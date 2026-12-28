#include "World/Gameplay/Runtime/GameHost.h"

#include "World/Asset/AsyncLoader.h"
#include "World/Asset/ScenePrefetch.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Core/Input.h"
#include "World/Level/Runtime/StreamingSettings.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Gameplay/Framework/InputMap.h"
#include "World/Gameplay/Framework/InputSystem.h"
#include "World/Gameplay/Framework/TimerSystem.h"

#include "World/Core/Application.h"
#include "World/Core/EngineHostMode.h"
#include "World/Core/Log.h"
#include "World/Core/StringPool.h"
#include "World/Core/WorldContext.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/SceneSerializer.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Network/NetSession.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiCommandRouter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string_view>
#include <utility>

namespace World::Gameplay
{
	namespace
	{
		bool ResolvePrimaryCamera(const Ref<Scene>& scene, entt::entity& camera, TransformComponent*& transform)
		{
			camera = entt::null;
			transform = nullptr;
			if (!scene)
				return false;

			Entity entity = scene->GetPrimaryCameraEntity();
			if (!entity || !entity.HasComponent<CameraComponent>() || !entity.HasComponent<TransformComponent>())
				return false;

			camera = static_cast<entt::entity>(entity);
			transform = &entity.GetComponent<TransformComponent>();
			return true;
		}

		// A headless host may never populate render transforms. Walk the current
		// authoritative TRS chain, including movement since the last render pass.
		bool StreamingPosition(const Scene& scene, entt::entity entity, glm::vec3& position)
		{
			const auto& registry = scene.GetRegistry();
			glm::vec4 origin(0.0f, 0.0f, 0.0f, 1.0f);
			for (unsigned depth = 0; depth <= 512; ++depth) // Hierarchy::SetParent depth limit
			{
				if (!registry.valid(entity) || scene.IsPendingDestroy(entity))
					return false;
				const auto* transform = registry.try_get<TransformComponent>(entity);
				if (!transform)
					return false;
				origin = transform->GetLocalMatrix() * origin;
				const auto* hierarchy = registry.try_get<HierarchyComponent>(entity);
				if (!hierarchy || !hierarchy->InheritTransform || hierarchy->Parent == entt::null)
				{
					position = glm::vec3(origin);
					return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
				}
				entity = hierarchy->Parent;
			}
			return false;
		}

		void StreamPlayerAreas(Level::LevelStreamingRuntime& streaming, Timestep frameTime,
			const Scene& scene, const Network::NetSession& session)
		{
			constexpr size_t capacity = Level::SpatialGridDriver::MaxObservers;
			const uint32_t players = session.PlayerCount();
			if (players > capacity)
				return; // Never withdraw demand for only a subset of the roster.

			struct Seat
			{
				uint64_t Object = 0;
				uint32_t Player = 0;
				uint32_t Priority = 0;
			};
			std::array<Seat, capacity> seats{};
			std::array<glm::vec3, capacity> positions{};
			for (uint32_t i = 0; i < players; ++i)
				seats[i].Player = session.PlayerAt(i);

			const auto& registry = scene.GetRegistry();
			const auto end = seats.begin() + players;
			for (const auto entity : registry.view<NetworkIdentityComponent, UUIDComponent, TransformComponent>())
			{
				const auto& identity = registry.get<NetworkIdentityComponent>(entity);
				if (!identity.Enabled || !identity.SyncTransform || identity.Dormant || !identity.Owner ||
					!scene.IsEntityInActiveDataLayers(entity) || registry.all_of<EditorOnlyComponent>(entity))
					continue;
				const auto seat = std::find_if(seats.begin(), end,
					[&](const Seat& s) { return s.Player == identity.Owner; });
				if (seat == end)
					continue;
				const uint64_t id = static_cast<uint64_t>(registry.get<UUIDComponent>(entity).ID);
				const uint32_t priority = session.StreamingAnchorPriority(id);
				if (!priority || (seat->Priority && (priority > seat->Priority ||
					(priority == seat->Priority && id >= seat->Object))))
					continue;
				glm::vec3 position;
				if (!StreamingPosition(scene, entity, position))
					continue;
				seat->Object = id;
				seat->Priority = priority;
				positions[seat - seats.begin()] = position;
			}
			size_t count = 0;
			for (uint32_t i = 0; i < players; ++i)
				if (seats[i].Object)
					positions[count++] = positions[i];
			streaming.UpdateObservers(frameTime, positions.data(), count);
		}
	}

