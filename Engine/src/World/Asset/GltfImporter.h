#pragma once

#include "World/Core/Export.h"
#include "World/Asset/ModelImportSettings.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World::Asset
{
	struct GltfImportResult
	{
		std::string WModelPath;
		std::vector<std::string> MaterialPaths;
		std::vector<std::string> TexturePaths;     // "textures/rock_<imageIndex>.<png|jpg>"
		std::vector<std::string> Warnings;
		uint32_t VertexCount = 0;
		uint32_t IndexCount = 0;
		uint32_t MeshCount = 0;
		uint32_t SubmeshCount = 0;
		uint32_t NodeCount = 0;
		uint32_t MaterialSlotCount = 0;
		uint64_t SourceFingerprint = 0;
		uint8_t UpAxis = 0;
	};

	struct GltfImportMetadata
	{
		uint32_t ImporterVersion = 1;
		uint64_t SettingsHash = 0;
		uint8_t UpAxis = 0;
		float Scale = 1.0f;
		std::string LogicalModelPath;
		std::string SourceLogicalPath;
		std::string DestinationLogicalDir;
		std::string ContentRootAbsolute;
		ModelImportSettings Settings;
	};

	struct GltfInMemoryOutput
	{
		std::string LogicalPath;
		std::vector<uint8_t> Data;
	};

	struct GltfImportBytesResult
	{
		GltfImportResult Summary;
		GltfImportMetadata Metadata;
		std::vector<GltfInMemoryOutput> Outputs;
	};

	//
	class WLD_API GltfImporter
	{
	public:
		static bool ImportAsBytes(const std::string& sourcePath,
			const ModelImportSettings& settings, GltfImportMetadata& metadata,
			GltfImportBytesResult* result, std::string* error);

		static bool ImportFile(const std::string& sourcePath, const std::string& outputRoot,
			GltfImportResult* result, std::string* error,
			const std::string& destinationLogicalDir = std::string());
		static bool ImportFileWithSettings(const std::string& sourcePath, const std::string& outputRoot,
			const ModelImportSettings& settings, GltfImportResult* result, std::string* error,
			const std::string& destinationLogicalDir = std::string());

	private:
		static bool ImportFileImpl(const std::string& sourcePath, const std::string& outputRoot,
			const ModelImportSettings* explicitSettings, GltfImportResult* result, std::string* error,
			const std::string& destinationLogicalDir);
	public:
	};

	// Exact leaf used by the importers, shared with the editor collision preview.
	WLD_API std::string ModelImportFileName(const std::filesystem::path& source);

	// New imports only. Reserve and publish all outputs without replacing existing assets.
	WLD_API bool ImportNewModel(const std::filesystem::path& source, const std::filesystem::path& root,
		const std::string& destination, GltfImportResult& result, std::string& error);

	WLD_API bool ImportFile(const std::filesystem::path& sourcePath,
		const std::filesystem::path& outputRoot, GltfImportResult* result, std::string* error,
		const std::string& destinationLogicalDir = std::string());
}
