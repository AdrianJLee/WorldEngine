#include "wldpch.h"
#include "World/UI/UiDependencies.h"

#include "World/Asset/MaterialDependencies.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Renderer/Texture/TextureCompiler.h"
#include "World/UI/UiBehavior.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiEffectStack.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiThemePackages.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cctype>
#include <deque>
#include <fstream>
#include <stdexcept>

namespace World::UI
{
	namespace
	{
		namespace fs = std::filesystem;
		using Names = std::set<std::string>;
		constexpr auto Header = "# WLD-UI-COOKED-1\n";
		constexpr auto KeepFile = "ui/theme.keep.yaml";

		void Require(bool ok, const std::string& message)
		{
			if (!ok) throw std::runtime_error(message);
		}

		std::string Lower(std::string name)
		{
			for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return name;
		}

		bool Layout(const fs::path& file)
		{
			return ResolveUiEntry(file.generic_u8string(), {}).Mode == UiEntryMode::Document;
		}

		fs::path Within(const fs::path& root, const std::string& path)
		{
			const auto relative = fs::u8path(path);
			Require(!path.empty() && !relative.has_root_path() && *relative.begin() != ".." &&
				relative.lexically_normal().generic_u8string() == path && path.find_first_of(":\\\r\n\t") == std::string::npos &&
				path.find('\0') == std::string::npos, "Invalid UI asset path: " + path);
			const auto base = fs::weakly_canonical(root);
			const auto file = fs::weakly_canonical(base / relative);
			Require(file == base / relative, "Redirected UI dependency: " + path);
			return file;
		}

		std::string Read(const fs::path& file)
		{
			std::ifstream input(file, std::ios::binary);
			Require(bool(input), "Missing UI input: " + file.u8string());
			std::string text(std::istreambuf_iterator<char>(input), {});
			Require(!input.bad(), "Cannot read UI input: " + file.u8string());
			return text;
		}

		UiDocument Source(const fs::path& root, const std::string& logical)
		{
			UiDocument page;
			std::string error;
			const auto file = Within(root, logical);
			const auto bytes = Read(file);
			const bool valid = IsUiLayoutModule(file) ? UiLuauDocument::Parse(bytes, page, &error)
				: UiDocumentIO::Parse(bytes, page, &error);
			if (!valid) throw std::runtime_error(logical + ": " + error);
			return page;
		}

		void ReplaceProperties(YAML::Node sequence, const std::vector<UiNode>& nodes)
		{
			Require(sequence.IsSequence() && sequence.size() == nodes.size(), "UI node count changed during publication");
			for (size_t i = 0; i < nodes.size(); ++i)
			{
				const auto& node = nodes[i];
				auto entry = sequence[i];
				if (node.FindProp("uiFx.version"))
				{
					YAML::Node props(YAML::NodeType::Map);
					for (const auto& field : node.Props) props.force_insert(field.Name, field.Value);
					entry["Props"] = props;
				}
				if (!node.Children.empty()) ReplaceProperties(entry["Children"], node.Children);
			}
		}

		bool Presentation(const std::string& path)
		{
			const auto file = fs::u8path(path);
			return Layout(file) || IsManagedUiThemeAsset(path) || path.rfind("scripts/ui/", 0) == 0 ||
				path.rfind("textures/ui/", 0) == 0 || path.rfind("ui/", 0) == 0;
		}
	}

	// A presentation-only image may live next to gameplay textures. Track
	// both users of an atlas and propagate ownership to its texture. Leave
	// unclassified assets to the existing role filter, never infer ownership
	// from a basename or from a media extension alone.
	void ClassifyUiMedia(const fs::path& source, const Names& inventory, UiDeployment& deployment)
	{
		std::map<std::string, std::vector<std::string>> media;
		Names visual, gameplay;
		std::map<std::string, Names> atlas;
		for (const auto& logical : inventory)
		{
			const auto ext = Lower(fs::u8path(logical).extension().u8string());
			if (ext != ".wtex" && ext != ".watlas" && ext != ".ttf" && ext != ".otf" &&
				!TextureCompiler::IsTextureSourceExtension(ext)) continue;
			media[ext].push_back(logical);
			if (Presentation(logical)) visual.insert(logical);
		}
		if (media.empty()) return;
		for (const auto& logical : inventory)
		{
			const auto path = fs::u8path(logical);
			const auto ext = Lower(path.extension().u8string());
			if (MaterialDependencies::Supports(path))
			{
				std::vector<std::string> dependencies;
				std::string error;
				if (!ReadMaterialDependencies(Within(source, logical), dependencies, error))
					throw std::runtime_error(logical + ": " + error);
				gameplay.insert(dependencies.begin(), dependencies.end());
				// Non-material components in entity documents (sprites, atlases,
				// fonts, etc.) are still handled by the presentation classifier.
				if (ext == ".wmodel" || ext == ".wmat" || ext == ".slang") continue;
			}
			// Native authoring formats and scripts use content-relative logical
			// names. Do not scan texture, audio, mesh or executable payloads.
			static const Names textTypes { ".wlevel", ".entity", ".wprefab", ".wterrain",
				".wvfx", ".wvfxmod", ".wseq", ".wtilemap", ".wruletile", ".wfoliage", ".wpcggraph",
				".wui", ".wuitheme", ".watlas", ".lua", ".luau", ".json", ".yaml", ".gltf" };
			if (!textTypes.count(ext)) continue;
			auto text = Read(Within(source, logical));
			std::replace(text.begin(), text.end(), '\\', '/');
			auto& found = ext == ".watlas" ? atlas[logical] : Presentation(logical) ? visual : gameplay;
			for (const auto& [suffix, paths] : media)
			{
				if (text.find(suffix) == std::string::npos) continue;
				for (const auto& candidate : paths)
					if (text.find(candidate) != std::string::npos) found.insert(candidate);
			}
		}
		for (const auto& [path, references] : atlas)
		{
			if (visual.count(path)) visual.insert(references.begin(), references.end());
			if (!visual.count(path) || gameplay.count(path)) gameplay.insert(references.begin(), references.end());
		}
		for (const auto& path : visual)
		{
			// The network publisher copies Shared directly from the source
			// inventory. Baked equivalents belong to the editor publication pass.
			if (gameplay.count(path)) deployment.Shared.insert(path);
			else if (!deployment.Resources.count(path))
			{
				deployment.Excluded.insert(path);
				auto baked = fs::u8path(path);
				if (baked.extension() == ".wtex" || TextureCompiler::IsTextureSourceExtension(Lower(baked.extension().u8string())))
				{
					deployment.Excluded.insert(baked.replace_extension(".wtexc").generic_u8string());
					deployment.Excluded.insert(path + ".wtexc");
				}
			}
		}
		for (const auto& shared : deployment.Shared) deployment.Excluded.erase(shared);
	}

