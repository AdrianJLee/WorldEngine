#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace World::Editor
{
	struct CookOptions
	{
		std::filesystem::path PublishDir;
		std::filesystem::path StartSceneOverride;
		// Empty for command-line cooks. Interactive cooks pin the previewed inputs.
		std::filesystem::path ApprovedModule, ApprovedManifest;
		std::filesystem::file_time_type ModuleTime {}, ManifestTime {};
		std::string SceneVersion;
		bool CheckOnly = false;
		bool StripSourceTextures = false;
		std::vector<std::string> Languages;
	};

	struct CookPreview
	{
		CookOptions Options;
		std::filesystem::path Startup, Current;
		std::string StartupVersion, CurrentVersion;
		bool Open = false, Fallback = false, Dirty = false;
		bool AcceptModule = false, AcceptSaved = false;
		int Selection = 0;
		std::string Error;
	};

	CookPreview PreviewCook(const std::filesystem::path& output, const std::string& document, bool dirty);

	struct CookResult
	{
		bool Ok = false;
		std::string Error;
		size_t AssetsTotal = 0;
		size_t AssetsChanged = 0;
		size_t AssetsSkipped = 0;
		size_t ShaderArtifacts = 0;
		size_t DistributionArtifacts = 0;
		size_t SurfaceShaders = 0;
		size_t SurfaceArtifacts = 0;
		size_t LocalizationLanguages = 0;
		size_t LocalizationFiles = 0;
		size_t TextureBaked = 0;
		size_t TextureUpToDate = 0;
		size_t TextureSkipped = 0;
		size_t StrippedSourceTextures = 0;
		size_t RestoredSourceCopies = 0;
		size_t LevelChunksCooked = 0;
		size_t LevelEntitiesCooked = 0;
		size_t PluginsShipped = 0;
		size_t PluginsSkipped = 0;
		size_t PluginMissingReferences = 0;
		std::vector<std::string> PluginDiagnostics;
	};

	CookResult CookProject(const CookOptions& options);
}
