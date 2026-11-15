#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include "World/Core/Export.h"

namespace World::Asset
{
	//
	struct WLD_API ModelImportSettings
	{
		float Scale = 1.0f;
		uint8_t UpAxis = 0;
		bool ExportMaterials = true;
		bool ExportTextures = true;
		bool ImportAnimations = true;
		bool ImportSkins = true;
		float AnimationSampleRate = 30.0f;
		bool GenerateNormals = true;
		bool ReuseMaterials = true;
		bool ReuseTextures = true;
		std::string SharedMaterialFolder;

		bool GenerateCollision = false;
		uint8_t DefaultCollisionType = 1; // 1 = AutoConvex
		uint32_t ConvexHullCount = 4;
		float ConvexConcavityThreshold = 0.05f;

		static ModelImportSettings Default() { return ModelImportSettings {}; }

		//
		static void SetProjectDefaults(const ModelImportSettings& settings);
		static const ModelImportSettings& ProjectDefaults();
		static bool LoadProjectDefaults(const std::string& manifestPath);

		static ModelImportSettings ResolveForImport(const std::string& existingModelPath = std::string(),
			std::string* reason = nullptr, bool* fromAsset = nullptr);
		static std::string FindProducedModel(const std::string& sourceDirectory,
			const std::string& sourceLogicalPath);
		static uint64_t Hash(const ModelImportSettings& settings);
	};
}
