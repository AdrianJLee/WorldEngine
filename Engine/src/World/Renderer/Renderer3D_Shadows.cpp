#include "Renderer3D_Internal.h"

namespace World
{

using namespace Renderer3DDetail;

namespace Renderer3DDetail
{

void FillMaterialObjectUniforms(ObjectUniforms& uniforms, const MaterialDesc* desc,
	const glm::vec4* fallbackColor, const MeshGpu& meshGpu, bool useDqs, uint8_t lodFadeByte,
	bool hasActiveMorph, float maxActiveMorphWeight)
{
	int32_t meshFlags = 0;
	if (meshGpu.VertexExtBuffer && meshGpu.VertexCount > 0u)
		meshFlags |= 1;
	if (useDqs)
		meshFlags |= 2;
	if (meshGpu.HasSkin8)
		meshFlags |= 4;
	// Cloth is never skinned here. The spare secondary joint lane holds previous
	// rendered positions. Bit 17 is outside the shading model and LOD bit fields.
	if (meshGpu.ClothHistory && meshGpu.VertexExtBuffer)
		meshFlags |= (1 << 17);
	meshFlags |= (static_cast<int32_t>(lodFadeByte) << 8);

	if (desc)
	{
		if (desc->BlendMode == MaterialBlendMode::Masked)
			meshFlags |= 8;
		const uint32_t smBits = static_cast<uint32_t>(desc->ShadingModel);
		meshFlags |= static_cast<int32_t>((smBits & 3u) << 4);
		if ((smBits & 4u) != 0u)
			meshFlags |= (1 << 16);
		uniforms.BaseColor = desc->BaseColor;
		uniforms.MetallicRoughness = {
			desc->Metallic, desc->Roughness, desc->Subsurface, desc->Anisotropy };
		uniforms.Emissive = {
			desc->Emissive.x, desc->Emissive.y, desc->Emissive.z, desc->Sheen };
		uniforms.Flags = {
			desc->AlbedoTexture.empty() ? 0.0f : 1.0f,
			desc->NormalTexture.empty() ? 0.0f : 1.0f,
			desc->DoubleSided ? 1.0f : 0.0f,
			NormalBc5Flag(desc) };
		uniforms.MaterialEx0 = {
			desc->ClearCoat, desc->ClearCoatRoughness, desc->HeightScale, desc->AlphaCutoff };
		uniforms.SubsurfaceColor = {
			desc->SubsurfaceColor.x, desc->SubsurfaceColor.y, desc->SubsurfaceColor.z, desc->OcclusionStrength };
		uniforms.TexFlagsEx = {
			desc->MetallicRoughnessTexture.empty() ? 0.0f : 1.0f,
			desc->OcclusionTexture.empty() ? 0.0f : 1.0f,
			desc->EmissiveTexture.empty() ? 0.0f : 1.0f,
			desc->HeightTexture.empty() ? 0.0f : 1.0f };
		if (!desc->WrinkleNormalTexture.empty())
		{
			meshFlags |= 64;
			if (WrinkleNormalBc5Flag(desc) > 0.5f)
				meshFlags |= 128;
		}
		const float baseWrinkle = std::max(0.0f, desc->WrinkleStrength);
		const float morphWeight = std::clamp(maxActiveMorphWeight, 0.0f, 1.0f);
		const float effectiveWrinkle = (hasActiveMorph && baseWrinkle > 0.0f)
			? (baseWrinkle * morphWeight)
			: 0.0f;
		uniforms.MaterialEx1 = {
			desc->SssScatterRadius,
			desc->IrisRefractionDepth,
			desc->IrisLimbusDarkening,
			effectiveWrinkle };
		// Skin/eye channels have no meaning on default-lit woven fabric. Leave
		// authored normal/height maps and custom material shaders in full control.
		if (meshGpu.ClothHistory && meshGpu.ClothWeave.x > 0.0f && meshGpu.ClothWeave.y > 0.0f &&
			meshGpu.ClothWeave.z > 0.0f && desc->ShaderPath.empty() &&
			desc->ShadingModel == MaterialShadingModel::DefaultLit &&
			desc->NormalTexture.empty() && desc->HeightTexture.empty())
		{
			meshFlags |= (1 << 18);
			uniforms.MaterialEx1 = meshGpu.ClothWeave;
		}
	}
	else
	{
		uniforms.BaseColor = fallbackColor ? *fallbackColor : glm::vec4(1.0f);
		uniforms.MetallicRoughness = { 0.0f, 0.5f, 0.0f, 0.0f };
		uniforms.Emissive = { 0.0f, 0.0f, 0.0f, 0.0f };
		uniforms.Flags = { 0.0f, 0.0f, fallbackColor ? 1.0f : 0.0f, 0.0f };
		uniforms.MaterialEx0 = { 0.0f, 0.08f, 0.0f, 0.5f };
		uniforms.SubsurfaceColor = { 1.0f, 0.86f, 0.72f, 1.0f };
		uniforms.TexFlagsEx = { 0.0f, 0.0f, 0.0f, 0.0f };
		uniforms.MaterialEx1 = { 0.35f, 0.12f, 0.45f, 0.0f };
	}
	uniforms.EntityId.z = meshFlags;
	uniforms.EntityId.w = static_cast<int32_t>(meshGpu.VertexCount);
}

void WriteObjectUniformsEx(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms,
	Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set,
	const Rhi::Handle<Rhi::Buffer>& boneBuffer, const Rhi::Handle<Rhi::Buffer>& paramBuffer,
	const MeshGpu* meshGpu, const MorphUniforms* morphUniforms)
{
	if (!buffer)
	{
		Rhi::BufferDesc uniformDesc;
		uniformDesc.Size = sizeof(ObjectUniforms);
		uniformDesc.Usage = Rhi::BufferUsageUniform;
		uniformDesc.Memory = Rhi::MemoryHint::HostVisible;
		uniformDesc.DebugName = "Renderer3D.ObjectUBO";
		buffer = Renderer::GetDevice()->CreateBuffer(uniformDesc);
	}
	if (!set)
		set = Renderer::GetDevice()->CreateDescriptorSet(state.ObjectLayout);
	ObjectUniforms copy = uniforms;
	if (&buffer >= &state.ShadowUniformBuffers[0][0] && &buffer <= &state.ShadowUniformBuffers[Renderer::FramesInFlight - 1][kObjectsPerFrame - 1])
	{
		copy.EntityId.y = static_cast<int32_t>(state.CurrentShadowCascade);
	}
	buffer->SetData(&copy, sizeof(copy));

	Rhi::Handle<Rhi::Buffer> morphUbo = state.DefaultMorphUniformBuffer;
	if (morphUniforms && morphUniforms->MorphInfo.x > 0u && index < kObjectsPerFrame)
	{
		Rhi::Handle<Rhi::Buffer>& slotMorphBuf = state.MorphUniformBuffers[slot % Renderer::FramesInFlight][index];
		if (!slotMorphBuf)
		{
			Rhi::BufferDesc md;
			md.Size = sizeof(MorphUniforms);
			md.Usage = Rhi::BufferUsageUniform;
			md.Memory = Rhi::MemoryHint::HostVisible;
			md.DebugName = "Renderer3D.MorphUBO";
			slotMorphBuf = Renderer::GetDevice()->CreateBuffer(md);
		}
		if (slotMorphBuf)
		{
			slotMorphBuf->SetData(morphUniforms, sizeof(MorphUniforms));
			morphUbo = slotMorphBuf;
		}
	}

	Rhi::DescriptorWrite write;
	write.Binding = 1;
	write.Type = Rhi::DescriptorType::UniformBuffer;
	write.Buffer = buffer;

	Rhi::DescriptorWrite bones;
	bones.Binding = 3;
	bones.Type = Rhi::DescriptorType::StorageBuffer;
	bones.Buffer = boneBuffer ? boneBuffer : state.DefaultPaletteBuffer;

	Rhi::DescriptorWrite params;
	params.Binding = 4;
	params.Type = Rhi::DescriptorType::UniformBuffer;
	params.Buffer = paramBuffer ? paramBuffer : state.SurfaceDefaultParamBuffer;

	Rhi::DescriptorWrite vertExt;
	vertExt.Binding = 8;
	vertExt.Type = Rhi::DescriptorType::StorageBuffer;
	vertExt.Buffer = (meshGpu && meshGpu->VertexExtBuffer) ? meshGpu->VertexExtBuffer : state.DefaultVertexExtBuffer;

	Rhi::DescriptorWrite morphDeltas;
	morphDeltas.Binding = 9;
	morphDeltas.Type = Rhi::DescriptorType::StorageBuffer;
	morphDeltas.Buffer = (meshGpu && meshGpu->MorphDeltaBuffer) ? meshGpu->MorphDeltaBuffer : state.DefaultMorphDeltaBuffer;

	Rhi::DescriptorWrite morphUboWrite;
	morphUboWrite.Binding = 10;
	morphUboWrite.Type = Rhi::DescriptorType::UniformBuffer;
	morphUboWrite.Buffer = morphUbo;

	set->Update({ write, bones, params, vertExt, morphDeltas, morphUboWrite });
}

void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set, Rhi::Handle<Rhi::Buffer>& boneBuffer, const Rhi::Handle<Rhi::Buffer>& paramBuffer){
			WriteObjectUniformsEx(state, slot, index, uniforms, buffer, set, boneBuffer, paramBuffer, nullptr, nullptr);
		}


void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set, Rhi::Handle<Rhi::Buffer>& boneBuffer){
			WriteObjectUniforms(state, slot, index, uniforms, buffer, set, boneBuffer,
				state.SurfaceDefaultParamBuffer);
		}


