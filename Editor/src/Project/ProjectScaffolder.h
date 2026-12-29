#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	class WorldContext;

	namespace Editor
	{
		//
		//
		class ProjectScaffolder
		{
		public:
			struct TemplateInfo
			{
				std::string Id;
				std::string Name;
				std::string Description;
				std::string DefaultScene;
				bool HasSamples = false;
				int Order = 100;
				bool Valid = true;
				std::string Error;
				std::filesystem::path Directory;
				bool NetworkExample = false;
			};

			static std::filesystem::path TemplateRoot();
			static std::filesystem::path TemplateDirectory(const std::string& templateId);
			static std::vector<TemplateInfo> ListTemplates();

			static std::filesystem::path DefaultProjectLocation();

			static std::string ValidateProjectName(const std::string& name);
			static std::string ValidateLocation(const std::filesystem::path& location, const std::string& name);
			static std::string ValidateTemplate(const std::string& templateId);

			static std::string ManifestId(const std::string& name);

			struct Result
			{
				bool Ok = false;
				std::string Error;
				std::filesystem::path ProjectRoot;
				std::vector<std::string> Files;
				std::vector<std::string> EntryPoints;
				std::vector<std::string> Warnings;
			};

			struct BuildEntryChange
			{
				std::string Name, Before, After;
				bool Exists = false, Merge = false, Remove = false;
			};

			struct BuildEntryResult
			{
				bool Ok = false;
				std::string Error;
				std::filesystem::path ProjectRoot;
				std::string TemplateId;
				bool Preview = false;
				bool ShowTask = false;
				float Scroll = 0;
				std::vector<BuildEntryChange> Changes;
				std::vector<std::string> Merged;
				std::vector<std::string> Created;
				std::vector<std::string> Skipped;
				std::vector<std::string> Upgraded;
				std::vector<std::string> Refreshed;
				std::vector<std::string> Removed;
				std::vector<std::string> Migrated;
				std::vector<std::string> Backups;
				std::vector<std::string> Warnings;
			};
			static BuildEntryResult PreviewBuildEntryPoints(const std::filesystem::path& projectRoot);
			static BuildEntryResult ApplyBuildEntryPoints(const BuildEntryResult& plan, bool replaceConflicts);
			static BuildEntryResult EnsureBuildEntryPoints(const std::filesystem::path& projectRoot);

			static Result Create(const std::filesystem::path& location, const std::string& name,
				WorldContext& context, bool includeStarterScene, const std::string& templateId = "empty");
		};
	}
}
