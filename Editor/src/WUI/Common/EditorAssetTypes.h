#pragma once

#include "World/Asset/AssetThumbnailCache.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <string>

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
		UiDocument,     // .wui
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
		std::string extension = path.extension().string();
		std::transform(extension.begin(), extension.end(), extension.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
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
		const std::string parent = iterator->string();
		if (iterator == path.begin())
			return 0;
		--iterator;
		if (iterator->string() != "scripts")
			return 0;
		if (parent == "systems")
			return 1;
		if (parent == "lib")
			return 2;
		return 0;
	}

	inline EditorAssetType DescribeAssetType(const std::filesystem::path& path, bool isDirectory)
	{
		if (isDirectory)
			return { EditorAssetKind::Folder, "Folder" };
		const std::string extension = LowerExtension(path);
		if (extension == ".wlevel")
			return { EditorAssetKind::Scene, "Level" };
		if (extension == ".wmat")
			return { EditorAssetKind::Material, "Material" };
		if (extension == ".slang")
			return { EditorAssetKind::Shader, "Material Shader" };
		if (extension == ".wmodel")
			return { EditorAssetKind::Model, "Model" };
		if (extension == ".gltf" || extension == ".glb" || extension == ".obj" || extension == ".fbx")
			return { EditorAssetKind::ModelSource, "3D Model Source" };
		if (extension == ".wprefab")
			return { EditorAssetKind::Prefab, "Prefab" };
		if (extension == ".watlas")
			return { EditorAssetKind::SpriteAtlas, "Sprite Atlas" };
		if (extension == ".wanim")
			return { EditorAssetKind::SpriteAnimation, "Sprite Animation" };
		if (extension == ".wtilemap")
			return { EditorAssetKind::Tilemap, "Tilemap" };
		if (extension == ".wruletile")
			return { EditorAssetKind::RuleTile, "Rule Tile", "asset.file.rule_tile" };
		if (extension == ".wcurve")
			return { EditorAssetKind::Curve, "Curve", "asset.file.curve" };
		if (extension == ".wphysmat")
			return { EditorAssetKind::PhysicsMaterial, "Physics Material", "asset.file.physics_material" };
		if (extension == ".wseq")
			return { EditorAssetKind::Sequence, "Level Sequence", "asset.file.sequence" };
		if (extension == ".wmm")
			return { EditorAssetKind::MotionMatching, "Motion Matching DB", "asset.file.motion_matching" };
		if (extension == ".wcloth")
			return { EditorAssetKind::Cloth, "Cloth", "asset.file.cloth" };
		if (extension == ".wpsd")
			return { EditorAssetKind::PoseSpaceDeformer, "PoseSpaceDeformer", "asset.file.pose_space_deformer" };
		if (extension == ".wanimgraph")
			return { EditorAssetKind::AnimGraph, "Animation Graph", "asset.file.animgraph" };
		if (extension == ".wskeleton")
			return { EditorAssetKind::Skeleton, "Skeleton", "asset.file.skeleton" };
		if (extension == ".wclip")
			return { EditorAssetKind::AnimationClip, "Animation Clip", "asset.file.animation_clip" };
		if (extension == ".wui")
			return { EditorAssetKind::UiDocument, "UI Document" };
		if (extension == ".wvfx" || extension == ".wparticle")
			return { EditorAssetKind::VFX, "VFX Effect", "asset.file.vfx" };
		if (extension == ".wbt" || extension == ".wbehaviortree")
			return { EditorAssetKind::BehaviorTree, "BehaviorTree", "asset.kind.behaviortree" };
		if (extension == ".wbb" || extension == ".wblackboard")
			return { EditorAssetKind::Blackboard, "Blackboard", "asset.kind.blackboard" };
		if (extension == ".weqs" || extension == ".weqsquery")
			return { EditorAssetKind::EQSQuery, "EQS Query", "asset.kind.eqsquery" };
		if (extension == ".wpcg" || extension == ".wpcggraph")
			return { EditorAssetKind::PCG, "PCG Graph", "asset.file.pcg" };
		if (extension == ".wsound" || extension == ".waudio" || extension == ".wav"
			|| extension == ".ogg" || extension == ".mp3" || extension == ".flac")
			return { EditorAssetKind::Audio, "Audio", "asset.file.audio" };
		if (extension == ".wtex")
			return { EditorAssetKind::TextureAsset, "Texture" };
		if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga"
			|| extension == ".bmp")
			return { EditorAssetKind::TextureSource, "Texture Source" };
		if (extension == ".lua" || extension == ".luau")
		{
			const int flavor = LuaScriptFlavor(path);
			if (flavor == 1)
				return { EditorAssetKind::Script, "Lua System", "asset.file.lua_system" };
			if (flavor == 2)
				return { EditorAssetKind::Script, "Lua Library", "asset.file.lua_library" };
			return { EditorAssetKind::Script, "Lua Script", "asset.file.lua_script" };
		}
		if (extension == ".h" || extension == ".hpp" || extension == ".inl")
			return { EditorAssetKind::CppHeader, "C++ Header" };
		if (extension == ".c" || extension == ".cc" || extension == ".cpp" || extension == ".cxx")
			return { EditorAssetKind::CppSource, "C++ Source" };
		return { EditorAssetKind::Unknown, "File" };
	}

	inline bool IsGeneratedSourcePath(const std::filesystem::path& relativeToSourceRoot)
	{
		auto it = relativeToSourceRoot.begin();
		if (it == relativeToSourceRoot.end())
			return false;
		std::string first = it->string();
		std::transform(first.begin(), first.end(), first.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return first == "generated";
	}

	enum class BrowserAssetFilterBit : uint32_t
	{
		None = 0, Level = 1u << 0, Model = 1u << 1, Material = 1u << 2, Texture = 1u << 3,
		Shader = 1u << 4, Prefab = 1u << 5, Animation = 1u << 6, VFX = 1u << 7,
		Audio = 1u << 8, UI = 1u << 9, Script = 1u << 10, Sprite2D = 1u << 11,
		AIAndPCG = 1u << 12, PhysicsCurve = 1u << 13, Cpp = 1u << 14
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
			case EditorAssetKind::VFX: return static_cast<uint32_t>(BrowserAssetFilterBit::VFX);
			case EditorAssetKind::Audio: return static_cast<uint32_t>(BrowserAssetFilterBit::Audio);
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
		const bool isLod = AssetThumbnailCache::IsLodAssetPath(path.filename().generic_string());
		return lodFilter == BrowserLodFilter::OnlyLod ? isLod : !isLod;
	}
}