	struct GameHost::ContextBinding
	{
		std::unique_ptr<WorldContext> Owned;
		WorldContext* Context = nullptr;
		UiHost* GameUi = nullptr;
		std::string ProjectUiEntry;
		bool Dedicated = false;
	};

	GameHost::GameHost()
	{
		m_WorldPositionResolver = [this](std::string_view target, glm::vec3& outWorld)
		{
			return ResolveWorldPositionByName(target, outWorld);
		};
	}

	GameHost::~GameHost()
	{
		Shutdown();
	}

	void GameHost::Init(const GameAppDesc& desc)
	{
		InitImpl(desc, nullptr);
	}

	void GameHost::Init(const GameAppDesc& desc, WorldContext& context)
	{
		InitImpl(desc, &context);
	}

	void GameHost::InitImpl(const GameAppDesc& desc, WorldContext* context)
	{
		if (m_Initialized)
			return;

		m_Context = std::make_unique<ContextBinding>();
		m_Context->Dedicated = !Application::HasInstance() && EngineEnvironment::IsHeadless();
		if (!context && Application::HasInstance())
			context = &Application::Get().GetContext();
		if (!context)
		{
			m_Context->Owned = std::make_unique<WorldContext>();
			context = m_Context->Owned.get();
		}
		m_Context->Context = context;

		if (!m_Context->Dedicated)
			PhysicsSettings::LoadFromProject(std::filesystem::current_path());
		GameAppDesc effectiveDesc = desc;
		effectiveDesc.FixedStepHz = PhysicsSettings::Get().FixedStepHz;

		if (!GameApp::Exists())
		{
			GameApp::Create(effectiveDesc);
			m_CreatedSession = true;
		}

		GameApp& app = GameApp::Get();
		app.SetPhaseCallbacks(
			[this](Timestep ts)
			{
				if (m_Scene && m_RuntimeStarted)
				{
					m_Scene->OnFixedUpdate(ts);
					Network::NetSession::Get().SyncScene(*m_Scene);
				}
			},
			[this](Timestep ts)
			{
				if (m_Scene && m_RuntimeStarted)
				{
					m_Scene->SetFixedStepAlpha(GameApp::Get().LastFixedStepAlpha());
					m_Scene->OnUpdateRuntime(ts);
				}
			},
			GameApp::PhaseCallback());

		InstallLevelServices(desc);

		if (!app.Saves())
			app.CreateSaveService([this] { return m_Scene.get(); });

		m_Initialized = true;
	}

	void GameHost::InstallLevelServices(const GameAppDesc& desc)
	{
		LevelService& levels = GameApp::Get().Levels();

		levels.SetSceneLoader([this](const std::filesystem::path& packageDir, std::string* error) -> Ref<Scene>
		{
			WorldContext* context = m_Context ? m_Context->Context : nullptr;
			if (!context)
			{
				if (error) *error = "no WorldContext available for level loading";
				return nullptr;
			}
			Level::LevelPackage package;
			if (!package.Load(packageDir, error))
				return nullptr;
			return package.Instantiate(*context);
		});

		levels.SetProgressCallback([this](const LevelLoadProgress& report)
		{
			m_LastLevelProgress = report;
			if (report.State == LevelLoadState::Failed)
			{
				WLD_CORE_ERROR("GameHost: level '{0}' failed: {1}", report.LevelId, report.Error);
				return;
			}
			if (report.State == LevelLoadState::Idle && report.Progress >= 1.0f)
			{
				const auto& service = GameApp::Get().Levels();
				if (!service.IsAdditiveLoad() && service.GetPrimaryLevel() == report.LevelId)
					if (auto scene = service.GetPrimaryScene())
						SetScene(scene, true);
			}
		});

		levels.SetContentRoot(desc.ContentRoot);
	}

	void GameHost::Shutdown()
	{
		StopRuntime();
		m_LevelStreaming.reset();
		m_LevelDeltaState.reset();
		m_Scene.reset();
		InvalidateWorldNameIndex();
		m_SceneRenderer.reset();
		m_LoadedPath.clear();

		if (m_Initialized)
		{
			if (GameApp* app = GameApp::TryGet())
			{
				app->SetPhaseCallbacks({}, {}, {});
				app->Levels().SetProgressCallback({});
				app->Levels().SetSceneLoader({});
			}
			m_Initialized = false;
		}

		if (m_CreatedSession)
		{
			GameApp::Shutdown();
			m_CreatedSession = false;
		}
		m_Context.reset();
	}

