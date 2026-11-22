#pragma once

#include "World/Asset/GltfImporter.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Core/Export.h"

#include <string>

namespace World::Asset
{
	class WLD_API ObjImporter
	{
	public:
		static bool ImportAsBytes(const std::string& sourcePath,
			const ModelImportSettings& settings, GltfImportMetadata& metadata,
			GltfImportBytesResult* result, std::string* error);

		static bool ImportFile(const std::string& sourcePath, const std::string& outputRoot,
			const ModelImportSettings& settings, GltfImportResult* result, std::string* error,
			const std::string& destinationLogicalDir = std::string());
	};
}