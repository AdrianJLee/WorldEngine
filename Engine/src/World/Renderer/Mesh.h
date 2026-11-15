#pragma once

#include "World/Core/Export.h"
#include "World/Asset/WModelIO.h"
#include "World/Core/StringPool.h"
#include "World/RHI/RhiPipeline.h"

#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace World
{
	struct WLD_API MeshVertexLayout
	{
		std::vector<Rhi::VertexAttribute> Attributes;
		std::vector<Rhi::VertexBinding> Bindings;

		uint32_t GetStride(uint32_t binding = 0) const;
	};

	struct MeshBounds
	{
		glm::vec3 Min { 0.0f };
		glm::vec3 Max { 0.0f };

		glm::vec3 GetCenter() const { return (Min + Max) * 0.5f; }
		glm::vec3 GetExtents() const { return (Max - Min) * 0.5f; }
		float GetRadius() const { return glm::length(GetExtents()); }
	};

	struct MeshSubmesh
	{
		uint32_t IndexOffset = 0;
		uint32_t IndexCount = 0;
		int32_t MaterialSlot = -1;
		MeshBounds Bounds;
	};

	struct MeshRange
	{
		uint32_t FirstSubmesh = 0;
		uint32_t SubmeshCount = 0;
	};

	struct MeshNode
	{
		int32_t Parent = -1;
		int32_t MeshIndex = -1;
		glm::vec3 Translation { 0.0f };
		glm::quat Rotation { 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 Scale { 1.0f };
		std::string Name;
	};

	struct MeshDesc
	{
		std::string DebugName = "Mesh";
		std::vector<uint8_t> VertexData;
		std::vector<uint32_t> Indices;
		MeshVertexLayout Layout;
		uint32_t VertexLayoutId = 1;
	};

	class WLD_API Mesh
	{
	public:
		static constexpr uint32_t kVertexLayoutStandard = 1;
		static constexpr uint32_t kVertexLayoutSkinned = 2;

		static Ref<Mesh> Create(const MeshDesc& desc);

		const MeshDesc& GetDesc() const { return m_Desc; }
		const MeshVertexLayout& GetLayout() const { return m_Desc.Layout; }
		uint32_t GetVertexLayoutId() const { return m_Desc.VertexLayoutId; }
		uint32_t GetVertexCount() const;
		uint32_t GetIndexCount() const { return static_cast<uint32_t>(m_Desc.Indices.size()); }
		const MeshBounds& GetBounds() const { return m_Bounds; }

		static Ref<Mesh> CreateUnitCube(float size = 1.0f);
		static Ref<Mesh> CreateUnitPlane(float size = 1.0f);
		static Ref<Mesh> CreateUnitSphere(float size = 1.0f, uint32_t segments = 32, uint32_t rings = 16);

		static MeshVertexLayout MakeStandardLayout();
		static MeshVertexLayout MakeSkinnedLayout();
		static MeshBounds ComputeBounds(const MeshVertexLayout& layout, const std::vector<uint8_t>& vertexData);

		static Ref<Mesh> LoadWModel(const std::string& path, std::string* error = nullptr);
		static Ref<Mesh> LoadWModel(PathId path, std::string* error = nullptr);
		static Ref<Mesh> BuildFromWModel(Asset::WModelData data, const std::string& debugPath,
			std::string* error = nullptr);
		static bool AdoptWModel(PathId path, Ref<Mesh> mesh);

		static void ClearWModelCache();
		static bool EvictWModel(PathId path);

		bool HasSubmeshes() const { return !m_Submeshes.empty(); }
		const std::vector<MeshSubmesh>& GetSubmeshes() const { return m_Submeshes; }
		const std::vector<MeshRange>& GetMeshes() const { return m_Meshes; }
		const std::vector<MeshNode>& GetNodes() const { return m_Nodes; }
		const std::vector<std::string>& GetMaterialSlots() const { return m_MaterialSlots; }
		void SetMaterialSlot(size_t index, const std::string& path)
		{
			if (index < m_MaterialSlots.size())
				m_MaterialSlots[index] = path;
		}
		void SetMaterialSlots(std::vector<std::string> slots)
		{
			m_MaterialSlots = std::move(slots);
		}

		//
		const Asset::WModelData* GetSkinSourceData() const { return m_SkinSource.get(); }

	private:
		explicit Mesh(MeshDesc desc, MeshBounds bounds);
		Mesh(MeshDesc desc, MeshBounds bounds, std::vector<MeshSubmesh> submeshes,
			std::vector<MeshRange> meshes, std::vector<MeshNode> nodes, std::vector<std::string> materialSlots,
			Ref<const Asset::WModelData> skinSource);

		MeshDesc m_Desc;
		MeshBounds m_Bounds;
		std::vector<MeshSubmesh> m_Submeshes;
		std::vector<MeshRange> m_Meshes;
		std::vector<MeshNode> m_Nodes;
		std::vector<std::string> m_MaterialSlots;
		Ref<const Asset::WModelData> m_SkinSource;
	};
}