	bool CollectUiDependencies(const fs::path& root, const Names& available, const std::string& projectEntry,
		UiDeployment& result, std::string& error)
	{
		error.clear();
		try
		{
			UiDeployment next;
			std::map<std::string, UiDocument> expanded, originals;
			std::deque<std::string> pending;
			Names images;
			const auto availablePath = [&](const std::string& name, const std::string& owner)
			{
				Require(available.count(name) && fs::is_regular_file(Within(root, name)),
					owner + ": missing or role-excluded UI dependency: " + name);
			};
			const auto add = [&](const std::string& name, const std::string& owner)
			{
				const auto entry = ResolveUiEntry(name, {});
				Require(entry.Mode == UiEntryMode::Document, owner + ": invalid layout reference " + name);
				availablePath(entry.Target, owner);
				if (next.Layouts.insert(entry.Target).second) pending.push_back(entry.Target);
			};
			const auto module = [&](const std::string& name, const std::string& owner)
			{
				Require(IsUiBehaviorPath(name), owner + ": invalid UI script: " + name);
				availablePath(name, owner);
				next.Modules.insert(name);
			};
			bool dynamic = projectEntry == "script", hasLevels = false;
			if (!projectEntry.empty() && !dynamic) add(projectEntry, "project.we.yaml#ui_entry");
			for (const auto& logical : available)
			{
				const auto file = fs::u8path(logical);
				if (file.extension() != ".wlevel" || *file.begin() != "scenes") continue;
				Level::LevelPackage level;
				std::string why;
				if (!level.LoadEntry(Within(root, logical), &why)) throw std::runtime_error(logical + ": " + why);
				const auto& entry = level.GetWorld().UiEntry;
				hasLevels = true;
				if (entry == "script" || (entry.empty() && projectEntry.empty())) dynamic = true;
				else if (!entry.empty()) add(entry, logical + "#World.ui_entry");
			}
			// Legacy startup and script-owned navigation may open an arbitrary
			// project page. Explicit document entries can use the project keep list.
			dynamic |= !hasLevels && projectEntry.empty();
			if (dynamic)
				for (const auto& logical : available)
				{
					if (Layout(fs::u8path(logical))) add(logical, "legacy UI");
					else if (IsUiBehaviorPath(logical)) module(logical, "legacy UI");
				}
			const auto keep = Within(root, KeepFile);
			if (fs::is_regular_file(keep))
			{
				const auto spec = YAML::Load(Read(keep));
				if (const auto paths = spec["Dynamic"])
				{
					Require(paths.IsSequence(), "Expected a Dynamic list in ui/theme.keep.yaml");
					for (const auto& item : paths)
					{
						const auto path = item.as<std::string>();
						if (Layout(fs::u8path(path))) add(path, KeepFile);
						else module(path, KeepFile);
					}
				}
			}
			const auto document = [&](const std::string& name) -> const UiDocument&
			{
				auto [it, created] = originals.try_emplace(name);
				if (created) it->second = Source(root, name);
				return it->second;
			};
			while (!pending.empty())
			{
				const auto logical = pending.front();
				pending.pop_front();
				auto& page = expanded[logical];
				page = document(logical);
				const auto load = [&](const std::string& name, UiDocument& definition, std::string*)
				{
					add(name, logical + "#componentSource");
					definition = document(name);
					return true;
				};
				std::string why;
				if (!ExpandUiComponents(page, &why, load)) throw std::runtime_error(logical + ": " + why);
				page.ForEachNode([&](const UiNode& node, const std::string& path)
				{
					const auto owner = logical + "#" + path;
					if (const auto* script = node.FindProp("uiScript"); script && !script->Value.empty())
						module(script->Value, owner);
					for (const auto& action : node.On)
					{
						if (action.Command.rfind("ui.open:", 0) == 0) add(action.Command.substr(8), owner);
						if (action.Command.rfind(kUiStepsPrefix, 0) != 0) continue;
						UiBehaviorSteps steps;
						if (!DecodeUiSteps(action.Command, steps, why)) throw std::runtime_error(owner + ": " + why);
						for (const auto& step : steps)
							if (step.size() == 2 && step.front() == "open") add(step[1], owner);
					}
					UiEffectStack effects;
					if (!ReadUiEffects(node, effects, &why)) throw std::runtime_error(owner + ": " + why);
					for (const auto& effect : effects)
						if (effect.Kind == UiEffectKind::Texture && !effect.Texture.empty())
						{
							if (effect.Texture.rfind("engine/", 0) != 0) availablePath(effect.Texture, owner);
							images.insert(effect.Texture);
						}
				});
				// Use the isolated UI VM, never the running project's game VM or VFS.
				UiBehavior behavior;
				if (!behavior.Prepare(page, root, [&](const fs::path& relative, std::string& text, std::string&)
				{
					const auto name = relative.generic_u8string();
					module(name, logical);
					text = Read(Within(root, name));
					return true;
				}, why)) throw std::runtime_error(logical + ": " + why);
			}
			if (!CollectUiThemeResources(root, expanded, images, next.Resources, error)) return false;
			for (const auto& name : next.Resources)
				if (name.rfind("engine/", 0) != 0 && fs::u8path(name).extension() != ".wtexc")
					availablePath(name, "UI theme or artwork");
			for (const auto& name : available)
				if ((Layout(fs::u8path(name)) && !next.Layouts.count(name)) ||
					(IsUiBehaviorPath(name) && !next.Modules.count(name))) next.Excluded.insert(name);
			if (!dynamic) ClassifyUiMedia(root, available, next);
			result = std::move(next);
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}

	bool StageUiLayouts(const fs::path& source, const fs::path& cooked, const fs::path& archive,
		UiDeployment& deployment, bool stripTextures, std::string& error)
	{
		error.clear();
		try
		{
			const bool network = fs::equivalent(source, cooked);
			Names programs;
			for (const auto& logical : deployment.Layouts)
			{
				const auto file = Within(cooked, logical);
				const bool module = IsUiLayoutModule(file);
				auto text = Read(file);
				std::string why;
				if (network && module)
				{
					std::string compiled;
					if (!CompileUiLayout(text, compiled, why)) throw std::runtime_error(logical + ": " + why);
					text = std::move(compiled);
				}
				Require(!module || text.rfind(Header, 0) == 0, "Uncompiled UI layout: " + logical);
				UiDocument page;
				if (!UiDocumentIO::Parse(text, page, &why)) throw std::runtime_error(logical + ": " + why);
				Require(UiDocumentsEquivalent(page, Source(source, logical)), "Stale layout in cook cache: " + logical);
				if (!CookUiEffects(page, archive, &why)) throw std::runtime_error(logical + ": " + why);
				bool custom = false;
				page.ForEachNode([&](const UiNode& node, const std::string&)
				{
					UiEffectStack effects;
					if (!ReadUiEffects(node, effects, &why)) throw std::runtime_error(logical + ": " + why);
					for (const auto& effect : effects)
					{
						if (effect.Kind != UiEffectKind::Custom) continue;
						custom = true;
						for (const bool vk : {false, true})
							for (const auto stage : {"VSMain", "PSMain"})
								programs.insert(ShaderCompiler::ArtifactLogicalPath("ui_fx_" + effect.Artifact + ".slang", stage, vk));
					}
				});
				if (custom)
				{
					auto yaml = YAML::Load(text);
					ReplaceProperties(yaml["Nodes"], page.Nodes);
					text = std::string(module ? Header : "") + YAML::Dump(yaml) + "\n";
				}
				const auto target = Within(archive, logical);
				Require(!fs::exists(target), "UI layout collides with a staged asset: " + logical);
				fs::create_directories(target.parent_path());
				std::ofstream stream(target, std::ios::binary | std::ios::trunc);
				stream << text;
				stream.close();
				UiDocument check;
				Require(stream && UiDocumentIO::Parse(Read(target), check, &why) && UiDocumentsEquivalent(page, check),
					"UI layout differs after publication: " + logical);
			}
			if (!network)
				for (const auto& path : deployment.Resources)
				{
					const auto ext = fs::u8path(path).extension();
					if (TextureCompiler::IsTextureSourceExtension(ext.u8string()) || (stripTextures && ext == ".wtex")) continue;
					Require(fs::is_regular_file(Within(cooked, path)), "Missing cooked UI dependency: " + path);
				}
			deployment.Programs = std::move(programs);
			return true;
		}
		catch (const std::exception& e) { error = e.what(); return false; }
	}
}
