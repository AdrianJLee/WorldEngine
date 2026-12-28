#include "World/Asset/RolePackaging.h"

#include "World/Asset/ProjectManifest.h"
#include "World/Asset/ScriptArtifact.h"
#include "World/Core/Log.h"
#include "World/Core/Vfs/Crc32.h"
#include "World/Core/Vfs/PackageProvider.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiThemePackages.h"
#include "World/UI/UiDependencies.h"
#include "World/Core/WorldContext.h"
#include "World/Level/Authoring/LevelCatalog.h"
#include "World/Network/NetWire.h"
#include "World/Plugins/PluginPackaging.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>
#if defined(_WIN32)
#include <windows.h>
#endif

namespace World::Asset
{
	namespace
	{
		namespace fs = std::filesystem;
		constexpr char kScriptIndex[] = "scripts/network.index";
		constexpr char kLevelIndex[] = "network/levels.index";
		constexpr char kUiIndex[] = "network/ui.index";
		constexpr char kProtocolIndex[] = "network/protocol.index";
		constexpr char kArchive[] = "network.wpak";

		std::string ReadText(const fs::path& path)
		{
			std::ifstream file(path, std::ios::binary);
			if (!file)
				throw std::runtime_error("missing file: " + path.u8string());
			std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
			if (file.bad())
				throw std::runtime_error("cannot read file: " + path.u8string());
			return text;
		}

		void Write(const fs::path& path, std::string_view bytes)
		{
			fs::create_directories(path.parent_path());
			std::ofstream out(path, std::ios::binary);
			out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
			out.close();
			if (!out)
				throw std::runtime_error("cannot write file: " + path.u8string());
		}

		std::string Lower(std::string value)
		{
			for (char& c : value)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return value;
		}

		bool IsScript(const fs::path& relative)
		{
			const auto ext = Lower(relative.extension().u8string());
			return ext == ".luau" || ext == ".lua";
		}

		bool AllowedForRole(const fs::path& relative, std::string_view role)
		{
			// Unlabelled runtime assets are shared. A role directory or filename
			// segment (e.g. systems/authority/ or item.server.luau) narrows it.
			for (const auto& part : relative)
			{
				const auto name = Lower(part.u8string());
				if (name.empty() || name[0] == '.' || name == "templates" || name == "intermediate")
					return false;
				std::istringstream segments(name);
				for (std::string token; std::getline(segments, token, '.');)
				{
					if (token == "private" || token == "secrets" || token == "credentials" ||
						token == "secret" || token == "tokens" || token == "passwords")
						return false;
					if ((token == "server" || token == "dedicated" || token == "server-only") && role != "server")
						return false;
					if (token == "authority" && role == "client") return false;
					if (token == "host" && role != "host") return false;
					if (token == "client" && role == "server") return false;
				}
			}
			return true;
		}

		bool Allowed(const fs::path& relative, const std::string& role)
		{
			if (!AllowedForRole(relative, role)) return false;
			const auto root = Lower(relative.begin()->u8string());
			if (role == "server" && (root == "ui" || Lower(relative.generic_u8string()).rfind("textures/ui/", 0) == 0 ||
				Lower(relative.generic_u8string()).rfind("scripts/ui/", 0) == 0))
				return false;
			if (UI::IsUiLayoutModule(relative)) return role != "server";
			if (IsScript(relative))
			{
				if (root != "scripts") return false;
				auto part = relative.begin();
				if (++part == relative.end()) return false;
				const auto folder = Lower(part->u8string());
				if (folder == "ui") return role != "server";
				return folder == "systems" || folder == "components" || folder == "levels" ||
					folder == "lib" || folder == "ai";
			}
			const auto ext = Lower(relative.extension().u8string());
			if (root == "ui" && relative.filename() == "theme.lock.yaml" &&
				relative.generic_u8string().rfind("ui/theme-packs/", 0) == 0) return role != "server";
			if (role == "server" && (ext == ".wui" || ext == ".wuitheme")) return false;
			if (role == "server" && UI::IsManagedUiThemeAsset(relative.generic_u8string())) return false;
			if (ext == ".json") return root == "localization";
			if (ext == ".wlevel") return root == "scenes";
			if (ext == ".entity") return root == "levels";
			if (ext == ".wnet" || ext == ".wprotocol") return root == "network";
			static const std::set<std::string> runtimeExtensions {
				".wanim", ".wanimgraph", ".watlas", ".waudio", ".wbb", ".wbt", ".wclip", ".wcloth", ".wcurve",
				".weinput", ".weqs", ".wfoliage", ".wmat", ".wmodel", ".wnavmesh", ".wpcggraph",
				".wprefab", ".wpsd", ".wruletile", ".wseq", ".wsound", ".wterrain", ".wtex",
				".wtilemap", ".wui", ".wuitheme", ".wvfx", ".wvfxmod", ".wmm", ".wskeleton", ".ogg", ".wav", ".flac", ".mp3", ".png", ".jpg",
				".jpeg", ".bmp", ".tga", ".hdr", ".dds", ".ttf", ".otf", ".glb", ".gltf", ".bin",
				".fbx", ".obj", ".slang", ".spv"
			};
			return runtimeExtensions.count(ext) != 0;
		}

