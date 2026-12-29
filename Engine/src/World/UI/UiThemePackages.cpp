#include "wldpch.h"
#include "World/UI/UiThemePackages.h"
#include "World/UI/UiThemePreset.h"
#include "World/UI/UiDependencies.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiThemeResolver.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiResources.h"
#include "World/Core/Sha256.h"
#include "World/Renderer/Texture/TextureImportSettings.h"
#include "World/Utils/Paths.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <stdexcept>

namespace World::UI
{
	namespace
	{
		namespace fs = std::filesystem;
		using Files = std::map<std::string, std::string>;
		constexpr auto engineThemes = "engine/ui/themes/";
		constexpr auto packageRoot = "ui/theme-packs/";

		void Require(bool ok, const std::string& message)
		{
			if (!ok) throw std::runtime_error(message);
		}

		std::string Lower(std::string value)
		{
			for (auto& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return value;
		}

		std::string Extension(const fs::path& path)
		{
			return Lower(path.extension().u8string());
		}

		bool ValidSegment(const std::string& name)
		{
			if (name.empty() || name.back() == '.' || name.back() == ' ' ||
				name.find_first_of("/\\:*?\"<>|#") != std::string::npos ||
				std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; })) return false;
			// Windows device names remain reserved with an extension.
			const auto base = Lower(name.substr(0, name.find('.')));
			return base != "con" && base != "prn" && base != "aux" && base != "nul" &&
				!(base.size() == 4 && (base.rfind("com", 0) == 0 || base.rfind("lpt", 0) == 0) &&
					base.back() >= '1' && base.back() <= '9');
		}

		bool Inside(const fs::path& relative)
		{
			if (relative.empty() || relative.has_root_path()) return false;
			for (const auto& part : relative)
				if (!ValidSegment(part.u8string())) return false;
			return true;
		}

		bool LogicalPath(const std::string& logical)
		{
			const auto relative = fs::u8path(logical);
			if (!Inside(relative) || relative.generic_u8string() != logical) return false;
			// Do not let a differently cased spelling bypass mount or lock checks
			// on a case-insensitive filesystem.
			const auto lower = Lower(logical);
			return (lower.rfind("engine/", 0) != 0 || logical.rfind("engine/", 0) == 0)
				&& (lower.rfind(packageRoot, 0) != 0 || logical.rfind(packageRoot, 0) == 0);
		}

		fs::path Within(const fs::path& base, const std::string& logical)
		{
			const auto relative = fs::u8path(logical);
			Require(!base.empty() && LogicalPath(logical),
				"Invalid UI resource path: " + logical);
			const auto root = fs::weakly_canonical(base);
			const auto resolved = fs::weakly_canonical(root / relative);
			Require(resolved == root / relative, "Redirected UI resource path: " + logical);
			return resolved;
		}

		fs::path Resource(const fs::path& root, const std::string& logical)
		{
			return logical.rfind("engine/", 0) == 0
				? Within(Paths::EngineContentRoot(), logical.substr(7)) : Within(root, logical);
		}

