#include "wldpch.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiJson.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace World::Wui
{
	namespace
	{
		struct LocalizationLayer
		{
			std::string Name;
			std::filesystem::path Directory;
			int Priority = 0;
			size_t Order = 0;
		};

		struct LocalizationEntry
		{
			bool HasText = false;
			std::string Text;
			std::unordered_map<std::string, std::string> Plural;
		};

		struct LocalizationFileStamp
		{
			std::filesystem::path Path;
			uintmax_t Size = 0;
			std::filesystem::file_time_type Modified{};
		};

		bool operator==(const LocalizationFileStamp& a, const LocalizationFileStamp& b)
		{
			return a.Path == b.Path && a.Size == b.Size && a.Modified == b.Modified;
		}

		struct LocalizationState
		{
			std::string Language = "en";
			std::string FallbackLanguage = "en";
			bool Loaded = false;
			bool FallbackLoaded = false;
			uint32_t Generation = 1;
			bool TermHints = true;
			std::filesystem::path Directory = World::Paths::AssetRoot() / "localization";
			std::vector<LocalizationLayer> Layers;
			size_t NextLayerOrder = 0;
			std::unordered_map<std::string, LocalizationEntry> Catalog;
			std::unordered_map<std::string, LocalizationEntry> FallbackCatalog;
			std::unordered_map<std::string, std::string> Sources;
			std::vector<std::string> Conflicts;
			std::unordered_set<std::string> Missing;
			std::unordered_map<std::string, std::string> Literals;
			std::vector<std::pair<std::string, std::string>> LiteralPrefixes;
			std::vector<std::pair<std::string, std::string>> LiteralSuffixes;
			uint32_t LiteralsGeneration = 0;
			std::vector<LocalizationFileStamp> Stamp;
			uint32_t LanguageListGeneration = 0;
			size_t LanguageListLayerCount = 0;
			std::vector<std::string> LanguageList;
		};

		std::mutex& StampMutex()
		{
			static std::mutex mutex;
			return mutex;
		}

		constexpr const char* kCatalogFileName = "catalog.json";
		constexpr const char* kCatalogFormat = "wld-localization-catalog/1";

		LocalizationState& State()
		{
			static LocalizationState state = [] {
				LocalizationState out;
				if (const char* lang = std::getenv("WLD_LANG"))
					if (lang[0])
						out.Language = lang;
				if (const char* hints = std::getenv("WLD_UI_TERM_HINTS"))
					out.TermHints = !(hints[0] == '0' || hints[0] == '\0');
				return out;
			}();
			return state;
		}

		std::string LowerAscii(std::string_view text)
		{
			std::string out(text);
			std::transform(out.begin(), out.end(), out.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		std::string MainLanguageTag(const std::string& language)
		{
			std::string main = language;
			if (const size_t cut = main.find_first_of("-_"); cut != std::string::npos)
				main.resize(cut);
			return LowerAscii(main);
		}

		bool IsEnglishLike(const std::string& language)
		{
			return language.size() >= 2 && (language[0] == 'e' || language[0] == 'E')
				&& (language[1] == 'n' || language[1] == 'N')
				&& (language.size() == 2 || language[2] == '-' || language[2] == '_');
		}

		bool IsInlineDefaultLanguage(const std::string& language)
		{
			//
			return language.empty();
		}

		bool LooksLikeLanguageTag(const std::string& name)
		{
			size_t start = 0;
			size_t segment = 0;
			while (start < name.size())
			{
				const size_t separator = name.find_first_of("-_", start);
				const size_t end = separator == std::string::npos ? name.size() : separator;
				const size_t length = end - start;
				const size_t maxLength = segment == 0 ? 3 : 8;
				if (length < 2 || length > maxLength)
					return false;
				for (size_t i = start; i < end; ++i)
					if (std::isalnum(static_cast<unsigned char>(name[i])) == 0)
						return false;
				if (separator == std::string::npos)
					return true;
				start = separator + 1;
				++segment;
			}
			return false;
		}

		std::vector<std::string> LanguageCandidates(const std::string& language)
		{
			std::vector<std::string> candidates;
			if (IsInlineDefaultLanguage(language))
				return candidates;
			candidates.push_back(language);
			const std::string main = MainLanguageTag(language);
			if (!main.empty() && main != LowerAscii(language))
				candidates.push_back(main);
			return candidates;
		}

		const char* PluralCategory(const std::string& language, long long count)
		{
			const std::string main = MainLanguageTag(language);
			if (main == "en")
				return count == 1 ? "one" : "other";
			if (main == "ru")
			{
				const long long n = count < 0 ? -count : count;
				const long long mod10 = n % 10;
				const long long mod100 = n % 100;
				if (mod10 == 1 && mod100 != 11)
					return "one";
				if (mod10 >= 2 && mod10 <= 4 && (mod100 < 12 || mod100 > 14))
					return "few";
				return "many";   // 0 / 5–9 / 11–14 → many
			}
			return "other";
		}

		bool ParseEntry(const JsonValue& value, LocalizationEntry& out)
		{
			out = LocalizationEntry{};
			if (value.type == JsonValue::Type::String)
			{
				out.HasText = true;
				out.Text = value.String;
				return true;
			}
			if (value.type != JsonValue::Type::Object)
				return false;
			if (const JsonValue* text = value.Find("text"))
				if (text->type == JsonValue::Type::String)
				{
					out.HasText = true;
					out.Text = text->String;
				}
			if (const JsonValue* plural = value.Find("plural"))
				if (plural->type == JsonValue::Type::Object)
					for (const auto& [category, variant] : plural->Object)
						if (variant.type == JsonValue::Type::String && !category.empty())
							out.Plural.emplace(category, variant.String);
			if (!out.HasText)
				if (const auto other = out.Plural.find("other"); other != out.Plural.end())
				{
					out.HasText = true;
					out.Text = other->second;
				}
			return out.HasText || !out.Plural.empty();
		}

		bool IsMetadataKey(const std::string& key)
		{
			return key.empty() || key.front() == '$';
		}

		std::string RelativeKey(const std::filesystem::path& file, const std::filesystem::path& root)
		{
			return file.lexically_relative(root).generic_string();
		}

		bool ReadJsonObject(const std::filesystem::path& path, JsonValue& out, std::string& error)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
			{
				error = "Cannot open file";
				return false;
			}
			std::ostringstream buffer;
			buffer << stream.rdbuf();
			const std::optional<JsonValue> root = JsonValue::Parse(buffer.str(), &error);
			if (!root || root->type != JsonValue::Type::Object)
			{
				if (error.empty())
					error = "JSON";
				return false;
			}
			out = *root;
			return true;
		}

		bool IsCompiledCatalog(const std::filesystem::path& path)
		{
			JsonValue root;
			std::string error;
			if (!ReadJsonObject(path, root, error))
				return false;
			const JsonValue* format = root.Find("$format");
			return format != nullptr && format->type == JsonValue::Type::String && format->String == kCatalogFormat;
		}

		std::string JoinCandidates(const std::vector<std::string>& candidates)
		{
			std::string out;
			for (const std::string& candidate : candidates)
			{
				if (!out.empty())
					out += ", ";
				out += candidate;
			}
			return out.empty() ? std::string("(none: no language specified; using inline English fallback)") : out;
		}

		struct LocalizationInputFile
		{
			std::string Relative;
			std::filesystem::path Path;
		};

		struct LayerInputs
		{
			std::filesystem::path Directory;
			bool Artifact = false;
			std::vector<LocalizationInputFile> Files;
			std::string Warning;
		};

		LayerInputs CollectLayerInputs(const LocalizationLayer& layer, const std::string& language)
		{
			LayerInputs inputs;
			for (const std::string& candidate : LanguageCandidates(language))
			{
				const std::filesystem::path directory = layer.Directory / candidate;
				std::error_code exists;
				if (std::filesystem::is_directory(directory, exists))
				{
					inputs.Directory = directory;
					break;
				}
			}
			if (inputs.Directory.empty())
				return inputs;

			const std::filesystem::path artifact = inputs.Directory / kCatalogFileName;
			std::error_code artifactError;
			if (std::filesystem::is_regular_file(artifact, artifactError) && IsCompiledCatalog(artifact))
			{
				inputs.Artifact = true;
				inputs.Files.push_back({ std::string(kCatalogFileName), artifact });
				return inputs;
			}

			std::vector<std::pair<std::string, std::filesystem::path>> files;
			std::error_code ec;
			for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(
					inputs.Directory, std::filesystem::directory_options::skip_permission_denied, ec))
				if (entry.is_regular_file() && entry.path().extension() == ".json")
					files.emplace_back(RelativeKey(entry.path(), inputs.Directory), entry.path());
			if (ec)
			{
				inputs.Warning = "Localization layer directory read failed: " + inputs.Directory.string() + "(" + ec.message() + ")";
				inputs.Files.clear();
				return inputs;
			}
			std::sort(files.begin(), files.end(), [](const auto& a, const auto& b)
			{
				return a.first < b.first;
			});
			for (auto& [relative, file] : files)
				inputs.Files.push_back({ relative, std::move(file) });
			return inputs;
		}

		void LoadInputFile(const LocalizationLayer& layer, const LocalizationInputFile& input,
			std::unordered_map<std::string, LocalizationEntry>& catalog,
			std::unordered_map<std::string, std::string>& sources,
			std::vector<std::string>& conflicts)
		{
			JsonValue root;
			std::string error;
			if (!ReadJsonObject(input.Path, root, error))
			{
				WLD_CORE_WARN("Localization bundle read failed ({0}): {1}", input.Path.string(), error);
				return;
			}
			const std::string label = layer.Name + "/" + input.Relative;
			size_t count = 0;
			for (const auto& [key, value] : root.Object)
			{
				if (IsMetadataKey(key))
					continue;
				LocalizationEntry entry;
				if (!ParseEntry(value, entry))
					continue;
				if (catalog.count(key))
				{
					conflicts.push_back(label + ":" + key);
					continue;
				}
				catalog.emplace(key, std::move(entry));
				sources[key] = label;
				++count;
			}
			WLD_CORE_TRACE("Localization file loaded: {0} ({1} entries)", input.Path.string(), count);
		}

		bool StatFile(const std::filesystem::path& path, LocalizationFileStamp& out)
		{
			std::error_code ec;
			const uintmax_t size = std::filesystem::file_size(path, ec);
			if (ec)
				return false;
			const std::filesystem::file_time_type modified = std::filesystem::last_write_time(path, ec);
			if (ec)
				return false;
			out.Path = path;
			out.Size = size;
			out.Modified = modified;
			return true;
		}

		void SortStamp(std::vector<LocalizationFileStamp>& stamp)
		{
			std::sort(stamp.begin(), stamp.end(), [](const LocalizationFileStamp& a, const LocalizationFileStamp& b)
			{
				const std::string left = a.Path.generic_string();
				const std::string right = b.Path.generic_string();
				if (left != right)
					return left < right;
				if (a.Size != b.Size)
					return a.Size < b.Size;
				return a.Modified < b.Modified;
			});
		}

		std::vector<LocalizationFileStamp> CurrentStamp(const LocalizationState& state)
		{
			std::vector<LocalizationFileStamp> stamp;
			for (const LocalizationLayer& layer : state.Layers)
			{
				const LayerInputs inputs = CollectLayerInputs(layer, state.Language);
				for (const LocalizationInputFile& input : inputs.Files)
				{
					LocalizationFileStamp file;
					if (StatFile(input.Path, file))
						stamp.push_back(std::move(file));
				}
			}
			SortStamp(stamp);
			return stamp;
		}

		void LoadAllLayers(LocalizationState& state)
		{
			state.Catalog.clear();
			state.Sources.clear();
			state.Conflicts.clear();

			std::vector<const LocalizationLayer*> ordered;
			ordered.reserve(state.Layers.size());
			for (const LocalizationLayer& layer : state.Layers)
				ordered.push_back(&layer);
			std::sort(ordered.begin(), ordered.end(), [](const LocalizationLayer* a, const LocalizationLayer* b)
			{
				if (a->Priority != b->Priority)
					return a->Priority < b->Priority;
				return a->Order < b->Order;
			});

			for (const LocalizationLayer* layer : ordered)
			{
				const LayerInputs inputs = CollectLayerInputs(*layer, state.Language);
				if (inputs.Directory.empty())
				{
					WLD_CORE_WARN("Localization layer directory missing: {0} (layer {1}, language {2}; candidates {3}; using inline defaults)",
						(layer->Directory / state.Language).string(), layer->Name, state.Language,
						JoinCandidates(LanguageCandidates(state.Language)));
					continue;
				}
				if (!inputs.Warning.empty())
					WLD_CORE_WARN("{0}", inputs.Warning);
				if (inputs.Artifact)
					WLD_CORE_WARN("Using compiled localization artifact: {0} (layer {1}; skipping domain file scan)",
						inputs.Files.front().Path.string(), layer->Name);

				std::unordered_map<std::string, LocalizationEntry> layerCatalog;
				std::unordered_map<std::string, std::string> layerSources;
				for (const LocalizationInputFile& input : inputs.Files)
					LoadInputFile(*layer, input, layerCatalog, layerSources, state.Conflicts);
				for (auto& [key, entry] : layerCatalog)
				{
					state.Catalog[key] = std::move(entry);
					state.Sources[key] = layerSources[key];
				}
			}
			auto stamp = CurrentStamp(state);
			{
				std::lock_guard<std::mutex> lock(StampMutex());
				state.Stamp = std::move(stamp);
			}
			state.Missing.clear();
			++state.Generation;
			WLD_CORE_INFO("Localization directories loaded: {0} layers/{1} entries (language {2}; duplicates {3}; input files {4})",
				ordered.size(), state.Catalog.size(), state.Language, state.Conflicts.size(), state.Stamp.size());
		}

		void EnsureCatalogLoaded(LocalizationState& state)
		{
			if (state.Loaded)
				return;
			state.Loaded = true;
			if (IsInlineDefaultLanguage(state.Language))
				return;
			if (state.Layers.empty())
			{
				WLD_CORE_WARN("No localization layers registered (language {0}; using inline defaults)", state.Language);
				return;
			}
			LoadAllLayers(state);
		}

		void InvalidateCatalog(LocalizationState& state)
		{
			std::lock_guard<std::mutex> lock(StampMutex());
			state.Loaded = false;
			state.FallbackLoaded = false;
			state.Catalog.clear();
			state.FallbackCatalog.clear();
			state.Sources.clear();
			state.Conflicts.clear();
			state.Literals.clear();
			state.LiteralPrefixes.clear();
			state.LiteralSuffixes.clear();
			state.LiteralsGeneration = 0;
			state.Stamp.clear();
			++state.Generation;
		}

		void EnsureLiteralsLoaded(LocalizationState& state)
		{
			if (state.LiteralsGeneration == state.Generation)
				return;
			state.Literals.clear();
			state.LiteralPrefixes.clear();
			state.LiteralSuffixes.clear();

			std::vector<const LocalizationLayer*> ordered;
			ordered.reserve(state.Layers.size());
			for (const LocalizationLayer& layer : state.Layers)
				ordered.push_back(&layer);
			std::sort(ordered.begin(), ordered.end(), [](const LocalizationLayer* a, const LocalizationLayer* b)
			{
				if (a->Priority != b->Priority)
					return a->Priority < b->Priority;
				return a->Order < b->Order;
			});

			for (const LocalizationLayer* layer : ordered)
			{
				for (const std::string& candidate : LanguageCandidates(state.Language))
				{
					const std::filesystem::path path = layer->Directory / "literals" / (candidate + ".json");
					std::error_code exists;
					if (!std::filesystem::is_regular_file(path, exists))
						continue;
					JsonValue root;
					std::string error;
					if (!ReadJsonObject(path, root, error))
					{
						WLD_CORE_WARN("Literal localization read failed ({0}): {1}", path.string(), error);
						continue;
					}
					for (const auto& [english, value] : root.Object)
					{
						if (value.type != JsonValue::Type::String)
							continue;
						state.Literals[english] = value.AsString();
					}
				}
			}
			for (const auto& [english, translated] : state.Literals)
			{
				if (english.size() < 6 || translated.empty())
					continue;
				const char last = english.back();
				if (last == ' ' || last == ':' || last == '(' || last == '[' || last == '-')
					state.LiteralPrefixes.emplace_back(english, translated);
				const char first = english.front();
				// Shortcut suffixes must stay exact-match only: appending a full
				// translated sentence to another label would duplicate wording.
				const bool shortcut = english.find("Ctrl+") != std::string::npos
					|| english.find("Alt+") != std::string::npos
					|| english.find("Shift+") != std::string::npos;
				if (!shortcut && (first == ' ' || first == '(' || first == '['))
					state.LiteralSuffixes.emplace_back(english, translated);
			}
			const auto longerFirst = [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); };
			std::sort(state.LiteralPrefixes.begin(), state.LiteralPrefixes.end(), longerFirst);
			std::sort(state.LiteralSuffixes.begin(), state.LiteralSuffixes.end(), longerFirst);
			state.LiteralsGeneration = state.Generation;
		}

		std::string FormatPlaceholders(std::string_view text,
			const std::vector<std::pair<std::string_view, std::string_view>>& args)
		{
			std::string out;
			out.reserve(text.size());
			for (size_t i = 0; i < text.size();)
			{
				const char c = text[i];
				if (c == '{')
				{
					if (i + 1 < text.size() && text[i + 1] == '{')
					{
						out.push_back('{');
						i += 2;
						continue;
					}
					const size_t close = text.find('}', i + 1);
					if (close != std::string_view::npos && text.find('{', i + 1) > close)
					{
						const std::string_view name = text.substr(i + 1, close - i - 1);
						std::string_view value;
						bool replaced = false;
						for (const auto& arg : args)
						{
							if (arg.first != name)
								continue;
							value = arg.second;
							replaced = true;
							break;
						}
						if (replaced)
						{
							out.append(value);
							i = close + 1;
							continue;
						}
					}
					out.push_back('{');
					++i;
					continue;
				}
				if (c == '}' && i + 1 < text.size() && text[i + 1] == '}')
				{
					out.push_back('}');
					i += 2;
					continue;
				}
				out.push_back(c);
				++i;
			}
			return out;
		}

		void LoadFallbackLayers(LocalizationState& state)
		{
			state.FallbackCatalog.clear();
			if (state.Layers.empty())
				return;

			std::vector<const LocalizationLayer*> ordered;
			ordered.reserve(state.Layers.size());
			for (const LocalizationLayer& layer : state.Layers)
				ordered.push_back(&layer);
			std::sort(ordered.begin(), ordered.end(), [](const LocalizationLayer* a, const LocalizationLayer* b)
			{
				if (a->Priority != b->Priority)
					return a->Priority < b->Priority;
				return a->Order < b->Order;
			});

			std::vector<std::string> ignoredConflicts;
			for (const LocalizationLayer* layer : ordered)
			{
				const LayerInputs inputs = CollectLayerInputs(*layer, state.FallbackLanguage);
				if (inputs.Directory.empty())
					continue;
				if (!inputs.Warning.empty())
					WLD_CORE_WARN("{0}", inputs.Warning);

				std::unordered_map<std::string, LocalizationEntry> layerCatalog;
				std::unordered_map<std::string, std::string> layerSources;
				for (const LocalizationInputFile& input : inputs.Files)
					LoadInputFile(*layer, input, layerCatalog, layerSources, ignoredConflicts);
				for (auto& [key, entry] : layerCatalog)
					state.FallbackCatalog[key] = std::move(entry);
			}
		}

		void EnsureFallbackCatalogLoaded(LocalizationState& state)
		{
			if (state.FallbackLoaded)
				return;
			state.FallbackLoaded = true;
			if (IsInlineDefaultLanguage(state.FallbackLanguage) ||
				IsEnglishLike(state.FallbackLanguage) ||
				state.FallbackLanguage == state.Language)
			{
				return;
			}
			LoadFallbackLayers(state);
		}

		const LocalizationEntry* FindEntry(LocalizationState& state, std::string_view key)
		{
			EnsureCatalogLoaded(state);
			const std::string keyStr(key);
			const auto found = state.Catalog.find(keyStr);
			if (found != state.Catalog.end())
				return &found->second;
			if (!IsInlineDefaultLanguage(state.FallbackLanguage) &&
				!IsEnglishLike(state.FallbackLanguage) &&
				state.FallbackLanguage != state.Language)
			{
				EnsureFallbackCatalogLoaded(state);
				const auto fallbackFound = state.FallbackCatalog.find(keyStr);
				if (fallbackFound != state.FallbackCatalog.end())
					return &fallbackFound->second;
			}
			return nullptr;
		}
	}

	std::string Tr(std::string_view key, std::string_view fallback)
	{
		LocalizationState& state = State();
		const LocalizationEntry* entry = FindEntry(state, key);
		if (entry != nullptr && entry->HasText)
			return entry->Text;
		if (entry == nullptr && !state.Catalog.empty())
		{
			if (state.Missing.insert(std::string(key)).second)
			{
				static constexpr std::size_t kWarnLimit = 32;
				if (state.Missing.size() <= kWarnLimit)
					WLD_CORE_WARN("Missing localization key: '{0}' (language {1}; using inline fallback)", key, state.Language);
				else if (state.Missing.size() == kWarnLimit + 1)
					WLD_CORE_WARN("Missing localization keys reached {0}, suppressing further warnings (use MissingLocalizationKeys for full list)",
						kWarnLimit);
			}
		}
		return std::string(fallback);
	}

	std::string LocalizeLiteral(std::string_view text)
	{
		LocalizationState& state = State();
		if (text.empty() || state.Language.empty() || IsEnglishLike(state.Language))
			return std::string(text);

		EnsureLiteralsLoaded(state);
		if (state.Literals.empty())
			return std::string(text);

		const std::string raw(text);
		if (const auto exact = state.Literals.find(raw); exact != state.Literals.end())
			return exact->second;

		const size_t first = raw.find_first_not_of(" \t\r\n");
		const size_t last = raw.find_last_not_of(" \t\r\n");
		if (first == std::string::npos)
			return raw;
		if (first != 0 || last + 1 != raw.size())
		{
			const auto hit = state.Literals.find(raw.substr(first, last - first + 1));
			if (hit != state.Literals.end())
				return hit->second;
		}
		const auto hasCjkUtf8 = [](std::string_view sv)
		{
			for (unsigned char c : sv)
			{
				if (c >= 0xE0)
					return true;
			}
			return false;
		};
		for (const auto& [prefix, translated] : state.LiteralPrefixes)
		{
			if (raw.size() > prefix.size() && raw.compare(0, prefix.size(), prefix) == 0)
			{
				const std::string tail = raw.substr(prefix.size());
				if (!hasCjkUtf8(tail))
					return translated + tail;
			}
		}
		for (const auto& [suffix, translated] : state.LiteralSuffixes)
		{
			if (raw.size() > suffix.size() &&
				raw.compare(raw.size() - suffix.size(), suffix.size(), suffix) == 0)
			{
				const std::string stem = raw.substr(0, raw.size() - suffix.size());
				if (!hasCjkUtf8(stem))
					return stem + translated;
			}
		}
		return raw;
	}

	LocalizedLabel TrLabel(std::string_view key, std::string_view englishTerm)
	{
		LocalizedLabel label;
		label.Text = Tr(key, englishTerm);
		const std::string& language = GetLanguage();
		const bool englishUi = language.empty() || language.rfind("en", 0) == 0;
		if (!englishUi)
		{
			std::string resolvedTerm(englishTerm);
			if (label.Text.size() > 3 && label.Text.back() == ')')
			{
				const size_t paren = label.Text.rfind(" (");
				if (paren != std::string::npos && paren > 0)
				{
					const std::string candidateTerm = label.Text.substr(paren + 2, label.Text.size() - paren - 3);
					bool isAscii = true;
					for (char c : candidateTerm)
					{
						if (static_cast<unsigned char>(c) >= 128)
						{
							isAscii = false;
							break;
						}
					}
					if (isAscii && !candidateTerm.empty())
					{
						label.Text = label.Text.substr(0, paren);
						if (resolvedTerm.empty())
							resolvedTerm = candidateTerm;
					}
				}
			}

			if (ShowTermHints() && !resolvedTerm.empty() && label.Text != resolvedTerm)
				label.Term = std::move(resolvedTerm);
		}
		return label;
	}

	bool ShowTermHints()
	{
		return State().TermHints;
	}

	void SetShowTermHints(bool enabled)
	{
		State().TermHints = enabled;
		++State().Generation;
	}

	bool LoadLocalizationCatalog(const std::filesystem::path& path)
	{
		LocalizationState& state = State();
		JsonValue root;
		std::string error;
		if (!ReadJsonObject(path, root, error))
		{
			WLD_CORE_WARN("Localization directory read failed ({0}): {1}", path.string(), error);
			return false;
		}
		state.Catalog.clear();
		state.Sources.clear();
		state.Conflicts.clear();
		const std::string label = "file/" + path.filename().string();
		size_t count = 0;
		for (const auto& [key, value] : root.Object)
		{
			if (IsMetadataKey(key))
				continue;
			LocalizationEntry entry;
			if (!ParseEntry(value, entry))
				continue;
			if (state.Catalog.count(key))
			{
				state.Conflicts.push_back(label + ":" + key);
				continue;
			}
			state.Catalog.emplace(key, std::move(entry));
			state.Sources[key] = label;
			++count;
		}
		state.Missing.clear();
		++state.Generation;
		WLD_CORE_INFO("Localization directory loaded: {0} ({1} entries, language {2})", path.string(), count, state.Language);
		return true;
	}

	void SetLanguage(const std::string& code)
	{
		LocalizationState& state = State();
		if (state.Language == code)
			return;
		{
			std::lock_guard<std::mutex> lock(StampMutex());
			state.Language = code;
		}
		InvalidateCatalog(state);
		EnsureCatalogLoaded(state);
	}

	void SetFallbackLanguage(const std::string& code)
	{
		LocalizationState& state = State();
		if (state.FallbackLanguage == code)
			return;
		state.FallbackLanguage = code;
		state.FallbackLoaded = false;
		state.FallbackCatalog.clear();
		++state.Generation;
	}

	const std::string& GetFallbackLanguage()
	{
		return State().FallbackLanguage;
	}

	void SetLocalizationDirectory(const std::filesystem::path& directory)
	{
		ClearLocalizationLayers();
		RegisterLocalizationLayer("default", directory, 0);
	}

	const std::filesystem::path& GetLocalizationDirectory()
	{
		LocalizationState& state = State();
		return state.Layers.empty() ? state.Directory : state.Layers.front().Directory;
	}

	void RegisterLocalizationLayer(std::string_view name, const std::filesystem::path& directory, int priority)
	{
		LocalizationState& state = State();
		LocalizationLayer layer;
		layer.Name = std::string(name);
		layer.Directory = directory;
		layer.Priority = priority;
		layer.Order = state.NextLayerOrder++;
		{
			std::lock_guard<std::mutex> lock(StampMutex());
			state.Layers.push_back(std::move(layer));
		}
		InvalidateCatalog(state);
		WLD_CORE_INFO("Localization layer registered: {0} -> {1} (priority {2})", std::string(name), directory.string(), priority);
	}

	void ClearLocalizationLayers()
	{
		LocalizationState& state = State();
		{
			std::lock_guard<std::mutex> lock(StampMutex());
			state.Layers.clear();
		}
		state.NextLayerOrder = 0;
		InvalidateCatalog(state);
	}

	void ReloadLocalization()
	{
		LocalizationState& state = State();
		InvalidateCatalog(state);
		EnsureCatalogLoaded(state);
	}

	std::string LocalizationSource(std::string_view key)
	{
		LocalizationState& state = State();
		EnsureCatalogLoaded(state);
		const auto found = state.Sources.find(std::string(key));
		return found == state.Sources.end() ? std::string() : found->second;
	}

	std::vector<std::string> LocalizationConflicts()
	{
		LocalizationState& state = State();
		EnsureCatalogLoaded(state);
		return state.Conflicts;
	}

	std::vector<std::string> LocalizationLanguageCandidates()
	{
		return LanguageCandidates(State().Language);
	}

	bool HasLocalizationKey(std::string_view key)
	{
		LocalizationState& state = State();
		if (IsInlineDefaultLanguage(state.Language))
			return true;
		const LocalizationEntry* entry = FindEntry(state, key);
		return entry != nullptr && entry->HasText;
	}

	std::vector<std::string> LocalizationLanguages()
	{
		LocalizationState& state = State();
		if (state.LanguageListGeneration == state.Generation &&
			state.LanguageListLayerCount == state.Layers.size())
			return state.LanguageList;

		std::vector<std::string> languages;
		const auto scan = [&languages](const std::filesystem::path& directory)
		{
			std::error_code ec;
			if (!std::filesystem::is_directory(directory, ec))
				return;
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(
					directory, std::filesystem::directory_options::skip_permission_denied, ec))
			{
				std::error_code entryError;
				if (!entry.is_directory(entryError))
					continue;
				const std::string name = entry.path().filename().string();
				if (LooksLikeLanguageTag(name))
					languages.push_back(name);
			}
		};
		if (state.Layers.empty())
			scan(state.Directory);
		else
			for (const LocalizationLayer& layer : state.Layers)
				scan(layer.Directory);
		std::sort(languages.begin(), languages.end());
		languages.erase(std::unique(languages.begin(), languages.end()), languages.end());
		state.LanguageListGeneration = state.Generation;
		state.LanguageListLayerCount = state.Layers.size();
		state.LanguageList = languages;
		return languages;
	}

	bool LocalizationFilesChanged()
	{
		LocalizationState snapshot;
		{
			std::lock_guard<std::mutex> lock(StampMutex());
			const LocalizationState& state = State();
			if (!state.Loaded || IsInlineDefaultLanguage(state.Language))
				return false;
			snapshot.Language = state.Language;
			snapshot.Layers = state.Layers;
			snapshot.Stamp = state.Stamp;
		}
		return CurrentStamp(snapshot) != snapshot.Stamp;
	}

	std::string TrFormat(std::string_view key, std::string_view fallback,
		const std::vector<std::pair<std::string_view, std::string_view>>& args)
	{
		LocalizationState& state = State();
		const LocalizationEntry* entry = FindEntry(state, key);
		if (entry != nullptr && entry->HasText)
			return FormatPlaceholders(entry->Text, args);
		if (entry == nullptr && !state.Catalog.empty())
			state.Missing.insert(std::string(key));
		return FormatPlaceholders(fallback, args);
	}

	std::string TrPlural(std::string_view key, std::string_view fallback, long long count)
	{
		LocalizationState& state = State();
		const LocalizationEntry* entry = FindEntry(state, key);
		std::string text;
		if (entry != nullptr && !entry->Plural.empty())
		{
			const auto variant = entry->Plural.find(PluralCategory(state.Language, count));
			if (variant != entry->Plural.end())
				text = variant->second;
			else if (const auto other = entry->Plural.find("other"); other != entry->Plural.end())
				text = other->second;
		}
		if (text.empty() && entry != nullptr && entry->HasText)
			text = entry->Text;
		if (text.empty())
		{
			if (entry == nullptr && !state.Catalog.empty())
				state.Missing.insert(std::string(key));
			text = std::string(fallback);
		}
		const std::string number = std::to_string(count);
		const std::vector<std::pair<std::string_view, std::string_view>> args{ { "count", number } };
		return FormatPlaceholders(text, args);
	}

	const std::string& GetLanguage()
	{
		return State().Language;
	}

	uint32_t LocalizationGeneration()
	{
		return State().Generation;
	}

	std::vector<std::string> MissingLocalizationKeys()
	{
		const LocalizationState& state = State();
		return { state.Missing.begin(), state.Missing.end() };
	}
}
