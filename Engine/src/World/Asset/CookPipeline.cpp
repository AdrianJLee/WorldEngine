#include "wldpch.h"
#include "World/Asset/CookPipeline.h"
#include "World/Asset/MaterialDependencies.h"
#include "World/Core/Log.h"
#include "World/Core/Vfs/Vfs.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiJson.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <unordered_set>
#include <stdexcept>

namespace World::Asset
{
	namespace
	{
		bool IsAuthoringScratch(const std::filesystem::path& path)
		{
			auto name = path.filename().u8string();
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
			return name.find(".wui.") != std::string::npos || name.find(".luau.") != std::string::npos ||
				name.find(".lua.") != std::string::npos;
		}

		// A cached output list is data, never an instruction to remove files.
		// Reject aliases, ADS, traversal and redirects out of the cache.
		bool CachePath(const std::filesystem::path& outputDir, const std::string& logical,
			std::filesystem::path& target)
		{
			namespace fs = std::filesystem;
			std::error_code ec;
			Vfs::Path normalized;
			if (!Vfs::Normalize(logical, normalized, ec) || normalized != logical ||
				logical.find_first_of(":\r\n") != std::string::npos) return false;
			const fs::path relative = fs::u8path(logical);
			for (const auto& part : relative)
				if (part.empty() || part.native().back() == '.' || part.native().back() == ' ') return false;
			const auto base = fs::weakly_canonical(fs::absolute(outputDir), ec);
			if (ec || base.empty()) return false;
			target = base / "cooked" / relative;
			return fs::weakly_canonical(target, ec) == target && !ec;
		}

		struct DatabaseEntry
		{
			uint64_t Fingerprint = 0;
			uint64_t Size = 0;
			std::vector<std::string> Warnings;
			std::vector<std::string> Outputs;
			std::vector<std::string> OutputHashes;
		};

		uint64_t Fnv1a64(const void* data, size_t size)
		{
			uint64_t hash = 14695981039346656037ULL;
			const auto* bytes = static_cast<const uint8_t*>(data);
			for (size_t i = 0; i < size; ++i)
			{
				hash ^= bytes[i];
				hash *= 1099511628211ULL;
			}
			return hash;
		}

		uint64_t Fnv1a64String(const std::string& text)
		{
			return Fnv1a64(text.data(), text.size());
		}

		std::string Hex(uint64_t value)
		{
			char buffer[24];
			std::snprintf(buffer, sizeof(buffer), "%016llx",
				static_cast<unsigned long long>(value));
			return buffer;
		}

		uint64_t CompositeFingerprint(const IAssetImporter& importer, const std::vector<uint8_t>& bytes,
			const std::filesystem::path& source)
		{
			uint64_t hash = Fnv1a64(bytes.data(), bytes.size());
			hash ^= Fnv1a64String(importer.Name());
			hash *= 1099511628211ULL;
			hash ^= importer.Version();
			hash *= 1099511628211ULL;

			hash ^= importer.SettingsFingerprint(source);
			hash *= 1099511628211ULL;
			return hash;
		}

		// One graph per cook. Hash the bytes behind each edge (including ancestor
		// materials and shader defaults) once, before considering any cache hit.
		class DependencyGraph
		{
			using Path = std::filesystem::path;
			struct Digest
			{
				uint64_t Hash;
				unsigned MaterialDepth;
			};
			Path m_Project, m_Engine;
			std::unordered_map<std::string, Digest> m_Digests;
			std::unordered_set<std::string> m_Visiting;

			Path Resolve(const std::string& logical) const
			{
				namespace fs = std::filesystem;
				const bool engine = logical.rfind("engine/", 0) == 0;
				const auto& root = engine ? m_Engine : m_Project;
				const auto relative = fs::u8path(engine ? logical.substr(7) : logical);
				if (root.empty() || relative.empty() || relative.has_root_path() || *relative.begin() == "..")
					throw std::runtime_error("Invalid dependency: " + logical);
				const auto path = root / relative;
				if (fs::weakly_canonical(path) != path || !fs::is_regular_file(path))
					throw std::runtime_error("Missing or redirected dependency: " + logical);
				return path;
			}

