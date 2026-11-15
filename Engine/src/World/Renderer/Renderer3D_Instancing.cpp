#include "Renderer3D_Internal.h"

namespace World
{

using namespace Renderer3DDetail;

namespace Renderer3DDetail
{
bool UploadInstances(State& state, uint32_t slot, const glm::mat4* transforms, const glm::vec4* colors, const int32_t* entityIds, uint32_t count, uint64_t* outOffset){
			if (count == 0 || !transforms || state.InstanceCursor + count > kInstanceCapacity)
				return false;
			if (!state.InstanceBuffers[slot])
			{
				Rhi::BufferDesc desc;
				desc.Size = sizeof(InstanceData) * kInstanceCapacity;
				desc.Usage = Rhi::BufferUsageVertex;
				desc.Memory = Rhi::MemoryHint::HostVisible;
				desc.DebugName = "Renderer3D.InstanceBuffer";
				state.InstanceBuffers[slot] = Renderer::GetDevice()->CreateBuffer(desc);
				if (!state.InstanceBuffers[slot])
					return false;
			}
			std::vector<InstanceData> batch(count);
			for (uint32_t index = 0; index < count; ++index)
			{
				const glm::mat4& transform = transforms[index];
				batch[index].Row0 = glm::row(transform, 0);
				batch[index].Row1 = glm::row(transform, 1);
				batch[index].Row2 = glm::row(transform, 2);
				batch[index].Row3 = glm::row(transform, 3);
				batch[index].Color = colors ? colors[index] : glm::vec4(1.0f);
				batch[index].EntityId = glm::vec4(
					static_cast<float>(entityIds ? entityIds[index] : -1), 0.0f, 0.0f, 0.0f);
			}
			*outOffset = static_cast<uint64_t>(state.InstanceCursor) * sizeof(InstanceData);
			state.InstanceBuffers[slot]->SetData(batch.data(), batch.size() * sizeof(InstanceData), *outOffset);
			state.InstanceCursor += count;
			return true;
		}


void DrawInstancedBatch(State& state, const MeshGpu& mesh, uint32_t indexCount, uint32_t firstIndex, const Rhi::Handle<Rhi::Buffer>& instanceBuffer, uint64_t instanceOffset, uint32_t count, const Rhi::Handle<Rhi::Pipeline>& pipeline, const Rhi::Handle<Rhi::DescriptorSet>& objectSet, const Rhi::Handle<Rhi::DescriptorSet>& materialSet, uint32_t slot, bool bindMaterialStates){
			state.CommandBuffer->BindPipeline(pipeline);
			state.CommandBuffer->BindDescriptorSet(objectSet, 1);
			if (bindMaterialStates)
			{
				if (materialSet)
					state.CommandBuffer->BindDescriptorSet(materialSet, 2);
				else if (state.DefaultMaterialSets[slot % Renderer::FramesInFlight])
					state.CommandBuffer->BindDescriptorSet(state.DefaultMaterialSets[slot % Renderer::FramesInFlight], 2);
			}
			state.CommandBuffer->BindVertexBuffer(0, mesh.VertexBuffer);
			state.CommandBuffer->BindVertexBuffer(1, instanceBuffer, instanceOffset);
			state.CommandBuffer->BindIndexBuffer(mesh.IndexBuffer);
			state.CommandBuffer->DrawIndexed(indexCount, count, firstIndex);
			state.Stats.DrawCalls++;
			state.Stats.Triangles += (indexCount / 3) * count;
			state.Stats.InstancedBatches++;
			state.Stats.InstancedObjects += count;
		}

}

uint32_t Renderer3D::SubmitInstanced(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4* transforms, const glm::vec4* colors, const int32_t* entityIds, uint32_t count){
		State& state = GetState();
		if (!mesh || !state.CommandBuffer || !state.InstancedPipeline || count == 0 || !transforms)
			return 0;
		const bool wholeMesh = submeshIndex == UINT32_MAX;
		if (!wholeMesh && submeshIndex >= mesh->GetSubmeshes().size())
			return 0;
		if (state.ObjectIndex >= kObjectsPerFrame)
		{
			state.Stats.DroppedObjects++;
			return 0;
		}
		EnsureMeshBuffersFor(state, mesh);
		const auto cached = state.MeshCache.find(mesh.get());
		if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
			return 0;
		uint32_t indexCount = cached->second.IndexCount;
		uint32_t firstIndex = 0;
		if (!wholeMesh)
		{
			const MeshSubmesh& submesh = mesh->GetSubmeshes()[submeshIndex];
			indexCount = submesh.IndexCount;
			firstIndex = submesh.IndexOffset;
		}
		if (indexCount == 0)
			return 0;

		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		uint64_t instanceOffset = 0;
		if (!UploadInstances(state, slot, transforms, colors, entityIds, count, &instanceOffset))
			return 0;

		const uint32_t index = state.ObjectIndex++;
		SurfaceDrawState surface;
		const MaterialDesc* desc = material ? &material->GetDesc() : nullptr;
		if (desc)
			surface = PrepareSurfaceDraw(state, material, SurfacePipelineVariant::Instanced, slot);
		ObjectUniforms uniforms;
		uniforms.Model = glm::mat4(1.0f);
		uniforms.EntityId = { -1, 0, 0, 0 };
		if (desc)
		{
			uniforms.BaseColor = desc->BaseColor;
			uniforms.MetallicRoughness = { desc->Metallic, desc->Roughness, 0.0f, 0.0f };
			uniforms.Emissive = { desc->Emissive.x, desc->Emissive.y, desc->Emissive.z, 0.0f };
			uniforms.Flags = {
				desc->AlbedoTexture.empty() ? 0.0f : 1.0f,
				desc->NormalTexture.empty() ? 0.0f : 1.0f,
				desc->DoubleSided ? 1.0f : 0.0f,
				NormalBc5Flag(desc) };
		}
		else
		{
			uniforms.BaseColor = glm::vec4(1.0f);
			uniforms.MetallicRoughness = { 0.0f, 0.5f, 0.0f, 0.0f };
			uniforms.Emissive = { 0.0f, 0.0f, 0.0f, 0.0f };
			uniforms.Flags = { 0.0f, 0.0f, 0.0f, 0.0f };
		}
		WriteObjectUniforms(state, slot, index, uniforms,
			state.ObjectUniformBuffers[slot][index], state.ObjectSets[slot][index],
			state.DefaultPaletteBuffer, surface.ParamBuffer);

		Rhi::Handle<Rhi::DescriptorSet> materialSet;
		const Rhi::Handle<Rhi::Pipeline>& batchPipeline =
			surface.Active ? surface.Pipeline : state.InstancedPipeline;
		if (desc)
			materialSet = surface.Active ? surface.SurfaceSet : MaterialSetFor(state, material, slot);
		DrawInstancedBatch(state, cached->second, indexCount, firstIndex,
			state.InstanceBuffers[slot], instanceOffset, count, batchPipeline,
			state.ObjectSets[slot][index], materialSet, slot, true);
		return count;
	}


uint32_t Renderer3D::SubmitShadowInstanced(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::mat4* transforms, uint32_t count){
		State& state = GetState();
		if (!mesh || !state.CommandBuffer || !state.InstancedShadowPipeline || count == 0 || !transforms)
			return 0;
		const bool wholeMesh = submeshIndex == UINT32_MAX;
		if (!wholeMesh && submeshIndex >= mesh->GetSubmeshes().size())
			return 0;
		if (state.ShadowObjectIndex >= kObjectsPerFrame)
			return 0;
		EnsureMeshBuffersFor(state, mesh);
		const auto cached = state.MeshCache.find(mesh.get());
		if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
			return 0;
		uint32_t indexCount = cached->second.IndexCount;
		uint32_t firstIndex = 0;
		if (!wholeMesh)
		{
			const MeshSubmesh& submesh = mesh->GetSubmeshes()[submeshIndex];
			indexCount = submesh.IndexCount;
			firstIndex = submesh.IndexOffset;
		}
		if (indexCount == 0)
			return 0;
		const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
		uint64_t instanceOffset = 0;
		if (!UploadInstances(state, slot, transforms, nullptr, nullptr, count, &instanceOffset))
			return 0;
		const uint32_t shadowIndex = state.ShadowObjectIndex++;
		ObjectUniforms uniforms;
		uniforms.Model = glm::mat4(1.0f);
		uniforms.EntityId.y = static_cast<int32_t>(state.CurrentShadowCascade);
		WriteObjectUniforms(state, slot, shadowIndex, uniforms,
			state.ShadowUniformBuffers[slot][shadowIndex], state.ShadowObjectSets[slot][shadowIndex]);
		DrawInstancedBatch(state, cached->second, indexCount, firstIndex,
			state.InstanceBuffers[slot], instanceOffset, count, state.InstancedShadowPipeline,
			state.ShadowObjectSets[slot][shadowIndex], nullptr, slot, false);
		return count;
	}


uint32_t Renderer3D::ReserveSlotBase(uint32_t identity, uint32_t span){
		constexpr uint32_t kSceneSlotCount = 16;
		const uint32_t count = span == 0 ? 1 : span;
		const uint32_t slotCount = kObjectsPerFrame - kSceneSlotCount;
		const uint32_t range = slotCount > count ? slotCount - count + 1 : 1;
		const uint32_t base = identity % range;
		return kSceneSlotCount + base;
	}


uint32_t Renderer3D::SubmitAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, const Ref<Material>& material, const glm::mat4& transform, int32_t entityId){
		State& state = GetState();
		if (!state.CommandBuffer || !state.Pipeline || slotBase >= kObjectsPerFrame)
			return UINT32_MAX;
		state.ObjectIndex = slotBase;
		const uint32_t result = Submit(mesh, material, transform, entityId);
		state.ObjectIndex = slotBase + 1;
		return result;
	}


