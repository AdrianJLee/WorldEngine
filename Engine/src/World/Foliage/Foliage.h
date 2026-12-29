#pragma once

#include "World/Core/AssetRef.h"
#include "World/Core/Export.h"
#include "World/Terrain/Terrain.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <iosfwd>
#include <string>
#include <vector>

namespace World
{
	struct FoliageType
	{
		std::string Name { "Grass" };
		AssetRef MeshAsset;
		AssetRef MaterialAsset;
		float Density { 1.0f };
		glm::vec2 ScaleMinMax { 0.8f, 1.2f };
		float RandomYaw { 360.0f };
		float PitchVariation { 5.0f };
		glm::vec2 SlopeLimit { 0.0f, 45.0f };
		glm::vec2 HeightLimit { -1000.0f, 1000.0f };
		float CullDistance { 150.0f };
		float WindMultiplier { 1.0f };
		float BendingStiffness { 1.0f };
		float BendingRecovery { 5.0f };
		bool EnablePhysicalInteraction { true };
		bool AlignToNormal { true };
		bool PaintingActive { true };
		uint32_t LayerMask { 0xFFFFFFFF };
	};

	struct FoliageInstanceData
	{
		glm::mat4 Transform { 1.0f };
		glm::vec4 Params { 0.0f }; // x = windPhase (0..2*pi), y = instance source (< 0.5f: Hand-Painted, >= 0.5f: PCG), z = scale, w = typeIndex
	};

	struct FoliageChunk
	{
		int32_t ChunkX { 0 };
		int32_t ChunkZ { 0 };
		glm::vec3 BoundsMin { 0.0f };
		glm::vec3 BoundsMax { 0.0f };
		std::vector<FoliageInstanceData> Instances;
		bool DirtyBuffer { true };
	};

	class WLD_API FoliageData
	{
	public:
		FoliageData();
		~FoliageData() = default;

		size_t GetTypeCount() const { return m_Types.size(); }
		FoliageType& GetType(size_t index) { return m_Types[index]; }
		const FoliageType& GetType(size_t index) const { return m_Types[index]; }
		size_t AddType(const FoliageType& type);
		void RemoveType(size_t index);

		size_t GetTotalInstanceCount() const;
		size_t GetInstanceCountByType(size_t typeIndex) const;
		uint32_t ClearPCGInstances();
		size_t GetPCGInstanceCount() const;
		size_t GetHandPaintedInstanceCount() const;
		const std::vector<FoliageChunk>& GetChunks() const { return m_Chunks; }
		std::vector<FoliageChunk>& GetChunksMut() { return m_Chunks; }

		uint32_t PaintFoliage(const glm::vec3& center, float radius, float density, size_t typeIndex,
			const TerrainData* terrain = nullptr, const glm::mat4& terrainTransform = glm::mat4(1.0f));
		uint32_t PaintFoliageMulti(const glm::vec3& center, float radius, float brushDensity,
			const std::vector<size_t>& activeTypes,
			const TerrainData* terrain = nullptr, const glm::mat4& terrainTransform = glm::mat4(1.0f));
		uint32_t EraseFoliage(const glm::vec3& center, float radius, int32_t typeIndex = -1);

		void RealignToTerrain(const TerrainData* terrain, const glm::mat4& terrainTransform = glm::mat4(1.0f));

		void CollectVisibleInstances(const glm::vec3& cameraPos, const glm::mat4& viewProj,
			float maxDistance, float fadeRange,
			std::vector<FoliageInstanceData>& outInstances) const;

		// The editor stores the same validated file format in local recovery copies.
		bool WriteToStream(std::ostream& stream) const;
		bool ReadFromStream(std::istream& stream);
		uint64_t AuthoringRevision() const { return m_AuthoringRevision; }
		void NoteAssetEdit() { ++m_AuthoringRevision; }
		bool SaveToFile(const std::string& path) const;
		bool LoadFromFile(const std::string& path);

		void Clear();

		static void SetMutationLocked(bool locked);
		static bool IsMutationLocked();

	private:
		uint64_t m_AuthoringRevision { 0 };
		friend class PCGBiomeGenerator;
		FoliageChunk& GetOrCreateChunk(int32_t cx, int32_t cz);

		std::vector<FoliageType> m_Types;
		std::vector<FoliageChunk> m_Chunks;
		float m_ChunkSize { 64.0f };
	};
}
