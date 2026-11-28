#pragma once

#include "World/Asset/WModelIO.h"
#include "World/Core/Export.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace World::Asset
{
	enum class ModelExportFormat : uint8_t
	{
		Auto = 0,
		Glb,
		Gltf,
		Obj,
	};

	struct WLD_API ModelExportOptions
	{
		ModelExportFormat Format = ModelExportFormat::Auto;
		bool IncludeMaterials = true;
		bool IncludeTextures = true;
		bool IncludeAnimations = true;
		bool IncludeSkins = true;
		bool IncludeMorphTargets = true;
		std::string TextureSubdir = "textures";
		std::vector<std::filesystem::path> SearchRoots;
	};

	struct WLD_API ModelExportResult
	{
		std::filesystem::path OutputPath;
		ModelExportFormat Format = ModelExportFormat::Glb;
		uint32_t MeshCount = 0;
		uint32_t SubmeshCount = 0;
		uint32_t VertexCount = 0;
		uint32_t TriangleCount = 0;
		uint32_t MaterialCount = 0;
		uint32_t TextureCount = 0;
		uint32_t SkinCount = 0;
		uint32_t AnimationCount = 0;
		std::vector<std::filesystem::path> WrittenFiles;
		std::vector<std::string> Warnings;
	};

	WLD_API ModelExportFormat InferModelExportFormat(const std::filesystem::path& outputPath,
		ModelExportFormat fallback = ModelExportFormat::Glb);

	WLD_API const char* ModelExportFormatExtension(ModelExportFormat format);

	WLD_API bool ExportWModelData(const WModelData& model, const std::filesystem::path& outputPath,
		const ModelExportOptions& options = {}, ModelExportResult* result = nullptr,
		std::string* error = nullptr);

	WLD_API bool ExportModelFile(const std::string& sourcePathOrLogical,
		const std::filesystem::path& outputPath,
		const ModelExportOptions& options = {}, ModelExportResult* result = nullptr,
		std::string* error = nullptr);
}