uint32_t Renderer3D::SubmitSubmeshAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform, int32_t entityId){
		State& state = GetState();
		if (!state.CommandBuffer || !state.Pipeline || slotBase >= kObjectsPerFrame)
			return UINT32_MAX;
		state.ObjectIndex = slotBase;
		const uint32_t result = SubmitSubmesh(mesh, submeshIndex, material, transform, entityId);
		state.ObjectIndex = slotBase + 1;
		return result;
	}


uint32_t Renderer3D::SubmitSkinnedAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId){
		State& state = GetState();
		if (!state.CommandBuffer || !state.SkinnedPipeline || slotBase >= kObjectsPerFrame)
			return UINT32_MAX;
		state.ObjectIndex = slotBase;
		const uint32_t result = SubmitSkinnedInternal(mesh, submeshIndex, material, nullptr, transform,
			palette, paletteCount, entityId, /*shadow*/ false, /*reservedPalette*/ true);
		state.ObjectIndex = slotBase + 1;
		return result;
	}


void Renderer3D::EndScene(){
		State& state = GetState();
		state.CommandBuffer = nullptr;
	}


void Renderer3D::InvalidateMaterialCache(){
		GetState().MaterialCache.clear();
		GetState().SurfaceCache.clear();
		TextureLibrary::Get().Clear();
	}


