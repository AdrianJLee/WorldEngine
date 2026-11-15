#include "Renderer3D_Internal.h"

namespace World
{

using namespace Renderer3DDetail;


uint32_t Renderer3D::SubmitSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::vec4& baseColor, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId){
		return SubmitSkinnedInternal(mesh, submeshIndex, nullptr, &baseColor, transform, palette,
			paletteCount, entityId, /*shadow*/ false);
	}


uint32_t Renderer3D::SubmitShadowSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount){
		return SubmitSkinnedInternal(mesh, submeshIndex, nullptr, nullptr, transform, palette,
			paletteCount, -1, /*shadow*/ true);
	}


uint32_t Renderer3D::SubmitSkinnedInternal(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::vec4* baseColor, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId, bool shadow, bool reservedPalette){
		State& state = GetState();
		const Rhi::Handle<Rhi::Pipeline>& pipeline = shadow ? state.SkinnedShadowPipeline : state.SkinnedPipeline;
		if (!mesh || !state.CommandBuffer || !pipeline)
			return UINT32_MAX;
		if (!palette || paletteCount == 0 || paletteCount > MaxBonePalette)
			return UINT32_MAX;
		if (mesh->GetVertexLayoutId() != Mesh::kVertexLayoutSkinned)
			return UINT32_MAX;
		if (material && material->GetDesc().BlendMode == MaterialBlendMode::Transparent)
			return UINT32_MAX;
		const bool wholeMesh = submeshIndex == UINT32_MAX;
		if (!wholeMesh && submeshIndex >= mesh->GetSubmeshes().size())
			return UINT32_MAX;

		uint32_t& objectIndex = shadow ? state.ShadowObjectIndex : state.ObjectIndex;
		if (objectIndex >= kObjectsPerFrame)
		{
			state.Stats.DroppedObjects++;
			return UINT32_MAX;
		}
		if (!reservedPalette && state.PaletteCursor >= MaxSkinnedDrawsPerFrame)
		{
			state.Stats.DroppedObjects++;
			return UINT32_MAX;
		}

		uint32_t indexCount = mesh->GetIndexCount();
		uint32_t firstIndex = 0;
		if (!wholeMesh)
		{
			const MeshSubmesh& submesh = mesh->GetSubmeshes()[submeshIndex];
			indexCount = submesh.IndexCount;
			firstIndex = submesh.IndexOffset;
		}
		if (indexCount == 0)
			return UINT32_MAX;

		EnsureMeshBuffersFor(state, mesh);
		const auto cached = state.MeshCache.find(mesh.get());
		if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
			return UINT32_MAX;

		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		uint32_t paletteSlot = 0;
		if (reservedPalette)
		{
			paletteSlot = kPaletteReservedBase + objectIndex;
			if (paletteSlot >= kPaletteSlotCount)
				return UINT32_MAX;
		}
		else
			paletteSlot = state.PaletteCursor++;
		const uint32_t index = objectIndex++;
		DrawSkinnedObject(state, cached->second, transform, entityId, baseColor, palette, paletteCount, index,
			paletteSlot, indexCount, firstIndex, pipeline, material, slot, shadow);
		return index;
	}

}
