#include "Renderer3D_Internal.h"

namespace World
{

using namespace Renderer3DDetail;

void Renderer3D::SetNextDrawOptions(uint8_t skinningMode,
	const float* morphWeights, uint32_t morphWeightCount,
	const glm::mat4* prevModel,
	const glm::mat4* prevPalette, uint32_t prevPaletteCount)
{
	State& state = GetState();
	const uint8_t keepLodFade = state.NextDraw.Active ? state.NextDraw.LodFadeByte : 0u;
	state.NextDraw = {};
	state.NextDraw.Active = true;
	state.NextDraw.LodFadeByte = keepLodFade;
	state.NextDraw.SkinningMode = skinningMode;
	if (morphWeights && morphWeightCount > 0u)
	{
		const uint32_t clamped = std::min(morphWeightCount, MaxMorphTargets);
		state.NextDraw.MorphWeightCount = clamped;
		std::memcpy(state.NextDraw.MorphWeights, morphWeights, clamped * sizeof(float));
	}
	if (prevModel)
	{
		state.NextDraw.HasPrevModel = true;
		state.NextDraw.PrevModel = *prevModel;
	}
	if (prevPalette && prevPaletteCount > 0u)
	{
		state.NextDraw.PrevPalette = prevPalette;
		state.NextDraw.PrevPaletteCount = std::min(prevPaletteCount, MaxBonePalette);
	}
}

void Renderer3D::ClearNextDrawOptions()
{
	GetState().NextDraw = {};
}

void Renderer3D::SetNextDrawLodFade(uint8_t lodFadeByte)
{
	State& state = GetState();
	state.NextDraw.Active = true;
	state.NextDraw.LodFadeByte = lodFadeByte;
}

Rhi::Handle<Rhi::RenderPass> Renderer3D::GetVelocityRenderPass()
{
	return GetState().VelocityPass;
}

void Renderer3D::BeginVelocityPass(const glm::mat4& currJitteredVP,
	const glm::mat4& currUnjitteredVP, const glm::mat4& prevUnjitteredVP,
	const Rhi::Handle<Rhi::Framebuffer>& framebuffer,
	const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer,
	uint32_t width, uint32_t height)
{
	State& state = GetState();
	if (!commandBuffer || !framebuffer || !state.VelocityPass || !state.VelocityPipeline)
		return;
	const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
	struct VelocityCamData { glm::mat4 CurrJitteredVP; glm::mat4 CurrUnjitteredVP; glm::mat4 PrevUnjitteredVP; };
	const VelocityCamData camData { currJitteredVP, currUnjitteredVP, prevUnjitteredVP };
	state.BeginUploads();
	auto& cameras = state.VelocityCameras[slot];
	if (cameras.size() == state.VelocityView)
	{
		State::VelocityCamera next;
		Rhi::BufferDesc desc;
		desc.Size = sizeof(camData);
		desc.Usage = Rhi::BufferUsageUniform;
		desc.Memory = Rhi::MemoryHint::HostVisible;
		desc.DebugName = "Renderer3D.VelocityCamUBO";
		next.Buffer = Renderer::GetDevice()->CreateBuffer(desc);
		next.Set = Renderer::GetDevice()->CreateDescriptorSet(state.VelocityCameraLayout);
		if (!next.Buffer || !next.Set) return;
		next.Set->Update({ { 0, 0, Rhi::DescriptorType::UniformBuffer, next.Buffer, 0, 0, nullptr, nullptr } });
		cameras.push_back(std::move(next));
	}
	const auto& camera = cameras[state.VelocityView++];
	camera.Buffer->SetData(&camData, sizeof(camData));
	state.CommandBuffer = commandBuffer;
	// GL uses command clear values. An implicit (0,0) is valid stationary
	// motion and would suppress camera reprojection outside moving objects.
	commandBuffer->BeginRenderPass(state.VelocityPass, framebuffer,
		{ state.VelocityPass->GetDesc().Attachments[0].Clear });
	commandBuffer->SetViewport({ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f });
	commandBuffer->SetScissor({ 0, 0, width, height });
	commandBuffer->BindDescriptorSet(camera.Set, 0);
}

void Renderer3D::SubmitVelocity(const Ref<Mesh>& mesh, uint32_t submeshIndex,
	const glm::mat4& currModel, const glm::mat4& prevModel,
	const float* morphWeights, uint32_t morphWeightCount)
{
	State& state = GetState();
	if (!mesh || !state.CommandBuffer || !state.VelocityPipeline)
		return;
	if (state.VelocityObjectIndex >= kObjectsPerFrame)
		return;
	const bool wholeMesh = submeshIndex == UINT32_MAX;
	if (!wholeMesh && submeshIndex >= mesh->GetSubmeshes().size())
		return;
	EnsureMeshBuffersFor(state, mesh);
	const auto cached = state.MeshCache.find(mesh.get());
	if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
		return;
	const uint32_t indexCount = wholeMesh ? cached->second.IndexCount : mesh->GetSubmeshes()[submeshIndex].IndexCount;
	const uint32_t firstIndex = wholeMesh ? 0u : mesh->GetSubmeshes()[submeshIndex].IndexOffset;
	if (indexCount == 0u) return;

	const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
	const uint32_t idx = state.VelocityObjectIndex++;
	ObjectUniforms u;
	u.Model = currModel;
	u.PrevModel = prevModel;
	FillMaterialObjectUniforms(u, nullptr, nullptr, cached->second, false, 0);
	MorphUniforms morphU;
	bool hasMorph = false;
	if (morphWeights && morphWeightCount > 0u && cached->second.MorphTargetCount > 0u && cached->second.MorphDeltaBuffer)
	{
		const uint32_t tc = std::min({ cached->second.MorphTargetCount, morphWeightCount, MaxMorphTargets });
		for (uint32_t i = 0; i < tc; ++i)
		{
			morphU.Weights[i >> 2u][i & 3u] = morphWeights[i];
			if (std::fabs(morphWeights[i]) > 1e-5f) hasMorph = true;
		}
		if (hasMorph) morphU.MorphInfo = glm::uvec4(tc, cached->second.VertexCount, 0u, 0u);
	}
	WriteObjectUniformsEx(state, slot, idx, u, state.VelocityUniformBuffers[slot][idx],
		state.VelocityObjectSets[slot][idx], state.DefaultPaletteBuffer,
		state.SurfaceDefaultParamBuffer, &cached->second, hasMorph ? &morphU : nullptr);

	state.CommandBuffer->BindPipeline(cached->second.ClothHistory && state.VelocityClothPipeline
		? state.VelocityClothPipeline : state.VelocityPipeline);
	state.CommandBuffer->BindDescriptorSet(state.VelocityObjectSets[slot][idx], 1);
	state.CommandBuffer->BindVertexBuffer(0, cached->second.VertexBuffer);
	state.CommandBuffer->BindIndexBuffer(cached->second.IndexBuffer);
	state.CommandBuffer->DrawIndexed(indexCount, 1, firstIndex);
}

void Renderer3D::SubmitVelocitySkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex,
	const glm::mat4& currModel, const glm::mat4& prevModel,
	const glm::mat4* currPalette, uint32_t currPaletteCount,
	const glm::mat4* prevPalette, uint32_t prevPaletteCount,
	const float* morphWeights, uint32_t morphWeightCount)
{
	State& state = GetState();
	if (!mesh || !state.CommandBuffer || !state.VelocitySkinnedPipeline)
		return;
	if (!currPalette || currPaletteCount == 0u || currPaletteCount > MaxBonePalette)
		return;
	if (mesh->GetVertexLayoutId() != Mesh::kVertexLayoutSkinned)
		return;
	if (state.VelocityObjectIndex >= kObjectsPerFrame)
		return;
	const bool wholeMesh = submeshIndex == UINT32_MAX;
	if (!wholeMesh && submeshIndex >= mesh->GetSubmeshes().size())
		return;
	EnsureMeshBuffersFor(state, mesh);
	const auto cached = state.MeshCache.find(mesh.get());
	if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
		return;
	const uint32_t indexCount = wholeMesh ? cached->second.IndexCount : mesh->GetSubmeshes()[submeshIndex].IndexCount;
	const uint32_t firstIndex = wholeMesh ? 0u : mesh->GetSubmeshes()[submeshIndex].IndexOffset;
	if (indexCount == 0u) return;

	const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
	uint32_t palSlot = 0;
	if (!AcquireBonePaletteSlot(state, slot, currPalette, currPaletteCount, prevPalette, prevPaletteCount, palSlot))
		return;
	const uint32_t idx = state.VelocityObjectIndex++;
	Rhi::Handle<Rhi::Buffer>& boneBuf = state.PaletteBuffers[slot][palSlot];

	ObjectUniforms u;
	u.Model = currModel;
	u.PrevModel = prevModel;
	FillMaterialObjectUniforms(u, nullptr, nullptr, cached->second, false, 0);
	MorphUniforms morphU;
	bool hasMorph = false;
	if (morphWeights && morphWeightCount > 0u && cached->second.MorphTargetCount > 0u && cached->second.MorphDeltaBuffer)
	{
		const uint32_t tc = std::min({ cached->second.MorphTargetCount, morphWeightCount, MaxMorphTargets });
		for (uint32_t i = 0; i < tc; ++i)
		{
			morphU.Weights[i >> 2u][i & 3u] = morphWeights[i];
			if (std::fabs(morphWeights[i]) > 1e-5f) hasMorph = true;
		}
		if (hasMorph) morphU.MorphInfo = glm::uvec4(tc, cached->second.VertexCount, 0u, 0u);
	}
	WriteObjectUniformsEx(state, slot, idx, u, state.VelocityUniformBuffers[slot][idx],
		state.VelocityObjectSets[slot][idx], boneBuf,
		state.SurfaceDefaultParamBuffer, &cached->second, hasMorph ? &morphU : nullptr);

	state.CommandBuffer->BindPipeline(state.VelocitySkinnedPipeline);
	state.CommandBuffer->BindDescriptorSet(state.VelocityObjectSets[slot][idx], 1);
	state.CommandBuffer->BindVertexBuffer(0, cached->second.VertexBuffer);
	state.CommandBuffer->BindIndexBuffer(cached->second.IndexBuffer);
	state.CommandBuffer->DrawIndexed(indexCount, 1, firstIndex);
}

