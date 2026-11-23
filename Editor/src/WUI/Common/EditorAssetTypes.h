#pragma once

#include <algorithm>
#include <cctype>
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
		if (extension == ".gltf" || extension == ".glb")
			return { EditorAssetKind::ModelSource, "glTF Source" };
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
}

