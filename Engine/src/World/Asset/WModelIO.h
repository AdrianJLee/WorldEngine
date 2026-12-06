#pragma once

#include "World/Core/AssetId.h"
#include "World/Core/Export.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Physics/ConvexDecomposition.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace World::Asset
{
	//
	namespace WModelIO
	{
		constexpr uint32_t kFormatVersion = 7;
		constexpr uint32_t kMinSupportedVersion = 6;
		constexpr uint32_t kVertexLayoutStandard = 1;
		constexpr uint32_t kVertexLayoutSkinned = 2;
		constexpr uint32_t kMaxJointsPerSkin = 256;
		constexpr uint32_t kMaxMorphTargets = 64;

		enum class WModelAnimationPath : uint8_t
		{
			Translation = 0,
			Rotation = 1,
			Scale = 2,
			Weights = 3,
		};
	}

	struct WModelVertex
	{
		glm::vec3 Position;
		glm::vec3 Normal;
		glm::vec2 TexCoord;
	};
	static_assert(sizeof(WModelVertex) == 32, "WModelVertex must match the standard vertex layout (32 bytes)");
	static_assert(offsetof(WModelVertex, Position) == 0, "WModelVertex.Position at 0");
	static_assert(offsetof(WModelVertex, Normal) == 12, "WModelVertex.Normal at 12");
	static_assert(offsetof(WModelVertex, TexCoord) == 24, "WModelVertex.TexCoord at 24");

	struct WModelSkinVertex
	{
		glm::vec4 Joints { 0.0f };
		glm::vec4 Weights { 0.0f };
	};
	static_assert(sizeof(WModelSkinVertex) == 32, "WModelSkinVertex must be 4 joints + 4 weights (32 bytes)");
	static_assert(offsetof(WModelSkinVertex, Joints) == 0, "WModelSkinVertex.Joints at 0");
	static_assert(offsetof(WModelSkinVertex, Weights) == 16, "WModelSkinVertex.Weights at 16");

	struct WModelBounds
	{
		glm::vec3 Min { 0.0f };
		glm::vec3 Max { 0.0f };
	};

	struct WModelSubmesh
	{
		uint32_t IndexOffset = 0;
		uint32_t IndexCount = 0;
		int32_t MaterialSlot = -1;
		WModelBounds Bounds;
	};

	struct WModelMeshRange
	{
		uint32_t FirstSubmesh = 0;
		uint32_t SubmeshCount = 0;
		int32_t SkinIndex = -1;
	};

	struct WModelNode
	{
		int32_t Parent = -1;
		int32_t MeshIndex = -1;
		glm::vec3 Translation { 0.0f };
		glm::quat Rotation { 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 Scale { 1.0f };
		std::string Name;
	};

	struct WModelSkin
	{
		std::string Name;
		std::vector<std::string> JointNames;
		std::vector<uint32_t> JointNodes;
		std::vector<int32_t> JointParents;
		std::vector<glm::mat4> InverseBindMatrices;
		std::vector<glm::vec3> BindTranslations;
		std::vector<glm::quat> BindRotations;
		std::vector<glm::vec3> BindScales;
	};

	struct WModelAnimationKey
	{
		float Time = 0.0f;
		glm::vec4 Value { 0.0f };
	};

	struct WModelAnimationChannel
	{
		uint32_t TargetNode = 0;
		WModelIO::WModelAnimationPath Path = WModelIO::WModelAnimationPath::Translation;
		std::vector<WModelAnimationKey> Keys;
	};

	struct WModelMorphTarget
	{
		std::string Name;
		std::vector<glm::vec3> PositionDeltas;
		std::vector<glm::vec3> NormalDeltas;
		std::vector<glm::vec3> TangentDeltas;
	};

	struct WModelMorphAnimationChannel
	{
		uint32_t TargetNode = 0;
		uint32_t TargetCount = 0;
		std::vector<float> Times;
		std::vector<float> Weights; // flattened [key * TargetCount + target]
	};

	struct WModelAnimation
	{
		std::string Name;
		float Duration = 0.0f;
		std::vector<WModelAnimationChannel> Channels;
		std::vector<WModelMorphAnimationChannel> MorphChannels;
	};

	struct ModelCollisionData
	{
		uint8_t CollisionType = 0; // 0=None, 1=AutoConvex, 2=BoundingBox, 3=StaticMesh
		uint32_t HullCount = 1;
		float ConcavityThreshold = 0.05f;
		uint32_t MaxVerticesPerHull = 32;
		std::string DefaultCollisionProfile = "Default";
		std::vector<ConvexHull> ConvexHulls;
	};

	struct WModelData
	{
		struct MetaData
		{
			bool Valid = false;
			uint64_t SourceFingerprint = 0;
			uint32_t ImporterVersion = 0;
			uint64_t SettingsHash = 0;        // ModelImportSettings::Hash
			uint8_t UpAxis = 0;
			float Scale = 1.0f;
			std::string SourcePath;
			bool HasSettings = false;
			ModelImportSettings Settings;
			AssetId Identity;
		};
		MetaData Meta;

		uint32_t Flags = 0;
		uint32_t VertexLayoutId = WModelIO::kVertexLayoutStandard;
		std::vector<WModelVertex> Vertices;
		std::vector<WModelSkinVertex> SkinVertices;
		std::vector<WModelSkinVertex> SkinVertices1;  // Optional second 4-bone influence (8-bone skinning)
		std::vector<glm::vec4> Tangents;             // Optional MikkTSpace/Lengyel tangent (xyz) + handedness (w=+-1)
		std::vector<glm::vec2> TexCoords1;           // Optional secondary UV1
		std::vector<glm::vec4> Colors;               // Optional linear RGBA vertex color
		std::vector<WModelMorphTarget> MorphTargets; // Optional blend shapes / morph targets
		std::vector<float> DefaultMorphWeights;      // Default morph weights per target
		std::vector<uint32_t> Indices;
		WModelBounds Bounds;
		std::vector<WModelSubmesh> Submeshes;
		std::vector<WModelMeshRange> Meshes;
		std::vector<WModelNode> Nodes;
		std::vector<std::string> MaterialSlots;
		std::vector<WModelSkin> Skins;
		std::vector<WModelAnimation> Animations;
		bool HasUv1 = false;
		bool HasColors = false;
		bool HasSkin8 = false;
		using ModelCollisionData = World::Asset::ModelCollisionData;
		ModelCollisionData Collision;
	};

	//
	//   Header{ magic 'WMDL' / version / flags / vertexLayoutId / reserved / vertexCount /
	//           indexCount / meshCount / submeshCount / nodeCount / materialSlotCount /
	//   Meta{sourceFingerprint(u64) / importerVersion(u32) / settingsHash(u64) / upAxis(u8) / scale(f32) /
	//        [settings{scale(f32) / upAxis(u8) / exportMaterials(u8) / exportTextures(u8) /
	//                  importAnimations(u8) / importSkins(u8) / animationSampleRate(f32) /
	//                  generateNormals(u8) / reuseMaterials(u8) / reuseTextures(u8) /
	//   Bounds{min,max} → Submeshes[] → Meshes[] → Nodes[] → MaterialSlots[] →
	//   Skins[] → Animations[] →
	//   Skins[]:name / jointCount(u32,≤128) / jointNames[] / jointNodes[u32] / jointParents[i32] /
	//           inverseBind[jointCount × mat4(f32×16)] / bindTranslation[jointCount × vec3] /
	//           bindRotation[jointCount × quat(f32×4)] / bindScale[jointCount × vec3]
	//   Animations[]:name / duration(f32) / channelCount(u32) /
	//           channel{ targetNode(u32) / path(u8:0=T,1=R,2=S) / keyCount(u32) /
	//                    key{ time(f32) / value(vec4) } }
	namespace WModelIO
	{
		WLD_API uint32_t GetVertexStride(uint32_t vertexLayoutId);
		WLD_API void ComputeTangents(WModelData& model);
		WLD_API std::vector<glm::vec4> ComputeTangentsFromArrays(
			const WModelVertex* vertices, size_t vertexCount,
			const uint32_t* indices, size_t indexCount);

		WLD_API std::vector<uint8_t> Serialize(const WModelData& data);
		WLD_API bool Parse(const uint8_t* bytes, size_t size, WModelData& out, std::string* error);
		WLD_API bool ParseMetadata(const uint8_t* bytes, size_t size, WModelData& out, std::string* error);
		WLD_API bool WriteFile(const std::string& path, const WModelData& data, std::string* error);
		WLD_API bool ReadRawBytes(const std::string& path, std::vector<uint8_t>& out, std::string* error);

		WLD_API bool Exists(const std::string& path);
		WLD_API bool ReadCounts(const std::string& path, uint32_t& outVertexCount, uint32_t& outIndexCount,
			std::string* error = nullptr);
		WLD_API bool ReadFile(const std::string& path, WModelData& out, std::string* error);
		WLD_API bool ReadMetadata(const std::string& path, WModelData& out, std::string* error);
		WLD_API bool ReadMeta(const std::string& path, WModelData::MetaData& out, std::string* error);
		WLD_API bool ParseHeaderAndBounds(const uint8_t* bytes, size_t size, WModelBounds& outBounds,
			WModelData::MetaData* outMeta = nullptr, std::string* error = nullptr);
		WLD_API bool ReadHeaderAndBounds(const std::string& path, WModelBounds& outBounds,
			WModelData::MetaData* outMeta = nullptr, std::string* error = nullptr);
	}
}