			Digest Visit(const std::string& logical, const std::vector<uint8_t>* source = nullptr)
			{
				if (const auto found = m_Digests.find(logical); found != m_Digests.end()) return found->second;
				if (m_Visiting.size() >= 64 || !m_Visiting.insert(logical).second)
					throw std::runtime_error("Cyclic or excessively deep material dependency: " + logical);
				const auto physical = Resolve(logical);
				std::vector<uint8_t> storage;
				if (!source)
				{
					std::ifstream input(physical, std::ios::binary);
					storage.assign(std::istreambuf_iterator<char>(input), {});
					if (!input || input.bad() || storage.empty()) throw std::runtime_error("Unreadable dependency: " + logical);
					source = &storage;
				}
				auto ext = physical.extension().u8string();
				for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				Digest result { Fnv1a64(source->data(), source->size()), ext == ".wmat" ? 1u : 0u };
				std::vector<std::string> edges;
				std::string error;
				if (MaterialDependencies::Supports(physical))
				{
					const std::string_view bytes(source->empty() ? "" : reinterpret_cast<const char*>(source->data()), source->size());
					if (!MaterialDependencies::Parse(physical, bytes, edges, error))
						throw std::runtime_error(logical + ": " + error);
				}
				else if (ext == ".wtex")
				{
					TextureAssetFile asset;
					if (!ParseTextureAssetBytes(*source, asset, error)) throw std::runtime_error(logical + ": " + error);
					if (asset.Payload.empty())
					{
						Vfs::Path path;
						std::error_code ec;
						if (!asset.Settings.Source.empty())
						{
							if (!Vfs::Normalize(asset.Settings.Source, path, ec) || path.find(':') != std::string::npos)
								throw std::runtime_error("Invalid texture source: " + logical);
							if (logical.rfind("engine/", 0) == 0) path = "engine/" + path;
						}
						else
							for (const auto suffix : { ".png", ".jpg", ".jpeg", ".tga", ".bmp" })
								if (std::filesystem::is_regular_file(Path(physical).replace_extension(suffix)))
								{
									path = std::filesystem::u8path(logical).replace_extension(suffix).generic_u8string();
									break;
								}
						if (path.empty()) throw std::runtime_error("Missing texture source: " + logical);
						edges.push_back(std::move(path));
					}
				}
				for (auto& edge : edges)
				{
					// Match Mesh::FromWModel's engine-local material slot lookup.
					if (ext == ".wmodel" && logical.rfind("engine/", 0) == 0 && edge.rfind("engine/", 0) != 0 &&
						std::filesystem::is_regular_file(m_Engine / std::filesystem::u8path(edge)))
						edge = "engine/" + edge;
					const Digest child = Visit(edge);
					if (ext == ".wmat" && child.MaterialDepth)
					{
						result.MaterialDepth = 1 + child.MaterialDepth;
						if (result.MaterialDepth > 9) throw std::runtime_error("Material parent depth exceeds 8: " + logical);
					}
					result.Hash = (result.Hash ^ Fnv1a64String(edge)) * 1099511628211ULL;
					result.Hash = (result.Hash ^ child.Hash) * 1099511628211ULL;
				}
				m_Visiting.erase(logical);
				m_Digests.emplace(logical, result);
				return result;
			}

		public:
			explicit DependencyGraph(const Path& content)
				: m_Project(std::filesystem::weakly_canonical(content)),
				  m_Engine(std::filesystem::weakly_canonical(Paths::EngineContentRoot())) {}

			uint64_t Fingerprint(const std::string& logical, const std::vector<uint8_t>& bytes)
			{
				m_Visiting.clear();
				return Visit(logical, &bytes).Hash;
			}
		};

