#pragma once

#include "World/Core/Export.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Scene/Scene.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace World::Gameplay
{
	enum class LevelLoadState : uint8_t
	{
		Idle = 0,
		Reading,
		Deserializing,
		Activating,
		Failed,
	};

	const char* LevelLoadStateName(LevelLoadState state);

	struct LevelLoadProgress
	{
		std::string LevelId;
		LevelLoadState State = LevelLoadState::Idle;
		float Progress = 0.0f;
		std::string Error;
	};

	//
	//
	class WLD_API LevelService
	{
	public:
		using SceneLoader = std::function<Ref<Scene>(const std::filesystem::path& packageDir, std::string* error)>;
		using ProgressCallback = std::function<void(const LevelLoadProgress&)>;

		void SetContentRoot(const std::filesystem::path& contentRoot);
		const std::filesystem::path& GetContentRoot() const { return m_ContentRoot; }
		void RefreshLevels();

		const std::vector<Level::LevelInfo>& GetLevels() const { return m_Levels; }
		const Level::LevelInfo* FindLevel(const std::string& levelId) const;

		void SetSceneLoader(SceneLoader loader) { m_Loader = std::move(loader); }
		void SetProgressCallback(ProgressCallback callback) { m_ProgressCallback = std::move(callback); }

		bool RequestLoad(const std::string& levelId, bool additive = false);
		void Pump();

		void Unload(const std::string& levelId);
		void UnloadAll();

		bool IsLoading() const { return m_State != LevelLoadState::Idle && m_State != LevelLoadState::Failed; }
		LevelLoadState GetState() const { return m_State; }
		const std::string& GetPendingLevelId() const { return m_PendingLevelId; }
		bool IsAdditiveLoad() const { return m_PendingAdditive; }
		const std::string& GetLastError() const { return m_LastError; }

		const std::vector<std::string>& GetActiveLevels() const { return m_ActiveLevelIds; }
		const std::string& GetPrimaryLevel() const;
		Ref<Scene> GetPrimaryScene() const;
		Ref<Scene> FindScene(const std::string& levelId) const;

	private:
		struct ActiveLevel
		{
			std::string Id;
			Ref<Scene> Scene_;
		};

		bool IsActive(const std::string& levelId) const;
		void Emit(LevelLoadState state, const std::string& levelId, float progress, const std::string& error = {});

		std::filesystem::path m_ContentRoot;
		std::vector<Level::LevelInfo> m_Levels;
		SceneLoader m_Loader;
		ProgressCallback m_ProgressCallback;

		std::string m_PendingLevelId;
		bool m_PendingAdditive = false;
		LevelLoadState m_State = LevelLoadState::Idle;
		std::string m_LastError;

		std::vector<ActiveLevel> m_ActiveLevels;
		std::vector<std::string> m_ActiveLevelIds;
	};
}
