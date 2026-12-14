#pragma once

#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace World::Wui
{
	//
	//
	WLD_API std::string Tr(std::string_view key, std::string_view fallback);
	WLD_API std::string LocalizeLiteral(std::string_view text);

	struct LocalizedLabel
	{
		std::string Text;
		std::string Term;
	};
	WLD_API LocalizedLabel TrLabel(std::string_view key, std::string_view englishTerm);
	WLD_API bool ShowTermHints();
	WLD_API void SetShowTermHints(bool enabled);

	WLD_API bool LoadLocalizationCatalog(const std::filesystem::path& path);
	WLD_API void SetLocalizationDirectory(const std::filesystem::path& directory);
	WLD_API const std::filesystem::path& GetLocalizationDirectory();
	WLD_API void SetLanguage(const std::string& code);
	WLD_API const std::string& GetLanguage();
	WLD_API void SetFallbackLanguage(const std::string& code);
	WLD_API const std::string& GetFallbackLanguage();
	WLD_API uint32_t LocalizationGeneration();
	WLD_API std::vector<std::string> MissingLocalizationKeys();

	WLD_API void RegisterLocalizationLayer(std::string_view name, const std::filesystem::path& directory, int priority);
	WLD_API void ClearLocalizationLayers();
	WLD_API void ReloadLocalization();
	WLD_API std::string LocalizationSource(std::string_view key);
	WLD_API std::vector<std::string> LocalizationConflicts();


	WLD_API std::vector<std::string> LocalizationLanguageCandidates();
	WLD_API bool HasLocalizationKey(std::string_view key);
	WLD_API std::vector<std::string> LocalizationLanguages();
	WLD_API bool LocalizationFilesChanged();


	WLD_API std::string TrFormat(std::string_view key, std::string_view fallback,
		const std::vector<std::pair<std::string_view, std::string_view>>& args);
	WLD_API std::string TrPlural(std::string_view key, std::string_view fallback, long long count);
}
