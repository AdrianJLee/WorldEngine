#pragma once

#include "World/Asset/AssetThumbnailCache.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

namespace World
{
	enum class EditorAssetKind
	{
		Unknown,
		Scene,
		Material,
		Shader,
		Model,
		ModelSource,
		Prefab,
		TextureSource,
		TextureAsset,
		Script,
		CppHeader,      // .h / .hpp / .inl
		CppSource,      // .c / .cc / .cpp / .cxx
		UiDocument,     // .wui or .ui.luau
		SpriteAtlas,
		SpriteAnimation,
		Tilemap,
		RuleTile,
		Curve,
		PhysicsMaterial,
		VFX,
		BehaviorTree,
		Blackboard,
		EQSQuery,
		AnimGraph,
		Skeleton,
		AnimationClip,
		Folder,
		Sequence,
		MotionMatching,
		PoseSpaceDeformer,
		Audio,
		PCG,
		Cloth,
		UiTheme,
		UiPackage,
		AudioShader,
		SoundSynth,
		VfxModule,
		Foliage,
		Terrain,
		NavMesh,
		Input,
		Network,
		Font,
		Texture = TextureSource,
	};

	struct EditorAssetType
	{
		EditorAssetKind Kind = EditorAssetKind::Unknown;
		const char* Name = "File";
		const char* LocalizationKey = nullptr;
	};

