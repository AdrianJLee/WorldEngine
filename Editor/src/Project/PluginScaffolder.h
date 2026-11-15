#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace World
{
	namespace Editor
	{
		//
		//
		class PluginScaffolder
		{
		public:
			enum class PluginTarget
			{
				Engine = 0,
				Project,
			};

			struct PluginTemplateInfo
			{
				std::string Id;
				std::string Name;
				std::string Description;
				std::string Requires;
				int Order = 100;
				bool EngineOk = true;
				bool ProjectOk = true;
				bool Valid = true;
				std::string Error;
				std::filesystem::path Directory;
			};

			struct PluginScaffoldRequest
			{
				PluginTarget Target = PluginTarget::Engine;
				std::string TemplateId;
				std::string Name;
				std::string PluginId;
			};

			struct PluginScaffoldResult
			{
				bool Ok = false;
				std::string Error;
				std::filesystem::path PluginRoot;
				std::vector<std::string> Files;
			};

			static std::filesystem::path TemplateRoot();
			static std::filesystem::path TemplateDirectory(const std::string& templateId);
			static std::vector<PluginTemplateInfo> ListTemplates();

			static const char* TargetName(PluginTarget target);

			static std::string ValidatePluginName(const std::string& name);
			static std::string ValidatePluginId(const std::string& id);
			static std::string ValidateTarget(const std::filesystem::path& pluginsRoot,
				const std::string& name, const std::string& pluginId);
			static std::string ValidateTemplate(const std::string& templateId, PluginTarget target);

			static PluginScaffoldResult Scaffold(const std::filesystem::path& pluginsRoot,
				const PluginScaffoldRequest& request);
		};
	}
}