		bool LoadDatabase(const std::filesystem::path& path, std::unordered_map<std::string, DatabaseEntry>& out)
		{
			out.clear();
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
				return true;
			std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
			std::string error;
			const std::optional<Wui::JsonValue> root = Wui::JsonValue::Parse(text, &error);
			if (!root)
				return false;
			const Wui::JsonValue* entries = root->Find("entries");
			if (!entries)
				return false;
			for (const Wui::JsonValue& node : entries->Array)
			{
				const std::string path = node.Find("path") ? node.Find("path")->AsString("") : "";
				const std::string fingerprint = node.Find("fingerprint") ? node.Find("fingerprint")->AsString("") : "";
				const auto* sizeValue = node.Find("size");
				const uint64_t size = !sizeValue ? 0 : sizeValue->type == Wui::JsonValue::Type::String
					? std::strtoull(sizeValue->AsString("").c_str(), nullptr, 10)
					: static_cast<uint64_t>(sizeValue->AsNumber(0));
				if (path.empty() || fingerprint.size() != 16)
					continue;
				DatabaseEntry entry;
				entry.Fingerprint = std::strtoull(fingerprint.c_str(), nullptr, 16);
				entry.Size = size;
				if (const auto* outputs = node.Find("outputs"))
					for (const auto& item : outputs->Array)
						entry.Outputs.push_back(item.AsString(""));
				if (const auto* hashes = node.Find("outputHashes"))
					for (const auto& item : hashes->Array)
						entry.OutputHashes.push_back(item.AsString(""));
				if (const Wui::JsonValue* warnings = node.Find("warnings"))
					for (const Wui::JsonValue& item : warnings->Array)
						entry.Warnings.push_back(item.AsString(""));
				out[path] = entry;
			}
			return true;
		}

		bool SaveDatabase(const std::filesystem::path& path,
			const std::unordered_map<std::string, DatabaseEntry>& entries)
		{
			Wui::JsonValue root;
			root.type = Wui::JsonValue::Type::Object;
			Wui::JsonValue array;
			array.type = Wui::JsonValue::Type::Array;
			for (const auto& [logical, entry] : entries)
			{
				Wui::JsonValue node;
				node.type = Wui::JsonValue::Type::Object;
				node.Object.push_back({ "path", Wui::JsonValue::MakeString(logical) });
				node.Object.push_back({ "fingerprint", Wui::JsonValue::MakeString(Hex(entry.Fingerprint)) });
				node.Object.push_back({ "size", Wui::JsonValue::MakeString(std::to_string(entry.Size)) });
				Wui::JsonValue outputs;
				outputs.type = Wui::JsonValue::Type::Array;
				for (const auto& output : entry.Outputs)
					outputs.Array.push_back(Wui::JsonValue::MakeString(output));
				node.Object.push_back({ "outputs", std::move(outputs) });
				Wui::JsonValue hashes;
				hashes.type = Wui::JsonValue::Type::Array;
				for (const auto& hash : entry.OutputHashes)
					hashes.Array.push_back(Wui::JsonValue::MakeString(hash));
				node.Object.push_back({ "outputHashes", std::move(hashes) });
				if (!entry.Warnings.empty())
				{
					Wui::JsonValue warnings;
					warnings.type = Wui::JsonValue::Type::Array;
					for (const std::string& warning : entry.Warnings)
						warnings.Array.push_back(Wui::JsonValue::MakeString(warning));
					node.Object.push_back({ "warnings", std::move(warnings) });
				}
				array.Array.push_back(std::move(node));
			}
			root.Object.push_back({ "entries", std::move(array) });

			std::error_code ec;
			std::filesystem::create_directories(path.parent_path(), ec);
			if (ec)
				return false;
			if (std::filesystem::is_symlink(path) ||
				(std::filesystem::exists(path) && std::filesystem::hard_link_count(path) > 1)) return false;
			std::ofstream stream(path, std::ios::binary | std::ios::trunc);
			if (!stream)
				return false;
			stream << root.Dump();
			stream.close();
			return static_cast<bool>(stream);
		}

		bool WriteArtifact(const std::filesystem::path& outputDir, const std::string& logical,
			const std::vector<uint8_t>& data)
		{
			std::error_code ec;
			std::filesystem::path target;
			if (!CachePath(outputDir, logical, target) || std::filesystem::is_symlink(target) ||
				(std::filesystem::exists(target) && std::filesystem::hard_link_count(target) > 1)) return false;
			std::filesystem::create_directories(target.parent_path(), ec);
			if (ec)
				return false;
			std::ofstream stream(target, std::ios::binary | std::ios::trunc);
			if (!stream)
				return false;
			stream.write(reinterpret_cast<const char*>(data.data()),
				static_cast<std::streamsize>(data.size()));
			stream.close();
			return static_cast<bool>(stream);
		}
	}

