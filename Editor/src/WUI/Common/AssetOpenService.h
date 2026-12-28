#pragma once

#include "WUI/Common/EditorAssetTypes.h"

namespace World::Editor
{
	// Used only by explicit open commands. Looking up a target never imports,
	// installs or opens an asset, and is safe to use while restoring a workspace.
	struct AssetOpenTarget
	{
		std::filesystem::path File;
		std::string Logical, Sprite;
		EditorAssetType Type;
	};

	namespace AssetOpenService
	{
		bool Resolve(const std::string& input, AssetOpenTarget& out, std::string& error);
	}
}