		std::string ComponentMetadata(const std::string& source)
		{
			std::istringstream input(source.compare(0, 3, "\xef\xbb\xbf") == 0 ? source.substr(3) : source);
			std::string result;
			for (std::string line; std::getline(input, line);)
			{
				std::string_view text(line);
				while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
				while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
				if (text.substr(0, 3) != "---") continue;
				text.remove_prefix(3);
				while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
				size_t end = 0;
				while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end]))) ++end;
				const auto token = Lower(std::string(text.substr(0, end)));
				if (token == "@component" || token == "@field")
					result += "---" + token + std::string(text.substr(end)) + "\n";
			}
			return result;
		}

		std::string Compatibility()
		{
			return "WorldNetwork/1 module=" + std::to_string(Modules::WE_MODULE_ABI_VERSION) +
				" luau=" + std::to_string(ScriptArtifact::LuauBytecodeVersion()) +
				" resync=" + std::to_string(static_cast<uint8_t>(Network::Wire::Kind::Resync)) + "\n";
		}

		std::string FileCrc(const fs::path& path)
		{
			std::ifstream file(path, std::ios::binary);
			if (!file) throw std::runtime_error("missing packaged file: " + path.u8string());
			std::array<char, 32768> buffer;
			Vfs::Crc32 crc;
			do
			{
				file.read(buffer.data(), buffer.size());
				crc.Update(buffer.data(), static_cast<size_t>(file.gcount()));
			} while (file);
			if (!file.eof()) throw std::runtime_error("cannot read packaged file: " + path.u8string());
			return std::to_string(crc.Final());
		}

		void CheckPath(const fs::path& path)
		{
			if (fs::is_symlink(path)
#if defined(_WIN32)
				|| (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)
#endif
			)
				throw std::runtime_error("linked content is not publishable: " + path.u8string());
		}

		fs::path PluginBuildDirectory()
		{
			return fs::path(WLD_OUTPUT_DIR) / "bin" / WLD_BUILD_TYPE / "plugins" / WLD_BUILD_TYPE;
		}

		std::string ValidateSharedPlugin(const Plugins::PluginPackage& package)
		{
			const auto& plugin = package.Manifest;
			// All roles use the same plugin list. A role-labelled plugin is
			// ineligible even if selected indirectly by a shared dependency.
			for (const auto& name : { fs::u8path(plugin.Id), plugin.Root.filename() })
				if (!AllowedForRole(name, "client") || !AllowedForRole(name, "server"))
					return "role-specific or private plugins cannot be shared across network packages";
			for (const auto& capability : plugin.Provides)
				if (capability.rfind("editor.", 0) == 0)
					return "editor extensions cannot be shipped as shared runtime plugins";
			if (plugin.Entry != Plugins::WE_PLUGIN_QUERY_SYMBOL)
				return "packaged plugins require the WePluginQuery entry";
			if (!Plugins::HostEngineSatisfies(plugin.EngineMinMajor, plugin.EngineMinMinor))
				return "requires engine " + plugin.Engine;

			CheckPath(plugin.Root.parent_path());
			CheckPath(plugin.Root);
			CheckPath(plugin.ManifestPath);
			if (package.LibraryFound)
			{
				// Development output must belong to the same project or engine
				// as the manifest, never a same-named DLL from the other build.
				auto parent = plugin.Root.parent_path().parent_path();
				if (package.LibraryPath != plugin.LibraryPath &&
					package.LibraryPath != parent / PluginBuildDirectory() / plugin.LibraryPath.filename())
					return "library is outside its plugin's build root";
				const auto relative = package.LibraryPath.lexically_relative(parent);
				for (const auto& part : relative)
				{
					parent /= part;
					CheckPath(parent);
				}
			}
			return {};
		}

		void CookPlugins(const fs::path& project, const fs::path& source, const fs::path& output,
			const std::set<fs::path>& files, PluginPackageSettings& settings)
		{
			Plugins::PluginPackRequest request;
			request.EnginePluginsRoot = fs::path(WLD_REPO_ROOT) / "plugins";
			request.ProjectPluginsRoot = project / "plugins";
			const auto binaries = PluginBuildDirectory();
			request.DevBinaryRoots = { project / binaries, fs::path(WLD_REPO_ROOT) / binaries };
			request.ContentRoot = source;
			request.PublishDir = output;
			request.Enabled = settings.Enabled;
			Plugins::ExplicitPluginSelection selection;
			selection.Validate = ValidateSharedPlugin;
			selection.ContentFiles.reserve(files.size());
			for (const auto& relative : files)
				selection.ContentFiles.push_back(source / relative);
			const auto result = Plugins::PackagePlugins(request, &selection);
			if (!result.Ok)
				throw std::runtime_error("network plugin packaging failed: " + result.Error);
			settings.Shipped = result.Shipped;
			settings.TolerateMissing.clear();
		}

		void CopyRoleLevel(const fs::path& source, const fs::path& target, bool dedicated)
		{
			if (!dedicated) { fs::copy_file(source, target); return; }
			const auto bytes = ReadText(source);
			auto root = YAML::Load(bytes);
			auto world = root["World"];
			if (!world || !world.IsMap() || !world["ui_entry"])
			{
				Write(target, bytes);
				return;
			}
			// Leave every other world, partition and extension field intact.
			// Calculate the role-local level CRC only after this transformation.
			world.remove("ui_entry");
			Write(target, YAML::Dump(root) + "\n");
			Level::LevelPackage check;
			std::string why;
			if (!check.LoadEntry(target, &why) || !check.GetWorld().UiEntry.empty())
				throw std::runtime_error("Invalid server level " + target.u8string() + ": " + why);
		}

		void CookPresentation(const fs::path& staging, const std::string& role)
		{
			const auto engine = fs::path(WLD_WORLD_DIR);
			const auto shaders = engine / "assets/shaders";
			const auto baked = ShaderCompiler::BakeDirectory(shaders, staging);
			if (baked.Failed || !baked.Artifacts)
				throw std::runtime_error("engine shader cook failed: " + baked.Error);
			const auto targets = ShaderCompiler::BakeDistributionTargets(shaders, staging);
			if (targets.Failed)
				throw std::runtime_error("distribution shader cook failed: " + targets.Error);
			const auto content = engine / "content";
			for (const auto& entry : fs::recursive_directory_iterator(content))
			{
				CheckPath(entry.path());
				const auto relative = entry.path().lexically_relative(content);
				if (!entry.is_regular_file() || IsScript(relative) || !Allowed(relative, role))
					continue;
				const auto destination = staging / "engine" / relative;
				fs::create_directories(destination.parent_path());
				fs::copy_file(entry.path(), destination);
			}
		}

		bool ComponentFile(const std::string& path)
		{
			return path.rfind("scripts/components/", 0) == 0;
		}

		void CookScript(const fs::path& input, const fs::path& temporary, const fs::path& relative)
		{
			const auto logical = relative.generic_u8string();
			const auto source = ReadText(input);
			std::vector<uint8_t> bytes;
			std::string error;
			if (!ScriptArtifact::Pack(logical, source, bytes, &error))
				throw std::runtime_error(error);
			Write(temporary / relative, { reinterpret_cast<const char*>(bytes.data()), bytes.size() });
			if (ComponentFile(logical))
			{
				// The component registry consumes declarations, not VM bytecode.
				// Ship just the two metadata directives; omit executable source.
				const auto metadata = ComponentMetadata(source);
				ScriptComponentDecl declaration;
				std::vector<std::string> diagnostics;
				if (!ScriptComponentRegistry::ParseComponentDeclaration(metadata, logical, &declaration, &diagnostics))
					throw std::runtime_error(diagnostics.empty() ? "invalid script component: " + logical : diagnostics.front());
				Write(temporary / "metadata" / relative, metadata);
			}
		}

		std::string ArchiveText(const Vfs::PackageProvider& archive, const std::string& path)
		{
			std::error_code ec;
			std::vector<uint8_t> bytes;
			if (!archive.Open(path, bytes, ec))
				throw std::runtime_error("cannot read network.wpak entry: " + path);
			return std::string(bytes.begin(), bytes.end());
		}

		void CheckUiSources(WorldContext& context, const Vfs::PackageProvider& archive, const std::string& entry)
		{
			std::error_code ec;
			Vfs::StatInfo info;
			// Before UI deployment v1 this optional member did not exist. The
			// network protocol and its compatibility header remain unchanged.
			if (!archive.Stat(kUiIndex, info, ec)) return;
			const auto fromPackage = [&](const std::string& path)
			{
				std::string canonical;
				if (!Vfs::Normalize(path, canonical, ec) || canonical != path ||
					!context.Vfs().Resolve(path, info, ec) || info.source != Vfs::Source::Package ||
					info.mountId != "pak:network.wpak" || info.isDirectory)
					throw std::runtime_error("Missing or shadowed UI package dependency: " + path);
			};
			fromPackage(kUiIndex);
			std::istringstream index(ArchiveText(archive, kUiIndex));
			std::string line;
			if (!std::getline(index, line) || line != "WorldUI/1" || !std::getline(index, line) || line != entry)
				throw std::runtime_error("Network UI entry does not match project.we.yaml");
			bool hasEntry = entry.empty() || entry == "script";
			while (std::getline(index, line))
			{
				fromPackage(line);
				hasEntry |= line == entry;
			}
			if (!hasEntry) throw std::runtime_error("Missing network UI entry: " + entry);
		}

		void CheckIndexedFiles(const fs::path& assets, const std::string& index)
		{
			std::istringstream input(index);
			for (std::string line; std::getline(input, line);)
			{
				const auto split = line.find('\t');
				std::string path;
				std::error_code ec;
				if (split == std::string::npos || !Vfs::Normalize(line.substr(split + 1), path, ec) ||
					FileCrc(assets / fs::u8path(path)) != line.substr(0, split))
					throw std::runtime_error("missing or changed indexed asset: " + path);
			}
		}
	}

	bool CookNetworkRole(const fs::path& project, const fs::path& output, const std::string& role,
		const std::string& startScene, std::string* error)
	{
		try
		{
			if (role != "server" && role != "client" && role != "host")
				throw std::runtime_error("expected client, host or server role");
			if (output.empty() || (fs::exists(output) && (!fs::is_directory(output) || !fs::is_empty(output))))
				throw std::runtime_error("an empty --output staging directory is required");
			const auto manifestPath = project / "project.we.yaml";
			ProjectManifest manifest;
			if (!ProjectManifest::Load(manifestPath, &manifest, error)) return false;
			const auto source = fs::canonical(manifest.ResolveContentRoot(manifestPath));
			if (source != fs::canonical(project) / "assets")
				throw std::runtime_error("role publishing requires the project-local assets directory");
			const auto inside = fs::weakly_canonical(output).lexically_relative(source);
			if (!inside.empty() && *inside.begin() != "..")
				throw std::runtime_error("staging directory must be outside assets");
			if (!startScene.empty()) manifest.StartScene = startScene;
			const auto scene = fs::u8path(manifest.StartScene);
			if (scene.parent_path() != "scenes" || scene.extension() != ".wlevel")
				throw std::runtime_error("start scene must be scenes/<name>.wlevel");
			const auto assets = output / "assets";
			const auto temporary = output / ".compile";
			fs::create_directories(output);
			CheckPath(output);
			std::set<fs::path> files;
			std::set<std::string> inventory;
			for (const auto& entry : fs::recursive_directory_iterator(source))
			{
				CheckPath(entry.path());
				if (!entry.is_regular_file()) continue;
				const auto relative = entry.path().lexically_relative(source);
				const auto path = relative.generic_u8string();
				if (Allowed(relative, role))
				{
					files.insert(relative);
					inventory.insert(path);
				}
				else if (role == "server" && (Allowed(relative, "client") || Allowed(relative, "host")))
					inventory.insert(path);
			}
			UI::UiDeployment deployment;
			if (role == "server")
			{
				manifest.UiEntry.clear();
				// No VM, UI package installation or shader compilation on the
				// dedicated path. Scanning here only disambiguates shared media.
				UI::ClassifyUiMedia(source, inventory, deployment);
				for (const auto& name : deployment.Shared)
				{
					const auto file = fs::u8path(name);
					if (AllowedForRole(file, role)) files.insert(file);
				}
			}
			else
			{
				std::string diagnostic;
				if (!UI::CollectUiDependencies(source, inventory, manifest.UiEntry, deployment, diagnostic))
					throw std::runtime_error(role + " UI dependencies: " + diagnostic);
			}
			const auto& themes = deployment.Resources;
			for (auto it = files.begin(); it != files.end();)
			{
				const auto path = it->generic_u8string();
				if (deployment.Excluded.count(path) || (UI::IsManagedUiThemeAsset(path) &&
					!themes.count(path) && !deployment.Shared.count(path))) it = files.erase(it);
				else ++it;
			}
			CookPlugins(fs::canonical(project), source, output, files, manifest.Plugins);
			std::string scripts, levels, protocol = Compatibility();
			for (const auto& relative : files)
			{
				const auto logical = relative.generic_u8string();
				if (deployment.Layouts.count(logical) || logical.rfind("shaders/ui_fx_", 0) == 0) continue;
				const auto ext = Lower(relative.extension().u8string());
				if (role != "server" && (themes.count(logical) || Lower(relative.begin()->u8string()) == "ui" ||
					ext == ".wui" || ext == ".wuitheme" || ext == ".watlas" ||
					logical.rfind("textures/ui/", 0) == 0))
				{
					Write(temporary / relative, ReadText(source / relative));
					continue;
				}
				if (IsScript(relative))
				{
					CookScript(source / relative, temporary, relative);
					scripts += logical + "\n";
					continue;
				}
				fs::create_directories((assets / relative).parent_path());
				if (ext == ".wlevel") CopyRoleLevel(source / relative, assets / relative, role == "server");
				else fs::copy_file(source / relative, assets / relative);
				if (relative.extension() == ".wlevel" || relative.extension() == ".entity")
					levels += FileCrc(assets / relative) + "\t" + logical + "\n";
				if (relative.extension() == ".wnet" || relative.extension() == ".wprotocol")
					protocol += FileCrc(assets / relative) + "\t" + logical + "\n";
			}

			for (const auto& relative : files)
			{
				if (relative.extension() != ".wlevel") continue;
				const auto id = relative.stem();
				if (fs::is_directory(source / "levels" / id))
					fs::create_directories(assets / "levels" / id / "entities");
			}
			if (!Level::LevelCatalog::Resolve(assets, scene.stem().u8string(), nullptr, error)) return false;
			if (role != "server")
			{
				CookPresentation(temporary, role);
				std::string diagnostic;
				if (!UI::StageUiLayouts(source, source, temporary, deployment, false, diagnostic))
					throw std::runtime_error(role + " UI publication: " + diagnostic);
			}
			Write(temporary / kScriptIndex, scripts);
			Write(assets / kScriptIndex, scripts);
			Write(temporary / kLevelIndex, levels);
			for (const char* name : {"network.protocol.json", "network.generated.json", "network.services.json"})
			{
				const auto path = project / name;
				if (!fs::exists(path)) continue;
				CheckPath(path);
				if (fs::file_size(path) > (std::string_view(name) == "network.services.json" ? 65536 : 1048576))
					throw std::runtime_error("oversize network settings file");
				auto settings = ReadText(path);
				Write(temporary / "network" / name, settings);
				Write(output / name, settings);
			}
			Write(temporary / kProtocolIndex, protocol);
			Write(temporary / "network.role", role + "\n");
			Write(output / "network.role", role + "\n");
			std::error_code ec;
			std::vector<std::string> omittedThemes;
			std::set<std::string> required;
			if (role != "server")
			{
				UI::StageUiResources(temporary);
				const auto catalog = temporary / "engine/ui/themes";
				if (fs::is_directory(catalog))
				{
					for (const auto& file : fs::recursive_directory_iterator(catalog))
					{
						if (!file.is_regular_file()) continue;
						const auto logical = file.path().lexically_relative(temporary).generic_u8string();
						if (!themes.count(logical)) omittedThemes.push_back(logical);
					}
					for (const auto& logical : omittedThemes) fs::remove(temporary / fs::u8path(logical));
				}
				for (const auto& path : themes)
					if (fs::u8path(path).extension() != ".wtexc") required.insert(path);
				required.insert(deployment.Layouts.begin(), deployment.Layouts.end());
				required.insert(deployment.Modules.begin(), deployment.Modules.end());
				required.insert(deployment.Programs.begin(), deployment.Programs.end());
				if (fs::is_regular_file(temporary / "ui/.wui-default")) required.insert("ui/.wui-default");
				std::string index = "WorldUI/1\n" + manifest.UiEntry + "\n";
				for (const auto& path : required) index += path + "\n";
				Write(temporary / kUiIndex, index);
				required.insert(kUiIndex);
			}
			if (!Vfs::PackageProvider::BuildFromDirectory(temporary, output / kArchive, ec))
				throw std::runtime_error("could not create network.wpak: " + ec.message());
			if (role != "server")
			{
				const auto ready = Vfs::PackageProvider::Open(output / kArchive, ec);
				if (!ready) throw std::runtime_error("Could not reopen network UI package");
				for (const auto& logical : required)
				{
					if (ArchiveText(*ready, logical) != ReadText(temporary / fs::u8path(logical)))
						throw std::runtime_error("Changed UI dependency in network.wpak: " + logical);
				}
				Vfs::StatInfo unused;
				for (const auto& logical : omittedThemes)
					if (ready->Stat(logical, unused, ec))
						throw std::runtime_error("Unreferenced UI dependency in network.wpak: " + logical);
			}
			fs::remove_all(temporary);
			manifest.ContentRoot = "assets";
			manifest.Packages = { kArchive };
			manifest.Packaging = {};
			manifest.Scripting.HotReloadEnabled = false;
			manifest.Scripting.GenerateLuaStubsOnStart = false;
			if (!ProjectManifest::Save(output / "project.we.yaml", manifest, error)) return false;
			WLD_CORE_INFO("[package] role={0} selected={1} start={2}", role, files.size(), manifest.StartScene);
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return false;
		}
	}

	bool HasNetworkPackage(const fs::path& root)
	{
		return !root.empty() && (fs::exists(root / "network.role") || fs::exists(root / kArchive) ||
			fs::exists(root / "network.files.json") || fs::exists(root / "assets" / kScriptIndex));
	}

	bool ValidateNetworkRole(WorldContext& context, const fs::path& project, const char* role, std::string* error)
	{
		try
		{
			const auto assets = project / "assets";
			const auto marker = project / "network.role";
			if (!HasNetworkPackage(project)) return true;
			const auto actual = ReadText(marker);
			if (role ? actual != std::string(role) + "\n" : (actual != "client\n" && actual != "host\n"))
				throw std::runtime_error("the network package role does not match this host");
			if (FileCrc(project / "bin/Game.dll") + "\n" != ReadText(project / "bin/Game.crc32"))
				throw std::runtime_error("Game.dll does not match the published module");
			ProjectManifest manifest;
			const auto manifestPath = project / "project.we.yaml";
			if (!ProjectManifest::Load(manifestPath, &manifest, error)) return false;
			if (manifest.Packages.size() != 1 || manifest.Packages.front() != kArchive ||
				!fs::equivalent(assets, manifest.ResolveContentRoot(manifestPath)))
				throw std::runtime_error("published manifest must use its own assets and network.wpak");

			std::error_code ec;
			Vfs::StatInfo source;
			if (!context.Vfs().Resolve(kProtocolIndex, source, ec) || source.source != Vfs::Source::Package ||
				source.mountId != "pak:network.wpak")
				throw std::runtime_error("network.wpak is not mounted or its protocol index is shadowed");
			const auto archive = Vfs::PackageProvider::Open(project / kArchive, ec);
			if (!archive || ArchiveText(*archive, "network.role") != actual)
				throw std::runtime_error("network.wpak missing, damaged or for a different role");
			if (actual != "server\n") CheckUiSources(context, *archive, manifest.UiEntry);
			for (const char* name : {"network.protocol.json", "network.generated.json", "network.services.json"})
			{
				std::vector<uint8_t> original;
				bool packaged = archive->Open(std::string("network/") + name, original, ec);
				ec.clear();
				if (packaged != fs::is_regular_file(project / name) ||
					(packaged && std::string(original.begin(), original.end()) != ReadText(project / name)))
					throw std::runtime_error(std::string("changed network settings: ") + name);
			}
			const auto protocol = ArchiveText(*archive, kProtocolIndex);
			const auto header = Compatibility();
			if (protocol.rfind(header, 0) != 0)
				throw std::runtime_error("incompatible network protocol or module ABI");
			CheckIndexedFiles(assets, protocol.substr(header.size()));
			const auto levels = ArchiveText(*archive, kLevelIndex);
			if (levels.empty()) throw std::runtime_error("missing level index");
			CheckIndexedFiles(assets, levels);
			const auto index = ArchiveText(*archive, kScriptIndex);
			if (index != ReadText(assets / kScriptIndex))
				throw std::runtime_error("scripts/network.index does not match network.wpak");
			for (const auto& entry : fs::recursive_directory_iterator(assets / "scripts"))
			{
				CheckPath(entry.path());
				if (!entry.is_regular_file()) continue;
				const auto logical = entry.path().lexically_relative(assets).generic_u8string();
				if (logical != kScriptIndex)
					throw std::runtime_error("unexpected loose script: " + logical);
			}
			std::istringstream lines(index);
			size_t scripts = 0;
			for (std::string logical; std::getline(lines, logical);)
			{
				std::string normalized;
				if (!Vfs::Normalize(logical, normalized, ec) || normalized != logical ||
					logical.rfind("scripts/", 0) != 0 || !IsScript(fs::u8path(logical)))
					throw std::runtime_error("invalid network script index entry");
				std::vector<uint8_t> bytes, payload;
				Vfs::StatInfo info;
				if (ComponentFile(logical) && ArchiveText(*archive, "metadata/" + logical).empty())
					throw std::runtime_error("component declaration missing: " + logical);
				if (!context.Vfs().Resolve(logical, info, ec) || info.source != Vfs::Source::Package ||
					info.mountId != "pak:network.wpak" || !context.Vfs().Read(logical, bytes, ec))
					throw std::runtime_error("missing or shadowed package script: " + logical);
				if (!ScriptArtifact::Unpack(logical, bytes.data(), bytes.size(), payload, error)) return false;
				++scripts;
			}
			WLD_CORE_INFO("[package] validated scripts={0} source=network.wpak", scripts);
			return true;
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return false;
		}
	}
}
