#pragma once
#include "World/Core/Timestep.h"
#include "World/Core/UUID.h"
#include "World/Core/RuntimeContract.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Prefab/PrefabTypes.h"
#include "World/Renderer/EditorCamera.h"
#include "World/Physics/PhysicsEvents.h"
#include "World/Renderer/RenderExtract.h"
#include "World/Scene/ISystem.h"
#include "World/Scene/Query.h"
#include "World/Scene/SceneOctree.h"
#include <box2d/id.h>
#include <cstddef>
#include <entt.hpp>
#include <functional>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World
{
namespace Animation
{
	struct AnimationEvent
	{
	entt::entity Entity = entt::null;
	std::string EventTag;
	uint32_t FrameIndex = 0;
	};
}

	class Entity;
	class Physics3DWorld;
	class NavMesh;
	namespace Gameplay { class SystemRegistry; }
	namespace Gameplay { class SaveService; }   // Save service needs read-only registry access
	enum class SceneState { Stopped, Starting, Running, Stopping };

	// Zero-memory tag component marking pending entity destruction
	struct PendingDestroyTag {};

	struct PlatformDropThroughRecord
	{
		entt::entity Platform = entt::null;
		entt::entity Target = entt::null;
		float RemainingTime = 0.0f;
	};

	class WLD_API Scene
	{
	public:
		static uint64_t LayoutFingerprint();
	private:
		struct ScriptSource
		{
			entt::entity EntityHandle = entt::null;
			entt::id_type Component = 0;
			uint64_t Generation = 0;
			bool Destroying = false;
		};

	public:
		explicit Scene(WorldContext& context);
		~Scene();
		Scene(const Scene&) = delete;
		Scene& operator=(const Scene&) = delete;

		// Generation slot checking for 16-byte trivially copyable Entity handles
		static bool IsSceneAlive(const Scene* scene, uint16_t slot, uint16_t generation) noexcept;
		uint16_t GetSceneSlot() const noexcept { return m_SceneSlot; }
		uint16_t GetSceneGeneration() const noexcept { return m_SceneGeneration; }

		// Lightweight anonymous entity and batch creation channels
		Entity CreateRawEntity();
		void CreateEntities(std::size_t count, std::vector<Entity>& out);

		struct WorldSettings
		{
			// Scene-level gravity (Y axis, m/s²). NaN = inherit from project.we.yaml physics.gravity.
			float Gravity = std::numeric_limits<float>::quiet_NaN();
			// Viewport debug visualization for physics colliders and contact points.
			bool PhysicsDebug = false;
			// Optional level-scoped Luau orchestration script (e.g. "scripts/levels/Arena01.luau").
			std::string LevelScript;
			// Empty inherits the project UI entry.
			std::string UiEntry;

			bool HasGravityOverride() const { return std::isfinite(Gravity); }
			// Returns true if any setting differs from defaults.
			bool IsDefault() const { return !HasGravityOverride() && !PhysicsDebug && LevelScript.empty() && UiEntry.empty(); }
		};
		WorldSettings& GetWorldSettings() { return m_WorldSettings; }
		const WorldSettings& GetWorldSettings() const { return m_WorldSettings; }

		uint32_t GetActiveDataLayers() const { return m_ActiveDataLayers; }
		void SetActiveDataLayers(uint32_t mask) { m_ActiveDataLayers = mask; }
		// Returns whether entity belongs to currently active data layers.
		bool IsEntityInActiveDataLayers(entt::entity entity) const;

		std::vector<Gameplay::PrefabInstanceRecord>& PrefabInstances();
		const std::vector<Gameplay::PrefabInstanceRecord>& PrefabInstances() const;
		Gameplay::PrefabInstanceRecord* FindPrefabInstance(entt::entity root);
		const Gameplay::PrefabInstanceRecord* FindPrefabInstance(entt::entity root) const;
		// If root exists, updates Path and returns existing record without duplicate insertion.
		Gameplay::PrefabInstanceRecord& AddPrefabInstance(const std::string& prefabPath, entt::entity root);
		bool RemovePrefabInstance(entt::entity root);

		void SetUnknownComponentFragment(const UUID& entity, const std::string& yaml);
		void AddPendingPrefabInstance(Gameplay::PendingPrefabInstanceRecord record);

		// NavMesh scene-level management, loading, and persistence.
		const std::shared_ptr<NavMesh>& GetNavMesh() const { return m_NavMesh; }
		void SetNavMesh(std::shared_ptr<NavMesh> navMesh) { m_NavMesh = std::move(navMesh); }
		std::shared_ptr<NavMesh> GetOrCreateNavMesh();

		const std::string& GetScenePath() const { return m_ScenePath; }
		void SetScenePath(const std::string& path);
		void TryAutoLoadNavMesh();
		bool SaveNavMesh(const std::string& path = "") const;
		bool LoadNavMesh(const std::string& path = "");

		void OnUpdateEditor(Timestep ts, const EditorCamera& camera);
		void OnUpdateRuntime(Timestep ts);
		void OnUpdateSimulation(Timestep ts, const EditorCamera& camera);

		// ---- Frame System Pipeline ----
		// Each system explicitly declares whether it is parallel-safe.
		struct FrameSystem
		{
			std::string Name;
			bool ParallelSafe = false;
			std::function<void(Timestep)> Update;
			Gameplay::SystemPhase Phase = Gameplay::SystemPhase::Update;
			std::vector<std::string> After;
			std::type_index TypeIndex = std::type_index(typeid(void));
			float Interval = 0.0f;
			std::function<bool()> Condition = nullptr;
			SystemKind Kind = SystemKind::Pipeline;
			std::string Owner = "Builtin";
			std::vector<entt::id_type> Reads;
			std::vector<entt::id_type> Writes;
			bool AccessDeclared = false;
		};

		struct LifecycleSystem
		{
			std::string Name;
			std::function<void(Scene&)> Action;
			std::type_index TypeIndex = std::type_index(typeid(void));
		};

		void RegisterStartupSystem(LifecycleSystem system);
		void RegisterTeardownSystem(LifecycleSystem system);
		bool UnregisterStartupSystem(std::string_view name);
		bool UnregisterTeardownSystem(std::string_view name);
		bool RunStartupSystem(std::string_view name);
		void RunStartupSystems();
		void RunTeardownSystems();
		Entity GetEntityByUUID(uint64_t uuid);

		uint64_t CurrentWorldTick() const { return m_WorldTick; }
		void AdvanceWorldTick() { ++m_WorldTick; }
		void MarkComponentChanged(entt::id_type componentId);
		uint64_t GetComponentChangeTick(entt::id_type componentId) const;

		template<typename T>
		void MarkChanged() { MarkComponentChanged(entt::type_hash<T>::value()); }

		template<typename T>
		uint64_t GetChangeTick() const { return GetComponentChangeTick(entt::type_hash<T>::value()); }

		using ComponentChangeObserverFn = std::function<void(Entity)>;
		uint64_t AddComponentChangeObserver(entt::id_type componentId, ComponentChangeObserverFn fn);
		bool RemoveComponentChangeObserver(uint64_t handle);
		void NotifyComponentChanged(Entity entity, entt::id_type componentId);
		struct FrameSystemTiming
		{
			std::string Name;
			bool ParallelSafe = false;
			double Milliseconds = 0.0;
			Gameplay::SystemPhase Phase = Gameplay::SystemPhase::Update;
			std::string Owner = "Builtin";
			bool Enabled = true;
		};

		struct FrameTimeService
		{
			double ElapsedSeconds = 0.0;
			float DeltaSeconds = 0.0f;
			float UnscaledDeltaSeconds = 0.0f;
			float FixedDeltaSeconds = 1.0f / 60.0f;
			uint64_t FrameCount = 0;
			uint64_t FixedStepCount = 0;
			float TimeScale = 1.0f;
		};

		struct InputSnapshot
		{
			std::unordered_map<std::string, bool> Buttons;
			std::unordered_map<std::string, float> Axes;
			std::unordered_map<uint32_t, bool> ButtonsById;
			std::unordered_map<uint32_t, float> AxesById;
			glm::vec2 MousePosition { 0.0f };
			glm::vec2 MouseDelta { 0.0f };
			uint16_t MouseButtons = 0;
			uint16_t MouseButtonsPressed = 0;
			uint16_t MouseButtonsReleased = 0;
			float ScrollDelta = 0.0f;
			uint64_t SampledFrame = 0;
			bool Valid = false;
			bool HasMouseButtonEdges = false;
		};
		void RegisterFrameSystem(FrameSystem system);
		bool UnregisterFrameSystem(const std::string& name);
		bool SetFrameSystemEnabled(const std::string& name, bool enabled);
		bool IsFrameSystemEnabled(const std::string& name) const;
		bool SetFrameSystemOwner(const std::string& name, std::string owner);
		const FrameTimeService& GetTime() const { return m_TimeService; }
		FrameTimeService& MutableTime() { return m_TimeService; }
		void SetInputSnapshot(InputSnapshot snapshot)
		{
			if (!snapshot.HasMouseButtonEdges && snapshot.MouseButtonsPressed == 0 && snapshot.MouseButtonsReleased == 0)
			{
				const uint16_t previousMouseButtons = m_InputSnapshot.MouseButtons;
				snapshot.MouseButtonsPressed = static_cast<uint16_t>(snapshot.MouseButtons & ~previousMouseButtons);
				snapshot.MouseButtonsReleased = static_cast<uint16_t>(~snapshot.MouseButtons & previousMouseButtons);
				snapshot.HasMouseButtonEdges = true;
			}
			m_InputSnapshot = std::move(snapshot);
		}
		const InputSnapshot& GetInputSnapshot() const { return m_InputSnapshot; }
		bool UnregisterSystemByType(std::type_index type);
		bool HasFrameSystem(const std::string& name) const;
		bool HasSystemByType(std::type_index type) const;
		void RunFrameSystems(Timestep ts);
		void RunFixedFrameSystems(Timestep fixedDt);
		void OnFixedUpdate(Timestep fixedDt);
		void EnsureDefaultFrameSystems();

		//
		// Standard simulation & presentation phase grouping (PostUpdate, PreRender, RenderExtract)
		//
		//
		void BeginFrame();
		void EnsureWorldTransforms();
		void EnsureAnimationAdvanced(Timestep dt);
		void SetRenderExtractSink(IRenderExtractSink* sink);
		void EnsureRenderExtract(float deltaSeconds);
		void EnsureInterpolatedWorldTransforms(float alpha);
		FrameExtract& RenderExtract();
		const FrameExtract& RenderExtract() const;

		const SceneOctree& GetOctree() const { return m_Octree; }
		SceneOctree& GetOctree() { return m_Octree; }
		void BuildOctree();

		template<typename T, typename... Args>
		T& RegisterSystem(Args&&... args)
		{
			static_assert(std::is_base_of_v<ISystem, T>, "T must derive from World::ISystem");
			auto system = std::make_unique<T>(std::forward<Args>(args)...);
			T& ref = *system;

			if (ref.Kind() == SystemKind::Startup)
			{
				RegisterStartupSystem({
					std::string(ref.Name()),
					[sys = std::shared_ptr<ISystem>(std::move(system))](Scene& scene)
					{
						sys->Update(scene, Timestep(0.0f));
					},
					std::type_index(typeid(T))
				});
				return ref;
			}
			if (ref.Kind() == SystemKind::Teardown)
			{
				RegisterTeardownSystem({
					std::string(ref.Name()),
					[sys = std::shared_ptr<ISystem>(std::move(system))](Scene& scene)
					{
						sys->Update(scene, Timestep(0.0f));
					},
					std::type_index(typeid(T))
				});
				return ref;
			}

			EnsureDefaultFrameSystems();
			SystemAccess access;
			ref.DeclareAccess(access);
			FrameSystem frameSystem {
				std::string(ref.Name()),
				ref.ParallelSafe(),
				[this, sys = std::shared_ptr<ISystem>(std::move(system))](Timestep ts)
				{
					sys->Update(*this, ts);
				},
				ref.Phase(),
				ref.After(),
				std::type_index(typeid(T)),
				ref.Interval(),
				[this, sysPtr = &ref]() { return sysPtr->ShouldRun(*this); },
				ref.Kind()
			};
			frameSystem.Reads = std::move(access.Reads);
			frameSystem.Writes = std::move(access.Writes);
			frameSystem.AccessDeclared = access.Declared || ref.AccessDeclared();
			RegisterFrameSystem(std::move(frameSystem));
			const std::string systemName(ref.Name());
			SetFrameSystemOwner(systemName, "Project:" + systemName);
			return ref;
		}

		template<typename T>
		bool UnregisterSystem()
		{
			static_assert(std::is_base_of_v<ISystem, T>, "T must derive from World::ISystem");
			return UnregisterSystemByType(std::type_index(typeid(T)));
		}

		template<typename T>
		bool HasSystem() const
		{
			static_assert(std::is_base_of_v<ISystem, T>, "T must derive from World::ISystem");
			return HasSystemByType(std::type_index(typeid(T)));
		}
		const std::vector<FrameSystemTiming>& GetFrameSystemTimings() const { return m_FrameSystemTimings; }
		static const char* GetFrameSystemStatsDescription(const Scene& scene);
		void OnViewportResize(uint32_t width, uint32_t height);
		uint32_t GetViewportWidth() const { return m_ViewportWidth; }
		uint32_t GetViewportHeight() const { return m_ViewportHeight; }
		void OnRuntimeStart();
		void OnRuntimeStop();
		void OnSimulationStart();
		void OnSimulationStop();

		bool IsActive() const { return m_State != SceneState::Stopped; }
		bool IsRunning() const { return m_State == SceneState::Running; }
		bool IsPendingDestroy(entt::entity entity) const;
		void DestroyEntity(entt::entity entity) { RequestDestroy(entity); }
		bool IsPhysics2DRunning() const;
		bool TryGetPhysicsBody(entt::entity entity, b2BodyId* bodyId, std::string* error = nullptr);
		b2BodyId GetPhysicsBody2D(entt::entity entity) const;
		b2JointId GetPhysicsJoint2D(entt::entity entity) const;
		void SyncPhysicsBodyFromTransform(entt::entity entity);
		void EnsurePhysicsBody(entt::entity entity);
		void SyncBodyFilter2D(entt::entity entity);
		using PlatformDropThroughRecord = World::PlatformDropThroughRecord;
		void RegisterPlatformDropThrough(entt::entity platform, entt::entity target, float duration = 0.35f);
		bool IsPlatformDropThroughActive(entt::entity platform, entt::entity target) const;
		void SetPhysicsInterpolationEnabled(bool enabled) { m_PhysicsInterpolationEnabled = enabled; }
		bool IsPhysicsInterpolationEnabled() const { return m_PhysicsInterpolationEnabled; }
		void SetFixedStepAlpha(float alpha);
		float FixedStepAlpha() const { return m_FixedStepAlpha; }
		void RecordPhysicsInterpolationState();

		void EnsurePhysicsJoint(entt::entity entity);
		void DestroyPhysicsJoint(entt::entity entity);
		void EnsurePhysicsJoint2D(entt::entity entity);
		void DestroyPhysicsJoint2D(entt::entity entity);
		void DestroyJointsReferencing(entt::entity entity);
		bool IsPhysics3DRunning() const { return m_Physics3D != nullptr; }
		Physics3DWorld* GetPhysics3DWorld() { return m_Physics3D.get(); }
		const Physics3DWorld* GetPhysics3DWorld() const { return m_Physics3D.get(); }
		void EnqueueContactEvent(const Physics::ContactEvent& event);
		void EnqueueTriggerEvent(const Physics::TriggerEvent& event);
		const std::vector<Physics::ContactEvent>& GetContactEvents() const { return m_ContactEvents; }
		const std::vector<Physics::TriggerEvent>& GetTriggerEvents() const { return m_TriggerEvents; }
		void PostAnimationEvent(entt::entity entity, const std::string& tag, uint32_t frame)
		{
			m_AnimationEvents.push_back({ entity, tag, frame });
		}
		const std::vector<Animation::AnimationEvent>& GetAnimationEvents() const { return m_AnimationEvents; }
		void ClearAnimationEvents() { m_AnimationEvents.clear(); }

		void ClearPhysicsEvents();
		bool SyncPhysics3DTransform(entt::entity entity, const glm::vec3& location, const glm::quat& rotation);
		Entity CreateEntityShell(const std::string& name = "Empty Entity");
		bool IsInsideScriptCallback() const;
		bool IsVisibleToCurrentScriptUpdate(entt::entity entity) const;
		class ScriptWriteScope
		{
		public:
			explicit ScriptWriteScope(Scene& scene);
			~ScriptWriteScope();
			ScriptWriteScope(const ScriptWriteScope&) = delete;
			ScriptWriteScope& operator=(const ScriptWriteScope&) = delete;
		private:
			Scene* m_Scene = nullptr;
		};
		bool IsInsideScriptWriteScope() const { return m_ScriptWriteDepth != 0; }
		class ScriptCallbackScope
		{
		public:
			ScriptCallbackScope(Scene& scene, Entity owner, entt::id_type component, uint64_t generation);
			~ScriptCallbackScope();
			ScriptCallbackScope(const ScriptCallbackScope&) = delete;
			ScriptCallbackScope& operator=(const ScriptCallbackScope&) = delete;
			ScriptCallbackScope(ScriptCallbackScope&&) = delete;
			ScriptCallbackScope& operator=(ScriptCallbackScope&&) = delete;
			bool IsValid() const { return m_Valid; }
		private:
			Scene* m_Scene = nullptr;
			ScriptSource m_PreviousSource;
			bool m_Valid = false;
		};
		bool CanApplyModuleReload() const;
		// Accepted commands execute once at a safe point; callbacks enqueue the next batch.
		bool DeferStructuralChange(std::function<void(Scene&)> command);
		void FlushStructuralChanges();
		void AssertOwnerThread() const;

		Entity GetPrimaryCameraEntity();
		void EnsureCameraView(entt::entity entity);
		const Camera& GetCameraView(entt::entity entity);
		WorldContext& GetContext() { return *m_Context; }
		const WorldContext& GetContext() const { return *m_Context; }
		static std::size_t CountLiveComponentInstances(entt::id_type componentId,
			const WorldContext* context = nullptr);
		static std::vector<Scene*> LiveScenes(const WorldContext* context = nullptr);
		static bool FindLiveEntity(const UUID& id, const WorldContext* context = nullptr,
			const Scene* only = nullptr, Scene** outScene = nullptr, entt::entity* outEntity = nullptr);
		void DuplicateEntity(Entity entity);
		entt::registry& GetRegistry();
		const entt::registry& GetRegistry() const;

		template<typename... Components>
		World::Query<Components...> Query()
		{
			return World::Query<Components...>(m_Registry);
		}

		template<typename... Components>
		World::Query<const Components...> Query() const
		{
			return World::Query<const Components...>(const_cast<entt::registry&>(m_Registry));
		}

		struct ComponentObserverEntry
		{
			uint64_t Id = 0;
			entt::id_type ComponentId = 0;
			std::function<void(Entity)> OnAdd;
			std::function<void(Entity)> OnRemove;
		};

		uint64_t AddComponentObserver(entt::id_type componentId, std::function<void(Entity)> onAdd, std::function<void(Entity)> onRemove = nullptr);
		void RemoveComponentObserver(uint64_t observerId);
		void NotifyComponentAdded(Entity entity, entt::id_type componentId);
		void NotifyComponentRemoved(Entity entity, entt::id_type componentId);

		template<typename T>
		uint64_t OnAdd(std::function<void(Entity)> callback)
		{
			return AddComponentObserver(entt::type_id<T>().hash(), std::move(callback), nullptr);
		}

		template<typename T>
		uint64_t OnRemove(std::function<void(Entity)> callback)
		{
			return AddComponentObserver(entt::type_id<T>().hash(), nullptr, std::move(callback));
		}
		static void CopyScene(Ref<Scene>& other, Ref<Scene>& newScene);

	private:
		bool m_WorldTransformsDone = false;
		bool m_AnimationDone = false;
		bool m_RenderExtractDone = false;
		bool m_InterpolatedWorldsDone = false;
		bool m_FrameTimingsBegun = false;
		bool m_PhysicsEventsBegun = false;
		// Render interpolation toggle and host interpolation factor.
		bool m_PhysicsInterpolationEnabled = false;
		float m_FixedStepAlpha = 0.0f;
		std::unique_ptr<FrameExtract> m_RenderExtract;
		IRenderExtractSink* m_RenderExtractSink = nullptr;
		friend class Entity;
		friend class SceneRenderer;
		friend class ClothSystem;
		friend class LocalVolumeSystem;
		friend class SceneHierarchyPanel;
		friend class SceneSerializer;
		friend class Gameplay::SaveService;

		enum class ChangeKind { General, DestroyEntity, RemoveComponent };
		struct StructuralChange
		{
			ChangeKind Kind = ChangeKind::General;
			std::function<void(Scene&)> Command;
			ScriptSource Source;
			entt::entity Target = entt::null;
			entt::id_type Component = 0;
		};

		void AssertStructuralWrite() const;
		bool IsPendingRemoval(entt::entity entity, entt::id_type component) const;
		bool IsSourceAlive(const ScriptSource& source) const;
		void RequestDestroy(entt::entity entity);
		void RequestRemove(entt::entity entity, entt::id_type component);
		void DestroyEntityNow(entt::entity entity);
		void RemoveComponentNow(entt::entity entity, entt::id_type component);
		void InvokeCallback(const ScriptSource& source, const std::function<void()>& callback);
		void FaultSource(const ScriptSource& source, const std::string& error);
		void StopScene();
		void OnPhysics2DStart();
		void OnUpdatePhysics2D(Timestep ts);
		void OnPhysics2DStop();
		void DestroyPhysicsBody(entt::entity entity);
		void OnPhysics3DStart();
		void OnUpdatePhysics3D(Timestep ts);
		void OnPhysics3DStop();

		std::unique_ptr<Gameplay::SystemRegistry> m_FrameSystems;
		std::vector<FrameSystem> m_FrameSystemDefinitions;
		std::vector<FrameSystemTiming> m_FrameSystemTimings;
		FrameTimeService m_TimeService;
		InputSnapshot m_InputSnapshot;

		entt::registry m_Registry;
		WorldContext* m_Context = nullptr;
		uint16_t m_SceneSlot = 0;
		uint16_t m_SceneGeneration = 0;
		std::thread::id m_OwnerThread;
		SceneState m_State = SceneState::Stopped;
		bool m_StopRequested = false;
		bool m_Committing = false;
		unsigned m_CallbackDepth = 0;
		unsigned m_ScriptWriteDepth = 0;
		ScriptSource m_CallbackSource;
		std::vector<StructuralChange> m_Changes;
		std::unordered_map<entt::entity, std::unordered_set<entt::id_type>> m_PendingRemove;
		uint32_t m_ViewportWidth = 0, m_ViewportHeight = 0;
		b2WorldId m_PhysicsWorldId = b2_nullWorldId;
		// WP3(PECS 1.1):2D runtime handles live here, not inside the components -- the same shape as
		// 3D (Physics3DWorld::Impl::m_Bodies / m_JointRecords). Entries exist only while the world runs;
		// destroying the entity / removing the component / stopping the world erases them.
		std::unordered_map<entt::entity, b2BodyId> m_PhysicsBodies2D;
		std::unordered_map<entt::entity, b2JointId> m_PhysicsJoints2D;
		std::unordered_map<entt::entity, uint64_t> m_PhysicsFilter2D;
		std::unique_ptr<Physics3DWorld> m_Physics3D;
		std::vector<Physics::ContactEvent> m_ContactEvents;
		std::vector<Physics::TriggerEvent> m_TriggerEvents;
		std::vector<Animation::AnimationEvent> m_AnimationEvents;
		std::set<std::uint64_t> m_SensorOverlaps2D;
		// One-way platform one-sided fallthrough tracking records
		std::vector<PlatformDropThroughRecord> m_PlatformDropThroughs;
		// Unrecognized component nodes saved as raw YAML by entity UUID to prevent data loss.
		std::unordered_map<UUID, std::string> m_UnknownComponentNodes;
		std::vector<Gameplay::PrefabInstanceRecord> m_PrefabInstances;
		std::vector<Gameplay::PendingPrefabInstanceRecord> m_PendingPrefabRecords;
		WorldSettings m_WorldSettings;
		// Defaults to 0xFFFFFFFF (all data layers visible).
		uint32_t m_ActiveDataLayers { 0xFFFFFFFFu };

		// Reactive component observer registry
		uint64_t m_NextObserverId = 0;
		std::vector<ComponentObserverEntry> m_ComponentObservers;

		// Lifecycle systems and change detection
		std::vector<LifecycleSystem> m_StartupSystems;
		std::vector<LifecycleSystem> m_TeardownSystems;
		uint64_t m_WorldTick = 0;
		std::unordered_map<entt::id_type, uint64_t> m_ComponentVersions;
		struct ComponentChangeObserverEntry
		{
			uint64_t Handle = 0;
			entt::id_type ComponentId = 0;
			ComponentChangeObserverFn Callback;
		};
		std::vector<ComponentChangeObserverEntry> m_ComponentChangeObservers;

		std::shared_ptr<NavMesh> m_NavMesh;
		std::string m_ScenePath;
		SceneOctree m_Octree;
	};


}

namespace World
{
	inline uint64_t Scene::LayoutFingerprint()
	{
		uint64_t h = LayoutHash::kOffsetBasis;
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_Registry)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_Context)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_SceneSlot)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_SceneGeneration)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_OwnerThread)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_State)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_ViewportWidth)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_ViewportHeight)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_PhysicsWorldId)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_PhysicsBodies2D)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_Physics3D)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_WorldSettings)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_ActiveDataLayers)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_RenderExtract)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_FrameSystems)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_StartupSystems)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_ComponentVersions)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(offsetof(Scene, m_WorldTick)));
		h = LayoutHash::Mix(h, static_cast<uint64_t>(sizeof(Scene)));
		return h;
	}
}