LightRig Renderer3D::BuildLightRig(const std::vector<DirectionalLightData>& directionalLights, const std::vector<PointLightData>& pointLights, const AmbientLightData* ambient, bool glDepthConvention){
		return BuildLightRig(directionalLights, pointLights, {}, ambient, glDepthConvention);
	}

LightRig Renderer3D::BuildLightRig(const std::vector<DirectionalLightData>& directionalLights, const std::vector<PointLightData>& pointLights, const std::vector<SpotLightData>& spotLights, const AmbientLightData* ambient, bool glDepthConvention){
		LightRig rig;
		rig.Uniforms.LightCounts.z = glDepthConvention ? 1u : 0u;
		if (ambient)
			rig.Uniforms.Ambient = { ambient->Color.r, ambient->Color.g, ambient->Color.b, ambient->Intensity };

		std::vector<DirectionalLightData> fallbackDirectional;
		const std::vector<DirectionalLightData>* directional = &directionalLights;
		if (directionalLights.empty())
		{
			fallbackDirectional.push_back(DirectionalLightData {});
			directional = &fallbackDirectional;
		}

		const Asset::RenderingSettings& settings = RenderSettings::Get();
		const uint32_t maxDirectional = std::min(settings.MaxDirectionalLights, MaxDirectionalLightCapacity);
		const uint32_t maxPoint = std::min(settings.MaxPointLights, MaxPointLightCapacity);
		const uint32_t directionalCount = std::min<uint32_t>(
			static_cast<uint32_t>(directional->size()), maxDirectional);
		const uint32_t pointCount = std::min<uint32_t>(
			static_cast<uint32_t>(pointLights.size()), maxPoint);

		uint32_t slot = 0;
		for (uint32_t index = 0; index < directionalCount; ++index)
		{
			const DirectionalLightData& source = (*directional)[index];
			const glm::vec3 direction = glm::length(source.Direction) > 1e-5f
				? glm::normalize(source.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
			LightUniforms::Light& light = rig.Uniforms.Lights[slot++];
			light.PositionType = { 0.0f, 0.0f, 0.0f, 1.0f };
			light.ColorIntensity = { source.Color.r, source.Color.g, source.Color.b, source.Intensity };
			light.DirectionRange = { direction.x, direction.y, direction.z, 0.0f };
			if (source.CastShadow)
				rig.ShadowCaster = true;
		}
		for (uint32_t index = 0; index < pointCount; ++index)
		{
			const PointLightData& source = pointLights[index];
			LightUniforms::Light& light = rig.Uniforms.Lights[slot++];
			light.PositionType = { source.Position.x, source.Position.y, source.Position.z, 0.0f };
			light.ColorIntensity = { source.Color.r, source.Color.g, source.Color.b, source.Intensity };
			light.DirectionRange = { source.Range, 0.0f, 0.0f, 0.0f };
		}

				const uint32_t spotCount = std::min<uint32_t>(static_cast<uint32_t>(spotLights.size()), (slot < 8 ? 8u - slot : 0u));
		for (uint32_t index = 0; index < spotCount; ++index)
		{
			const SpotLightData& source = spotLights[index];
			LightUniforms::Light& light = rig.Uniforms.Lights[slot++];
			light.PositionType = { source.Position.x, source.Position.y, source.Position.z, 2.0f };
			light.ColorIntensity = { source.Color.r, source.Color.g, source.Color.b, source.Intensity };
			const glm::vec3 direction = glm::length(source.Direction) > 1e-5f
				? glm::normalize(source.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
			light.DirectionRange = { direction.x, direction.y, direction.z, source.Range };
			const float cosInner = std::cos(glm::radians(std::clamp(source.InnerConeAngle, 0.0f, 89.0f)));
			const float cosOuter = std::cos(glm::radians(std::clamp(source.OuterConeAngle, source.InnerConeAngle + 0.1f, 90.0f)));
			light.SpotAngles = { cosInner, cosOuter, 0.0f, 0.0f };
			if (source.CastShadow)
				rig.ShadowCaster = true;
		}

		rig.DirectionalLights = directionalCount;
		rig.PointLights = pointCount;
		rig.SpotLights = spotCount;
		rig.TotalLights = directionalCount + pointCount + spotCount;
		const uint32_t sourceDirectional = static_cast<uint32_t>(directionalLights.size());
		const uint32_t sourcePoint = static_cast<uint32_t>(pointLights.size());
		rig.DroppedLights = (sourceDirectional - std::min(sourceDirectional, maxDirectional))
			+ (sourcePoint - std::min(sourcePoint, maxPoint));
		rig.Uniforms.LightCounts.x = directionalCount;
		rig.Uniforms.LightCounts.y = pointCount;
		rig.Uniforms.LightCounts.w = spotCount;
		rig.Uniforms.ShadowParams.z = static_cast<float>(GetShadowMapSize());
		const char* csmEnv = std::getenv("WLD_CSM_DEBUG");
		const bool envDebug = (csmEnv != nullptr && std::strcmp(csmEnv, "0") != 0 && std::strlen(csmEnv) > 0);
		if (IsCascadeDebugVisualization() || envDebug)
		{
			rig.Uniforms.LightCounts.z |= 0x100u;
		}
		return rig;
	}

}