	CookPipeline::CookPipeline(std::vector<std::shared_ptr<IAssetImporter>> importers)
		: m_Importers(std::move(importers))
	{
	}

	std::vector<CookEntryResult> CookPipeline::Cook(const ProjectManifest& manifest,
		const std::filesystem::path& manifestPath,
		const std::filesystem::path& outputDir,
		bool force,
		CookSummary* summary)
	{
		std::vector<CookEntryResult> results;
		CookSummary stats;

		std::unordered_map<std::string, DatabaseEntry> database;
		LoadDatabase(outputDir / "cook.db.json", database);
		// Stale files are never enumerated for publication. Only this cook's
		// successful importer outputs are recorded in the new database.
		std::unordered_map<std::string, DatabaseEntry> nextDatabase;

		const std::filesystem::path contentRoot = manifest.ResolveContentRoot(manifestPath);
		DependencyGraph dependencies(contentRoot);
		std::error_code walkEc;
		std::filesystem::recursive_directory_iterator it(
			contentRoot, std::filesystem::directory_options::skip_permission_denied, walkEc);
		const std::filesystem::recursive_directory_iterator end;
		if (walkEc)
		{
			CookEntryResult failure;
			failure.Path = contentRoot.string();
			failure.Failed = true;
			failure.Error = walkEc.message();
			results.push_back(std::move(failure));
			stats.Failed = 1;
			if (summary) *summary = stats;
			return results;
		}

		for (; it != end; it.increment(walkEc))
		{
			if (walkEc)
				break;
			const std::filesystem::directory_entry& entry = *it;
			std::error_code fileEc;
			if (!entry.is_regular_file(fileEc) || IsAuthoringScratch(entry.path()))
				continue;
			std::filesystem::path relative;
			{
				std::error_code relEc;
				relative = std::filesystem::relative(entry.path(), contentRoot, relEc);
				if (relEc)
					continue;
			}
			const std::string logical = relative.generic_u8string();
			CookEntryResult result;
			result.Path = logical;
			++stats.Total;

			const IAssetImporter* importer = nullptr;
			for (const auto& candidate : m_Importers)
				if (candidate && candidate->Matches(entry.path()))
				{
					importer = candidate.get();
					break;
				}
			if (!importer)
			{
				result.Failed = true;
				result.Error = "no importer matches " + logical;
				++stats.Failed;
				results.push_back(std::move(result));
				continue;
			}

			std::ifstream sourceStream(entry.path(), std::ios::binary);
			if (!sourceStream)
			{
				result.Failed = true;
				result.Error = "cannot open " + logical;
				++stats.Failed;
				results.push_back(std::move(result));
				continue;
			}
			std::vector<uint8_t> sourceBytes((std::istreambuf_iterator<char>(sourceStream)),
				std::istreambuf_iterator<char>());
			uint64_t fingerprint = CompositeFingerprint(*importer, sourceBytes, entry.path());
			try
			{
				if (sourceStream.bad()) throw std::runtime_error("Cannot read source: " + logical);
				if (MaterialDependencies::Supports(entry.path()))
					fingerprint = (fingerprint ^ dependencies.Fingerprint(logical, sourceBytes)) * 1099511628211ULL;
			}
			catch (const std::exception& exception)
			{
				result.Failed = true;
				result.Error = exception.what();
				++stats.Failed;
				results.push_back(std::move(result));
				continue;
			}

			const auto existing = database.find(logical);
			if (!force && existing != database.end() && existing->second.Fingerprint == fingerprint &&
				!existing->second.Outputs.empty() && existing->second.OutputHashes.size() == existing->second.Outputs.size() &&
				std::all_of(existing->second.Outputs.begin(), existing->second.Outputs.end(), [&](const auto& output) {
					std::filesystem::path cached;
					if (!CachePath(outputDir, output, cached) || !std::filesystem::is_regular_file(cached) ||
						IsAuthoringScratch(cached) || std::filesystem::hard_link_count(cached) != 1) return false;
					std::ifstream input(cached, std::ios::binary);
					const std::string bytes(std::istreambuf_iterator<char>(input), {});
					const size_t index = &output - existing->second.Outputs.data();
					return input && !input.bad() && Hex(Fnv1a64String(bytes)) == existing->second.OutputHashes[index];
				}))
			{
				nextDatabase[logical] = existing->second;
				result.Changed = false;
				++stats.Skipped;
				if (!existing->second.Warnings.empty())
				{
					result.Warnings = existing->second.Warnings;
					++stats.Warnings;
					stats.WarningMessages += existing->second.Warnings.size();
				}
				results.push_back(std::move(result));
				continue;
			}

			std::error_code importEc;
			ImportRequest request;
			request.LogicalPath = logical;
			request.Source = entry.path();
			ImportResult imported = importer->Import(request, importEc);
			if (!imported.Ok || importEc)
			{
				result.Failed = true;
				result.Error = imported.Error.empty() ? importEc.message() : imported.Error;
				++stats.Failed;
				results.push_back(std::move(result));
				continue;
			}

			if (!imported.Warnings.empty())
			{
				result.Warnings = imported.Warnings;
				++stats.Warnings;
				stats.WarningMessages += imported.Warnings.size();
				for (const std::string& warning : imported.Warnings)
					WLD_CORE_WARN("[cook] '{0}': {1}", logical, warning);
			}

			std::vector<std::pair<std::string, const std::vector<uint8_t>*>> artifacts;
			artifacts.reserve(imported.Outputs.empty() ? 1u : imported.Outputs.size());
			if (!imported.Outputs.empty())
			{
				if (!imported.Data.empty())
				{
					result.Failed = true;
					result.Error = "importer '" + importer->Name() + "' returned both Data and Outputs for "
						+ logical + " (contract: Outputs non-empty requires Data empty)";
					++stats.Failed;
					results.push_back(std::move(result));
					continue;
				}
				for (const ImportOutput& output : imported.Outputs)
					artifacts.emplace_back(output.LogicalPath, &output.Data);
			}
			else
			{
				artifacts.emplace_back(logical, &imported.Data);
			}

			bool writeFailed = false;
			for (const auto& [logicalOutput, data] : artifacts)
			{
				if (logicalOutput.empty() || !data)
				{
					result.Failed = true;
					result.Error = "importer '" + importer->Name() + "' produced an empty logical path for "
						+ logical;
					writeFailed = true;
					break;
				}
				if (!WriteArtifact(outputDir, logicalOutput, *data))
				{
					result.Failed = true;
					result.Error = "cannot write cooked artifact for " + logicalOutput;
					writeFailed = true;
					break;
				}
			}
			if (writeFailed)
			{
				++stats.Failed;
				results.push_back(std::move(result));
				continue;
			}

			DatabaseEntry stored;
			stored.Fingerprint = fingerprint;
			stored.Size = imported.Outputs.empty() ? imported.Data.size()
				: static_cast<uint64_t>(imported.Outputs.size());
			stored.Warnings = result.Warnings;
			for (const auto& artifact : artifacts)
			{
				stored.Outputs.push_back(artifact.first);
				stored.OutputHashes.push_back(Hex(Fnv1a64(artifact.second->data(), artifact.second->size())));
			}
			nextDatabase[logical] = stored;
			result.Changed = true;
			++stats.Changed;
			results.push_back(std::move(result));
		}

		if (walkEc || !SaveDatabase(outputDir / "cook.db.json", nextDatabase))
		{
			CookEntryResult failure;
			failure.Path = outputDir.u8string();
			failure.Failed = true;
			failure.Error = walkEc ? walkEc.message() : "cannot save the current cook output list";
			results.push_back(std::move(failure));
			++stats.Failed;
		}
		if (stats.Warnings)
		{
			WLD_CORE_WARN("[cook] import warnings: {0} of {1} asset(s), {2} message(s) "
				"(see the per-asset [cook] lines above)",
				stats.Warnings, stats.Total, stats.WarningMessages);
		}
		if (summary)
			*summary = stats;
		return results;
	}
}