void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set){
			Rhi::Handle<Rhi::Buffer> noPalette;
			WriteObjectUniforms(state, slot, index, uniforms, buffer, set, noPalette);
		}


void WriteBoneUniforms(State& state, uint32_t slot, const glm::mat4* palette, uint32_t paletteCount, Rhi::Handle<Rhi::Buffer>& buffer, const glm::mat4* prevPalette, uint32_t prevPaletteCount){
			if (!buffer)
			{
				Rhi::BufferDesc desc;
				desc.Size = sizeof(BoneUniforms);
				desc.Usage = Rhi::BufferUsageStorage;
				desc.Memory = Rhi::MemoryHint::HostVisible;
				desc.DebugName = "Renderer3D.BoneSSBO";
				buffer = Renderer::GetDevice()->CreateBuffer(desc);
			}
			if (!buffer || !palette || paletteCount == 0u)
				return;
			static thread_local std::vector<GpuSkinBone> packed(Renderer3D::MaxBonePalette);
			const uint32_t clampedCount = std::min(paletteCount, Renderer3D::MaxBonePalette);
			for (uint32_t bone = 0; bone < clampedCount; ++bone)
			{
				const glm::mat4& prevM = (prevPalette && bone < prevPaletteCount) ? prevPalette[bone] : palette[bone];
				packed[bone] = BuildGpuSkinBone(palette[bone], prevM);
			}
			const GpuSkinBone& lastBone = packed[clampedCount - 1];
			for (uint32_t bone = clampedCount; bone < Renderer3D::MaxBonePalette; ++bone)
				packed[bone] = lastBone;
			buffer->SetData(packed.data(), packed.size() * sizeof(GpuSkinBone));
			(void)state; (void)slot;
		}

