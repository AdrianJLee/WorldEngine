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

	struct GpuVertexExt
	{
		glm::vec4 Tangent { 0.0f, 0.0f, 0.0f, 0.0f };
		glm::vec4 Color { 1.0f, 1.0f, 1.0f, 1.0f };
		glm::vec4 Joints1 { 0.0f };
		glm::vec4 Weights1 { 0.0f };
		glm::vec4 TexCoord1AndPad { 0.0f };
	};
	static_assert(sizeof(GpuVertexExt) == 80, "GpuVertexExt must be 80 bytes (std430 SSBO parity)");
	static_assert(offsetof(GpuVertexExt, Tangent) == 0, "GpuVertexExt.Tangent at 0");
	static_assert(offsetof(GpuVertexExt, Color) == 16, "GpuVertexExt.Color at 16");
	static_assert(offsetof(GpuVertexExt, Joints1) == 32, "GpuVertexExt.Joints1 at 32");
	static_assert(offsetof(GpuVertexExt, Weights1) == 48, "GpuVertexExt.Weights1 at 48");
	static_assert(offsetof(GpuVertexExt, TexCoord1AndPad) == 64, "GpuVertexExt.TexCoord1AndPad at 64");

	struct GpuMorphDelta
	{
		glm::vec4 DeltaPos { 0.0f };
		glm::vec4 DeltaNormal { 0.0f };
		glm::vec4 DeltaTangent { 0.0f };
	};
	static_assert(sizeof(GpuMorphDelta) == 48, "GpuMorphDelta must be 48 bytes (std430 SSBO parity)");
	static_assert(offsetof(GpuMorphDelta, DeltaPos) == 0, "GpuMorphDelta.DeltaPos at 0");
	static_assert(offsetof(GpuMorphDelta, DeltaNormal) == 16, "GpuMorphDelta.DeltaNormal at 16");
	static_assert(offsetof(GpuMorphDelta, DeltaTangent) == 32, "GpuMorphDelta.DeltaTangent at 32");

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
		uint32_t GetIndexCount() const { return m_StreamIndexCount ? m_StreamIndexCount : static_cast<uint32_t>(m_Desc.Indices.size()); }
		const MeshBounds& GetBounds() const { return m_Bounds; }

		static Ref<Mesh> CreateUnitCube(float size = 1.0f);
		static Ref<Mesh> CreateUnitPlane(float size = 1.0f);
		static Ref<Mesh> CreateUnitSphere(float size = 1.0f, uint32_t segments = 32, uint32_t rings = 16);

		static MeshVertexLayout MakeStandardLayout();
		static MeshVertexLayout MakeSkinnedLayout();
		static MeshBounds ComputeBounds(const MeshVertexLayout& layout, const std::vector<uint8_t>& vertexData);

		static Ref<Mesh> FindCachedWModel(const std::string& path);
		static Ref<Mesh> FindCachedWModel(PathId path);
		static bool IsWModelMissing(const std::string& path);
		static bool IsWModelMissing(PathId path);
		static Ref<Mesh> LoadWModel(const std::string& path, std::string* error = nullptr);
		static Ref<Mesh> LoadWModel(PathId path, std::string* error = nullptr);
		static Ref<Mesh> BuildFromWModel(Asset::WModelData data, const std::string& debugPath,
			std::string* error = nullptr);
		static bool AdoptWModel(PathId path, Ref<Mesh> mesh);

		bool UpdateMutableGeometry(std::vector<uint8_t> vertexData, const MeshBounds& bounds,
			std::vector<GpuVertexExt> vertexExt);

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
		const std::vector<GpuVertexExt>& GetVertexExt() const { return m_VertexExt; }
		bool HasVertexExt() const { return !m_VertexExt.empty(); }
		bool HasSkin8() const { return m_HasSkin8; }
		bool HasMorphTargets() const { return !m_MorphTargetNames.empty(); }
		uint32_t GetMorphTargetCount() const { return static_cast<uint32_t>(m_MorphTargetNames.size()); }
		const std::vector<std::string>& GetMorphTargetNames() const { return m_MorphTargetNames; }
		const std::vector<float>& GetDefaultMorphWeights() const { return m_DefaultMorphWeights; }
		const std::vector<GpuMorphDelta>& GetPackedMorphDeltas() const
		{
			return m_LocalVolumeSource ? m_LocalVolumeSource->m_PackedMorphDeltas : m_PackedMorphDeltas;
		}
		int32_t FindMorphTargetIndex(const std::string& name) const;

	private:
		// A streamed mesh has no CPU replica of the subdivided vertex or index buffers.
		// ClothRenderer owns both the RHI buffers and this mesh's Renderer3D registration.
		friend class ClothRenderer;
		friend class LocalVolumeSurface;
		explicit Mesh(MeshDesc desc, MeshBounds bounds, std::vector<GpuVertexExt> vertexExt = {});
		Mesh(MeshDesc desc, MeshBounds bounds, std::vector<MeshSubmesh> submeshes,
			std::vector<MeshRange> meshes, std::vector<MeshNode> nodes, std::vector<std::string> materialSlots,
			Ref<const Asset::WModelData> skinSource, std::vector<GpuVertexExt> vertexExt,
			bool hasSkin8, std::vector<std::string> morphTargetNames,
			std::vector<float> defaultMorphWeights, std::vector<GpuMorphDelta> packedMorphDeltas);

		MeshDesc m_Desc;
		MeshBounds m_Bounds;
		std::vector<MeshSubmesh> m_Submeshes;
		std::vector<MeshRange> m_Meshes;
		std::vector<MeshNode> m_Nodes;
		std::vector<std::string> m_MaterialSlots;
		Ref<const Asset::WModelData> m_SkinSource;
		std::vector<GpuVertexExt> m_VertexExt;
		bool m_HasSkin8 = false;
		std::vector<std::string> m_MorphTargetNames;
		std::vector<float> m_DefaultMorphWeights;
		std::vector<GpuMorphDelta> m_PackedMorphDeltas;
		uint32_t m_StreamVertexCount = 0;
		uint32_t m_StreamIndexCount = 0;
		// A volume instance owns its vertex streams, but all slots share the
		// original model's immutable morph table (targets x vertices).
		Ref<Mesh> m_LocalVolumeSource;
	};
}
