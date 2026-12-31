#include "Renderer3D_Internal.h"

namespace World
{

using namespace Renderer3DDetail;


void Renderer3D::ApplyShadowCaster(LightRig& rig, const glm::mat4& lightViewProjection){
		rig.Uniforms.ShadowViewProjections[0] = lightViewProjection;
		rig.Uniforms.ShadowViewProjections[1] = lightViewProjection;
		rig.Uniforms.ShadowViewProjections[2] = lightViewProjection;
		rig.Uniforms.ShadowViewProjections[3] = lightViewProjection;
		rig.Uniforms.ShadowParams.x = 1.0f;
	}

void Renderer3D::ApplyShadowCascades(LightRig& rig, const glm::mat4 cascades[4], const glm::vec4& splits){
		for (int i = 0; i < 4; ++i)
			rig.Uniforms.ShadowViewProjections[i] = cascades[i];
		rig.Uniforms.CascadeSplits = splits;
		rig.Uniforms.ShadowParams.x = 1.0f;
		rig.Uniforms.ShadowParams.y = 0.0025f;
		rig.Uniforms.ShadowParams.w = 1.0f;
		const char* csmEnv = std::getenv("WLD_CSM_DEBUG");
		const bool envDebug = (csmEnv != nullptr && std::strcmp(csmEnv, "0") != 0 && std::strlen(csmEnv) > 0);
		if (IsCascadeDebugVisualization() || envDebug)
		{
			rig.Uniforms.LightCounts.z |= 0x100u;
		}
	}


void Renderer3D::SetShadowCascade(uint32_t cascade){
		GetState().CurrentShadowCascade = cascade;
	}


uint32_t Renderer3D::GetShadowCascade(){
		return GetState().CurrentShadowCascade;
	}


void Renderer3D::SetCascadeDebugVisualization(bool enabled){
		GetState().CascadeDebugVisualization = enabled;
	}


bool Renderer3D::IsCascadeDebugVisualization(){
		return GetState().CascadeDebugVisualization;
	}


void Renderer3D::ReportLighting(const LightRig& rig, double shadowPassMilliseconds){
		State& state = GetState();
		state.Stats.Lights = rig.TotalLights;
		state.Stats.MaxLights = GetMaxDirectionalLights() + GetMaxPointLights();
		state.Stats.DroppedLights = rig.DroppedLights;
		state.Stats.ShadowPassMilliseconds = shadowPassMilliseconds;

		const uint32_t directional = rig.Uniforms.LightCounts.x;
		const uint32_t point = rig.Uniforms.LightCounts.y;
		const int32_t shadow = rig.Uniforms.ShadowParams.x > 0.5f ? 1 : 0;
		if (directional == state.LastLoggedDirectional && point == state.LastLoggedPoint &&
			rig.DroppedLights == state.LastLoggedDropped && shadow == state.LastLoggedShadow)
			return;
		state.LastLoggedDirectional = directional;
		state.LastLoggedPoint = point;
		state.LastLoggedDropped = rig.DroppedLights;
		state.LastLoggedShadow = shadow;
		WLD_CORE_INFO("[lighting] directional={0} point={1} dropped={2} shadowMs={3:.3f} shadow={4}",
			directional, point, rig.DroppedLights, shadowPassMilliseconds, shadow);
	}


std::vector<Rhi::DescriptorWrite> Renderer3D::MakeGlobalLightingWrites(
		const Rhi::Handle<Rhi::Buffer>& lightUniformBuffer,
		const Rhi::Handle<Rhi::Buffer>& dynamicLightStorageBuffer,
		const Rhi::Handle<Rhi::Buffer>& localShadowUniformBuffer,
		const Rhi::Handle<Rhi::Buffer>& giProbeVolumesBuffer,
		const Rhi::Handle<Rhi::Buffer>& giProbeGridBuffer,
		const Rhi::Handle<Rhi::Buffer>& clusterGridBuffer){
		State& state = GetState();
		std::vector<Rhi::DescriptorWrite> writes;
		const Rhi::Handle<Rhi::Buffer> buffer = lightUniformBuffer ? lightUniformBuffer : state.DefaultLightBuffer;
		if (buffer)
		{
			Rhi::DescriptorWrite light;
			light.Binding = 2;
			light.Type = Rhi::DescriptorType::UniformBuffer;
			light.Buffer = buffer;
			writes.push_back(light);
		}
		if (state.ShadowMapTexture)
		{
			Rhi::DescriptorWrite shadow;
			shadow.Binding = 3;
			shadow.Type = Rhi::DescriptorType::CombinedImageSampler;
			shadow.Texture = state.ShadowMapTexture;
			shadow.Sampler = state.ShadowSampler;
			writes.push_back(shadow);
		}
		const Rhi::Handle<Rhi::Buffer> localShadowBuf = localShadowUniformBuffer ? localShadowUniformBuffer : state.DefaultLocalShadowBuffer;
		if (localShadowBuf)
		{
			Rhi::DescriptorWrite localShadowWrite;
			localShadowWrite.Binding = 6;
			localShadowWrite.Type = Rhi::DescriptorType::UniformBuffer;
			localShadowWrite.Buffer = localShadowBuf;
			writes.push_back(localShadowWrite);
		}
		const Rhi::Handle<Rhi::Buffer> clusterBuf = clusterGridBuffer ? clusterGridBuffer : state.DefaultClusterGridBuffer;
		if (clusterBuf)
		{
			Rhi::DescriptorWrite clusterWrite;
			clusterWrite.Binding = 7;
			clusterWrite.Type = Rhi::DescriptorType::StorageBuffer;
			clusterWrite.Buffer = clusterBuf;
			writes.push_back(clusterWrite);
		}
		const Rhi::Handle<Rhi::Buffer> ssboBuf = dynamicLightStorageBuffer ? dynamicLightStorageBuffer : state.DefaultDynamicLightsBuffer;
		if (ssboBuf)
		{
			Rhi::DescriptorWrite ssboWrite;
			ssboWrite.Binding = 12;
			ssboWrite.Type = Rhi::DescriptorType::StorageBuffer;
			ssboWrite.Buffer = ssboBuf;
			writes.push_back(ssboWrite);
		}
		const Rhi::Handle<Rhi::Texture> localAtlas = state.LocalShadowMapTexture ? state.LocalShadowMapTexture : state.ShadowMapTexture;
		if (localAtlas)
		{
			Rhi::DescriptorWrite localAtlasWrite;
			localAtlasWrite.Binding = 13;
			localAtlasWrite.Type = Rhi::DescriptorType::CombinedImageSampler;
			localAtlasWrite.Texture = localAtlas;
			localAtlasWrite.Sampler = state.ShadowSampler;
			writes.push_back(localAtlasWrite);
		}
		const Rhi::Handle<Rhi::Buffer> giVolBuf = giProbeVolumesBuffer ? giProbeVolumesBuffer : state.DefaultGIProbeVolumesBuffer;
		if (giVolBuf)
		{
			Rhi::DescriptorWrite giVolWrite;
			giVolWrite.Binding = 14;
			giVolWrite.Type = Rhi::DescriptorType::StorageBuffer;
			giVolWrite.Buffer = giVolBuf;
			writes.push_back(giVolWrite);
		}
		const Rhi::Handle<Rhi::Buffer> giGridBuf = giProbeGridBuffer ? giProbeGridBuffer : state.DefaultGIProbeGridBuffer;
		if (giGridBuf)
		{
			Rhi::DescriptorWrite giGridWrite;
			giGridWrite.Binding = 15;
			giGridWrite.Type = Rhi::DescriptorType::StorageBuffer;
			giGridWrite.Buffer = giGridBuf;
			writes.push_back(giGridWrite);
		}
		return writes;
	}

Rhi::Handle<Rhi::Framebuffer> Renderer3D::GetLocalShadowFramebuffer(){
		return GetState().LocalShadowFramebuffer;
	}

Rhi::Handle<Rhi::Texture> Renderer3D::GetLocalShadowAtlasTexture(){
		return GetState().LocalShadowMapTexture;
	}

uint32_t Renderer3D::GetLocalShadowMapSize(){
		return GetState().ShadowMapSize;
	}


Rhi::Handle<Rhi::RenderPass> Renderer3D::GetShadowRenderPass(){
		return GetState().ShadowPass;
	}


Rhi::Handle<Rhi::Framebuffer> Renderer3D::GetShadowFramebuffer(){
		return GetState().ShadowFramebuffer;
	}


Rhi::Handle<Rhi::Texture> Renderer3D::GetShadowMapTexture(){
		return GetState().ShadowMapTexture;
	}


Rhi::Handle<Rhi::Sampler> Renderer3D::GetShadowMapSampler(){
		return GetState().ShadowSampler;
	}


void Renderer3D::BeginShadowSubPass(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer){
		State& state = GetState();
		state.CommandBuffer = commandBuffer;
		if (!commandBuffer)
			return;
		commandBuffer->SetViewport({ 0.0f, 0.0f, static_cast<float>(state.ShadowMapSize),
			static_cast<float>(state.ShadowMapSize) });
		commandBuffer->SetScissor({ 0, 0, state.ShadowMapSize, state.ShadowMapSize });
		if (state.ShadowPipeline)
			commandBuffer->BindPipeline(state.ShadowPipeline);
	}

void Renderer3D::BeginShadowPass(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer){
		State& state = GetState();
		state.CommandBuffer = commandBuffer;
		state.BeginUploads();
		if (!commandBuffer)
			return;
		commandBuffer->SetViewport({ 0.0f, 0.0f, static_cast<float>(state.ShadowMapSize),
			static_cast<float>(state.ShadowMapSize) });
		commandBuffer->SetScissor({ 0, 0, state.ShadowMapSize, state.ShadowMapSize });
	}


uint32_t Renderer3D::SubmitShadow(const Ref<Mesh>& mesh, const glm::mat4& transform){
		return SubmitShadow(mesh, nullptr, transform);
	}

uint32_t Renderer3D::SubmitShadow(const Ref<Mesh>& mesh, const Ref<Material>& material, const glm::mat4& transform){
		State& state = GetState();
		if (!mesh || !state.CommandBuffer || !state.ShadowPipeline)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}
		if (state.ShadowObjectIndex >= kShadowUploads)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}

		EnsureMeshBuffers(mesh);
		const auto cached = state.MeshCache.find(mesh.get());
		if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}

		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		const uint32_t index = state.ShadowObjectIndex++;

		ObjectUniforms uniforms;
		uniforms.Model = transform;
		uniforms.PrevModel = transform;
		uniforms.EntityId.y = static_cast<int32_t>(state.CurrentShadowCascade);
		const MaterialDesc* desc = material ? &material->GetDesc() : nullptr;
		FillMaterialObjectUniforms(uniforms, desc, nullptr, cached->second, false);
		MorphUniforms morphUniforms;
		const bool hasMorph = BuildMorphUniformsForDraw(state, cached->second, morphUniforms);
		state.NextDraw = {};
		SurfaceDrawState surface;
		if (desc && desc->BlendMode == MaterialBlendMode::Masked)
			surface = PrepareSurfaceDraw(state, material, SurfacePipelineVariant::Shadow, slot);
		WriteObjectUniformsEx(state, slot, index, uniforms,
			state.ShadowUniformBuffers[slot][index], state.ShadowObjectSets[slot][index],
			state.DefaultPaletteBuffer, surface.ParamBuffer, &cached->second,
			hasMorph ? &morphUniforms : nullptr);

		Rhi::Handle<Rhi::DescriptorSet> matSet = surface.Active ? surface.SurfaceSet
			: material ? MaterialSetFor(state, material, slot) : nullptr;
		const Rhi::Handle<Rhi::Pipeline>& shadowPipe = (desc && desc->DoubleSided && state.ShadowPipelineDoubleSided)
			? state.ShadowPipelineDoubleSided : state.ShadowPipeline;
		state.CommandBuffer->BindPipeline(surface.Active ? surface.Pipeline : shadowPipe);
		state.CommandBuffer->BindDescriptorSet(state.ShadowObjectSets[slot][index], 1);
		if (matSet) state.CommandBuffer->BindDescriptorSet(matSet, 2);
		else if (state.DefaultMaterialSets[slot]) state.CommandBuffer->BindDescriptorSet(state.DefaultMaterialSets[slot], 2);
		state.CommandBuffer->BindVertexBuffer(0, cached->second.VertexBuffer);
		state.CommandBuffer->BindIndexBuffer(cached->second.IndexBuffer);
		state.CommandBuffer->DrawIndexed(cached->second.IndexCount);
		return index;
	}