void Renderer3D::EndVelocityPass()
{
	State& state = GetState();
	if (state.CommandBuffer)
		state.CommandBuffer->EndRenderPass();
	state.CommandBuffer = nullptr;
}

uint32_t Renderer3D::SubmitSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::vec4& baseColor, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId){
		return SubmitSkinnedInternal(mesh, submeshIndex, nullptr, &baseColor, transform, palette,
			paletteCount, entityId, /*shadow*/ false);
	}

uint32_t Renderer3D::SubmitShadowSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount){
		return SubmitSkinnedInternal(mesh, submeshIndex, nullptr, nullptr, transform, palette,
			paletteCount, -1, /*shadow*/ true);
	}

uint32_t Renderer3D::SubmitShadowSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount){
		return SubmitSkinnedInternal(mesh, submeshIndex, material, nullptr, transform, palette,
			paletteCount, -1, /*shadow*/ true);
	}

uint32_t Renderer3D::SubmitSkinnedInternal(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::vec4* baseColor, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId, bool shadow, bool reservedPalette){
		State& state = GetState();
		const bool isAdditive = !shadow && material && material->GetDesc().BlendMode == MaterialBlendMode::Additive;
		const bool isTransparent = !shadow && material && material->GetDesc().BlendMode == MaterialBlendMode::Transparent;
		const bool doubleSided = material && material->GetDesc().DoubleSided;
		const Rhi::Handle<Rhi::Pipeline>& pipeline = shadow
			? ((doubleSided && state.SkinnedShadowPipelineDoubleSided) ? state.SkinnedShadowPipelineDoubleSided : state.SkinnedShadowPipeline)
			: (isAdditive
				? ((doubleSided && state.SkinnedAdditivePipelineDoubleSided) ? state.SkinnedAdditivePipelineDoubleSided : state.SkinnedAdditivePipeline)
				: (isTransparent
					? ((doubleSided && state.SkinnedTransparentPipelineDoubleSided) ? state.SkinnedTransparentPipelineDoubleSided : state.SkinnedTransparentPipeline)
					: ((doubleSided && state.SkinnedPipelineDoubleSided) ? state.SkinnedPipelineDoubleSided : state.SkinnedPipeline)));
		if (!mesh || !state.CommandBuffer || !pipeline)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}
		if (!palette || paletteCount == 0 || paletteCount > MaxBonePalette)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}
		if (mesh->GetVertexLayoutId() != Mesh::kVertexLayoutSkinned)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}
		const bool wholeMesh = submeshIndex == UINT32_MAX;
		if (!wholeMesh && submeshIndex >= mesh->GetSubmeshes().size())
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}

		uint32_t& objectIndex = shadow ? state.ShadowObjectIndex : state.ObjectIndex;
		if (objectIndex >= (shadow ? kShadowUploads : kObjectsPerFrame))
		{
			state.Stats.DroppedObjects++;
			state.NextDraw = {};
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
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}

		EnsureMeshBuffersFor(state, mesh);
		const auto cached = state.MeshCache.find(mesh.get());
		if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}

		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		uint32_t paletteSlot = 0;
		bool uploadBones = true;
		if (reservedPalette)
		{
			paletteSlot = kPaletteReservedBase + objectIndex;
			if (paletteSlot >= kPaletteSlotCount)
			{
				state.NextDraw = {};
				return UINT32_MAX;
			}
		}
		else
		{
			const glm::mat4* prevPal = state.NextDraw.Active ? state.NextDraw.PrevPalette : nullptr;
			const uint32_t prevPalCount = state.NextDraw.Active ? state.NextDraw.PrevPaletteCount : 0u;
			if (!AcquireBonePaletteSlot(state, slot, palette, paletteCount, prevPal, prevPalCount, paletteSlot))
			{
				state.Stats.DroppedObjects++;
				state.NextDraw = {};
				return UINT32_MAX;
			}
			uploadBones = false;
		}
		const uint32_t index = objectIndex++;
		DrawSkinnedObject(state, cached->second, transform, entityId, baseColor, palette, paletteCount, index,
			paletteSlot, indexCount, firstIndex, pipeline, material, slot, shadow, uploadBones);
		return index;
	}

}
