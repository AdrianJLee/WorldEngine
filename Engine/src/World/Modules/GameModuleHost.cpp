#include "wldpch.h"
#include "World/Modules/GameModuleHost.h"
#include "World/Modules/ModuleManager.h"
#include "World/Core/WorldContext.h"
#include "World/Utils/Paths.h"

#include <filesystem>
#include <vector>

namespace World::Modules
{
	namespace
	{
		//
		std::filesystem::path AnchoredGameDllPath()
		{
			return std::filesystem::path(WLD_REPO_ROOT) / WLD_OUTPUT_DIR / "bin" / WLD_BUILD_TYPE / "Game" / WLD_BUILD_TYPE / "Game.dll";
		}

		//
		std::filesystem::path ProjectBuiltGameDllPath()
		{
			const std::filesystem::path candidate =
				World::Paths::ProjectDir() / WLD_OUTPUT_DIR / "bin" / WLD_BUILD_TYPE / "Game" / WLD_BUILD_TYPE / "Game.dll";
			std::error_code error;
			return std::filesystem::is_regular_file(candidate, error) ? candidate : std::filesystem::path();
		}

		std::filesystem::path FindGameDllBesideExecutable(std::filesystem::path& searchRoot)
		{
			char exePathBuf[MAX_PATH];
			if (!GetModuleFileNameA(NULL, exePathBuf, MAX_PATH))
				return {};
			searchRoot = std::filesystem::path(exePathBuf).parent_path() / "bin";
			if (!std::filesystem::exists(searchRoot))
				return {};
			for (const auto& entry : std::filesystem::recursive_directory_iterator(searchRoot))
			{
				if (entry.is_regular_file() && entry.path().filename() == "Game.dll")
					return entry.path();
			}
			return {};
		}
	}

	bool GameModuleHost::LoadDefault(WorldContext& context, std::string* error)
	{
		std::filesystem::path besideExeSearchDir;
		const std::filesystem::path besideExe = FindGameDllBesideExecutable(besideExeSearchDir);
		const std::filesystem::path anchored = AnchoredGameDllPath();
		const std::filesystem::path projectBuilt = ProjectBuiltGameDllPath();

		const std::string besideExeSearchText = besideExeSearchDir.empty() ? std::string("(exe path unavailable)") : besideExeSearchDir.string();
		const std::string besideExeText = besideExe.empty() ? std::string("(no Game.dll found)") : besideExe.string();
		WLD_CORE_TRACE("[game-module] candidate 0 (project build): {0}",
			projectBuilt.empty() ? std::string("(none)") : projectBuilt.string());
		WLD_CORE_TRACE("[game-module] candidate 1 (beside exe): searched {0} -> {1}", besideExeSearchText, besideExeText);
		WLD_CORE_TRACE("[game-module] candidate 2 (repo-root anchored): {0}", anchored.string());

		std::vector<std::filesystem::path> candidates;
		if (!projectBuilt.empty())
			candidates.push_back(projectBuilt);
		if (!besideExe.empty())
			candidates.push_back(besideExe);
		candidates.push_back(anchored);

		std::string failure;
		for (const std::filesystem::path& candidate : candidates)
		{
			std::string candidateError;
			if (context.Modules().Load(candidate, context, &candidateError) == ModuleManager::Status::Ok)
			{
				WLD_CORE_INFO("[game-module] loaded: {0}", candidate.string());
				return true;
			}
			WLD_CORE_WARN("[game-module] candidate failed: {0} ({1})", candidate.string(), candidateError);
			if (!failure.empty())
				failure += "; ";
			failure += candidate.string() + ": " + candidateError;
		}

		if (error)
			*error = failure;
		return false;
	}

	std::filesystem::path GameModuleHost::ResolveDefaultPath()
	{
		if (const std::filesystem::path projectBuilt = ProjectBuiltGameDllPath(); !projectBuilt.empty())
			return projectBuilt;
		std::filesystem::path besideExeSearchDir;
		const std::filesystem::path besideExe = FindGameDllBesideExecutable(besideExeSearchDir);
		if (!besideExe.empty())
			return besideExe;
		return AnchoredGameDllPath();
	}
}