uint32_t Renderer3D::SubmitShadowSubmesh(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::mat4& transform){
		return SubmitShadowSubmesh(mesh, submeshIndex, nullptr, transform);
	}

uint32_t Renderer3D::SubmitShadowSubmesh(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform){
		State& state = GetState();
		if (!mesh || !state.CommandBuffer || !state.ShadowPipeline)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}
		if (submeshIndex >= mesh->GetSubmeshes().size())
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}
		if (state.ShadowObjectIndex >= kShadowUploads)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}
		const MeshSubmesh& submesh = mesh->GetSubmeshes()[submeshIndex];
		if (submesh.IndexCount == 0)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}

		EnsureMeshBuffers(mesh);
		const auto cached = state.MeshCache.find(mesh.get());
		if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
		{
			state.NextDraw = {};
			return UINT32_MAX;
		}

		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		const uint32_t index = state.ShadowObjectIndex++;

		ObjectUniforms uniforms;
		uniforms.Model = transform;
		uniforms.PrevModel = transform;
		uniforms.EntityId.y = static_cast<int32_t>(state.CurrentShadowCascade);
		const MaterialDesc* desc = material ? &material->GetDesc() : nullptr;
		FillMaterialObjectUniforms(uniforms, desc, nullptr, cached->second, false);
		MorphUniforms morphUniforms;
		const bool hasMorph = BuildMorphUniformsForDraw(state, cached->second, morphUniforms);
		state.NextDraw = {};
		SurfaceDrawState surface;
		if (desc && desc->BlendMode == MaterialBlendMode::Masked)
			surface = PrepareSurfaceDraw(state, material, SurfacePipelineVariant::Shadow, slot);
		WriteObjectUniformsEx(state, slot, index, uniforms,
			state.ShadowUniformBuffers[slot][index], state.ShadowObjectSets[slot][index],
			state.DefaultPaletteBuffer, surface.ParamBuffer, &cached->second,
			hasMorph ? &morphUniforms : nullptr);

		Rhi::Handle<Rhi::DescriptorSet> matSet = surface.Active ? surface.SurfaceSet
			: material ? MaterialSetFor(state, material, slot) : nullptr;
		const Rhi::Handle<Rhi::Pipeline>& shadowPipe = (desc && desc->DoubleSided && state.ShadowPipelineDoubleSided)
			? state.ShadowPipelineDoubleSided : state.ShadowPipeline;
		state.CommandBuffer->BindPipeline(surface.Active ? surface.Pipeline : shadowPipe);
		state.CommandBuffer->BindDescriptorSet(state.ShadowObjectSets[slot][index], 1);
		if (matSet) state.CommandBuffer->BindDescriptorSet(matSet, 2);
		else if (state.DefaultMaterialSets[slot]) state.CommandBuffer->BindDescriptorSet(state.DefaultMaterialSets[slot], 2);
		state.CommandBuffer->BindVertexBuffer(0, cached->second.VertexBuffer);
		state.CommandBuffer->BindIndexBuffer(cached->second.IndexBuffer);
		state.CommandBuffer->DrawIndexed(submesh.IndexCount, 1, submesh.IndexOffset);
		return index;
	}


void Renderer3D::EndShadowPass(){
		State& state = GetState();
		state.CommandBuffer = nullptr;
		state.CurrentShadowCascade = 0;
	}


Renderer3D::Statistics Renderer3D::GetStats(){
		return GetState().Stats;
	}


void Renderer3D::ResetStats(){
		GetState().Stats = {};
	}


void Renderer3D::ReportSceneStatistics(const SceneStatistics& statistics){
		GetState().SceneStats = statistics;
	}


Renderer3D::SceneStatistics Renderer3D::GetSceneStatistics(){
		return GetState().SceneStats;
	}


uint32_t Renderer3D::GetObjectsPerFrameLimit(){
		return kObjectsPerFrame;
	}


uint32_t Renderer3D::GetShadowMapSize(){
		return GetState().ShadowMapSize;
	}


uint32_t Renderer3D::GetMaxDirectionalLights(){
		return std::min(RenderSettings::Get().MaxDirectionalLights, MaxDirectionalLightCapacity);
	}


uint32_t Renderer3D::GetMaxPointLights(){
		return std::min(RenderSettings::Get().MaxPointLights, MaxPointLightCapacity);
	}

}