bool AcquireBonePaletteSlot(State& state, uint32_t slot, const glm::mat4* palette, uint32_t paletteCount,
	const glm::mat4* prevPalette, uint32_t prevPaletteCount, uint32_t& outPaletteSlot)
{
	if (state.PaletteCursor == 0)
		state.FramePaletteCache.clear();
	const uint32_t clampedCurr = std::min(paletteCount, Renderer3D::MaxBonePalette);
	const uint32_t clampedPrev = prevPalette ? std::min(prevPaletteCount, Renderer3D::MaxBonePalette) : 0u;
	for (const State::FramePaletteEntry& entry : state.FramePaletteCache)
	{
		if (entry.Curr == palette && entry.CurrCount == clampedCurr
			&& entry.Prev == prevPalette && entry.PrevCount == clampedPrev)
		{
			const bool currMatch = (clampedCurr == 0u)
				|| (entry.CurrCopy.size() == clampedCurr
					&& std::memcmp(entry.CurrCopy.data(), palette, clampedCurr * sizeof(glm::mat4)) == 0);
			const bool prevMatch = (clampedPrev == 0u)
				|| (entry.PrevCopy.size() == clampedPrev
					&& std::memcmp(entry.PrevCopy.data(), prevPalette, clampedPrev * sizeof(glm::mat4)) == 0);
			if (currMatch && prevMatch)
			{
				Rhi::Handle<Rhi::Buffer>& existingBuf = state.PaletteBuffers[slot][entry.Slot];
				if (existingBuf)
				{
					outPaletteSlot = entry.Slot;
					return true;
				}
			}
		}
	}
	if (state.PaletteCursor >= Renderer3D::MaxSkinnedDrawsPerFrame)
		return false;
	const uint32_t palSlot = state.PaletteCursor++;
	Rhi::Handle<Rhi::Buffer>& boneBuf = state.PaletteBuffers[slot][palSlot];
	WriteBoneUniforms(state, slot, palette, paletteCount, boneBuf, prevPalette, prevPaletteCount);
	State::FramePaletteEntry entry;
	entry.Curr = palette;
	entry.CurrCount = clampedCurr;
	entry.Prev = prevPalette;
	entry.PrevCount = clampedPrev;
	entry.Slot = palSlot;
	if (clampedCurr > 0u && palette)
		entry.CurrCopy.assign(palette, palette + clampedCurr);
	if (clampedPrev > 0u && prevPalette)
		entry.PrevCopy.assign(prevPalette, prevPalette + clampedPrev);
	state.FramePaletteCache.push_back(std::move(entry));
	outPaletteSlot = palSlot;
	return true;
}


