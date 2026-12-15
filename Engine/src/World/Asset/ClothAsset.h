#pragma once
#include "World/Physics/ClothSolver.h"
#include "World/Core/Export.h"
#include <string>

namespace World
{
	struct ClothComponent;
	struct ClothInteractionComponent;
	namespace Asset
	{
		struct WModelData;
		struct ClothVertex
		{
			glm::vec3 Position {0.0f};
			glm::vec2 UV {0.0f};
			ClothWeights Weights;
			uint32_t ModelVertex = UINT32_MAX;
		};
		struct ClothBoneCollider
		{
			std::string StartBone, EndBone;
			float Radius = 0.09f;
		};
		struct ClothAsset
		{
			uint64_t Id = 0;
			uint32_t Version = 1;
			uint8_t Shape = 0, Preset = 2;
			std::string Model, Material, AnchorBone;
			int32_t TargetSubmesh = -1;
			int32_t SourceMeshIndex = -1; // MeshRange. Legacy assets with no index require an unambiguous source.
			ClothMaterial Fabric;
			std::vector<ClothVertex> Vertices;
			std::vector<uint32_t> Indices;
			std::vector<ClothBoneCollider> Colliders;
		};
		namespace ClothAssetIO
		{
			WLD_API ClothMaterial Preset(uint8_t index);
			WLD_API void ApplyPreset(ClothInteractionComponent& settings, uint8_t preset);
			WLD_API ClothMaterial MaterialOf(const ClothInteractionComponent& settings);
			WLD_API bool Generate(const ClothComponent& component, ClothAsset& out, std::string* error = nullptr);
			WLD_API bool FromModel(const WModelData& model, int32_t submesh, ClothAsset& out,
				std::string* error = nullptr, int32_t meshIndex = 0);
			WLD_API bool MatchesModel(const ClothAsset& asset, const WModelData& model, int32_t meshIndex,
				std::string* error = nullptr);
			WLD_API bool Validate(const ClothAsset& asset, std::string* error = nullptr);
			WLD_API bool ReadBytes(const std::vector<uint8_t>& bytes, ClothAsset& asset, std::string* error = nullptr);
			WLD_API bool ReadFile(const std::string& path, ClothAsset& asset, std::string* error = nullptr);
			WLD_API bool WriteFile(const std::string& path, const ClothAsset& asset, std::string* error = nullptr);
		}
	}
}