	inline std::string LowerExtension(const std::filesystem::path& path)
	{
		std::string extension = path.extension().generic_u8string();
		std::transform(extension.begin(), extension.end(), extension.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (extension == ".luau")
		{
			const auto stem = path.stem().generic_u8string();
			const auto n = stem.size();
			if (n >= 3 && stem[n-3] == '.' && (stem[n-2] == 'U' || stem[n-2] == 'u')
				&& (stem[n-1] == 'I' || stem[n-1] == 'i'))
				return ".ui.luau";
		}
		return extension;
	}

	inline int LuaScriptFlavor(const std::filesystem::path& path)
	{
		auto iterator = path.end();
		if (iterator == path.begin())
			return 0;
		--iterator;
		if (iterator == path.begin())
			return 0;
		--iterator;
		const std::string parent = iterator->generic_u8string();
		if (iterator == path.begin())
			return 0;
		--iterator;
		if (iterator->generic_u8string() != "scripts")
			return 0;
		if (parent == "systems")
			return 1;
		if (parent == "lib")
			return 2;
		return 0;
	}

	// Authoring types are independent of thumbnail rendering. The browser, search
	// index and reference fields use these same suffixes and schema aliases.
	struct EditorAssetDefinition
	{
		EditorAssetType Type;
		const char* Extensions;
		const char* Aliases; // ASCII folded, ignoring spaces, underscores and hyphens.
	};

	inline constexpr EditorAssetDefinition EditorAssetDefinitions[] = {
		{ { EditorAssetKind::Scene, "Level", "asset.file.scene" }, ".wlevel", "scene|level" },
		{ { EditorAssetKind::Material, "Material", "asset.file.material" }, ".wmat", "material" },
		{ { EditorAssetKind::Shader, "Material Shader", "asset.file.shader" }, ".slang", "shader|materialshader" },
		{ { EditorAssetKind::Model, "Model", "asset.file.model" }, ".wmodel", "model|mesh|staticmesh|wmodel" },
		{ { EditorAssetKind::ModelSource, "3D Model Source", "asset.file.model_source" }, ".gltf|.glb|.fbx|.obj", "modelsource|gltf|glb|fbx|obj" },
		{ { EditorAssetKind::Prefab, "Prefab", "asset.file.prefab" }, ".wprefab", "prefab" },
		{ { EditorAssetKind::SpriteAtlas, "Sprite Atlas", "asset.file.sprite_atlas" }, ".watlas", "spriteatlas|textureatlas|atlas" },
		{ { EditorAssetKind::SpriteAnimation, "Sprite Animation", "asset.file.sprite_animation" }, ".wanim", "spriteanimation|animation2d" },
		{ { EditorAssetKind::Tilemap, "Tilemap", "asset.file.tilemap" }, ".wtilemap", "tilemap" },
		{ { EditorAssetKind::RuleTile, "Rule Tile", "asset.file.rule_tile" }, ".wruletile", "ruletile|rule|autotile" },
		{ { EditorAssetKind::Curve, "Curve", "asset.file.curve" }, ".wcurve", "curve|beziercurve" },
		{ { EditorAssetKind::PhysicsMaterial, "Physics Material", "asset.file.physics_material" }, ".wphysmat", "physicsmaterial|physmat|physicalmaterial" },
		{ { EditorAssetKind::Sequence, "Level Sequence", "asset.file.sequence" }, ".wseq", "sequence|levelsequence|wsequence" },
		{ { EditorAssetKind::MotionMatching, "Motion Matching DB", "asset.file.motion_matching" }, ".wmm", "motionmatching|motionmatchingdb|wmm" },
		{ { EditorAssetKind::Cloth, "Cloth", "asset.file.cloth" }, ".wcloth", "cloth|wcloth" },
		{ { EditorAssetKind::PoseSpaceDeformer, "PoseSpaceDeformer", "asset.file.pose_space_deformer" }, ".wpsd", "posespacedeformer|psd|wpsd" },
		{ { EditorAssetKind::AnimGraph, "Animation Graph", "asset.file.animgraph" }, ".wanimgraph", "animgraph|animationgraph" },
		{ { EditorAssetKind::Skeleton, "Skeleton", "asset.file.skeleton" }, ".wskeleton", "skeleton|wskeleton" },
		{ { EditorAssetKind::AnimationClip, "Animation Clip", "asset.file.animation_clip" }, ".wclip", "animationclip|wanimationclip|clip|animation" },
		{ { EditorAssetKind::UiDocument, "UI Document", "asset.file.ui" }, ".wui|.ui.luau", "uidocument|uilayout|ui" },
		{ { EditorAssetKind::UiTheme, "UI Theme", "asset.file.ui_theme" }, ".wuitheme", "uitheme|theme|wuitheme" },
		{ { EditorAssetKind::UiPackage, "UI Package", "asset.file.ui_package" }, ".wuipackage", "uipackage|uithemepackage|wuipackage" },
		{ { EditorAssetKind::VFX, "VFX Effect", "asset.file.vfx" }, ".wvfx|.wparticle", "vfx|particle|visualeffect|effect" },
		{ { EditorAssetKind::VfxModule, "VFX Module", "asset.file.vfx_module" }, ".wvfxmod", "vfxmodule|vfxmod" },
		{ { EditorAssetKind::BehaviorTree, "BehaviorTree", "asset.kind.behaviortree" }, ".wbt|.wbehaviortree", "behaviortree|bt|behaviortreeasset" },
		{ { EditorAssetKind::Blackboard, "Blackboard", "asset.kind.blackboard" }, ".wbb|.wblackboard", "blackboard|bb|blackboardasset" },
		{ { EditorAssetKind::EQSQuery, "EQS Query", "asset.kind.eqsquery" }, ".weqs|.weqsquery", "eqsquery|eqs|envquery|eqsasset" },
		{ { EditorAssetKind::PCG, "PCG Graph", "asset.file.pcg" }, ".wpcg|.wpcggraph", "pcg|pcgrule|pcggraph" },
		{ { EditorAssetKind::Audio, "Audio", "asset.file.audio" }, ".wsound|.waudio|.wav|.mp3|.ogg|.flac", "audio|sound|soundevent" },
		{ { EditorAssetKind::AudioShader, "Audio Shader", "asset.file.audio_shader" }, ".washader", "audioshader" },
		{ { EditorAssetKind::SoundSynth, "Sound Synth Patch", "asset.file.sound_synth" }, ".wsynth", "soundsynth|synth|soundsynthpatch" },
		{ { EditorAssetKind::TextureAsset, "Texture", "asset.file.texture" }, ".wtex", "texture|texture2d|textureasset" },
		{ { EditorAssetKind::TextureSource, "Texture Source", "asset.file.texture_source" }, ".png|.jpg|.jpeg|.tga|.bmp", "texturesource" },
		{ { EditorAssetKind::Script, "Lua Script", "asset.file.lua_script" }, ".lua|.luau", "script|luascript" },
		{ { EditorAssetKind::Terrain, "Terrain", "asset.file.terrain" }, ".wterrain", "terrain" },
		{ { EditorAssetKind::Foliage, "Foliage", "asset.file.foliage" }, ".wfoliage", "foliage" },
		{ { EditorAssetKind::NavMesh, "Navigation Mesh", "asset.file.navigation_mesh" }, ".wnavmesh", "navmesh|navigationmesh" },
		{ { EditorAssetKind::Input, "Input Map", "asset.file.input_map" }, ".weinput", "input|inputmap" },
		{ { EditorAssetKind::Network, "Network Schema", "asset.file.network" }, ".wnet|.wprotocol", "network|protocol" },
		{ { EditorAssetKind::Font, "Font", "asset.file.font" }, ".ttf|.otf", "font" },
		{ { EditorAssetKind::CppHeader, "C++ Header", "asset.file.cpp_header" }, ".h|.hpp|.inl", "cppheader" },
		{ { EditorAssetKind::CppSource, "C++ Source", "asset.file.cpp_source" }, ".c|.cc|.cpp|.cxx", "cppsource" },
	};

	inline bool AssetTokenInList(std::string_view tokens, std::string_view key)
	{
		while (!tokens.empty())
		{
			const auto end = tokens.find('|');
			if (tokens.substr(0, end) == key) return true;
			if (end == std::string_view::npos) break;
			tokens.remove_prefix(end + 1);
		}
		return false;
	}

	inline std::string AssetTypeNameKey(std::string_view name)
	{
		std::string key;
		for (char c : name)
			if (c != ' ' && c != '_' && c != '-')
				key.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c);
		return key;
	}

