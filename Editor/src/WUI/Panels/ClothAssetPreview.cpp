#include "WUI/Panels/ClothAssetPreview.h"

#include "World/Asset/WModelIO.h"
#include "World/Core/Application.h"
#include "World/Core/KeyCodes.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Renderer/SceneRenderer.h"
#include "World/Scene/Components.h"
#include "World/Scene/SceneOcclusion.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiPlot.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <vector>

namespace World
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		using ClothAuthoring::Draft;
		using ClothAuthoring::Tool;
		const Wui::WuiId PreviewId = Wui::HashId("cloth.preview");

#include "WUI/Panels/ClothAssetPreview_Recording.inl"

		// Opt-in trace for a single benchmark document. Use the same frame key
		// as Application's frame timing CSV, with no disk I/O in the render loop.
		struct StudioTiming
		{
			struct Row
			{
				uint64_t HostFrame, Revision, Topology;
				size_t Retained, Bytes, AddedBytes, Vertices;
				double StageMs, RecordMs;
				uint32_t Width, Height, Cuts, Tears;
				bool Live, Playing, RecordingEnabled, Appended, Cutting;
			};
			std::filesystem::path Path;
			std::vector<Row> Rows;

			explicit StudioTiming(const char* path) : Path(std::filesystem::u8path(path))
			{
				Rows.reserve(65536);
			}

			~StudioTiming()
			{
				if (Rows.empty()) return;
				std::ofstream out(Path, std::ios::trunc);
				out.imbue(std::locale::classic());
				out << "host_frame,revision,topology,retained,bytes,added_bytes,vertices,stage_ms,record_ms,"
					"width,height,cuts,tears,live,playing,recording,appended,cutting\n"
					<< std::fixed << std::setprecision(6);
				for (const auto& r : Rows)
					out << r.HostFrame << ',' << r.Revision << ',' << r.Topology << ',' << r.Retained << ','
						<< r.Bytes << ',' << r.AddedBytes << ',' << r.Vertices << ',' << r.StageMs << ',' << r.RecordMs
						<< ',' << r.Width << ',' << r.Height << ',' << r.Cuts << ',' << r.Tears << ',' << r.Live
						<< ',' << r.Playing << ',' << r.RecordingEnabled << ',' << r.Appended << ',' << r.Cutting << '\n';
				out.close();
				if (!out) WLD_CORE_WARN("[cloth] could not write studio timing: {0}", Path.u8string());
			}
		};

		// Test-only, one-shot readback. Keep the source texture alive until the
		// fence signals, including across resizes. No GPU waits in the draw loop.
		struct PreviewCapture
		{
			std::filesystem::path Path;
			Rhi::Handle<Rhi::Texture> Source;
			Rhi::Handle<Rhi::CommandQueue> Queue;
			Rhi::Handle<Rhi::CommandBuffer> Commands;
			Rhi::Handle<Rhi::Buffer> Readback;
			Rhi::Handle<Rhi::Fence> Fence;
			unsigned Warmup = 8;

			bool Tick(const Rhi::Handle<Rhi::Texture>& color)
			{
				if (Warmup) { --Warmup; return false; }
				if (!Fence)
				{
					Source = color;
					const auto& desc = Source->GetDesc();
					if (desc.Format != Rhi::Format::R8G8B8A8_UNORM) return true;
					const auto device = Renderer::GetDevice();
					Rhi::BufferDesc buffer;
					buffer.Size = uint64_t(desc.Extent.Width) * desc.Extent.Height * 4;
					buffer.Usage = Rhi::BufferUsageTransferDst;
					buffer.Memory = Rhi::MemoryHint::HostVisible;
					buffer.DebugName = "ClothPreview.Readback";
					Readback = device->CreateBuffer(buffer);
					Queue = device->CreateQueue(buffer.DebugName);
					Commands = device->CreateCommandBuffer(buffer.DebugName);
					Fence = device->CreateFence();
					if (!Queue || !Commands || !Readback || !Fence) return true;
					Rhi::ResourceBarrier copy;
					copy.Texture = Source;
					copy.Before = Rhi::ResourceState::ShaderReadOnly;
					copy.After = Rhi::ResourceState::CopySrc;
					Commands->Begin();
					Commands->PipelineBarrier({copy});
					Commands->CopyTextureToBuffer(Source, Readback, 0);
					std::swap(copy.Before, copy.After);
					Commands->PipelineBarrier({copy});
					Commands->End();
					Rhi::SubmitInfo submit;
					submit.CommandBuffers = { Commands };
					submit.Fence = Fence;
					Queue->Submit(submit);
					return false;
				}
				if (!Fence->IsSignaled()) return false;
				const auto pixels = static_cast<const uint8_t*>(Readback->Map());
				if (!pixels) return true;
				const auto& size = Source->GetDesc().Extent;
				std::ofstream out(Path, std::ios::binary);
				out << "P6\n" << size.Width << ' ' << size.Height << "\n255\n";
				std::vector<char> row(size_t(size.Width) * 3);
				for (uint32_t y = size.Height; y > 0 && out; --y)
				{
					const auto* src = pixels + size_t(y - 1) * size.Width * 4;
					for (uint32_t x = 0; x < size.Width; ++x)
						std::memcpy(row.data() + 3 * x, src + 4 * x, 3);
					out.write(row.data(), static_cast<std::streamsize>(row.size()));
				}
				Readback->Unmap();
				if (!out) WLD_CORE_WARN("[cloth] could not write preview capture: {0}", Path.u8string());
				return true;
			}
		};

		struct Bounds
		{
			glm::vec3 Min { std::numeric_limits<float>::max() };
			glm::vec3 Max { -std::numeric_limits<float>::max() };

			void Add(const glm::vec3& p)
			{
				Min = glm::min(Min, p);
				Max = glm::max(Max, p);
			}
			glm::vec3 Center() const { return (Max + Min) * .5f; }
			float Span() const
			{
				const glm::vec3 size = Max - Min;
				return std::max({size.x, size.y, size.z, .01f});
			}
		};

		// Keep pointer rays and the displayed perspective in the same coordinate
		// system. SceneRenderer owns the backend-specific projection adjustment.
		struct OrbitCamera
		{
			inline static const float Fov = glm::radians(40.f);
			float Yaw = 0, Pitch = 0, Distance = 1, Span = 1, FramedAspect = 0;
			glm::vec3 Center {}, Eye {}, Right {}, Up {}, Back {};
			glm::mat4 Projection { 1.f }, Transform { 1.f };
			bool FitPending = true;

			void Update(float aspect)
			{
				// Stop the orbit just above the floor without shifting its pivot.
				const float floor = Span * .002f;
				Center.y = std::max(Center.y, floor);
				Pitch = std::max(Pitch, std::asin(std::max(-1.f, (floor - Center.y) / Distance)));
				Back = { std::sin(Yaw) * std::cos(Pitch), std::sin(Pitch), std::cos(Yaw) * std::cos(Pitch) };
				Right = { std::cos(Yaw), 0.f, -std::sin(Yaw) };
				Up = glm::cross(Back, Right);
				Eye = Center + Back * Distance;
				Transform = glm::mat4(glm::vec4(Right, 0), glm::vec4(Up, 0), glm::vec4(Back, 0), glm::vec4(Eye, 1));
				Projection = glm::perspective(Fov, aspect, Span * .001f, Distance + Span * 30.f);
			}

			void Fit(const Bounds& box, float aspect)
			{
				Center = box.Center();
				Span = box.Span();
				Update(aspect);
				Distance = .05f * Span;
				for (unsigned i = 0; i < 8; ++i)
				{
					const glm::vec3 corner(i & 1 ? box.Max.x : box.Min.x, i & 2 ? box.Max.y : box.Min.y,
						i & 4 ? box.Max.z : box.Min.z);
					const auto v = corner - Center;
					const float halfHeight = std::max(std::abs(glm::dot(v, Right)) / aspect, std::abs(glm::dot(v, Up)));
					Distance = std::max(Distance, glm::dot(v, Back) + 1.18f * halfHeight / std::tan(Fov * .5f));
				}
				FitPending = false;
				FramedAspect = aspect;
				Update(aspect);
			}

			ClothBladeRay Ray(const glm::vec2& local, const Wui::WuiRect& rect) const
			{
				const float units = std::tan(Fov * .5f) / rect.H;
				return { Eye, glm::normalize(-Back + units * ((2.f * local.x - rect.W) * Right +
					(rect.H - 2.f * local.y) * Up)) };
			}
		};
	}

	struct ClothAssetPreview::State
	{
		Ref<Scene> Stage;
		Entity Cloth, Ground, Stand, Character;
		std::vector<Entity> Parts;
		Draft Source;
		std::string Logical, RigPath, Message;
		Bounds Rest;
		OccluderMeshData Body;
		glm::vec3 BodyOffset {};
		OrbitCamera Orbit;
		Ref<SceneRenderer> View;
		std::unique_ptr<PreviewCapture> Capture;
		std::unique_ptr<StudioTiming> Timing;
		uint64_t Texture = 0;
		uint32_t Generation = 0;
		uint32_t PendingWidth = 0, PendingHeight = 0;
		Clock::time_point ResizeTime {};
		Clock::time_point LastTime {};
		bool Running = true, AdvanceOne = false;
		Recording Take;
		std::optional<ClothQualitySettings> Quality;
		std::vector<uint8_t> Selection;
		uint32_t PatternHover = UINT32_MAX, Hover = UINT32_MAX, Pick = UINT32_MAX;
		bool SelectVertex = false, MaskBrush = true;
		mutable uint64_t CheckedTopology = 0;
		mutable bool PatternMatches = false;
		ClothAuthoring::Stroke Stroke;
		enum class Drag { None, Orbit, Pan, Tool };
		Drag Action = Drag::None;
		int Button = 0;
		uint64_t LastFrame = 0, LastDrawFrame = 0;
		glm::vec2 Previous {};
		float CursorRadius = 0;
		Tool CursorMode = Tool::Select;

		State()
		{
			Stage = CreateRef<Scene>(Application::Get().GetContext());
			ClothSystem::SetAssetPreview(*Stage);
			auto create = [&](const char* name)
			{
				Entity e = Entity::CreateEntity(Stage.get(), name);
				e.AddComponent<TransformComponent>();
				return e;
			};
			Cloth = create("Cloth");
			Cloth.AddComponent<ClothComponent>();
			Cloth.AddComponent<ClothInteractionComponent>().Cutting = 1;
			Cloth.AddComponent<ClothDamageComponent>();
			Ground = create("Floor");
			Ground.AddComponent<BoxCollider3DComponent>();
			Character = create("Bind pose");
			Stand = create("Support");
			auto light = create("Key light");
			auto& key = light.AddComponent<DirectionalLightComponent>();
			key.Direction = { .4f, -.72f, -.57f };
			key.Intensity = 2.f;
			auto fill = create("Fill light");
			fill.AddComponent<DirectionalLightComponent>().Direction = { -.5f, -.35f, .8f };
			if (const auto* path = std::getenv("WLD_CLOTH_PREVIEW_CAPTURE"); path && *path)
			{
				Capture = std::make_unique<PreviewCapture>();
				Capture->Path = std::filesystem::u8path(path);
			}
			if (const auto* path = std::getenv("WLD_CLOTH_STUDIO_TIMING_CSV"); path && *path)
				Timing = std::make_unique<StudioTiming>(path);
			Renderer::RegisterDeviceReleaseHook(this, [this] { ReleaseView(); });
		}

		~State()
		{
			Renderer::UnregisterDeviceReleaseHook(this);
			if (View) Renderer::WaitForGpu();
			ReleaseView();
			ClothSystem::Release(*Stage, Cloth);
			ClothAuthoring::Erase(Cloth);
			ClothSystem::Clear(*Stage);
		}

		void ReleaseView()
		{
			Capture.reset();
			if (Texture && Generation == Wui::WuiTextureRegistry::Get().Generation())
				Wui::WuiTextureRegistry::Get().Update(Texture, {});
			Texture = 0;
			if (View) View->Shutdown();
			View.reset();
		}

		void Resize(uint32_t width, uint32_t height, Clock::time_point now)
		{
			// Defer allocations while the independent window is being dragged.
			// WUI stretches the previous target but camera/rays use the live rect.
			if (!View)
			{
				View = CreateRef<SceneRenderer>();
				View->OnResize(width, height);
				View->Init();
			}
			else if (PendingWidth != width || PendingHeight != height)
				ResizeTime = now + std::chrono::milliseconds(90);
			else if (now >= ResizeTime && (width != View->GetRequestedWidth() || height != View->GetRequestedHeight()))
				View->OnResize(width, height);
			PendingWidth = width;
			PendingHeight = height;
		}

		const ClothFrame* Frame() const { return ClothSystem::GetFrame(*Stage, Cloth); }
		bool CanEditPattern() const;
		void Show(size_t index, bool reference = false);
		void Live();
		void Replay();
		void ClearStageHistory()
		{
			Take = {};
			CheckedTopology = UINT64_MAX;
			PatternMatches = false;
			Selection.clear();
			PatternHover = Hover = Pick = UINT32_MAX;
			AdvanceOne = false;
			LastTime = {};
			CursorRadius = 0.f;
		}
		static bool FreeStanding(const ClothAuthoring::Fabric& asset)
		{
			return (asset.Shape < 2 || asset.Shape == 4 || asset.Shape == 5) &&
				asset.AnchorBone.empty() && asset.Colliders.empty();
		}
		void Arrange();
		bool BindModel(const std::string& logical);
		bool ApplySource(bool reset);
		Draft Finish();
		Draft Interact(Wui::WuiContext& ctx, const Wui::WuiRect& rect, bool interactive);
		void Draw(Wui::WuiContext& ctx, const Wui::WuiRect& rect);
		void ClipRay(ClothBladeRay& ray) const;
	};

	void ClothAssetPreview::State::Arrange()
	{
		// Everything in this stage is in metres. Keep the character and its
		// attachment in the same local space, even for off-centre source models.
		Rest = {};
		for (const auto& v : Source->Vertices) Rest.Add(v.Position);
		const auto size = Rest.Max - Rest.Min;
		const float span = Rest.Span();
		const bool horizontal = Source->Shape == 4 || Source->Shape == 5;
		const float height = horizontal ? span * .48f : std::max(.06f, span * .08f);
		const glm::vec3 offset(-Rest.Center().x, height - Rest.Min.y, -Rest.Center().z);
		auto& cloth = Cloth.GetComponent<ClothComponent>();
		const bool independent = RigPath.empty() || FreeStanding(*Source);
		Cloth.GetComponent<TransformComponent>().SetLocation(independent ? offset :
			cloth.TargetEntityUuid ? glm::vec3(0.f) : BodyOffset);
		Character.GetComponent<TransformComponent>().SetLocation(BodyOffset);
		for (auto part : Parts) part.GetComponent<TransformComponent>().SetLocation(BodyOffset);
		const float groundSpan = std::max(2.f, span) * 10.f;
		auto& floor = Ground.GetComponent<TransformComponent>();
		floor.SetLocation({0, -.5f, 0});
		floor.SetScale({groundSpan, 1, groundSpan});

		const bool table = Source->Shape == 4;
		if (independent && (table || Source->Shape < 2))
		{
			auto& support = Stand.GetComponent<TransformComponent>();
			const float bar = std::max(.008f, span * .015f);
			const float clearance = std::max(bar, Source->Fabric.Thickness * 3.f);
			if (table)
			{
				const float top = std::max(height * .5f, height - clearance);
				support.SetScale({size.x * .56f, top, size.z * .56f});
				support.SetLocation({0, top * .5f, 0});
			}
			else if (Source->Shape == 0)
			{
				support.SetScale({size.x + bar * 4, bar, bar});
				support.SetLocation({0, height + size.y + clearance, 0});
			}
			else
			{
				const float post = height + size.y + bar * 2;
				support.SetScale({bar, post, bar});
				support.SetLocation({-size.x * .5f - clearance, post * .5f, 0});
			}
			Stand.AddOrReplaceComponent<MeshRendererComponent>().Color = { .28f, .32f, .37f, 1.f };
			Stand.AddOrReplaceComponent<BoxCollider3DComponent>();
		}
		else
		{
			Stand.RemoveComponent<MeshRendererComponent>();
			Stand.RemoveComponent<BoxCollider3DComponent>();
		}
	}

	bool ClothAssetPreview::State::BindModel(const std::string& logical)
	{
		const bool ownModel = Source->Shape == 6 && !logical.empty() && Source->Model == logical;
		Asset::WModelData model;
		std::vector<int32_t> visible;
		int32_t range = 0;
		bool skinned = false;
		if (!logical.empty())
		{
			if (!Asset::WModelIO::ReadFile(logical, model, &Message)) return false;
			// Imported models may keep alternate detail levels in one file.
			// Exclude ranges used only by a lower-LOD node (or its children).
			std::vector<uint8_t> detail(model.Meshes.size());
			for (const auto& node : model.Nodes)
			{
				if (node.MeshIndex < 0 || size_t(node.MeshIndex) >= detail.size()) continue;
				bool lower = false;
				const auto* parent = &node;
				for (size_t depth = 0; depth < model.Nodes.size() && !lower; ++depth)
				{
					std::string name = parent->Name;
					std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
					const auto tag = name.rfind("lod");
					if (tag != std::string::npos)
					{
						size_t i = tag + 3;
						while (i < name.size() && (name[i] == '_' || name[i] == ' ' || name[i] == '-')) ++i;
						for (; i < name.size() && name[i] >= '0' && name[i] <= '9'; ++i)
							if (name[i] != '0') lower = true;
					}
					if (parent->Parent < 0 || size_t(parent->Parent) >= model.Nodes.size()) break;
					parent = &model.Nodes[parent->Parent];
				}
				detail[node.MeshIndex] |= lower ? 1 : 2;
			}
			const auto hasSkin = [&](const Asset::WModelMeshRange& mesh)
			{
				if (mesh.SkinIndex < 0 || size_t(mesh.SkinIndex) >= model.Skins.size() ||
					model.Skins[mesh.SkinIndex].JointNodes.empty()) return false;
				const auto weighted = [](const auto& vertices, size_t i)
				{
					return i < vertices.size() && glm::any(glm::greaterThan(vertices[i].Weights, glm::vec4(0.f)));
				};
				for (size_t j = mesh.FirstSubmesh; j < size_t(mesh.FirstSubmesh) + mesh.SubmeshCount &&
					j < model.Submeshes.size(); ++j)
				{
					const auto& part = model.Submeshes[j];
					const size_t end = std::min(model.Indices.size(), size_t(part.IndexOffset) + part.IndexCount);
					for (size_t k = part.IndexOffset; k < end; ++k)
						if (weighted(model.SkinVertices, model.Indices[k]) || weighted(model.SkinVertices1, model.Indices[k]))
							return true;
				}
				return false;
			};
			if (ownModel)
			{
				range = std::max(0, Source->SourceMeshIndex);
				if (!Asset::ClothAssetIO::MatchesModel(*Source, model, range, &Message)) return false;
				skinned = size_t(range) < model.Meshes.size() && hasSkin(model.Meshes[range]);
			}
			else
			{
				const auto found = std::find_if(model.Meshes.begin(), model.Meshes.end(), [&](const auto& mesh)
				{
					return detail[&mesh - model.Meshes.data()] != 1 && hasSkin(mesh);
				});
				if (found == model.Meshes.end())
				{
					Message = Wui::Tr("cloth.preview.no_skin", "Select a model with a skeleton and skin weights.");
					return false;
				}
				range = static_cast<int32_t>(found - model.Meshes.begin());
				skinned = true;
			}
			if (size_t(range) < model.Meshes.size()) visible.push_back(range);
			if (skinned)
			{
				const auto& joints = model.Skins[model.Meshes[range].SkinIndex].JointNodes;
				for (size_t i = 0; i < model.Meshes.size(); ++i)
				{
					const auto& part = model.Meshes[i];
					if (i == size_t(range) || detail[i] == 1 || !hasSkin(part)) continue;
					if (model.Skins[part.SkinIndex].JointNodes == joints) visible.push_back(int32_t(i));
				}
			}
		}

		Cloth.RemoveComponent<SkinnedMeshRendererComponent>();
		Cloth.RemoveComponent<MeshRendererComponent>();
		Character.RemoveComponent<SkinnedMeshRendererComponent>();
		for (auto part : Parts) part.RemoveComponent<SkinnedMeshRendererComponent>();
		auto& cloth = Cloth.GetComponent<ClothComponent>();
		cloth.TargetEntityUuid = 0;
		RigPath = logical;
		Body = {};
		BodyOffset = {};
		if (!logical.empty())
		{
			Entity target = ownModel ? Cloth : Character;
			if (skinned)
			{
				auto& skin = target.AddComponent<SkinnedMeshRendererComponent>();
				skin.Mesh = AssetRef::FromPath(logical);
				skin.MeshIndex = range;
			}
			else
			{
				auto& mesh = target.AddComponent<MeshRendererComponent>();
				mesh.Mesh = AssetRef::FromPath(logical);
				mesh.MeshIndex = range;
			}
			BodyOffset.y = -model.Bounds.Min.y;
			if (FreeStanding(*Source))
			{
				// A curtain hangs from its rail, not from the character's feet.
				// Place a scale reference alongside it without adding ghost
				// skeleton contacts at the cloth's local transform.
				Bounds bounds;
				for (const auto& v : Source->Vertices) bounds.Add(v.Position);
				BodyOffset.x = (bounds.Max.x - bounds.Min.x) * .5f + .15f * bounds.Span() - model.Bounds.Min.x;
				BodyOffset.z = -.5f * (model.Bounds.Min.z + model.Bounds.Max.z);
			}
			else if (!ownModel) cloth.TargetEntityUuid = uint64_t(Character.GetComponent<UUIDComponent>().ID);

			// Only the visible bind-pose submeshes may block tools. In particular,
			// never hit the original triangles replaced by the simulated garment.
			for (size_t i = 0; i < visible.size(); ++i)
			{
				if (i)
				{
					if (Parts.size() < i)
					{
						auto part = Entity::CreateEntity(Stage.get(), "Bind pose part");
						part.AddComponent<TransformComponent>();
						Parts.push_back(part);
					}
					auto& part = Parts[i - 1].AddComponent<SkinnedMeshRendererComponent>();
					part.Mesh = AssetRef::FromPath(logical);
					part.MeshIndex = visible[i];
				}
				const auto& mesh = model.Meshes[visible[i]];
				for (size_t j = mesh.FirstSubmesh; j < size_t(mesh.FirstSubmesh) + mesh.SubmeshCount &&
					j < model.Submeshes.size(); ++j)
				{
					if (ownModel && !i && (cloth.TargetSubmesh < 0 || j == size_t(cloth.TargetSubmesh))) continue;
					const auto& sub = model.Submeshes[j];
					const size_t end = std::min(model.Indices.size(), size_t(sub.IndexOffset) + sub.IndexCount);
					for (size_t k = sub.IndexOffset; k + 2 < end; k += 3)
					{
						const auto a = model.Indices[k], b = model.Indices[k + 1], c = model.Indices[k + 2];
						if (std::max({a,b,c}) >= model.Vertices.size()) continue;
						Body.Tris.push_back({model.Vertices[a].Position + BodyOffset, model.Vertices[b].Position + BodyOffset,
							model.Vertices[c].Position + BodyOffset});
					}
				}
			}
			if (!Body.Tris.empty()) FinalizeOccluderMeshData(Body);
		}
		Arrange();
		Orbit.FitPending = true;
		return true;
	}

	bool ClothAssetPreview::State::ApplySource(bool reset)
	{
		auto& work = ClothAuthoring::For(Cloth);
		work.Base.reset();
		work.Preview.reset();
		work.Error.clear();
		if (reset)
		{
			// Bootstrap the actual source/rig before the first working copy.
			// Zero time publishes the mesh without consuming a physics step.
			ClothSystem::PrepareFrame(*Stage, 0.f);
			ClothSystem::Reset(*Stage, Cloth);
			ClothSystem::SetPaused(*Stage, Cloth, !Running);
		}
		if (!ClothSystem::SetPreviewAsset(*Stage, Cloth, *Source))
		{
			Message = Frame() && !Frame()->Error.empty() ? Frame()->Error :
				Wui::Tr("panel.properties.fabric.preview_failed", "Invalid cloth preview. Check the mesh and joint names.");
			return false;
		}
		work.Preview = Source;
		ClothSystem::PrepareFrame(*Stage, 0.f);
		const auto* f = Frame();
		if (!f || !f->Error.empty() || f->Positions.empty()) return false;
		work.PreviewTopology = f->TopologyRevision;
		return true;
	}

	ClothAssetPreview::ClothAssetPreview() : m_State(std::make_unique<State>()) {}
	ClothAssetPreview::~ClothAssetPreview() = default;
	Entity ClothAssetPreview::Owner() const { return m_State->Cloth; }
	const ClothFrame* ClothAssetPreview::Frame() const { return m_State->Frame(); }
	const std::optional<ClothQualitySettings>& ClothAssetPreview::QualityOverride() const { return m_State->Quality; }

	void ClothAssetPreview::SetQualityOverride(const std::optional<ClothQualitySettings>& quality)
	{
		auto& s = *m_State;
		if (!s.Take.Live() || quality == s.Quality) return;
		s.Quality = quality;
		ClothSystem::SetPreviewQuality(*s.Stage, s.Quality ? &*s.Quality : nullptr);
	}

	ClothAuthoring::Workspace& ClothAssetPreview::Tools() { return ClothAuthoring::For(Owner()); }
	const std::string& ClothAssetPreview::Model() const { return m_State->RigPath; }
	const std::string& ClothAssetPreview::Error() const
	{
		if (!m_State->Message.empty()) return m_State->Message;
		if (const auto* frame = Frame(); frame && !frame->Error.empty()) return frame->Error;
		return ClothAuthoring::For(Owner()).Error;
	}

	bool ClothAssetPreview::Load(Draft draft, bool fit, const std::string& logical)
	{
		auto& s = *m_State;
		s.Message.clear();
		if (!draft || !Asset::ClothAssetIO::Validate(*draft, &s.Message)) return false;
		s.Finish();
		s.Live();
		const bool first = !s.Source;
		const bool changed = first || fit || s.Logical != logical || s.Source->Shape != draft->Shape ||
			s.Source->Model != draft->Model || s.Source->SourceMeshIndex != draft->SourceMeshIndex ||
			s.Source->TargetSubmesh != draft->TargetSubmesh || s.Source->Id != draft->Id;
		const bool moveRig = !changed && !s.RigPath.empty() &&
			State::FreeStanding(*s.Source) != State::FreeStanding(*draft);
		const bool rebind = changed || moveRig || s.Source->AnchorBone != draft->AnchorBone;
		s.Logical = logical;
		s.Source = std::move(draft);
		auto& cloth = s.Cloth.GetComponent<ClothComponent>();
		cloth.Fabric = logical.empty() ? AssetRef{} : AssetRef::FromPath(logical);
		cloth.Shape = s.Source->Shape;
		cloth.Preset = s.Source->Preset;
		cloth.TargetSubmesh = s.Source->TargetSubmesh;
		if (first)
		{
			auto& physics = s.Cloth.GetComponent<ClothInteractionComponent>();
			physics.Tearing = cloth.Shape == 0;
		}
		if (changed || moveRig) s.ClearStageHistory();
		if (moveRig && !s.BindModel(s.RigPath)) return false;
		if (changed)
		{
			// Explicit reloads can replace the source while preserving its UUID.
			// Rebuild the binding against that source, not the old working copy.
			if (!first) ClothSystem::ClearPreviewAsset(*s.Stage, s.Cloth);
			const bool wearable = cloth.Shape == 2 || cloth.Shape == 3 || cloth.Shape == 7;
			const bool horizontal = cloth.Shape == 4 || cloth.Shape == 5;
			s.Orbit.Yaw = cloth.Shape == 2 || cloth.Shape == 7 ? glm::radians(158.f) :
				glm::radians(horizontal || wearable ? 25.f : 0.f);
			s.Orbit.Pitch = glm::radians(horizontal ? 38.f : 7.f);
			s.Orbit.FitPending = true;
			std::string model = first || fit ? s.Source->Model : s.RigPath;
			if ((first || fit) && model.empty() && (wearable ||
				!s.Source->AnchorBone.empty() || !s.Source->Colliders.empty()))
				model = "engine/models/characters/mannequin.wmodel";
			if (!s.BindModel(model))
			{
				// A missing source must leave a valid stage and framing bounds,
				// including when an external file changed during a reload.
				s.BindModel({});
				if (cloth.Shape != 6 && s.Source->AnchorBone.empty() && s.Source->Colliders.empty()) s.Message.clear();
			}
		}
		return s.ApplySource(rebind) && s.Message.empty();
	}

	bool ClothAssetPreview::SetModel(const std::string& logical)
	{
		auto& s = *m_State;
		if (!s.Source || !s.Take.Live() || s.Action != State::Drag::None) return false;
		s.Message.clear();
		if (logical.empty() && (!s.Source->AnchorBone.empty() || !s.Source->Colliders.empty()))
		{
			s.Message = Wui::Tr("panel.cloth.rig_required", "Select another character or clear the anchor and bone capsules before removing this one.");
			return false;
		}
		// Resolve the actual garment mapping, joint names and collision bones on
		// an isolated, unrendered stage. A failed attempt must never reset the
		// current solver, cuts, recording, selection or camera.
		State trial;
		if (s.Quality) ClothSystem::SetPreviewQuality(*trial.Stage, &*s.Quality);
		trial.Source = s.Source;
		trial.Logical = s.Logical;
		trial.Running = s.Running;
		trial.Cloth.GetComponent<ClothComponent>() = s.Cloth.GetComponent<ClothComponent>();
		trial.Cloth.GetComponent<ClothInteractionComponent>() = s.Cloth.GetComponent<ClothInteractionComponent>();
		trial.Cloth.GetComponent<ClothDamageComponent>() = s.Cloth.GetComponent<ClothDamageComponent>();
		if (!trial.BindModel(logical) || !trial.ApplySource(true))
		{
			s.Message = trial.Message;
			if (s.Message.empty() && trial.Frame()) s.Message = trial.Frame()->Error;
			if (s.Message.empty()) s.Message = Wui::Tr("panel.cloth.incompatible", "This character does not match the garment's bones.");
			return false;
		}

		// Publish the validated stage itself. No second disk read or fallible
		// rebind after validation. Keep this frame's renderer, texture registry
		// slot and tool workspace alive, including references held by the panel.
		auto& work = ClothAuthoring::For(s.Cloth);
		auto& initialized = ClothAuthoring::For(trial.Cloth);
		std::swap(work.Owner, initialized.Owner);
		work.Preview = s.Source;
		work.PreviewTopology = initialized.PreviewTopology;
		work.Base.reset();
		work.Error.clear();
		std::swap(s.Stage, trial.Stage);
		std::swap(s.Cloth, trial.Cloth);
		std::swap(s.Character, trial.Character);
		std::swap(s.Stand, trial.Stand);
		std::swap(s.Ground, trial.Ground);
		s.Parts = std::move(trial.Parts);
		s.RigPath = std::move(trial.RigPath);
		s.Body = std::move(trial.Body);
		s.BodyOffset = trial.BodyOffset;
		s.Rest = trial.Rest;
		s.ClearStageHistory();
		s.Orbit.FitPending = true;
		return true;
	}

	bool ClothAssetPreview::Playing() const { return m_State->Running; }
	void ClothAssetPreview::SetPlaying(bool playing)
	{
		auto& s = *m_State;
		s.Live();
		s.Running = playing;
		s.AdvanceOne = false;
		s.LastTime = {};
		ClothSystem::SetPaused(*s.Stage, s.Cloth, !playing);
	}
	void ClothAssetPreview::Step()
	{
		SetPlaying(false);
		m_State->AdvanceOne = true;
		ClothSystem::SingleStep(*m_State->Stage, Owner());
	}
	void ClothAssetPreview::Reset()
	{
		auto& s = *m_State;
		s.Finish();
		s.Message.clear();
		Tools().Error.clear();
		SetPlaying(s.Running);
		ClothSystem::Reset(*s.Stage, s.Cloth);
		ClothSystem::PrepareFrame(*s.Stage, 0.f);
	}
	void ClothAssetPreview::Fit() { m_State->Orbit.FitPending = true; }

#include "WUI/Panels/ClothAssetPreview_Timeline.inl"
#include "WUI/Panels/ClothAssetPreview_Input.inl"
}
