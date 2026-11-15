#include "wldpch.h"

#include "World/Utils/Paths.h"

#include <cstdlib>
#include <mutex>
#include <system_error>

namespace World::Paths
{
	namespace
	{
		struct PathsState
		{
			std::mutex Mutex;
			bool EnvironmentRead = false;
			std::filesystem::path EnvironmentProjectDir;
			std::filesystem::path ProjectOverride;
			std::filesystem::path AssetOverride;
			bool ProjectResolved = false;
			std::filesystem::path ProjectDir;
			bool AssetResolved = false;
			std::filesystem::path AssetRoot;
			std::filesystem::path EngineContentOverride;
			bool EngineContentResolved = false;
			std::filesystem::path EngineContentRoot;
		};

		PathsState& State()
		{
			static PathsState state;
			return state;
		}

		std::filesystem::path NormalizeDirectory(const std::filesystem::path& dir)
		{
			if (dir.empty())
				return {};

			std::error_code error;
			std::filesystem::path absolute = dir.is_absolute() ? dir : std::filesystem::absolute(dir, error);
			if (error)
				absolute = dir;

			std::filesystem::path normalized = absolute.lexically_normal();
			while (!normalized.has_filename() && normalized != normalized.root_path())
				normalized = normalized.parent_path();
			return normalized;
		}

		std::filesystem::path CompileTimeProjectDir()
		{
			return NormalizeDirectory(std::filesystem::path(WLD_PROJECT_DIR));
		}

		void ResolveProjectLocked(PathsState& state)
		{
			if (!state.EnvironmentRead)
			{
				state.EnvironmentRead = true;
				if (const char* value = std::getenv("WLD_PROJECT_DIR"))
					if (value[0] != '\0')
						state.EnvironmentProjectDir = NormalizeDirectory(std::filesystem::path(value));
			}
			if (state.ProjectResolved)
				return;

			if (!state.ProjectOverride.empty())
				state.ProjectDir = state.ProjectOverride;
			else if (!state.EnvironmentProjectDir.empty())
				state.ProjectDir = state.EnvironmentProjectDir;
			else
				state.ProjectDir = CompileTimeProjectDir();
			state.ProjectResolved = true;
		}
	}

	const std::filesystem::path& ProjectDir()
	{
		PathsState& state = State();
		std::lock_guard<std::mutex> lock(state.Mutex);
		ResolveProjectLocked(state);
		return state.ProjectDir;
	}

	void SetProjectDirOverride(const std::filesystem::path& dir)
	{
		PathsState& state = State();
		std::lock_guard<std::mutex> lock(state.Mutex);
		state.ProjectOverride = NormalizeDirectory(dir);
		state.ProjectResolved = false;
		state.AssetResolved = false;
	}

	std::filesystem::path ProjectFile(const std::filesystem::path& relative)
	{
		return ProjectDir() / relative;
	}

	const std::filesystem::path& AssetRoot()
	{
		PathsState& state = State();
		std::lock_guard<std::mutex> lock(state.Mutex);
		ResolveProjectLocked(state);
		if (!state.AssetResolved)
		{
			state.AssetRoot = state.AssetOverride.empty()
				? state.ProjectDir / "assets"
				: state.AssetOverride;
			state.AssetResolved = true;
		}
		return state.AssetRoot;
	}

	void SetAssetRootOverride(const std::filesystem::path& dir)
	{
		PathsState& state = State();
		std::lock_guard<std::mutex> lock(state.Mutex);
		state.AssetOverride = NormalizeDirectory(dir);
		state.AssetResolved = false;
	}

	const std::filesystem::path& EngineContentRoot()
	{
		PathsState& state = State();
		std::lock_guard<std::mutex> lock(state.Mutex);
		if (!state.EngineContentResolved)
		{
			if (!state.EngineContentOverride.empty())
			{
				state.EngineContentRoot = state.EngineContentOverride;
			}
			else
			{
				std::filesystem::path repoRoot(WLD_REPO_ROOT);
				std::filesystem::path candidate = repoRoot / "Engine" / "content";
				std::error_code ec;
				if (!std::filesystem::exists(candidate, ec))
				{
					std::filesystem::path localCandidate = std::filesystem::current_path() / "Engine" / "content";
					if (std::filesystem::exists(localCandidate, ec))
						candidate = localCandidate;
				}
				state.EngineContentRoot = NormalizeDirectory(candidate);
			}
			state.EngineContentResolved = true;
		}
		return state.EngineContentRoot;
	}

	void SetEngineContentRootOverride(const std::filesystem::path& dir)
	{
		PathsState& state = State();
		std::lock_guard<std::mutex> lock(state.Mutex);
		state.EngineContentOverride = NormalizeDirectory(dir);
		state.EngineContentResolved = false;
	}
}