void BindObject(State& state, uint32_t slot, uint32_t index, const MeshGpu& mesh, const Rhi::Handle<Rhi::Pipeline>& pipeline, const Rhi::Handle<Rhi::DescriptorSet>& objectSet, const Rhi::Handle<Rhi::DescriptorSet>& materialSet, uint32_t indexCount, uint32_t firstIndex){
			state.CommandBuffer->BindPipeline(pipeline);
			state.CommandBuffer->BindDescriptorSet(objectSet, 1);
			if (materialSet)
				state.CommandBuffer->BindDescriptorSet(materialSet, 2);
			else if (state.DefaultMaterialSets[slot % Renderer::FramesInFlight])
				state.CommandBuffer->BindDescriptorSet(state.DefaultMaterialSets[slot % Renderer::FramesInFlight], 2);
			state.CommandBuffer->BindVertexBuffer(0, mesh.VertexBuffer);
			state.CommandBuffer->BindIndexBuffer(mesh.IndexBuffer);
			state.CommandBuffer->DrawIndexed(indexCount, 1, firstIndex);
			state.Stats.DrawCalls++;
			state.Stats.Triangles += indexCount / 3;
			(void)slot; (void)index;
		}


		//

uint32_t SurfaceNeededBindings(const MaterialParamLayout& layout, bool hasLayout){
			uint32_t mask = (1u << 1) | (1u << 2);
			if (!hasLayout)
				return mask;
			for (const MaterialParamTextureSlot& slot : layout.Textures)
			{
				if (slot.Set == 2 && slot.Binding < 32)
					mask |= (1u << slot.Binding);
			}
			return mask;
		}

}