		std::string Read(const fs::path& path)
		{
			Require(fs::is_regular_file(path), "Missing UI dependency: " + path.u8string());
			std::ifstream input(path, std::ios::binary);
			Require(bool(input), "Missing UI dependency: " + path.u8string());
			std::string data((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
			Require(!input.bad() && !data.empty(), "Unreadable UI dependency: " + path.u8string());
			return data;
		}

		std::string Digest(const std::string& bytes, bool text)
		{
			// Normalize only checked-out text. Binary texture bytes are exact.
			if (text && bytes.find("\r\n") != std::string::npos)
			{
				std::string canonical;
				canonical.reserve(bytes.size());
				for (size_t i = 0; i < bytes.size(); ++i)
					if (bytes[i] != '\r' || i + 1 == bytes.size() || bytes[i + 1] != '\n')
						canonical += bytes[i];
				return Digest(canonical, false);
			}
			return Crypto::Sha256Hex(Crypto::Sha256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
		}

		std::string AssetDigest(const std::string& logical, const std::string& data)
		{
			const auto ext = Extension(fs::u8path(logical));
			return Digest(data, ext == ".wuitheme" || ext == ".watlas");
		}

		void WriteChecked(const fs::path& path, const std::string& data)
		{
			Require(!fs::exists(path), "Conflicting staged UI dependency: " + path.u8string());
			std::ofstream out(path, std::ios::binary | std::ios::trunc);
			out.write(data.data(), static_cast<std::streamsize>(data.size()));
			out.close();
			Require(out && Read(path) == data, "Theme publication failed: " + path.u8string());
		}

		std::string ThemePath(const std::string& theme)
		{
			if (theme.empty() || theme == "ui/default" || IsNeutralUiTheme(theme)) return {};
			return fs::u8path(theme).has_extension() ? theme : engineThemes + theme + ".wuitheme";
		}

		bool ResourceField(const std::string& key)
		{
			return key == "skin" || key == "atlas" || key == "texture" || key == "TexturePath";
		}

		std::set<std::string> AtlasSprites(const YAML::Node& atlas)
		{
			std::set<std::string> sprites;
			const int width = atlas["Width"].as<int>(), height = atlas["Height"].as<int>();
			Require(width > 0 && height > 0 && atlas["Sprites"].IsSequence(), "Invalid UI atlas bounds");
			for (const auto& sprite : atlas["Sprites"])
			{
				const auto name = sprite["Name"].as<std::string>();
				const auto rect = sprite["Rect"].as<std::vector<double>>();
				Require(!name.empty() && sprites.insert(name).second && rect.size() == 4 &&
					rect[0] >= 0 && rect[1] >= 0 && rect[2] > 0 && rect[3] > 0 &&
					rect[0] <= width - rect[2] && rect[1] <= height - rect[3], "Invalid UI sprite: " + name);
			}
			return sprites;
		}

		struct Graph
		{
			fs::path Root;
			Files Assets;
			std::map<std::string, std::set<std::string>> Sprites;
			// A package (unlike an ordinary project theme) has a closed list.
			// Check membership before reading a referenced resource.
			Files Expected;
			bool Locked = false;
			fs::path Staging;

			void Add(const std::string& logical)
			{
				if (logical.empty() || Assets.count(logical)) return;
				Require(Expected.empty() || Expected.count(logical), "Unlisted UI package dependency: " + logical);
				// Check the relocated graph under its final logical names while
				// all files are still private to the staging directory.
				const auto file = Staging.empty() ? Resource(Root, logical)
					: Within(Staging, fs::u8path(logical).filename().u8string());
				const auto ext = Extension(file);
				Require(ext == ".wuitheme" || ext == ".watlas" || ext == ".wtex" || ext == ".png"
					|| ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga",
					"Unsupported UI dependency: " + logical);
				auto& bytes = Assets.emplace(logical, Read(file)).first->second;
				if (!Expected.empty())
				{
					Require(AssetDigest(logical, bytes) == Expected.at(logical),
						(Locked ? "Modified locked theme dependency: " : "UI package digest mismatch: ") + logical);
					if (ext == ".wtex")
					{
						TextureAssetFile texture;
						std::string why;
						if (!ParseTextureAssetBytes({ bytes.begin(), bytes.end() }, texture, why) || texture.Payload.empty())
							throw std::runtime_error("Invalid packaged texture: " + logical + " " + why);
					}
				}
				if (ext == ".watlas")
				{
					const auto atlas = YAML::Load(bytes);
					Sprites[logical] = AtlasSprites(atlas);
					const auto texture = atlas["TexturePath"].as<std::string>();
					const auto textureExt = Extension(fs::u8path(texture));
					Require(!texture.empty() && textureExt != ".watlas" && textureExt != ".wuitheme",
						"Invalid atlas texture: " + logical);
					Add(texture);
				}
				else if (ext == ".wuitheme")
				{
					const auto theme = YAML::Load(bytes);
					Detail::ValidateUiTheme(theme);
					for (const auto& control : theme["Controls"])
						for (const auto& entry : control.second)
						{
							if (!ResourceField(entry.first.as<std::string>())) continue;
							const auto path = entry.second.as<std::string>();
							if (path.empty()) continue;
							if (IsUiTokenRef(path))
							{
								Require(Expected.empty(), "Unresolved UI package dependency: " + path);
								continue;
							}
							Require(Extension(fs::u8path(path)) != ".wuitheme", "Invalid skin: " + path);
							Add(path);
							const auto sprite = control.second["sprite"].as<std::string>("");
							if (!sprite.empty() && (Sprites.count(path) || !Expected.empty()))
								Require(Sprites.count(path) && Sprites.at(path).count(sprite),
									"Missing sprite: " + path + "#" + sprite);
						}
				}
			}
		};

		// Resolve project-local style inheritance without consulting the active
		// editor project. The cook root can be a different project or a test copy.
		void ResolveLocalStyles(UiDocument& page)
		{
			page.Theme.clear();
			std::string diagnostic;
			ResolveGameTheme(page, diagnostic);
			Require(diagnostic.empty(), diagnostic);
		}

		// Only known resource fields are relocated. Labels, bindings, IDs and
		// user strings that happen to contain paths remain unchanged.
		std::string Relocate(const std::string& logical, const std::string& bytes, const Files& names)
		{
			const auto ext = Extension(fs::u8path(logical));
			if (ext == ".wtex")
			{
				// A new project path must not register the source texture's ID.
				// Use the locked destination for reproducible reinstalls.
				std::string why;
				TextureAssetFile asset, check;
				if (!ParseTextureAssetBytes({ bytes.begin(), bytes.end() }, asset, why))
					throw std::runtime_error(logical + ": " + why);
				const auto id = Digest(names.at(logical), false).substr(0, 16);
				Require(ParseAssetId(id, &asset.Settings.Identity), "Invalid texture identity: " + logical);
				std::vector<uint8_t> output;
				if (!SerializeTextureAssetBytes(asset.Settings, asset.Payload, output, why)
					|| !ParseTextureAssetBytes(output, check, why))
					throw std::runtime_error(logical + ": " + why);
				Require(check.Payload == asset.Payload && check.Settings.Identity == asset.Settings.Identity,
					"Texture round trip failed: " + logical);
				return std::string(output.begin(), output.end());
			}
			if (ext != ".wuitheme" && ext != ".watlas") return bytes;
			auto root = YAML::Load(bytes);
			if (ext == ".wuitheme" && names.count(logical))
				root["Id"] = Digest(names.at(logical), false).substr(0, 32);
			auto rewrite = [&](YAML::Node map)
			{
				for (const auto& prop : map)
				{
					const auto key = prop.first.as<std::string>();
					if (!ResourceField(key)) continue;
					const auto found = names.find(prop.second.as<std::string>());
					if (found != names.end()) map[key] = found->second;
				}
			};
			if (ext == ".watlas") rewrite(root);
			else for (const auto& control : root["Controls"]) rewrite(control.second);
			return YAML::Dump(root) + "\n";
		}

		// Only the uniquely created staging directory is eligible for cleanup.
		struct Stage
		{
			fs::path Directory;
			explicit Stage(const fs::path& parent)
			{
				fs::create_directories(parent);
				Directory = parent / (".theme-stage-" + NewUiKey());
				Require(fs::create_directory(Directory), "Could not reserve theme staging directory");
			}
			~Stage()
			{
				if (Directory.empty()) return;
				std::error_code ec;
				for (fs::directory_iterator it(Directory, ec), end; it != end && !ec; it.increment(ec))
					fs::remove(it->path(), ec);
				fs::remove(Directory, ec);
			}
			void Publish(const fs::path& destination)
			{
				fs::rename(Directory, destination);
				Directory.clear();
			}
		};

		bool ValidDigest(const std::string& digest)
		{
			return digest.size() == 64 && digest.find_first_not_of("0123456789abcdef") == std::string::npos;
		}

		bool PackageSource(const std::string& logical)
		{
			return LogicalPath(logical) && Extension(fs::u8path(logical)) == ".wuipackage" &&
				Lower(logical).rfind(packageRoot, 0) != 0;
		}

		std::string InstalledTheme(const UiThemePackagePreview& info)
		{
			return packageRoot + info.Name + "/" + info.Version + "-" + info.Digest.substr(0, 16)
				+ "/" + info.Name + ".wuitheme";
		}

		// Version 1 uses the same logical paths and digest format for source
		// manifests and installed locks. Locks must work without the source mount.
		UiThemePackagePreview ReadPackage(const std::string& bytes, const std::string& logical, Graph& graph, bool locked)
		{
			const auto documents = YAML::LoadAll(bytes);
			const auto invalid = "Invalid UI package " + std::string(locked ? "lock: " : "manifest: ") + logical;
			Require(documents.size() == 1 && documents.front().IsMap(), invalid);
			const auto& spec = documents.front();
			std::set<std::string> keys;
			for (const auto& entry : spec)
				Require(entry.first.IsScalar() && keys.insert(entry.first.Scalar()).second, invalid);
			Require(spec["FormatVersion"].as<int>(0) == 1 && spec["Files"].IsMap() && spec["Files"].size(), invalid);
			for (const auto* key : { "Name", "Version", "Source", "Theme" })
				Require(spec[key].IsScalar(), invalid + " (" + key + ")");
			UiThemePackagePreview info;
			info.Name = spec["Name"].Scalar();
			info.Version = spec["Version"].Scalar();
			info.Source = spec["Source"].Scalar();
			const auto theme = spec["Theme"].Scalar();
			Require(ValidSegment(info.Name) && !info.Version.empty() && info.Version.front() != '.' &&
				info.Version.back() != '.' && info.Version.find("..") == std::string::npos &&
				info.Version.find_first_not_of("0123456789.") == std::string::npos &&
				PackageSource(info.Source) && Extension(fs::u8path(theme)) == ".wuitheme", invalid);
			info.Digest = locked ? spec["Digest"].as<std::string>() : Digest(bytes, true);
			Require(ValidDigest(info.Digest), invalid);
			info.Theme = InstalledTheme(info);
			if (locked)
				Require(theme == logical && logical == info.Theme, invalid);
			else
			{
				Require(info.Source == logical, "UI package Source does not match " + logical);
				info.SourceTheme = theme;
			}

			graph.Locked = locked;
			const auto directory = fs::u8path(info.Theme).parent_path();
			std::set<std::string> outputs;
			for (const auto& entry : spec["Files"])
			{
				Require(entry.first.IsScalar() && entry.second.IsScalar(), invalid);
				const auto path = entry.first.Scalar();
				const auto digest = entry.second.Scalar();
				const auto file = fs::u8path(path);
				Require(LogicalPath(path) && ValidDigest(digest) && graph.Expected.emplace(path, digest).second,
					"Invalid or duplicate UI package file: " + path);
				if (locked)
					Require(file.parent_path() == directory, "Dependency outside theme lock: " + path);
				else
					Require(Lower(path).rfind(packageRoot, 0) != 0 &&
						(info.Source.rfind("engine/", 0) != 0 || path.rfind("engine/", 0) == 0),
						"Invalid UI package dependency root: " + path);
				// Installed groups are flat. Never let different source paths
				// overwrite one another or produce the same cooked texture.
				const auto filename = path == theme ? fs::u8path(info.Theme).filename() : file.filename();
				const auto ext = Extension(filename);
				const auto output = ext == ".watlas" || ext == ".wuitheme" ? filename.u8string()
					: filename.stem().u8string() + ".wtexc";
				Require(outputs.insert(Lower(output)).second, "Conflicting UI package filenames: " + path);
			}
			graph.Add(theme);
			Require(graph.Assets.size() == graph.Expected.size(), "Incomplete UI package dependency list: " + logical);
			for (const auto& item : graph.Assets) info.Files.push_back(item.first);
			return info;
		}

		UiThemePackagePreview Inspect(const std::string& package, const UiDocument* page, Graph& graph)
		{
			auto source = package;
			if (Extension(fs::u8path(source)) != ".wuipackage")
			{
				Require(ValidSegment(package), "Invalid UI package name: " + package);
				source = engineThemes + package + ".wuipackage";
			}
			Require(PackageSource(source), "Invalid UI package path: " + source);
			auto info = ReadPackage(Read(Resource(graph.Root, source)), source, graph, false);
			Within(graph.Root, info.Theme);
			if (page)
			{
				const auto styles = YAML::Load(graph.Assets.at(info.SourceTheme))["Controls"];
				auto local = *page;
				ResolveLocalStyles(local);
				local.ForEachNode([&](const UiNode& node, const std::string&)
				{
					const auto* sprite = node.FindProp("sprite");
					if (!sprite || sprite->Value.empty() || node.FindProp("atlas") || node.FindProp("texture")
						|| node.FindProp("skin")) return;
					const auto style = styles[node.Type];
					const auto field = node.Type == "Image" ? "atlas" : "skin";
					Require(style && style[field], "Theme upgrade would remove " + node.Type + " artwork on " + node.Id);
					const auto atlas = style[field].as<std::string>();
					const auto resolved = ResolveUiToken(*page, "sprite", sprite->Value);
					Require(resolved.Ok && graph.Sprites.count(atlas) && graph.Sprites.at(atlas).count(resolved.Value),
						"Theme upgrade would remove sprite " + sprite->Value + " on " + node.Id);
				});
			}
			return info;
		}

		void VerifyLock(const fs::path& root, const std::string& logical)
		{
			const auto directory = fs::u8path(logical).parent_path();
			const auto lock = Read(Within(root, (directory / "theme.lock.yaml").generic_u8string()));
			Graph assets { root };
			ReadPackage(lock, logical, assets, true);
		}
	}

	bool PreviewUiThemePackage(const std::string& package, const fs::path& root,
		const UiDocument* page, UiThemePackagePreview& preview, std::string& error)
	{
		error.clear();
		preview = {};
		try
		{
			Graph graph { root };
			preview = Inspect(package, page, graph);
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}

	bool VerifyInstalledUiTheme(const std::string& logical, const fs::path& root, std::string& error)
	{
		error.clear();
		try
		{
			VerifyLock(root, logical);
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}

	static bool PublishThemePackage(const std::string& package, const fs::path& root, std::string& logical,
		std::string& error, const UiDocument* page, const std::string& expectedDigest, fs::path* backup)
	{
		error.clear();
		try
		{
			Graph graph { root };
			const auto info = Inspect(package, page, graph);
			Require(expectedDigest.empty() || expectedDigest == info.Digest, "Theme changed since preview. Preview again.");
			const auto directory = fs::u8path(info.Theme).parent_path();
			const auto destination = Within(root, directory.generic_u8string());
			Files names;
			for (const auto& path : info.Files)
				names[path] = path == info.SourceTheme ? info.Theme : (directory / fs::u8path(path).filename()).generic_u8string();
			YAML::Node lock;
			lock["FormatVersion"] = 1;
			lock["Name"] = info.Name;
			lock["Version"] = info.Version;
			lock["Source"] = info.Source;
			lock["Digest"] = info.Digest;
			lock["Theme"] = info.Theme;
			Stage stage(destination.parent_path());
			for (const auto& [path, data] : graph.Assets)
			{
				const auto relocated = Relocate(path, data, names);
				WriteChecked(stage.Directory / fs::u8path(names.at(path)).filename(), relocated);
				lock["Files"][names.at(path)] = AssetDigest(path, relocated);
			}
			const auto encoded = YAML::Dump(lock) + "\n";
			WriteChecked(stage.Directory / "theme.lock.yaml", encoded);
			const auto lockLogical = (directory / "theme.lock.yaml").generic_u8string();
			const auto verifyPublished = [&] {
				const auto lockPath = Within(root, lockLogical);
				Require(Digest(Read(lockPath), true) == Digest(encoded, true), "Conflicting theme lock: " + lockPath.u8string());
				VerifyLock(root, info.Theme);
			};
			const bool exists = fs::exists(destination);
			if (backup || !exists)
			{
				Graph staged { root };
				staged.Staging = stage.Directory;
				ReadPackage(Read(stage.Directory / "theme.lock.yaml"), info.Theme, staged, true);
				if (backup)
				{
					// Only a freshly inspected package fixes the destination. Never
					// use a directory or backup path supplied by a damaged lock.
					Require(expectedDigest == info.Digest && exists && fs::is_directory(destination) &&
						!fs::is_symlink(fs::symlink_status(destination)), "Cannot repair theme directory: " + destination.u8string());
					const auto lockPath = Within(root, lockLogical);
					if (fs::exists(lockPath))
					{
						Require(fs::is_regular_file(lockPath), "Invalid theme lock: " + lockPath.u8string());
						const auto prior = YAML::Load(Read(lockPath));
						Require(prior.IsMap() && prior["Name"].as<std::string>("") == info.Name &&
							prior["Version"].as<std::string>("") == info.Version &&
							prior["Source"].as<std::string>("") == info.Source &&
							prior["Digest"].as<std::string>("") == info.Digest &&
							prior["Theme"].as<std::string>("") == info.Theme,
							"Conflicting theme lock: " + lockPath.u8string());
					}
					std::string reason;
					Require(!VerifyInstalledUiTheme(info.Theme, root, reason),
						"Theme installation is already valid: " + info.Theme);
					const auto old = destination.parent_path() /
						(".theme-backup-" + destination.filename().u8string() + "-" + NewUiKey());
					Require(!fs::exists(old) && Within(root, directory.generic_u8string()) == destination,
						"Cannot reserve theme backup: " + old.u8string());
					fs::rename(destination, old);
					*backup = old;
				}
				try
				{
					stage.Publish(destination);
					verifyPublished();
				}
				catch (const std::exception& failure)
				{
					if (!backup) throw;
					// Preserve both trees if an external writer blocks rollback.
					std::error_code ec;
					if (stage.Directory.empty())
						fs::rename(destination, destination.parent_path() / (".theme-failed-" + NewUiKey()), ec);
					if (!ec && !fs::exists(destination, ec) && !ec)
					{
						fs::rename(*backup, destination, ec);
						if (!ec) backup->clear();
					}
					if (!backup->empty())
						throw std::runtime_error(std::string(failure.what()) + " Original directory: " + backup->u8string());
					throw;
				}
			}
			else verifyPublished();
			logical = info.Theme;
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}

	bool InstallUiThemePackage(const std::string& package, const fs::path& root, std::string& logical,
		std::string& error, const UiDocument* page, const std::string& expectedDigest)
	{
		return PublishThemePackage(package, root, logical, error, page, expectedDigest, nullptr);
	}

	bool RepairUiThemePackage(const std::string& package, const fs::path& root,
		const std::string& expectedDigest, fs::path& backup, std::string& error)
	{
		backup.clear();
		if (!ValidDigest(expectedDigest))
		{
			error = "Validate the theme package before repair.";
			return false;
		}
		std::string installed;
		return PublishThemePackage(package, root, installed, error, nullptr, expectedDigest, &backup);
	}

	bool CopyUiThemeAsset(const std::string& source, const fs::path& root, const fs::path& target, std::string& error)
	{
		error.clear();
		try
		{
			const auto relative = fs::absolute(target).lexically_normal().lexically_relative(fs::absolute(root).lexically_normal());
			Require(Inside(relative) && Extension(relative) == ".wuitheme", "Choose a project .wuitheme path");
			const auto logical = relative.generic_u8string();
			Require(Lower(logical).rfind("engine/", 0) != 0 && Lower(logical).rfind(packageRoot, 0) != 0,
				"Choose a writable project theme outside installed packages: " + logical);
			const auto destination = Within(root, logical);
			Require(!fs::exists(destination) && !fs::is_symlink(fs::symlink_status(target)),
				"Theme already exists: " + logical);
			const auto original = ThemePath(source);
			Graph graph { root };
			if (original.rfind(packageRoot, 0) == 0) VerifyLock(root, original);
			if (!original.empty()) graph.Add(original);
			const auto id = NewUiKey();
			const auto folder = relative.parent_path() / ("theme-assets-" + id);
			const auto assets = Within(root, folder.generic_u8string());
			Stage stage(destination.parent_path());
			Files names;
			for (const auto& [path, bytes] : graph.Assets)
			{
				if (path == original) continue;
				const auto filename = std::to_string(names.size()) + "-" + fs::u8path(path).filename().u8string();
				names[path] = (folder / fs::u8path(filename)).generic_u8string();
			}
			for (const auto& [path, renamed] : names)
				WriteChecked(stage.Directory / fs::u8path(renamed).filename(), Relocate(path, graph.Assets.at(path), names));
			auto theme = YAML::Load(original.empty()
				? NeutralUiThemeYaml(IsNeutralUiTheme(source) ? source : "ui/soft")
				: Relocate(original, graph.Assets.at(original), names));
			Detail::ValidateUiTheme(theme);
			theme["Id"] = id;
			theme["Name"] = target.stem().u8string();
			theme["EditorPreset"] = Detail::CaptureThemePreset(theme);
			const auto encoded = YAML::Dump(theme) + "\n";
			Stage draft(destination.parent_path());
			const auto temporary = draft.Directory / "copy.wuitheme";
			WriteChecked(temporary, encoded);
			bool published = false, moved = false;
			try
			{
				if (!names.empty())
				{
					stage.Publish(assets);
					moved = true;
				}
				// Publish the root last, without overwriting a concurrent creator.
				fs::create_hard_link(temporary, destination);
				published = true;
				Graph reloaded { root };
				reloaded.Add(logical);
				Require(reloaded.Assets.at(logical) == encoded && reloaded.Assets.size() == names.size() + 1,
					"Independent theme round trip failed: " + logical);
				for (const auto& [path, renamed] : names)
					Require(reloaded.Assets.at(renamed) == Relocate(path, graph.Assets.at(path), names),
						"Independent dependency mismatch: " + renamed);
			}
			catch (...)
			{
				std::error_code ec;
				if (published && fs::equivalent(temporary, destination, ec)) fs::remove(destination, ec);
				if (moved && !fs::exists(destination, ec))
				{
					for (const auto& item : names)
						fs::remove(assets / fs::u8path(item.second).filename(), ec);
					fs::remove(assets, ec);
				}
				throw;
			}
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}

	bool IsManagedUiThemeAsset(const std::string& logical)
	{
		const auto path = fs::u8path(logical);
		const auto ext = Extension(path);
		if (logical.rfind(engineThemes, 0) == 0 || logical.rfind(packageRoot, 0) == 0
			|| logical == "ui/theme.keep.yaml" || ext == ".wuitheme" || ext == ".wuipackage")
			return true;
		for (const auto& component : path.parent_path())
		{
			const auto name = component.u8string();
			if (name.rfind("theme-assets-", 0) == 0 && name.size() == 13 + 32) return true;
		}
		return false;
	}

	bool CollectUiThemeDependencies(const fs::path& root, const fs::path& cooked,
		const std::set<std::string>& current, std::set<std::string>& included, std::string& error)
	{
		error.clear();
		try
		{
			std::map<std::string, UiDocument> pages;
			for (const auto& logical : current)
			{
				const auto relative = fs::u8path(logical);
				if (ResolveUiEntry(logical, {}).Mode != UiEntryMode::Document) continue;
				auto& doc = pages[logical];
				std::string why;
				const auto bytes = Read(Within(cooked, logical));
				const bool sourceModule = IsUiLayoutModule(relative) && bytes.rfind("# WLD-UI-COOKED-1\n", 0) != 0;
				if (!(sourceModule ? UiLuauDocument::Parse(bytes, doc, &why) : UiDocumentIO::Parse(bytes, doc, &why)))
					throw std::runtime_error("Invalid cooked UI page " + logical + ": " + why);
			}
			return CollectUiThemeResources(root, pages, {}, included, error);
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}

	bool CollectUiThemeResources(const fs::path& root, const std::map<std::string, UiDocument>& pages,
		const std::set<std::string>& images, std::set<std::string>& included, std::string& error)
	{
		error.clear();
		try
		{
			Graph graph { root };
			for (const auto& image : images) graph.Add(image);
			std::set<std::string> result;
			const auto addTheme = [&](const std::string& name)
			{
				const auto path = ThemePath(name);
				if (path.empty()) return;
				Require(Extension(fs::u8path(path)) == ".wuitheme", "Invalid UI theme reference: " + path);
				graph.Add(path);
			};
			for (const auto& [logical, source] : pages)
			{
				auto doc = source;
				addTheme(doc.Theme);
				const auto themePath = ThemePath(doc.Theme);
				const auto styles = themePath.empty() ? YAML::Node(YAML::NodeType::Map)
					: YAML::Load(graph.Assets.at(themePath))["Controls"];
				ResolveLocalStyles(doc);
				doc.ForEachNode([&](const UiNode& node, const std::string&)
				{
					const auto style = styles[node.Type];
					const auto valueOf = [&](const char* key)
					{
						const auto* local = node.FindProp(key);
						const auto value = local ? local->Value : style && style[key]
							? style[key].as<std::string>() : std::string();
						const auto resolved = ResolveUiToken(doc, key, value);
						Require(resolved.Ok, "Invalid UI resource token on " + logical + "#" + node.Id + ": " + value);
						return resolved.Value;
					};
					const bool image = node.Type == "Image";
					if (image && !node.FindProp("texture") && !node.FindProp("sprite") && !node.FindProp("atlas")) return;
					auto path = valueOf(image ? "texture" : "skin");
					if (image && path.empty()) path = valueOf("atlas");
					if (path.empty()) return;
					graph.Add(path);
					const auto sprite = valueOf("sprite");
					if (!sprite.empty())
						Require(graph.Sprites.count(path) && graph.Sprites.at(path).count(sprite),
							"Missing sprite on " + logical + "#" + node.Id + ": " + path + "#" + sprite);
				});
			}
			// Dynamic theme selection has no static page edge. Projects may
			// explicitly retain themes or individual atlas/texture resources.
			const auto keep = Within(root, "ui/theme.keep.yaml");
			if (fs::is_regular_file(keep))
			{
				const auto spec = YAML::Load(Read(keep));
				Require(spec["FormatVersion"].as<int>(0) == 1 && spec["Keep"].IsSequence(),
					"Invalid ui/theme.keep.yaml");
				for (const auto& entry : spec["Keep"])
				{
					const auto path = entry.as<std::string>();
					const auto ext = Extension(fs::u8path(path));
					if (ext.empty() || ext == ".wuitheme") addTheme(path);
					else graph.Add(path);
				}
			}
			// A page may reference an installed atlas directly while using another
			// theme. Validate that lock too, and retain the complete locked group.
			std::map<std::string, std::set<std::string>> locks;
			for (const auto& [path, data] : graph.Assets)
				if (path.rfind(packageRoot, 0) == 0)
					locks[(fs::u8path(path).parent_path() / "theme.lock.yaml").generic_u8string()].insert(path);
			for (const auto& [lockPath, paths] : locks)
			{
				const auto lock = YAML::Load(Read(Within(root, lockPath)));
				const auto theme = lock["Theme"].as<std::string>();
				Require(fs::u8path(theme).parent_path() == fs::u8path(lockPath).parent_path(),
					"Misplaced theme lock: " + lockPath);
				VerifyLock(root, theme);
				for (const auto& path : paths)
					Require(lock["Files"][path].IsScalar(), "Unlisted theme asset: " + path);
				graph.Add(theme);
				result.insert(lockPath);
			}
			for (const auto& [path, data] : graph.Assets)
			{
				result.insert(path);
				const auto file = fs::u8path(path);
				const auto ext = Extension(file);
				if (ext != ".watlas" && ext != ".wuitheme")
				{
					auto baked = file;
					baked.replace_extension(".wtexc");
					result.insert(baked.generic_u8string());
				}
			}
			included.swap(result);
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}
}
