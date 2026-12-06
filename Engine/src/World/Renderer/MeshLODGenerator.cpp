#include "World/Renderer/MeshLODGenerator.h"
#include "World/Renderer/MeshSimplifier.h"
#include "World/Asset/WModelIO.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>

namespace World
{
	bool MeshLODGenerator::GenerateLODs(
		const Asset::WModelData& sourceModel,
		const std::vector<LODLevelConfig>& configs,
		std::vector<GeneratedLODAsset>& outLODs,
		std::string* outError)
	{
		if (sourceModel.Vertices.empty() || sourceModel.Indices.empty())
		{
			if (outError) *outError = "Source model contains no vertices or indices";
			return false;
		}

		outLODs.clear();
		outLODs.reserve(configs.size());

		const uint32_t totalSourceTriangles = static_cast<uint32_t>(sourceModel.Indices.size() / 3u);

		for (const auto& config : configs)
		{
			GeneratedLODAsset lod;
			lod.Level = config.Level;

			SimplificationOptions options;
			options.TargetRatio = config.TargetRatio;
			options.PreserveBorders = true;
			options.CheckNormalFlip = true;

			float actualRatio = 0.0f;
			if (!MeshSimplifier::SimplifyModelData(sourceModel, options, lod.ModelData, &actualRatio, outError))
			{
				return false;
			}

			lod.ModelData.Meta.Valid = true;
			const size_t expectedMorphs = std::min<size_t>(
				sourceModel.MorphTargets.size(), Asset::WModelIO::kMaxMorphTargets);
			if (lod.ModelData.MorphTargets.size() > expectedMorphs)
				lod.ModelData.MorphTargets.resize(expectedMorphs);
			if (lod.ModelData.MorphTargets.size() != expectedMorphs)
			{
				if (outError)
				{
					*outError = "LOD morph target count mismatch ("
						+ std::to_string(lod.ModelData.MorphTargets.size())
						+ " != " + std::to_string(expectedMorphs) + ")";
				}
				return false;
			}
			lod.ModelData.DefaultMorphWeights.resize(expectedMorphs, 0.0f);
			for (float& w : lod.ModelData.DefaultMorphWeights)
			{
				if (!std::isfinite(w))
					w = 0.0f;
			}
			const size_t lodVertCount = lod.ModelData.Vertices.size();
			for (size_t m = 0; m < expectedMorphs; ++m)
			{
				auto& dstMt = lod.ModelData.MorphTargets[m];
				const auto& srcMt = sourceModel.MorphTargets[m];
				if (dstMt.Name.empty())
					dstMt.Name = srcMt.Name;
				if (!srcMt.PositionDeltas.empty() && dstMt.PositionDeltas.size() != lodVertCount)
					dstMt.PositionDeltas.resize(lodVertCount, glm::vec3(0.0f));
				if (!srcMt.NormalDeltas.empty() && dstMt.NormalDeltas.size() != lodVertCount)
					dstMt.NormalDeltas.resize(lodVertCount, glm::vec3(0.0f));
				if (!srcMt.TangentDeltas.empty() && dstMt.TangentDeltas.size() != lodVertCount)
					dstMt.TangentDeltas.resize(lodVertCount, glm::vec3(0.0f));
			}
			lod.TriangleCount = static_cast<uint32_t>(lod.ModelData.Indices.size() / 3u);
			lod.ActualRatio = totalSourceTriangles > 0u
				? (static_cast<float>(lod.TriangleCount) / static_cast<float>(totalSourceTriangles))
				: actualRatio;

			outLODs.push_back(std::move(lod));
		}

		return true;
	}

	bool MeshLODGenerator::GenerateAndSaveLODFiles(
		const std::string& sourceModelPath,
		const std::vector<LODLevelConfig>& configs,
		std::vector<GeneratedLODAsset>& outGenerated,
		std::string* outError)
	{
		Asset::WModelData sourceModel;
		std::string readErr;
		if (!Asset::WModelIO::ReadFile(sourceModelPath, sourceModel, &readErr))
		{
			if (outError) *outError = "Failed to read source model from '" + sourceModelPath + "': " + readErr;
			return false;
		}

		if (!GenerateLODs(sourceModel, configs, outGenerated, outError))
		{
			return false;
		}

		std::filesystem::path p(sourceModelPath);
		std::filesystem::path parentDir = p.parent_path();
		std::string stem = p.stem().string();

		for (auto& lod : outGenerated)
		{
			std::string filename = stem + "_LOD" + std::to_string(lod.Level) + ".wmodel";
			std::filesystem::path lodPath = parentDir.empty() ? std::filesystem::path(filename) : (parentDir / filename);
			lod.RelativePath = lodPath.generic_string();

			std::string writeErr;
			if (!Asset::WModelIO::WriteFile(lod.RelativePath, lod.ModelData, &writeErr))
			{
				if (outError) *outError = "Failed to write LOD file '" + lod.RelativePath + "': " + writeErr;
				return false;
			}
		}

		return true;
	}
}
