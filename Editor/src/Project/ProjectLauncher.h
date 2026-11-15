#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace World::Editor
{
	//
	struct RecentProjectEntry
	{
		std::string Path;
		std::string Name;
		std::string LastOpened;
		bool Valid = false;
		std::string InvalidReason;
	};

	class ProjectLauncher
	{
	public:
		static constexpr const char* kManifestFileName = "project.we.yaml";

		static std::filesystem::path StorePath();

		static std::vector<RecentProjectEntry> LoadRecent();

		static bool AddRecent(const std::filesystem::path& projectRoot, std::string* error = nullptr);

		static bool RemoveRecent(const std::filesystem::path& projectRoot, std::string* error = nullptr);

		static bool IsValidProjectRoot(const std::filesystem::path& root, std::string* reason = nullptr);

		//
		//
		static std::string DeleteProjectPermanently(const std::filesystem::path& projectRoot);

		static bool SamePath(const std::filesystem::path& left, const std::filesystem::path& right);

		static std::string DisplayName(const std::filesystem::path& projectRoot);

		static std::string NowIso8601();

	private:
		static std::vector<RecentProjectEntry> LoadRaw();
		static bool SaveRecent(const std::vector<RecentProjectEntry>& entries, std::string* error);
	};
}
