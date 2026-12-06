#pragma once

#include "World/Asset/GltfImporter.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WModelIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World::Asset
{
	struct FbxImportResult
	{
		std::string WModelPath;
		std::string WSkeletonPath;
		std::vector<std::string> WClipPaths;
		std::vector<std::string> MaterialPaths;
		std::vector<std::string> Warnings;
		uint32_t VertexCount = 0;
		uint32_t IndexCount = 0;
		uint32_t SubmeshCount = 0;
		uint32_t BoneCount = 0;
		uint32_t MorphTargetCount = 0;
		uint32_t AnimationClipCount = 0;
	};

	// Zero-external-dependency Kaydara FBX 7100..7700 Binary (via stb zlib inflate) & ASCII importer.
	class WLD_API FbxImporter
	{
	public:
		static bool ParseMemoryToModelData(
			const uint8_t* bytes,
			size_t size,
			const ModelImportSettings& settings,
			WModelData& outModel,
			WSkeletonData* outSkeleton = nullptr,
			std::vector<WAnimationClipData>* outClips = nullptr,
			std::vector<std::string>* outWarnings = nullptr,
			std::string* outError = nullptr);

		static bool ImportFileWithSettings(
			const std::string& sourcePath,
			const std::string& outputRoot,
			const ModelImportSettings& settings,
			FbxImportResult* result,
			std::string* error,
			const std::string& destinationLogicalDir = std::string());

		static bool ImportFile(
			const std::string& sourcePath,
			const std::string& outputRoot,
			FbxImportResult* result,
			std::string* error,
			const std::string& destinationLogicalDir = std::string());
	};
}