	inline const EditorAssetDefinition* AssetDefinitionForName(std::string_view name)
	{
		const auto key = AssetTypeNameKey(name);
		for (const auto& definition : EditorAssetDefinitions)
			if (AssetTokenInList(definition.Aliases, key))
				return &definition;
		return nullptr;
	}

	inline EditorAssetType DescribeAssetType(const std::filesystem::path& path, bool isDirectory)
	{
		if (isDirectory)
			return { EditorAssetKind::Folder, "Folder" };
		const std::string extension = LowerExtension(path);
		static const auto byExtension = [] {
			std::unordered_map<std::string_view, EditorAssetType> result;
			for (const auto& definition : EditorAssetDefinitions)
			{
				std::string_view tokens = definition.Extensions;
				while (!tokens.empty())
				{
					const auto end = tokens.find('|');
					result.emplace(tokens.substr(0, end), definition.Type);
					if (end == std::string_view::npos) break;
					tokens.remove_prefix(end + 1);
				}
			}
			return result;
		}();
		const auto found = byExtension.find(extension);
		if (found == byExtension.end()) return {};
		if (found->second.Kind == EditorAssetKind::Script)
		{
			const int flavor = LuaScriptFlavor(path);
			if (flavor == 1)
				return { EditorAssetKind::Script, "Lua System", "asset.file.lua_system" };
			if (flavor == 2)
				return { EditorAssetKind::Script, "Lua Library", "asset.file.lua_library" };
		}
		return found->second;
	}

