#include "Renderer3D_Internal.h"

namespace World
{

using namespace Renderer3DDetail;

namespace Renderer3DDetail
{

void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set, Rhi::Handle<Rhi::Buffer>& boneBuffer, const Rhi::Handle<Rhi::Buffer>& paramBuffer){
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
			Rhi::DescriptorWrite write;
			write.Binding = 1;
			write.Type = Rhi::DescriptorType::UniformBuffer;
			write.Buffer = buffer;
			Rhi::DescriptorWrite bones;
			bones.Binding = 3;
			bones.Type = Rhi::DescriptorType::UniformBuffer;
			bones.Buffer = boneBuffer ? boneBuffer : state.DefaultPaletteBuffer;
			Rhi::DescriptorWrite params;
			params.Binding = 4;
			params.Type = Rhi::DescriptorType::UniformBuffer;
			params.Buffer = paramBuffer ? paramBuffer : state.SurfaceDefaultParamBuffer;
			set->Update({ write, bones, params });
			(void)slot; (void)index;
		}


void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set, Rhi::Handle<Rhi::Buffer>& boneBuffer){
			WriteObjectUniforms(state, slot, index, uniforms, buffer, set, boneBuffer,
				state.SurfaceDefaultParamBuffer);
		}


void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set){
			Rhi::Handle<Rhi::Buffer> noPalette;
			WriteObjectUniforms(state, slot, index, uniforms, buffer, set, noPalette);
		}


void WriteBoneUniforms(State& state, uint32_t slot, const glm::mat4* palette, uint32_t paletteCount, Rhi::Handle<Rhi::Buffer>& buffer){
			if (!buffer)
			{
				Rhi::BufferDesc desc;
				desc.Size = sizeof(BoneUniforms);
				desc.Usage = Rhi::BufferUsageUniform;
				desc.Memory = Rhi::MemoryHint::HostVisible;
				desc.DebugName = "Renderer3D.BoneUBO";
				buffer = Renderer::GetDevice()->CreateBuffer(desc);
			}
			if (!buffer)
				return;
			BoneUniforms padded;
			std::memcpy(padded.Bones, palette, static_cast<size_t>(paletteCount) * sizeof(glm::mat4));
			const glm::mat4& last = palette[paletteCount - 1];
			for (uint32_t bone = paletteCount; bone < Renderer3D::MaxBonePalette; ++bone)
				padded.Bones[bone] = last;
			buffer->SetData(&padded, sizeof(padded));
			(void)state; (void)slot;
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
		const Rhi::Handle<Rhi::Pipeline> oldInstanced = state.InstancedPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldTransparent = state.TransparentPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldShadow = state.ShadowPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldInstancedShadow = state.InstancedShadowPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldSkinned = state.SkinnedPipeline;
		const Rhi::Handle<Rhi::Pipeline> oldSkinnedShadow = state.SkinnedShadowPipeline;
		state.Pipeline = pipelines.Solid;
		state.InstancedPipeline = pipelines.Instanced;
		state.TransparentPipeline = pipelines.Transparent;
		state.ShadowPipeline = pipelines.Shadow;
		state.InstancedShadowPipeline = pipelines.InstancedShadow;
		state.SkinnedPipeline = pipelines.Skinned;
		state.SkinnedShadowPipeline = pipelines.SkinnedShadow;
		Renderer::QueueRelease([oldSolid, oldInstanced, oldTransparent, oldShadow, oldInstancedShadow,
			oldSkinned, oldSkinnedShadow]() {});
		return 7;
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
		for (Rhi::Handle<Rhi::DescriptorSet>& set : state.DefaultMaterialSets)
			set = nullptr;
		state.MeshCache.clear();
		state.MaterialCache.clear();
		TextureLibrary::Get().Clear();
		state.Pipeline = nullptr;
		state.TransparentPipeline = nullptr;
		state.InstancedPipeline = nullptr;
		state.InstancedShadowPipeline = nullptr;
		for (Rhi::Handle<Rhi::Buffer>& buffer : state.InstanceBuffers)
			buffer = nullptr;
		state.InstanceCursor = 0;
		state.SkinnedPipeline = nullptr;
		state.SkinnedShadowPipeline = nullptr;
		state.DefaultPaletteBuffer = nullptr;
		for (auto& slot : state.PaletteBuffers)
			for (Rhi::Handle<Rhi::Buffer>& buffer : slot)
				buffer = nullptr;
		state.PaletteCursor = 0;
		state.ShadowPipeline = nullptr;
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
		state.PaletteCursor = 0;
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