uint32_t Renderer3D::ReloadShaders(std::string* error){
		WLD_TRACE_FUNCTION();
		State& state = GetState();
		if (!Renderer::GetDevice() || !state.RenderPass || !state.ShadowPass
			|| !state.ObjectLayout || !state.MaterialLayout)
		{
			if (error) *error = "Renderer3D is not initialized";
			return 0;
		}

		const Rhi::FrontFace frontFace = Renderer::GetBackendName() == "vulkan"
			? Rhi::FrontFace::Clockwise : Rhi::FrontFace::CounterClockwise;
		const Rhi::SampleCount sceneSamples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());

		EnginePipelineSet pipelines;
		std::string reason;
		if (!CreateEnginePipelines(state, frontFace, sceneSamples, /*reload*/ true, pipelines, &reason))
		{
			if (error) *error = reason.empty() ? std::string("engine pipeline rebuild failed") : reason;
			return 0;
		}

		const Rhi::Handle<Rhi::Pipeline> oldSolid = state.Pipeline;
		const Rhi::Handle<Rhi::Pipeline> oldSolidDs = state.PipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldCloth = state.ClothOpaquePipeline;
		const Rhi::Handle<Rhi::Pipeline> oldInstanced = state.InstancedPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldInstancedDs = state.InstancedPipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldTransparent = state.TransparentPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldTransparentDs = state.TransparentPipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldAdditive = state.AdditivePipeline;
		const Rhi::Handle<Rhi::Pipeline> oldAdditiveDs = state.AdditivePipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldShadow = state.ShadowPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldShadowDs = state.ShadowPipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldInstancedShadow = state.InstancedShadowPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldInstancedShadowDs = state.InstancedShadowPipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldSkinned = state.SkinnedPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldSkinnedDs = state.SkinnedPipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldSkinnedTransparent = state.SkinnedTransparentPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldSkinnedTransparentDs = state.SkinnedTransparentPipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldSkinnedAdditive = state.SkinnedAdditivePipeline;
		const Rhi::Handle<Rhi::Pipeline> oldSkinnedAdditiveDs = state.SkinnedAdditivePipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldSkinnedShadow = state.SkinnedShadowPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldSkinnedShadowDs = state.SkinnedShadowPipelineDoubleSided;
		const Rhi::Handle<Rhi::Pipeline> oldVel = state.VelocityPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldVelCloth = state.VelocityClothPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldVelSkinned = state.VelocitySkinnedPipeline;
		state.Pipeline = pipelines.Solid;
		state.PipelineDoubleSided = pipelines.SolidDoubleSided;
		state.ClothOpaquePipeline = pipelines.ClothOpaque;
		state.InstancedPipeline = pipelines.Instanced;
		state.InstancedPipelineDoubleSided = pipelines.InstancedDoubleSided;
		state.TransparentPipeline = pipelines.Transparent;
		state.TransparentPipelineDoubleSided = pipelines.TransparentDoubleSided;
		state.AdditivePipeline = pipelines.Additive;
		state.AdditivePipelineDoubleSided = pipelines.AdditiveDoubleSided;
		state.ShadowPipeline = pipelines.Shadow;
		state.ShadowPipelineDoubleSided = pipelines.ShadowDoubleSided;
		state.InstancedShadowPipeline = pipelines.InstancedShadow;
		state.InstancedShadowPipelineDoubleSided = pipelines.InstancedShadowDoubleSided;
		state.SkinnedPipeline = pipelines.Skinned;
		state.SkinnedPipelineDoubleSided = pipelines.SkinnedDoubleSided;
		state.SkinnedTransparentPipeline = pipelines.SkinnedTransparent;
		state.SkinnedTransparentPipelineDoubleSided = pipelines.SkinnedTransparentDoubleSided;
		state.SkinnedAdditivePipeline = pipelines.SkinnedAdditive;
		state.SkinnedAdditivePipelineDoubleSided = pipelines.SkinnedAdditiveDoubleSided;
		state.SkinnedShadowPipeline = pipelines.SkinnedShadow;
		state.SkinnedShadowPipelineDoubleSided = pipelines.SkinnedShadowDoubleSided;
		if (pipelines.Velocity) state.VelocityPipeline = pipelines.Velocity;
		if (pipelines.VelocityCloth) state.VelocityClothPipeline = pipelines.VelocityCloth;
		if (pipelines.VelocitySkinned) state.VelocitySkinnedPipeline = pipelines.VelocitySkinned;
		Renderer::QueueRelease([oldSolid, oldSolidDs, oldCloth, oldInstanced, oldInstancedDs, oldTransparent, oldTransparentDs,
			oldAdditive, oldAdditiveDs, oldShadow, oldShadowDs, oldInstancedShadow, oldInstancedShadowDs,
			oldSkinned, oldSkinnedDs, oldSkinnedTransparent, oldSkinnedTransparentDs,
			oldSkinnedAdditive, oldSkinnedAdditiveDs, oldSkinnedShadow, oldSkinnedShadowDs, oldVel, oldVelCloth, oldVelSkinned]() {});
		return 9;
	}


void Renderer3D::PurgeMeshGpu(const Mesh* mesh)
{
	if (!mesh)
		return;
	State& state = GetState();
	const auto found = state.MeshCache.find(mesh);
	if (found == state.MeshCache.end())
		return;

	MeshGpu gpu = std::move(found->second);
	state.MeshCache.erase(found);
	Renderer::QueueRelease([gpu]() mutable
	{
		gpu.VertexBuffer = nullptr;
		gpu.IndexBuffer = nullptr;
		gpu.VertexExtBuffer = nullptr;
		gpu.MorphDeltaBuffer = nullptr;
		gpu.Owner.reset();
	});
}

