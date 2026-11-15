#pragma once

#include "World/Asset/AssetImporter.h"

#include <memory>
#include <vector>

namespace World::Asset
{
	WLD_API std::vector<std::shared_ptr<IAssetImporter>> DefaultImporters();
}