	void GameHost::SetRenderer(const Ref<SceneRenderer>& renderer)
	{
		m_SceneRenderer = renderer;
	}

	void GameHost::SetUiHost(UiHost& host, std::string projectEntry)
	{
		if (!m_Context || m_Context->Dedicated || host.IsSimulation() || UiHost::GetActive() != &host)
			return;
		m_Context->GameUi = &host;
		m_Context->ProjectUiEntry = std::move(projectEntry);
	}

	bool GameHost::LoadLevel(const std::string& scenePath, bool startRuntime)
	{
		if (scenePath.empty())
		{
			WLD_CORE_ERROR("GameHost::LoadLevel: empty scene path");
			return false;
		}

		if (startRuntime)
		{
			//
			const LevelService& levels = GameApp::Get().Levels();
			const std::filesystem::path sceneFsPath = std::filesystem::u8path(scenePath);
			std::string levelId = sceneFsPath.filename().u8string();
			if (sceneFsPath.extension() == Level::LevelPackage::EntryExtension)
				levelId = sceneFsPath.stem().u8string();

			if (const Level::LevelInfo* match = Level::LevelCatalog::Find(levels.GetLevels(), levelId))
			{
				if (levels.IsLoading())
					return false;
				if (levels.GetPrimaryLevel() == match->Id && levels.GetPrimaryScene() == m_Scene && m_RuntimeStarted)
					return true;
				if (LoadLevelById(match->Id))
					return true;

				std::string streamingError;
				if (StartLevelStreaming(match->Id, match->ContentDir, &streamingError))
				{
					StartRuntime();
					return true;
				}
				WLD_CORE_INFO("GameHost::LoadLevel: '{0}' not using streaming ({1}), falling back to direct instantiation",
					scenePath, streamingError);
			}
		}

		WorldContext* context = m_Context ? m_Context->Context : nullptr;
		if (!context)
		{
			WLD_CORE_ERROR("GameHost::LoadLevel('{0}') needs a WorldContext; call Init() first", scenePath);
			return false;
		}

		Ref<Scene> scene = CreateRef<Scene>(*context);
		SceneSerializer serializer(scene);
		if (!serializer.Deserialize(scenePath))
		{
			WLD_CORE_ERROR("GameHost::LoadLevel failed: '{0}' ({1})", scenePath, serializer.GetLastError());
			return false;
		}

		StopRuntime();
		m_LevelStreaming.reset();
		m_LevelDeltaState.reset();
		m_Scene = scene;
		InvalidateWorldNameIndex();
		m_LoadedPath = scenePath;
		ApplyViewportToScene();
		if (!m_Context->Dedicated)
		{
			const ScenePrefetchResult prefetch = PrefetchSceneAssets(*context, *m_Scene);
			WLD_CORE_INFO("[load] '{0}': assets prefetched={1} already-known={2} ({3})",
				scenePath, prefetch.Requested, prefetch.AlreadyKnown, DescribeAssetLoads());
		}

		bool hasCamera = false;
		{
			const Scene& constScene = *m_Scene;
			for (const auto entity : constScene.GetRegistry().view<CameraComponent>())
			{
				(void)entity;
				hasCamera = true;
				break;
			}
		}
		if (!hasCamera && !m_Context->Dedicated)
		{
			WLD_CORE_WARN("Scene '{0}' has no CameraComponent entity; nothing will be rendered", scenePath);
		}

		if (startRuntime)
			StartRuntime();

		WLD_CORE_INFO("GameHost loaded level '{0}' (runtime {1})", scenePath, startRuntime ? "started" : "not started");
		return true;
	}

