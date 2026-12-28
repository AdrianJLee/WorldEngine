#pragma once

#include "World/Core/Export.h"
#include "World/Core/Timestep.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Gameplay/Framework/InputFrame.h"
#include "World/Gameplay/Framework/InputReplay.h"
#include <vector>
#include <filesystem>
#include "World/Renderer/SceneRenderer.h"
#include "World/Level/Runtime/LevelStreamingRuntime.h"
#include "World/Scene/Scene.h"
#include "World/UI/UiWorldProjector.h"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include <glm/glm.hpp>

namespace World
{
	class WorldContext;
	class UiHost;
}

namespace World::Gameplay
{
	//
	class WLD_API GameHost
	{
	public:
		GameHost();
		~GameHost();

		void Init(const GameAppDesc& desc);
		// The injected context must outlive Shutdown(), including all active levels.
		void Init(const GameAppDesc& desc, WorldContext& context);
		void Shutdown();

		void SetRenderer(const Ref<SceneRenderer>& renderer);
		// Inject the game UI before the first activation. A simulation cannot be attached.
		void SetUiHost(UiHost& host, std::string projectEntry);
		SceneRenderer* GetRenderer() const { return m_SceneRenderer ? m_SceneRenderer.get() : nullptr; }

		bool LoadLevel(const std::string& scenePath, bool startRuntime = true);
		bool LoadLevelById(const std::string& levelId, bool additive = false);
		const LevelLoadProgress& GetLastLevelProgress() const { return m_LastLevelProgress; }
		bool StartLevelStreaming(const std::string& levelId,
			const std::filesystem::path& physicalDir, std::string* error = nullptr);
		const Level::LevelStreamingRuntime* GetLevelStreaming() const { return m_LevelStreaming.get(); }
		bool IsLevelStreaming() const { return m_LevelStreaming != nullptr; }

		void SetScene(const Ref<Scene>& scene, bool startRuntime);

		void Tick(Timestep frameTime, bool render);

		void StartRuntime();
		void StopRuntime();
		bool IsRuntimeStarted() const { return m_RuntimeStarted; }

		bool StartRecording(const std::filesystem::path& path);
		bool StopRecording(std::string* error = nullptr);
		bool IsRecording() const { return m_IsRecording; }

		bool StartReplay(const std::filesystem::path& path, std::string* error = nullptr);
		bool IsReplaying() const;

		void SetPointerCaptured(bool captured) { m_PointerCaptured = captured; }
		bool IsPointerCaptured() const { return m_PointerCaptured; }

		Ref<Scene> GetScene() const { return m_Scene; }

		bool GetMainCameraViewProjection(glm::mat4& outViewProjection, glm::vec2& outScreenSize) const;

		bool ResolveWorldPositionByName(std::string_view target, glm::vec3& outWorld) const;

		void SetWorldPositionResolver(UI::UiWorldPositionResolver resolver)
		{
			m_WorldPositionResolver = std::move(resolver);
		}
		const UI::UiWorldPositionResolver& GetWorldPositionResolver() const { return m_WorldPositionResolver; }

		void PumpAssetLoads();
		std::size_t PendingAssetLoads() const;
		std::string DescribeAssetLoads() const;

	private:
		struct ContextBinding;
		void InitImpl(const GameAppDesc& desc, WorldContext* context);
		void SubmitSceneRender();
		void InvalidateWorldNameIndex() const;
		void InstallLevelServices(const GameAppDesc& desc);
		void ApplyViewportToScene();

		Ref<Scene> m_Scene;
		std::unique_ptr<Level::LevelStreamingRuntime> m_LevelStreaming;
		std::unique_ptr<Level::DeltaStateRegistry> m_LevelDeltaState;
		Ref<SceneRenderer> m_SceneRenderer;
		LevelLoadProgress m_LastLevelProgress;
		std::unique_ptr<ContextBinding> m_Context;
		std::string m_LoadedPath;
		bool m_RuntimeStarted = false;
		bool m_Initialized = false;
		float m_LastTickSeconds = 0.0f;
		bool m_CreatedSession = false;
		bool m_PointerCaptured = false;
		bool m_IsRecording = false;
		std::filesystem::path m_RecordPath;
		std::vector<Gameplay::InputFrame> m_RecordedFrames;
		UI::UiWorldPositionResolver m_WorldPositionResolver;
		mutable std::unordered_map<std::string_view, entt::entity> m_WorldNameIndex;
		mutable const Scene* m_WorldNameIndexScene = nullptr;
		mutable uint64_t m_WorldNameIndexTick = 0;
		mutable bool m_WorldNameIndexValid = false;
	};
}
