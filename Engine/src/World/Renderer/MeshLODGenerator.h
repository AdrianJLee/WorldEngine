#pragma once

#include "World/Core/Export.h"
#include "World/Asset/WModelIO.h"

#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	struct LODLevelConfig
	{
		uint8_t Level = 1;            // 1, 2, 3...
		float TargetRatio = 0.5f;     // 0.5 = 50%, 0.25 = 25%
		float Distance = 30.0f;
	};

	struct GeneratedLODAsset
	{
		uint8_t Level = 1;
		std::string RelativePath;
		Asset::WModelData ModelData;
		uint32_t TriangleCount = 0;
		float ActualRatio = 0.0f;
	};

	class WLD_API MeshLODGenerator
	{
	public:
		static bool GenerateLODs(
			const Asset::WModelData& sourceModel,
			const std::vector<LODLevelConfig>& configs,
			std::vector<GeneratedLODAsset>& outLODs,
			std::string* outError = nullptr);

		static bool GenerateAndSaveLODFiles(
			const std::string& sourceModelPath,
			const std::vector<LODLevelConfig>& configs,
			std::vector<GeneratedLODAsset>& outGenerated,
			std::string* outError = nullptr);
	};
}