	bool GameHost::StartLevelStreaming(const std::string& levelId,
		const std::filesystem::path& physicalDir, std::string* error)
	{
		WorldContext* context = m_Context ? m_Context->Context : nullptr;
		if (!context)
		{
			if (error) *error = "no WorldContext available for level streaming";
			return false;
		}

		auto streaming = std::make_unique<Level::LevelStreamingRuntime>();

		if (StreamingSettings::Generation() == 0)
		{
			std::filesystem::path manifestPath;
			if (Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
				StreamingSettings::LoadFromProject(std::filesystem::current_path());
		}

		const Asset::StreamingSettings& streamingSettings = StreamingSettings::Get();
		streaming->SetViewDistances(streamingSettings.ViewDistance, streamingSettings.UnloadDistance);
		streaming->SetTimeBudgetMs(streamingSettings.TimeBudgetMs);
		streaming->SetAsyncIO(streamingSettings.AsyncIO);
		streaming->SetMaxConcurrentLoads(streamingSettings.MaxConcurrentLoads);
		const bool asyncIO = streamingSettings.AsyncIO;

		if (!streaming->Initialize(*context, levelId, physicalDir, error))
			return false;

		Level::LevelWorldSettings world;
		if (m_Context->GameUi && GameApp::TryGet())
		{
			if (const auto* info = GameApp::Get().Levels().FindLevel(levelId))
			{
				Level::LevelPackage package;
				if (!package.LoadEntry(info->EntryPath, error))
					return false;
				world = package.GetWorld();
			}
		}
		StopRuntime();
		m_LevelStreaming.reset();
		m_LevelDeltaState.reset();
		m_Scene = CreateRef<Scene>(*context);
		InvalidateWorldNameIndex();
		ApplyViewportToScene();

		m_LevelDeltaState = std::make_unique<Level::DeltaStateRegistry>();
		streaming->SetScene(m_Scene.get());
		streaming->SetDeltaState(m_LevelDeltaState.get());
		m_LevelStreaming = std::move(streaming);

		m_LoadedPath = "levels/" + levelId;
		if (m_Context->GameUi)
		{
			auto& settings = m_Scene->GetWorldSettings();
			if (world.HasGravityOverride) settings.Gravity = world.Gravity;
			settings.PhysicsDebug = world.PhysicsDebug;
			settings.LevelScript = world.LevelScript;
			settings.UiEntry = world.UiEntry;
		}
		WLD_CORE_WARN("[level] Streaming mode: '{0}' ({1} chunks, async={2})",
			m_LoadedPath, m_LevelStreaming->TotalChunks(), asyncIO ? "on" : "off");
		return true;
	}

	void GameHost::SetScene(const Ref<Scene>& scene, bool startRuntime)
	{
		if (m_Scene == scene && m_RuntimeStarted == startRuntime)
			return;
		if (scene)
			scene->SetPhysicsInterpolationEnabled(true);
		StopRuntime();
		if (m_Scene != scene)
		{
			m_LevelStreaming.reset();
			m_LevelDeltaState.reset();
		}
		m_Scene = scene;
		InvalidateWorldNameIndex();
		m_LoadedPath.clear();
		ApplyViewportToScene();

		if (startRuntime)
			StartRuntime();
	}

	void GameHost::StartRuntime()
	{
		if (!m_Scene || m_RuntimeStarted)
			return;

		if (GameApp* app = GameApp::TryGet())
			Gameplay::TimerSystem::SetFixedDeltaSeconds(*m_Scene, static_cast<float>(app->FixedStepSeconds()));
		// Only a committed primary scene reaches this point. Install the entry
		// before startup systems examine ui.isOpen(), with no intermediate default page.
		if (m_Context && m_Context->GameUi && m_Context->GameUi == UiHost::GetActive())
		{
			const auto entry = UI::ResolveUiEntry(m_Context->ProjectUiEntry, m_Scene->GetWorldSettings().UiEntry);
			std::string error;
			if (!m_Context->GameUi->ActivateLevel(entry, &error))
				WLD_CORE_ERROR("[ui] cannot activate entry '{}': {}", entry.Target, error);
			else if (entry.Mode == UI::UiEntryMode::Document && Application::HasInstance())
			{
				auto& window = Application::Get().GetWindow();
				window.SetCursorLocked(false);
				window.SetCursorVisible(true);
			}
		}
		m_Scene->OnRuntimeStart();
		m_RuntimeStarted = true;
	}

	bool GameHost::LoadLevelById(const std::string& levelId, bool additive)
	{
		if (!m_Initialized)
		{
			WLD_CORE_ERROR("GameHost::LoadLevelById('{0}') called before Init()", levelId);
			return false;
		}
		return GameApp::Get().Levels().RequestLoad(levelId, additive);
	}

	void GameHost::StopRuntime()
	{
		if (!m_Scene || !m_RuntimeStarted)
			return;

		m_Scene->OnRuntimeStop();
		if (GameApp* app = GameApp::TryGet())
			app->Events().CancelPending(EventBus::TypeIdOf<UI::UiCommandEvent>());
		if (m_Context && m_Context->GameUi && m_Context->GameUi == UiHost::GetActive())
			m_Context->GameUi->CloseDocument();
		Gameplay::InputSystem::Forget(*m_Scene);
		if (m_IsRecording)
		{
			std::string recErr;
			StopRecording(&recErr);
		}
		m_RuntimeStarted = false;
	}

	void GameHost::Tick(Timestep frameTime, bool render)
	{
		if (m_LevelStreaming && m_Scene && Network::NetSession::Get().IsAuthority())
		{
			StreamPlayerAreas(*m_LevelStreaming, frameTime, *m_Scene, Network::NetSession::Get());
		}
		else if (m_LevelStreaming && m_Scene)
		{
			glm::mat4 viewProjection{ 1.0f };
			const bool hasCamera = [&]()
			{
				if (!m_SceneRenderer)
					return false;
				Entity camera = m_Scene->GetPrimaryCameraEntity();
				if (!camera.IsValid() || !camera.HasComponent<CameraComponent>()
					|| !camera.HasComponent<TransformComponent>())
					return false;
				glm::mat4 world = camera.GetComponent<TransformComponent>().GetLocalMatrix();
				if (camera.HasComponent<WorldTransformComponent>())
					world = camera.GetComponent<WorldTransformComponent>().Matrix;
				const Camera& view = m_Scene->GetCameraView(static_cast<entt::entity>(camera));
				viewProjection = view.GetProjectionMatrix() * glm::inverse(world);
				return true;
			}();

			const glm::vec3 viewPosition = hasCamera
				? glm::vec3(glm::inverse(viewProjection)[3])
				: glm::vec3(0.0f);
			m_LevelStreaming->Update(frameTime, viewPosition, viewProjection);
		}

		const bool pointerCaptured = m_PointerCaptured;
		m_PointerCaptured = false;

		if (!m_Initialized)
			return;

		if (!m_Context->Dedicated)
		{
			Gameplay::InputService& input = GameApp::Get().Input();
			input.SetFrameDelta(frameTime.GetSeconds());
			input.Poll(frameTime.GetSeconds(), pointerCaptured);
			input.BuildSnapshot(0);

			if (m_IsRecording)
			{
				m_RecordedFrames.push_back(
					input.CaptureFrame(0, static_cast<uint32_t>(m_RecordedFrames.size())));
			}
		}

		PumpAssetLoads();

		GameApp::Get().Levels().Pump();
		if (!m_Context->Dedicated && m_Scene && m_RuntimeStarted)
		{
			glm::vec2 mousePosition(0.0f);
			glm::vec2 scrollDelta(0.0f);
			if (Application::HasInstance())
			{
				const auto position = Input::GetMousePosition();
				mousePosition = glm::vec2(position.first, position.second);
				if (!pointerCaptured)
				{
					const auto scroll = Input::GetScrollDelta();
					scrollDelta = glm::vec2(scroll.first, scroll.second);
				}
			}
			Gameplay::InputSystem::Sample(*m_Scene, GameApp::Get().Input(), mousePosition, scrollDelta);
		}
		GameApp::Get().Tick(frameTime);
		if (!m_Context->Dedicated)
			GameApp::Get().Input().EndFrame();

		m_LastTickSeconds = frameTime.GetSeconds();
		if (const std::size_t pending = PendingAssetLoads(); pending > 0)
		{
			static uint64_t loadingFrame = 0;
			if (++loadingFrame % 120 == 1)
				WLD_CORE_INFO("[load] streaming: {0} asset(s) pending ({1})",
					pending, DescribeAssetLoads());
			return;
		}
		if (render && !m_Context->Dedicated)
			SubmitSceneRender();
	}

	void GameHost::PumpAssetLoads()
	{
		if (!m_Scene)
			return;
		if (AsyncLoader* loader = m_Scene->GetContext().Resources().TryGet<AsyncLoader>())
			loader->PumpCompletions();
		if (!m_Context || !m_Context->Dedicated)
			TextureLibrary::Get().PumpCompletions();
	}

	std::size_t GameHost::PendingAssetLoads() const
	{
		if (!m_Scene)
			return 0;
		const AsyncLoader* loader = m_Scene->GetContext().Resources().TryGet<AsyncLoader>();
		const auto textures = m_Context && m_Context->Dedicated ? 0 : TextureLibrary::Get().PendingCount();
		return (loader ? loader->PendingCount() : 0) + textures;
	}

	std::string GameHost::DescribeAssetLoads() const
	{
		if (!m_Scene)
			return {};
		const AsyncLoader* loader = m_Scene->GetContext().Resources().TryGet<AsyncLoader>();
		std::string mesh = loader ? loader->Describe() : std::string();
		const std::string textures = m_Context && m_Context->Dedicated ? std::string() : TextureLibrary::Get().DescribeLoads();
		if (!mesh.empty() && !textures.empty())
			return mesh + "  texture[" + textures + "]";
		return mesh.empty() ? textures : mesh;
	}

	void GameHost::SubmitSceneRender()
	{
		if (!m_Scene || !m_SceneRenderer || !m_RuntimeStarted)
			return;

		entt::entity camera = entt::null;
		TransformComponent* transform = nullptr;
		if (!ResolvePrimaryCamera(m_Scene, camera, transform))
			return;

				SceneRendererOptions runtimeOptions;
		runtimeOptions.ShowGrid = false;
		runtimeOptions.ShowDebugColliders = false;
		runtimeOptions.ShowDebugLights = false;
		runtimeOptions.ShowSelectionOutline = false;
		runtimeOptions.ShowNavMesh = false;
		m_SceneRenderer->BeginScene(m_Scene.get(), runtimeOptions);
		m_SceneRenderer->SetDeltaSeconds(m_LastTickSeconds);
		const glm::mat4 camMatrix = transform->GetLocalMatrix();
		const Camera& cameraView = m_Scene->GetCameraView(camera);
		m_SceneRenderer->SubmitScene(cameraView, camMatrix);
		m_SceneRenderer->EndScene();

		if (std::getenv("WLD_TRACE_HOST"))
		{
			static uint64_t calls = 0;
			++calls;
			if (calls <= 4 || calls % 120 == 0)
			{
				const glm::mat4& projection = cameraView.GetProjectionMatrix();
				WLD_CORE_INFO("[host] SubmitSceneRender call#{0} renderer={9} target={1}x{2} projDiag=({3},{4},{5}) camPos=({6},{7},{8})",
					calls, m_SceneRenderer->GetWidth(), m_SceneRenderer->GetHeight(),
					projection[0][0], projection[1][1], projection[2][2],
					camMatrix[3][0], camMatrix[3][1], camMatrix[3][2],
					static_cast<const void*>(m_SceneRenderer.get()));
			}
		}
	}

	bool GameHost::GetMainCameraViewProjection(glm::mat4& outViewProjection, glm::vec2& outScreenSize) const
	{
		outViewProjection = glm::mat4(1.0f);
		outScreenSize = glm::vec2(0.0f);

		entt::entity camera = entt::null;
		TransformComponent* transform = nullptr;
		if (!ResolvePrimaryCamera(m_Scene, camera, transform))
			return false;

		glm::vec2 screenSize(0.0f);
		if (m_SceneRenderer)
		{
			screenSize = glm::vec2(static_cast<float>(m_SceneRenderer->GetRequestedWidth()),
				static_cast<float>(m_SceneRenderer->GetRequestedHeight()));
		}
		else if (Application::HasInstance())
		{
			screenSize = glm::vec2(static_cast<float>(Application::Get().GetWindow().GetWidth()),
				static_cast<float>(Application::Get().GetWindow().GetHeight()));
		}
		if (!(screenSize.x > 0.0f) || !(screenSize.y > 0.0f))
			return false;

		const glm::mat4 cameraTransform = transform->GetLocalMatrix();
		const Camera& cameraView = m_Scene->GetCameraView(camera);
		outViewProjection = cameraView.GetProjectionMatrix() * glm::inverse(cameraTransform);
		outScreenSize = screenSize;
		return true;
	}

	void GameHost::InvalidateWorldNameIndex() const
	{
		m_WorldNameIndex.clear();
		m_WorldNameIndexScene = nullptr;
		m_WorldNameIndexTick = 0;
		m_WorldNameIndexValid = false;
	}

	bool GameHost::ResolveWorldPositionByName(std::string_view target, glm::vec3& outWorld) const
	{
		outWorld = glm::vec3(0.0f);
		if (target.empty())
			return false;

		const Scene* scene = m_Scene.get();
		if (scene == nullptr)
			return false;

		const uint64_t tick = scene->CurrentWorldTick();
		if (!m_WorldNameIndexValid || m_WorldNameIndexScene != scene || m_WorldNameIndexTick != tick)
		{
			m_WorldNameIndex.clear();
			const entt::registry& registry = std::as_const(*scene).GetRegistry();
			for (const entt::entity entity : registry.view<TagComponent>())
			{
				const NameId name = registry.get<TagComponent>(entity).Tag;
				if (!name.IsValid())
					continue;
				const std::string& text = StringPool::Get().NameOf(name);
				if (text.empty())
					continue;
				m_WorldNameIndex.emplace(std::string_view(text), entity);
			}
			m_WorldNameIndexScene = scene;
			m_WorldNameIndexTick = tick;
			m_WorldNameIndexValid = true;
		}

		const auto it = m_WorldNameIndex.find(target);
		if (it == m_WorldNameIndex.end())
			return false;

		const entt::entity entity = it->second;
		const entt::registry& registry = std::as_const(*scene).GetRegistry();
		if (!registry.valid(entity))
			return false;
		if (const auto* world = registry.try_get<WorldTransformComponent>(entity))
		{
			outWorld = glm::vec3(world->Matrix[3][0], world->Matrix[3][1], world->Matrix[3][2]);
			return true;
		}
		if (const auto* transform = registry.try_get<TransformComponent>(entity))
		{
			outWorld = transform->Location;
			return true;
		}
		return false;
	}

	void GameHost::ApplyViewportToScene()
	{
		if (!m_Scene)
			return;

		uint32_t width = 0;
		uint32_t height = 0;
		if (Application::HasInstance())
		{
			width = Application::Get().GetWindow().GetWidth();
			height = Application::Get().GetWindow().GetHeight();
		}
		else if (m_SceneRenderer)
		{
			width = m_SceneRenderer->GetWidth();
			height = m_SceneRenderer->GetHeight();
		}

		if (width == 0 || height == 0)
		{
			width = 1280;
			height = 720;
		}

		m_Scene->OnViewportResize(width, height);
	}

	bool GameHost::StartRecording(const std::filesystem::path& path)
	{
		m_RecordPath = path;
		m_RecordedFrames.clear();
		m_IsRecording = true;
		WLD_CORE_INFO("[replay] started recording input to '{0}'", path.string());
		return true;
	}

	bool GameHost::StopRecording(std::string* error)
	{
		if (!m_IsRecording)
		{
			if (error) *error = "not recording";
			return false;
		}
		m_IsRecording = false;
		ReplayHeader header;
		header.RandomSeed = 123456789ULL;
		header.FixedDelta = static_cast<float>(m_LastTickSeconds > 0.0 ? m_LastTickSeconds : (1.0 / 60.0));
		header.FrameCount = static_cast<uint32_t>(m_RecordedFrames.size());
		header.FinalStateHash = InputReplay::ComputeStateHash(m_RecordedFrames);
		const bool ok = InputReplay::Save(m_RecordPath, header, m_RecordedFrames, error);
		if (ok)
		{
			WLD_CORE_INFO("[replay] stopped recording: wrote {0} frame(s), hash 0x{1:08x} to '{2}'",
				header.FrameCount, header.FinalStateHash, m_RecordPath.string());
		}
		return ok;
	}

	bool GameHost::StartReplay(const std::filesystem::path& path, std::string* error)
	{
		ReplayHeader header;
		std::vector<InputFrame> frames;
		if (!InputReplay::Load(path, &header, &frames, error))
			return false;

		if (GameApp* app = GameApp::TryGet())
		{
			app->Input().SetInputSource(std::make_shared<ReplayInputSource>(std::move(frames)));
			WLD_CORE_INFO("[replay] started replay from '{0}' ({1} frame(s), hash 0x{2:08x})",
				path.string(), header.FrameCount, header.FinalStateHash);
			return true;
		}
		if (error) *error = "GameApp session does not exist";
		return false;
	}

	bool GameHost::IsReplaying() const
	{
		if (GameApp* app = GameApp::TryGet())
		{
			if (auto* rep = dynamic_cast<ReplayInputSource*>(app->Input().GetInputSource()))
				return !rep->IsFinished();
		}
		return false;
	}

}