	inline bool IsGeneratedSourcePath(const std::filesystem::path& relativeToSourceRoot)
	{
		auto it = relativeToSourceRoot.begin();
		if (it == relativeToSourceRoot.end())
			return false;
		std::string first = it->generic_u8string();
		std::transform(first.begin(), first.end(), first.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return first == "generated";
	}

	enum class BrowserAssetFilterBit : uint32_t
	{
		None = 0, Level = 1u << 0, Model = 1u << 1, Material = 1u << 2, Texture = 1u << 3,
		Shader = 1u << 4, Prefab = 1u << 5, Animation = 1u << 6, VFX = 1u << 7,
		Audio = 1u << 8, UI = 1u << 9, Script = 1u << 10, Sprite2D = 1u << 11,
		AIAndPCG = 1u << 12, PhysicsCurve = 1u << 13, Cpp = 1u << 14,
		Environment = 1u << 15, Data = 1u << 16
	};

	enum class BrowserLodFilter : uint8_t { All = 0, HideLod = 1, OnlyLod = 2 };

	inline uint32_t AssetFilterBitForKind(EditorAssetKind kind)
	{
		switch (kind)
		{
			case EditorAssetKind::Scene: return static_cast<uint32_t>(BrowserAssetFilterBit::Level);
			case EditorAssetKind::Model:
			case EditorAssetKind::ModelSource: return static_cast<uint32_t>(BrowserAssetFilterBit::Model);
			case EditorAssetKind::Material: return static_cast<uint32_t>(BrowserAssetFilterBit::Material);
			case EditorAssetKind::TextureAsset:
			case EditorAssetKind::TextureSource: return static_cast<uint32_t>(BrowserAssetFilterBit::Texture);
			case EditorAssetKind::Shader: return static_cast<uint32_t>(BrowserAssetFilterBit::Shader);
			case EditorAssetKind::Prefab: return static_cast<uint32_t>(BrowserAssetFilterBit::Prefab);
			case EditorAssetKind::AnimGraph:
			case EditorAssetKind::Skeleton:
			case EditorAssetKind::AnimationClip:
			case EditorAssetKind::Sequence:
			case EditorAssetKind::MotionMatching:
			case EditorAssetKind::PoseSpaceDeformer: return static_cast<uint32_t>(BrowserAssetFilterBit::Animation);
			case EditorAssetKind::VfxModule:
			case EditorAssetKind::VFX: return static_cast<uint32_t>(BrowserAssetFilterBit::VFX);
			case EditorAssetKind::AudioShader:
			case EditorAssetKind::SoundSynth:
			case EditorAssetKind::Audio: return static_cast<uint32_t>(BrowserAssetFilterBit::Audio);
			case EditorAssetKind::UiTheme:
			case EditorAssetKind::UiPackage:
			case EditorAssetKind::Font:
			case EditorAssetKind::UiDocument: return static_cast<uint32_t>(BrowserAssetFilterBit::UI);
			case EditorAssetKind::Script: return static_cast<uint32_t>(BrowserAssetFilterBit::Script);
			case EditorAssetKind::SpriteAtlas:
			case EditorAssetKind::SpriteAnimation:
			case EditorAssetKind::Tilemap:
			case EditorAssetKind::RuleTile: return static_cast<uint32_t>(BrowserAssetFilterBit::Sprite2D);
			case EditorAssetKind::BehaviorTree:
			case EditorAssetKind::Blackboard:
			case EditorAssetKind::EQSQuery:
			case EditorAssetKind::PCG: return static_cast<uint32_t>(BrowserAssetFilterBit::AIAndPCG);
			case EditorAssetKind::Cloth:
			case EditorAssetKind::PhysicsMaterial:
			case EditorAssetKind::Curve: return static_cast<uint32_t>(BrowserAssetFilterBit::PhysicsCurve);
			case EditorAssetKind::Foliage:
			case EditorAssetKind::Terrain:
			case EditorAssetKind::NavMesh: return static_cast<uint32_t>(BrowserAssetFilterBit::Environment);
			case EditorAssetKind::Input:
			case EditorAssetKind::Network: return static_cast<uint32_t>(BrowserAssetFilterBit::Data);
			case EditorAssetKind::CppHeader:
			case EditorAssetKind::CppSource: return static_cast<uint32_t>(BrowserAssetFilterBit::Cpp);
			default: return 0u;
		}
	}

	inline bool MatchesAssetTypeMask(EditorAssetKind kind, uint32_t mask)
	{
		return mask == 0u || (AssetFilterBitForKind(kind) & mask) != 0u;
	}

	inline bool MatchesBrowserFilters(const std::filesystem::path& path, bool isDir, EditorAssetKind kind,
		uint32_t typeMask, BrowserLodFilter lodFilter)
	{
		if (isDir)
			return typeMask == 0u && lodFilter != BrowserLodFilter::OnlyLod;
		if (!MatchesAssetTypeMask(kind, typeMask))
			return false;
		if (lodFilter == BrowserLodFilter::All)
			return true;
		const bool isLod = AssetThumbnailCache::IsLodAssetPath(path.filename().generic_u8string());
		return lodFilter == BrowserLodFilter::OnlyLod ? isLod : !isLod;
	}
}