void Renderer3D::Shutdown(){
		State& state = GetState();
		for (auto& slot : state.ObjectUniformBuffers)
			for (Rhi::Handle<Rhi::Buffer>& buffer : slot)
				buffer = nullptr;
		for (auto& slot : state.ObjectSets)
			for (Rhi::Handle<Rhi::DescriptorSet>& set : slot)
				set = nullptr;
		for (auto& slot : state.ShadowUniformBuffers)
			for (Rhi::Handle<Rhi::Buffer>& buffer : slot)
				buffer = nullptr;
		for (auto& slot : state.ShadowObjectSets)
			for (Rhi::Handle<Rhi::DescriptorSet>& set : slot)
				set = nullptr;
		state.ShadowObjectIndex = 0;
		state.DefaultLightBuffer = nullptr;
		state.DefaultDynamicLightsBuffer = nullptr;
		state.DefaultLocalShadowBuffer = nullptr;
		state.DefaultGIProbeVolumesBuffer = nullptr;
		state.DefaultGIProbeGridBuffer = nullptr;
		state.DefaultClusterGridBuffer = nullptr;
		state.DefaultFlatNormalTexture = nullptr;
		for (Rhi::Handle<Rhi::DescriptorSet>& set : state.DefaultMaterialSets)
			set = nullptr;
		state.MeshCache.clear();
		state.MaterialCache.clear();
		TextureLibrary::Get().Clear();
		state.Pipeline = nullptr;
		state.PipelineDoubleSided = nullptr;
		state.ClothOpaquePipeline = nullptr;
		state.TransparentPipeline = nullptr;
		state.TransparentPipelineDoubleSided = nullptr;
		state.AdditivePipeline = nullptr;
		state.AdditivePipelineDoubleSided = nullptr;
		state.InstancedPipeline = nullptr;
		state.InstancedPipelineDoubleSided = nullptr;
		state.InstancedShadowPipeline = nullptr;
		state.InstancedShadowPipelineDoubleSided = nullptr;
		for (Rhi::Handle<Rhi::Buffer>& buffer : state.InstanceBuffers)
			buffer = nullptr;
		state.InstanceCursor = 0;
		state.SkinnedPipeline = nullptr;
		state.SkinnedPipelineDoubleSided = nullptr;
		state.SkinnedTransparentPipeline = nullptr;
		state.SkinnedTransparentPipelineDoubleSided = nullptr;
		state.SkinnedAdditivePipeline = nullptr;
		state.SkinnedAdditivePipelineDoubleSided = nullptr;
		state.SkinnedShadowPipeline = nullptr;
		state.SkinnedShadowPipelineDoubleSided = nullptr;
		state.VelocityPipeline = nullptr;
		state.VelocityClothPipeline = nullptr;
		state.VelocitySkinnedPipeline = nullptr;
		state.VelocityPass = nullptr;
		state.VelocityCameraLayout = nullptr;
		for (auto& b : state.VelocityCameraBuffers) b = nullptr;
		for (auto& ds : state.VelocityCameraSets) ds = nullptr;
		for (auto& slot : state.VelocityUniformBuffers)
			for (auto& b : slot) b = nullptr;
		for (auto& slot : state.VelocityObjectSets)
			for (auto& ds : slot) ds = nullptr;
		state.VelocityObjectIndex = 0;
		state.DefaultPaletteBuffer = nullptr;
		state.DefaultVertexExtBuffer = nullptr;
		state.DefaultMorphDeltaBuffer = nullptr;
		state.DefaultMorphUniformBuffer = nullptr;
		for (auto& slot : state.MorphUniformBuffers)
			for (Rhi::Handle<Rhi::Buffer>& buffer : slot)
				buffer = nullptr;
		state.NextDraw = {};
		for (auto& slot : state.PaletteBuffers)
			for (Rhi::Handle<Rhi::Buffer>& buffer : slot)
				buffer = nullptr;
		state.PaletteCursor = 0;
		state.FramePaletteCache.clear();
		state.LastShadowPassCmd = nullptr;
		state.LastShadowPassFrame = UINT64_MAX;
		state.ShadowPipeline = nullptr;
		state.ShadowPipelineDoubleSided = nullptr;
		state.ShadowFramebuffer = nullptr;
		state.LocalShadowFramebuffer = nullptr;
		state.LocalShadowMapTexture = nullptr;
		state.LocalShadowColorTexture = nullptr;
		state.ShadowMapTexture = nullptr;
		state.ShadowColorTexture = nullptr;
		state.ShadowSampler = nullptr;
		state.ShadowPass = nullptr;
		state.RenderPass = nullptr;
		state.ObjectLayout = nullptr;
		state.MaterialLayout = nullptr;
		MaterialSurfaceRuntime::Shutdown();
		ClearSurfacePipelineEnvironment();
		state.SurfaceCache.clear();
		for (Rhi::Handle<Rhi::DescriptorSet>& set : state.SurfaceDefaultSets)
			set = nullptr;
		state.SurfaceDefaultParamBuffer = nullptr;
		state.SurfaceMaterialLayout = nullptr;
		state.PendingSurfaceUpdates.clear();
		state.PendingSurfaceSlots.clear();
		state.MaterialSampler = nullptr;
		state.CommandBuffer = nullptr;
		state.GlobalSet = nullptr;
		state.ObjectIndex = 0;
		state.Stats = {};
		state.LastLoggedDirectional = UINT32_MAX;
		state.LastLoggedPoint = UINT32_MAX;
		state.LastLoggedDropped = UINT32_MAX;
		state.LastLoggedShadow = -1;
	}


void Renderer3D::EnsureMeshBuffers(const Ref<Mesh>& mesh){
		EnsureMeshBuffersFor(GetState(), mesh);
	}


void Renderer3D::BeginScene(const glm::mat4&, const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer){
		State& state = GetState();
		FlushMaterialUpdates(state);
		FlushSurfaceUpdates(state);
		state.CommandBuffer = commandBuffer;
		state.ObjectIndex = 0;
		state.InstanceCursor = 0;
		const bool shareWithShadow = (commandBuffer != nullptr)
			&& (state.LastShadowPassCmd == commandBuffer.get())
			&& (state.LastShadowPassFrame == Renderer::FrameNumber());
		if (!shareWithShadow)
		{
			state.PaletteCursor = 0;
			state.FramePaletteCache.clear();
		}
	}


void Renderer3D::BeginSubPass(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer){
		State& state = GetState();
		FlushMaterialUpdates(state);
		FlushSurfaceUpdates(state);
		state.CommandBuffer = commandBuffer;
	}
void Renderer3D::BindPipelineForCurrentPass(){
		State& state = GetState();
		if (state.CommandBuffer && state.Pipeline)
		{
			state.CommandBuffer->BindPipeline(state.Pipeline);
			if (state.GlobalSet)
				state.CommandBuffer->BindDescriptorSet(state.GlobalSet, 0);
		}
	}


void Renderer3D::SetNonBlockingTextures(bool enabled){
		GetState().NonBlockingTextures = enabled;
	}

void Renderer3D::SetGlobalDescriptorSet(const Rhi::Handle<Rhi::DescriptorSet>& set){
		GetState().GlobalSet = set;
	}


uint32_t Renderer3D::Submit(const Ref<Mesh>& mesh, const glm::mat4& transform, const glm::vec4& baseColor, int32_t entityId){
		return SubmitObject(GetState(), mesh, nullptr, baseColor, transform, entityId,
			mesh ? mesh->GetIndexCount() : 0u, 0u);
	}


uint32_t Renderer3D::Submit(const Ref<Mesh>& mesh, const Ref<Material>& material, const glm::mat4& transform, int32_t entityId){
		if (!material)
			return Submit(mesh, transform, glm::vec4(1.0f), entityId);
		return SubmitObject(GetState(), mesh, material, glm::vec4(1.0f), transform, entityId,
			mesh ? mesh->GetIndexCount() : 0u, 0u);
	}


uint32_t Renderer3D::SubmitSubmesh(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform, int32_t entityId){
		if (!mesh || submeshIndex >= mesh->GetSubmeshes().size())
			return UINT32_MAX;
		const MeshSubmesh& submesh = mesh->GetSubmeshes()[submeshIndex];
		return SubmitObject(GetState(), mesh, material, glm::vec4(1.0f), transform, entityId,
			submesh.IndexCount, submesh.IndexOffset);
	}


uint32_t Renderer3D::SubmitSubmesh(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::vec4& baseColor, const glm::mat4& transform, int32_t entityId){
		if (!mesh || submeshIndex >= mesh->GetSubmeshes().size())
			return UINT32_MAX;
		const MeshSubmesh& submesh = mesh->GetSubmeshes()[submeshIndex];
		return SubmitObject(GetState(), mesh, nullptr, baseColor, transform, entityId,
			submesh.IndexCount, submesh.IndexOffset);
	}


uint32_t Renderer3D::SubmitSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId){
		return SubmitSkinnedInternal(mesh, submeshIndex, material, nullptr, transform, palette,
			paletteCount, entityId, /*shadow*/ false);
	}

}
