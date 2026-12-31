#include "Renderer3D_Internal.h"
#include "World/Renderer/ProjectionConventions.h"
#include "World/Renderer/PostProcess/LightingPostProcess.h"
#include <glm/gtc/matrix_transform.hpp>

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
				// Carry all 32 bits, including the entity generation. Float32
				// cannot exactly represent a packed generation and index.
				const uint32_t id = static_cast<uint32_t>(entityIds ? entityIds[index] : -1);
				batch[index].EntityId = glm::vec4(static_cast<float>(id & 0xffffu),
					static_cast<float>(id >> 16u), 0.0f, 0.0f);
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
		uniforms.PrevModel = glm::mat4(1.0f);
		uniforms.EntityId = { -1, 0, 0, 0 };
		FillMaterialObjectUniforms(uniforms, desc, nullptr, cached->second, false);
		if (!desc) uniforms.MetallicRoughness.y = 0.25f;
		WriteObjectUniformsEx(state, slot, index, uniforms,
			state.ObjectUniformBuffers[slot][index], state.ObjectSets[slot][index],
			state.DefaultPaletteBuffer, surface.ParamBuffer, &cached->second, nullptr);

		Rhi::Handle<Rhi::DescriptorSet> materialSet;
		const Rhi::Handle<Rhi::Pipeline>& batchPipeline =
			surface.Active ? surface.Pipeline
			: ((desc && desc->DoubleSided && state.InstancedPipelineDoubleSided)
				? state.InstancedPipelineDoubleSided : state.InstancedPipeline);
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
		if (state.ShadowObjectIndex >= kShadowUploads)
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
		uniforms.PrevModel = glm::mat4(1.0f);
		uniforms.EntityId.y = static_cast<int32_t>(state.CurrentShadowCascade);
		FillMaterialObjectUniforms(uniforms, nullptr, nullptr, cached->second, false);
		WriteObjectUniformsEx(state, slot, shadowIndex, uniforms,
			state.ShadowUniformBuffers[slot][shadowIndex], state.ShadowObjectSets[slot][shadowIndex],
			state.DefaultPaletteBuffer, state.SurfaceDefaultParamBuffer, &cached->second, nullptr);
		DrawInstancedBatch(state, cached->second, indexCount, firstIndex,
			state.InstanceBuffers[slot], instanceOffset, count, state.InstancedShadowPipeline,
			state.ShadowObjectSets[slot][shadowIndex], nullptr, slot, true);
		return count;
	}


uint32_t Renderer3D::ReserveSlotBase(uint32_t /*identity*/, uint32_t span){
		// A hash cannot reserve a range: other previews and ordinary scene
		// submissions share these buffers until the frame fence completes.
		State& state = GetState();
		state.BeginUploads();
		const uint32_t count = std::max(1u, span);
		const uint32_t base = state.ObjectIndex;
		// Callers add a draw offset. Keep the whole failed range out of
		// bounds instead of returning UINT32_MAX, which wraps on +1.
		if (base >= kObjectsPerFrame || count > kObjectsPerFrame - base)
			return kObjectsPerFrame;
		state.ObjectIndex += count;
		return base;
	}


uint32_t Renderer3D::SubmitAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, const Ref<Material>& material, const glm::mat4& transform, int32_t entityId){
		State& state = GetState();
		if (!state.CommandBuffer || !state.Pipeline || slotBase >= kObjectsPerFrame)
			return UINT32_MAX;
		const uint32_t nextObject = state.ObjectIndex;
		state.ObjectIndex = slotBase;
		const uint32_t result = Submit(mesh, material, transform, entityId);
		state.ObjectIndex = nextObject;
		return result;
	}


uint32_t Renderer3D::SubmitSubmeshAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform, int32_t entityId){
		State& state = GetState();
		if (!state.CommandBuffer || !state.Pipeline || slotBase >= kObjectsPerFrame)
			return UINT32_MAX;
		const uint32_t nextObject = state.ObjectIndex;
		state.ObjectIndex = slotBase;
		const uint32_t result = SubmitSubmesh(mesh, submeshIndex, material, transform, entityId);
		state.ObjectIndex = nextObject;
		return result;
	}


uint32_t Renderer3D::SubmitSkinnedAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId){
		State& state = GetState();
		if (!state.CommandBuffer || !state.SkinnedPipeline || slotBase >= kObjectsPerFrame)
			return UINT32_MAX;
		const uint32_t nextObject = state.ObjectIndex;
		state.ObjectIndex = slotBase;
		const uint32_t result = SubmitSkinnedInternal(mesh, submeshIndex, material, nullptr, transform,
			palette, paletteCount, entityId, /*shadow*/ false, /*reservedPalette*/ true);
		state.ObjectIndex = nextObject;
		return result;
	}


void Renderer3D::EndScene(){
		State& state = GetState();
		state.CommandBuffer = nullptr;
		state.NonBlockingTextures = false;
	}


void Renderer3D::InvalidateMaterialCache(){
		State& state = GetState();
		Renderer::QueueRelease([materials = std::move(state.MaterialCache),
			surfaces = std::move(state.SurfaceCache)] {});
		state.MaterialCache.clear();
		state.SurfaceCache.clear();
		TextureLibrary::Get().Clear();
	}


LightRig Renderer3D::BuildLightRig(const std::vector<DirectionalLightData>& directionalLights, const std::vector<PointLightData>& pointLights, const AmbientLightData* ambient, bool glDepthConvention){
		return BuildLightRig(directionalLights, pointLights, {}, {}, ambient, glDepthConvention);
	}

LightRig Renderer3D::BuildLightRig(const std::vector<DirectionalLightData>& directionalLights, const std::vector<PointLightData>& pointLights, const std::vector<SpotLightData>& spotLights, const AmbientLightData* ambient, bool glDepthConvention){
		return BuildLightRig(directionalLights, pointLights, spotLights, {}, ambient, glDepthConvention);
	}

LightRig Renderer3D::BuildLightRig(const std::vector<DirectionalLightData>& directionalLights, const std::vector<PointLightData>& pointLights, const std::vector<SpotLightData>& spotLights, const std::vector<AreaLightData>& areaLights, const AmbientLightData* ambient, bool glDepthConvention){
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

		// Pack up to 256 dynamic lights (Directional, Point, Spot, AreaRect/Disk/Tube) into GPU SSBO
		// and compute up to 4 real-time SpotLight perspective shadow atlas projections.
		rig.DynamicLights.clear();
		rig.DynamicLights.reserve(std::min<size_t>(
			directional->size() + pointLights.size() + spotLights.size() + areaLights.size(), MaxDynamicLights));

		auto pushDynamicLight = [&](const GpuLightEx& ex) -> bool
		{
			if (rig.DynamicLights.size() >= MaxDynamicLights)
				return false;
			rig.DynamicLights.push_back(ex);
			return true;
		};

		for (size_t i = 0; i < directional->size(); ++i)
		{
			const DirectionalLightData& src = (*directional)[i];
			const glm::vec3 dir = glm::length(src.Direction) > 1e-5f
				? glm::normalize(src.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
			GpuLightEx ex;
			ex.PositionType = { 0.0f, 0.0f, 0.0f, 1.0f };
			ex.ColorIntensity = { src.Color.r, src.Color.g, src.Color.b, src.Intensity };
			ex.DirectionRange = { dir.x, dir.y, dir.z, 0.0f };
			ex.Extra0 = { 0.0f, 0.0f, (i == 0 && src.CastShadow) ? 0.0f : -1.0f, 0.0025f };
			ex.Extra1 = { 0.0f, 0.0f, 0.0f, 0.0f };
			pushDynamicLight(ex);
		}

		uint32_t localShadowSlot = 0;
		uint32_t spotShadowCount = 0;
		uint32_t pointShadowCount = 0;
		constexpr float kTileScaleUV = 0.25f;

		// Allocate SpotLight shadow tiles first (1 tile per SpotLight in 4x4 16-tile atlas)
		std::vector<float> spotAssignedSlots(spotLights.size(), -1.0f);
		for (size_t si = 0; si < spotLights.size(); ++si)
		{
			const SpotLightData& src = spotLights[si];
			if (src.CastShadow && localShadowSlot < MaxLocalShadowCasters && src.Range > 0.25f)
			{
				const glm::vec3 dir = glm::length(src.Direction) > 1e-5f
					? glm::normalize(src.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
				const float innerDeg = std::clamp(src.InnerConeAngle, 0.0f, 89.0f);
				const float outerDeg = std::clamp(src.OuterConeAngle, innerDeg + 0.1f, 89.5f);
				const float fovYRad = glm::radians(std::clamp(outerDeg * 2.0f + 2.0f, 10.0f, 165.0f));
				const float nearClip = 0.15f;
				const float farClip = std::max(nearClip + 1.0f, src.Range);
				const glm::vec3 up = (std::abs(dir.y) < 0.98f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
				const glm::mat4 spotView = glm::lookAt(src.Position, src.Position + dir, up);
				const glm::mat4 spotProj = glm::perspective(fovYRad, 1.0f, nearClip, farClip);
				rig.LocalShadows.LocalShadowViewProjections[localShadowSlot] =
					AdaptViewProjectionForOffscreen(spotProj * spotView, !glDepthConvention);
				rig.LocalShadows.LocalShadowParams[localShadowSlot] = glm::vec4(
					static_cast<float>(localShadowSlot % 4u) * kTileScaleUV,
					static_cast<float>(localShadowSlot / 4u) * kTileScaleUV,
					kTileScaleUV,
					1.0f);
				spotAssignedSlots[si] = static_cast<float>(localShadowSlot);
				++localShadowSlot;
				++spotShadowCount;
			}
		}

		// Allocate 6 contiguous omnidirectional cubemap face tiles per shadow-casting PointLight
		for (const PointLightData& src : pointLights)
		{
			float assignedBaseSlot = -1.0f;
			if (src.CastShadow && (localShadowSlot + 6u) <= MaxLocalShadowCasters && src.Range > 0.25f)
			{
				const uint32_t baseSlot = localShadowSlot;
				const float nearClip = 0.08f;
				const float farClip = std::max(nearClip + 0.5f, src.Range);
				const glm::mat4 faceProj = glm::perspective(glm::radians(90.0f), 1.0f, nearClip, farClip);
				for (uint32_t face = 0u; face < 6u; ++face)
				{
					glm::vec3 fwd, up, right;
					LightingPostProcessMath::GetReflectionProbeFaceBasis(face, fwd, up, right);
					const glm::mat4 faceView = glm::lookAt(src.Position, src.Position + fwd, up);
					const uint32_t tile = baseSlot + face;
					rig.LocalShadows.LocalShadowViewProjections[tile] =
						AdaptViewProjectionForOffscreen(faceProj * faceView, !glDepthConvention);
					rig.LocalShadows.LocalShadowParams[tile] = glm::vec4(
						static_cast<float>(tile % 4u) * kTileScaleUV,
						static_cast<float>(tile / 4u) * kTileScaleUV,
						kTileScaleUV,
						1.0f);
				}
				assignedBaseSlot = static_cast<float>(baseSlot);
				localShadowSlot += 6u;
				++pointShadowCount;
			}

			GpuLightEx ex;
			ex.PositionType = { src.Position.x, src.Position.y, src.Position.z, 0.0f };
			ex.ColorIntensity = { src.Color.r, src.Color.g, src.Color.b, src.Intensity };
			ex.DirectionRange = { std::max(src.Range, 0.01f), 0.0f, 0.0f, std::max(src.Range, 0.01f) };
			ex.Extra0 = { 0.0f, 0.0f, assignedBaseSlot, 0.0022f };
			ex.Extra1 = { 0.05f, 0.0f, 0.0f, 1.0f };
			pushDynamicLight(ex);
		}

		for (size_t si = 0; si < spotLights.size(); ++si)
		{
			const SpotLightData& src = spotLights[si];
			const glm::vec3 dir = glm::length(src.Direction) > 1e-5f
				? glm::normalize(src.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
			const float innerDeg = std::clamp(src.InnerConeAngle, 0.0f, 89.0f);
			const float outerDeg = std::clamp(src.OuterConeAngle, innerDeg + 0.1f, 89.5f);
			const float cosInner = std::cos(glm::radians(innerDeg));
			const float cosOuter = std::cos(glm::radians(outerDeg));
			const float assignedShadowSlot = spotAssignedSlots[si];

			GpuLightEx ex;
			ex.PositionType = { src.Position.x, src.Position.y, src.Position.z, 2.0f };
			ex.ColorIntensity = { src.Color.r, src.Color.g, src.Color.b, src.Intensity };
			ex.DirectionRange = { dir.x, dir.y, dir.z, std::max(src.Range, 0.01f) };
			ex.Extra0 = { cosInner, cosOuter, assignedShadowSlot, 0.0018f };
			ex.Extra1 = { 0.05f, 0.0f, 0.0f, 1.0f };
			pushDynamicLight(ex);
		}

		uint32_t areaPacked = 0;
		for (const AreaLightData& src : areaLights)
		{
			if (src.Intensity <= 0.0f || src.Range <= 0.05f)
				continue;
			const glm::vec3 dir = glm::length(src.Direction) > 1e-5f
				? glm::normalize(src.Direction) : glm::vec3(0.0f, -1.0f, 0.0f);
			glm::vec3 right = glm::length(src.Right) > 1e-5f
				? glm::normalize(src.Right - dir * glm::dot(src.Right, dir))
				: glm::normalize(glm::cross((std::abs(dir.y) < 0.98f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f)), dir));
			const float typeCode = (src.Shape == 1) ? 4.0f : ((src.Shape == 2) ? 5.0f : 3.0f);

			GpuLightEx ex;
			ex.PositionType = { src.Position.x, src.Position.y, src.Position.z, typeCode };
			ex.ColorIntensity = { src.Color.r, src.Color.g, src.Color.b, src.Intensity };
			ex.DirectionRange = { dir.x, dir.y, dir.z, std::max(src.Range, 0.1f) };
			ex.Extra0 = { std::max(0.025f, src.Width * 0.5f), std::max(0.025f, src.Height * 0.5f), src.TwoSided ? 1.0f : 0.0f, std::clamp(src.Softness, 0.0f, 1.0f) };
			ex.Extra1 = { right.x, right.y, right.z, std::max(0.0f, src.SpecularScale) };
			if (pushDynamicLight(ex))
				++areaPacked;
		}

		rig.SpotShadowCount = spotShadowCount;
		rig.PointShadowCount = pointShadowCount;
		rig.TotalLocalShadowTiles = localShadowSlot;
		rig.AreaLights = areaPacked;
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
		// Encode total dynamic SSBO light count [0..256] in LightCounts.z bits [16..24]
		rig.Uniforms.LightCounts.z = (rig.Uniforms.LightCounts.z & 0xFFFFu)
			| ((static_cast<uint32_t>(rig.DynamicLights.size()) & 0x1FFu) << 16u);
		rig.Uniforms.ShadowParams.z = static_cast<float>(GetShadowMapSize());
		const char* csmEnv = std::getenv("WLD_CSM_DEBUG");
		const bool envDebug = (csmEnv != nullptr && std::strcmp(csmEnv, "0") != 0 && std::strlen(csmEnv) > 0);
		if (IsCascadeDebugVisualization() || envDebug)
		{
			rig.Uniforms.LightCounts.z |= 0x100u;
		}

		const glm::vec3 ambBase = glm::vec3(rig.Uniforms.Ambient) * rig.Uniforms.Ambient.a;
		glm::vec3 sunColor(0.0f);
		if (directionalCount > 0)
		{
			const auto& dir0 = rig.Uniforms.Lights[0];
			sunColor = glm::vec3(dir0.ColorIntensity) * std::min(dir0.ColorIntensity.a, 4.0f) * 0.12f;
		}
		rig.Uniforms.SkyIrradianceSH[0] = glm::vec4(ambBase * glm::vec3(0.92f, 1.02f, 1.18f) + sunColor * 0.35f, 1.0f);
		rig.Uniforms.SkyIrradianceSH[1] = glm::vec4(ambBase * glm::vec3(1.05f, 1.00f, 0.94f) + sunColor * 0.50f, 0.35f);
		rig.Uniforms.SkyIrradianceSH[2] = glm::vec4(ambBase * glm::vec3(0.58f, 0.52f, 0.46f) + sunColor * 0.20f, 1.0f);
		rig.Uniforms.GIProbeVolumeBounds[1].w = 0.0f;
		rig.Uniforms.GIProbeBounceColor[1].w = 0.0f;
		return rig;
	}

	float Renderer3D::ComputeGIProbeVolumeWeight(const GIProbeVolumeData& volume, const glm::vec3& worldPosition)
	{
		if (!volume.Enabled || volume.BounceIntensity <= 0.0f)
			return 0.0f;

		const glm::vec3 localOffset = glm::transpose(volume.Rotation) * (worldPosition - volume.Center);
		const glm::vec3 halfExtents = glm::max(volume.WorldHalfExtents, glm::vec3(1e-4f));
		const glm::vec3 excess = glm::max(glm::abs(localOffset) - halfExtents, glm::vec3(0.0f));
		const float outsideDist = glm::length(excess);
		if (outsideDist <= 1e-5f)
			return 1.0f;

		const float blendDist = std::max(volume.BlendDistance, 1e-4f);
		if (outsideDist >= blendDist)
			return 0.0f;

		const float t = glm::clamp(outsideDist / blendDist, 0.0f, 1.0f);
		return 1.0f - t * t * (3.0f - 2.0f * t);
	}

	void Renderer3D::ConfigureGlobalIllumination(
		LightRig& rig,
		const glm::vec3& cameraPosition,
		float aoIntensity,
		const glm::vec3& skyZenithColor,
		const glm::vec3& skyHorizonColor,
		const glm::vec3& skyGroundColor,
		const std::vector<GIProbeVolumeData>& probeVolumes,
		float iblSpecularIntensity,
		float tonemapMode)
	{
		rig.Uniforms.CameraPositionAO = glm::vec4(cameraPosition, glm::clamp(aoIntensity, 0.0f, 2.0f));

		const glm::vec3 ambBase = glm::vec3(rig.Uniforms.Ambient) * rig.Uniforms.Ambient.a;
		glm::vec3 sunRadiance(0.0f);
		if (rig.Uniforms.LightCounts.x > 0u)
		{
			const auto& dir0 = rig.Uniforms.Lights[0];
			sunRadiance = glm::vec3(dir0.ColorIntensity) * std::min(dir0.ColorIntensity.a, 5.0f);
		}

		const glm::vec3 zenithIrr = glm::max(skyZenithColor * 0.55f + ambBase * 0.65f + sunRadiance * 0.08f, glm::vec3(0.0f));
		const glm::vec3 horizonIrr = glm::max(skyHorizonColor * 0.50f + ambBase * 0.55f + sunRadiance * 0.14f, glm::vec3(0.0f));
		const glm::vec3 groundIrr = glm::max(skyGroundColor * 0.45f + ambBase * 0.40f + sunRadiance * 0.10f, glm::vec3(0.0f));

		rig.Uniforms.SkyIrradianceSH[0] = glm::vec4(zenithIrr, std::max(0.0f, iblSpecularIntensity));
		rig.Uniforms.SkyIrradianceSH[1] = glm::vec4(horizonIrr, 0.35f);
		rig.Uniforms.SkyIrradianceSH[2] = glm::vec4(groundIrr, tonemapMode);

		const GIProbeVolumeData* dominant = nullptr;
		float bestScore = -1.0f;
		for (const auto& vol : probeVolumes)
		{
			if (!vol.Enabled || vol.BounceIntensity <= 0.0f)
				continue;
			const float w = ComputeGIProbeVolumeWeight(vol, cameraPosition);
			const float dist = glm::distance(cameraPosition, vol.Center);
			const float volumeSpan = vol.WorldHalfExtents.x * vol.WorldHalfExtents.y * vol.WorldHalfExtents.z;
			const float score = w * 1000.0f + std::min(volumeSpan, 10000.0f) * 0.01f - dist * 0.005f;
			if (score > bestScore)
			{
				bestScore = score;
				dominant = &vol;
			}
		}

		if (!dominant)
		{
			rig.Uniforms.GIProbeVolumeBounds[1].w = 0.0f;
			rig.Uniforms.GIProbeBounceColor[1].w = 0.0f;
			return;
		}

		glm::vec3 localPointBounce(0.0f);
		const uint32_t totalLights = std::min(
			rig.Uniforms.LightCounts.x + rig.Uniforms.LightCounts.y + rig.Uniforms.LightCounts.w,
			MaxLights);
		for (uint32_t i = 0; i < totalLights; ++i)
		{
			const auto& l = rig.Uniforms.Lights[i];
			if (std::abs(l.PositionType.w - 1.0f) < 0.25f)
				continue;
			const glm::vec3 lightPos(l.PositionType);
			const float lw = ComputeGIProbeVolumeWeight(*dominant, lightPos);
			if (lw > 0.0f)
			{
				localPointBounce += glm::vec3(l.ColorIntensity) * std::min(l.ColorIntensity.a, 6.0f) * (lw * 0.05f);
			}
		}

		glm::vec3 probeSky = dominant->SkyBounceTint;
		glm::vec3 probeGround = dominant->GroundBounceColor;
		if (dominant->AutoSyncWeather)
		{
			const float skyLuma = glm::clamp(glm::dot(zenithIrr + horizonIrr, glm::vec3(0.2126f, 0.7152f, 0.0722f)), 0.15f, 2.5f);
			probeSky = dominant->SkyBounceTint * glm::mix(glm::vec3(skyLuma * 0.6f), zenithIrr + horizonIrr * 0.5f, 0.45f);
			probeGround = dominant->GroundBounceColor * glm::mix(glm::vec3(skyLuma * 0.5f), groundIrr + sunRadiance * 0.25f, 0.50f);
		}
		probeSky += localPointBounce * 0.6f;
		probeGround += localPointBounce;

		const float gridDensity = static_cast<float>(
			std::max<uint32_t>(1u, (static_cast<uint32_t>(dominant->GridCountX)
				+ static_cast<uint32_t>(dominant->GridCountY)
				+ static_cast<uint32_t>(dominant->GridCountZ)) / 3u));

		rig.Uniforms.GIProbeVolumeBounds[0] = glm::vec4(dominant->Center, std::max(0.05f, dominant->BlendDistance));
		rig.Uniforms.GIProbeVolumeBounds[1] = glm::vec4(glm::max(dominant->WorldHalfExtents, glm::vec3(0.05f)), std::max(0.0f, dominant->BounceIntensity));
		rig.Uniforms.GIProbeBounceColor[0] = glm::vec4(glm::max(probeSky, glm::vec3(0.0f)), gridDensity);
		rig.Uniforms.GIProbeBounceColor[1] = glm::vec4(glm::max(probeGround, glm::vec3(0.0f)), 1.0f);
	}

	glm::vec3 Renderer3D::EvaluateGIIrradianceAt(
		const LightUniforms& uniforms,
		const glm::vec3& worldPosition,
		const glm::vec3& worldNormal,
		const std::vector<GIProbeVolumeData>* activeVolumes)
	{
		const glm::vec3 N = glm::length(worldNormal) > 1e-5f
			? glm::normalize(worldNormal) : glm::vec3(0.0f, 1.0f, 0.0f);

		const float upHemisphere = glm::clamp(N.y * 0.5f + 0.5f, 0.0f, 1.0f);
		const float horizonWeight = 1.0f - std::abs(N.y);
		const glm::vec3 zenithSH = glm::vec3(uniforms.SkyIrradianceSH[0]);
		const glm::vec3 horizonSH = glm::vec3(uniforms.SkyIrradianceSH[1]);
		const glm::vec3 groundSH = glm::vec3(uniforms.SkyIrradianceSH[2]);

		glm::vec3 skyIrradiance = glm::mix(groundSH, zenithSH, upHemisphere)
			+ horizonSH * (horizonWeight * 0.45f);

		if (uniforms.LightCounts.x > 0u)
		{
			const glm::vec3 sunDir = glm::length(glm::vec3(uniforms.Lights[0].DirectionRange)) > 1e-5f
				? glm::normalize(glm::vec3(uniforms.Lights[0].DirectionRange))
				: glm::vec3(0.0f, -1.0f, 0.0f);
			const glm::vec3 toSun = -sunDir;
			const float forwardScatter = glm::clamp(glm::dot(N, toSun) * 0.5f + 0.5f, 0.0f, 1.0f);
			const float bounceLobe = glm::clamp(glm::dot(N, glm::vec3(-toSun.x, std::abs(toSun.y), -toSun.z)), 0.0f, 1.0f);
			const glm::vec3 sunCol = glm::vec3(uniforms.Lights[0].ColorIntensity) * std::min(uniforms.Lights[0].ColorIntensity.a, 4.0f);
			skyIrradiance += sunCol * (forwardScatter * 0.06f + bounceLobe * 0.04f) * uniforms.SkyIrradianceSH[1].w;
		}

		if (activeVolumes && !activeVolumes->empty())
		{
			glm::vec3 accumProbeIrr(0.0f);
			float accumWeight = 0.0f;
			for (const auto& vol : *activeVolumes)
			{
				const float w = ComputeGIProbeVolumeWeight(vol, worldPosition);
				if (w <= 1e-5f)
					continue;
				const glm::vec3 localPos = glm::transpose(vol.Rotation) * (worldPosition - vol.Center);
				const glm::vec3 halfExt = glm::max(vol.WorldHalfExtents, glm::vec3(1e-4f));
				const float normY = glm::clamp(localPos.y / halfExt.y * 0.5f + 0.5f, 0.0f, 1.0f);
				const float normalSkyFactor = glm::clamp(N.y * 0.5f + 0.5f, 0.0f, 1.0f);
				const float verticalBlend = glm::clamp( glm::mix(normalSkyFactor, normY, 0.35f), 0.0f, 1.0f );
				const glm::vec3 probeIrr = glm::mix(vol.GroundBounceColor, vol.SkyBounceTint, verticalBlend) * vol.BounceIntensity;
				accumProbeIrr += probeIrr * w;
				accumWeight += w;
			}
			if (accumWeight > 1e-5f)
			{
				const float blendAlpha = glm::clamp(accumWeight, 0.0f, 1.0f);
				const glm::vec3 avgProbeIrr = accumProbeIrr / std::max(accumWeight, 1.0f);
				skyIrradiance = glm::mix(skyIrradiance, skyIrradiance * 0.35f + avgProbeIrr, blendAlpha);
			}
		}
		else if (uniforms.GIProbeBounceColor[1].w > 0.5f && uniforms.GIProbeVolumeBounds[1].w > 0.0f)
		{
			const glm::vec3 center = glm::vec3(uniforms.GIProbeVolumeBounds[0]);
			const float blendDist = std::max(uniforms.GIProbeVolumeBounds[0].w, 1e-4f);
			const glm::vec3 halfExt = glm::max(glm::vec3(uniforms.GIProbeVolumeBounds[1]), glm::vec3(1e-4f));
			const float bounceIntensity = uniforms.GIProbeVolumeBounds[1].w;

			const glm::vec3 localOffset = worldPosition - center;
			const glm::vec3 excess = glm::max(glm::abs(localOffset) - halfExt, glm::vec3(0.0f));
			const float outsideDist = glm::length(excess);
			if (outsideDist < blendDist)
			{
				const float t = glm::clamp(outsideDist / blendDist, 0.0f, 1.0f);
				const float w = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));
				const float normY = glm::clamp(localOffset.y / halfExt.y * 0.5f + 0.5f, 0.0f, 1.0f);
				const float normalSkyFactor = glm::clamp(N.y * 0.5f + 0.5f, 0.0f, 1.0f);
				const float verticalBlend = glm::clamp(glm::mix(normalSkyFactor, normY, 0.35f), 0.0f, 1.0f);
				const glm::vec3 probeSky = glm::vec3(uniforms.GIProbeBounceColor[0]);
				const glm::vec3 probeGround = glm::vec3(uniforms.GIProbeBounceColor[1]);
				const glm::vec3 probeIrr = glm::mix(probeGround, probeSky, verticalBlend) * bounceIntensity;
				skyIrradiance = glm::mix(skyIrradiance, skyIrradiance * 0.35f + probeIrr, w);
			}
		}

		return glm::max(skyIrradiance, glm::vec3(0.0f));
	}

	glm::vec3 Renderer3D::EvaluatePBRSurfaceLighting(
		const LightUniforms& uniforms,
		const glm::vec3& worldPosition,
		const glm::vec3& worldNormal,
		const glm::vec3& albedo,
		float metallic,
		float roughness,
		float shadowVisibility,
		float surfaceAO)
	{
		constexpr float kPi = 3.14159265359f;
		const glm::vec3 N = glm::length(worldNormal) > 1e-5f
			? glm::normalize(worldNormal) : glm::vec3(0.0f, 1.0f, 0.0f);
		const glm::vec3 camPos = glm::vec3(uniforms.CameraPositionAO);
		const glm::vec3 toCam = camPos - worldPosition;
		const glm::vec3 V = glm::length(toCam) > 1e-5f
			? glm::normalize(toCam) : glm::vec3(0.0f, 0.0f, 1.0f);

		const float clampedMetallic = glm::clamp(metallic, 0.0f, 1.0f);
		const float clampedRoughness = glm::clamp(roughness, 0.04f, 1.0f);
		const glm::vec3 cleanAlbedo = glm::max(albedo, glm::vec3(0.0f));
		const glm::vec3 F0 = glm::mix(glm::vec3(0.04f), cleanAlbedo, clampedMetallic);

		const float NdotV = std::max(glm::dot(N, V), 1e-4f);

		// 1. Global Illumination (Diffuse SH + Probe Volume + Split-Sum Specular IBL + Multi-Bounce AO)
		const glm::vec3 diffuseIrradiance = EvaluateGIIrradianceAt(uniforms, worldPosition, N, nullptr);
		const glm::vec3 F_ibl = F0 + (glm::max(glm::vec3(1.0f - clampedRoughness), F0) - F0) * std::pow(1.0f - NdotV, 5.0f);
		const glm::vec3 kS_ibl = F_ibl;
		const glm::vec3 kD_ibl = (glm::vec3(1.0f) - kS_ibl) * (1.0f - clampedMetallic);

		const float aoStrength = glm::clamp(uniforms.CameraPositionAO.w, 0.0f, 1.0f);
		const float hemiCavityAO = glm::clamp(N.y * 0.35f + 0.65f, 0.25f, 1.0f);
		const float rawAO = glm::clamp(surfaceAO * glm::mix(1.0f, hemiCavityAO, aoStrength * 0.65f), 0.05f, 1.0f);
		const glm::vec3 multiBounceAO = rawAO + (1.0f - rawAO) * rawAO * cleanAlbedo * 0.45f;

		const glm::vec3 R = glm::reflect(-V, N);
		const glm::vec3 reflEnvIrr = EvaluateGIIrradianceAt(uniforms, worldPosition, R, nullptr);
		const float specOcclusion = glm::clamp(std::pow(NdotV + rawAO, clampedRoughness * clampedRoughness) - 1.0f + rawAO, 0.0f, 1.0f);
		const float envMipAtten = (1.0f - clampedRoughness * 0.72f);
		const glm::vec3 specularIBL = reflEnvIrr * F_ibl * envMipAtten * specOcclusion * std::max(0.0f, uniforms.SkyIrradianceSH[0].w);

		glm::vec3 litColor = kD_ibl * cleanAlbedo * diffuseIrradiance * multiBounceAO + specularIBL;

		// 2. Direct Lighting (Cook-Torrance GGX Microfacet BRDF)
		const uint32_t lightCount = std::min(
			uniforms.LightCounts.x + uniforms.LightCounts.y + uniforms.LightCounts.w,
			MaxLights);
		for (uint32_t i = 0; i < lightCount; ++i)
		{
			const auto& light = uniforms.Lights[i];
			const float lightType = light.PositionType.w;
			glm::vec3 L(0.0f, 1.0f, 0.0f);
			float attenuation = 1.0f;

			if (lightType > 0.5f && lightType < 1.5f)
			{
				const glm::vec3 dir = glm::vec3(light.DirectionRange);
				L = glm::length(dir) > 1e-5f ? -glm::normalize(dir) : glm::vec3(0.0f, 1.0f, 0.0f);
			}
			else if (lightType > 1.5f)
			{
				const glm::vec3 offset = glm::vec3(light.PositionType) - worldPosition;
				const float dist = glm::length(offset);
				L = dist > 1e-5f ? (offset / dist) : glm::vec3(0.0f);
				const float range = std::max(light.DirectionRange.w, 1e-4f);
				const float falloff = glm::clamp(1.0f - dist / range, 0.0f, 1.0f);
				attenuation = falloff * falloff;

				const glm::vec3 spotDir = glm::length(glm::vec3(light.DirectionRange)) > 1e-5f
					? glm::normalize(glm::vec3(light.DirectionRange)) : glm::vec3(0.0f, -1.0f, 0.0f);
				const float cosAngle = glm::dot(spotDir, -L);
				const float cosInner = light.SpotAngles.x;
				const float cosOuter = light.SpotAngles.y;
				const float spotFalloff = glm::clamp((cosAngle - cosOuter) / std::max(cosInner - cosOuter, 1e-4f), 0.0f, 1.0f);
				attenuation *= spotFalloff * spotFalloff;
			}
			else
			{
				const glm::vec3 offset = glm::vec3(light.PositionType) - worldPosition;
				const float dist = glm::length(offset);
				L = dist > 1e-5f ? (offset / dist) : glm::vec3(0.0f);
				const float range = std::max(light.DirectionRange.x, 1e-4f);
				const float falloff = glm::clamp(1.0f - dist / range, 0.0f, 1.0f);
				attenuation = falloff * falloff;
			}

			const float NdotL = std::max(glm::dot(N, L), 0.0f);
			if (NdotL <= 0.0f || attenuation <= 0.0f)
				continue;

			const float vis = (lightType > 0.5f && lightType < 1.5f) ? glm::clamp(shadowVisibility, 0.0f, 1.0f) : 1.0f;
			const glm::vec3 radiance = glm::vec3(light.ColorIntensity) * light.ColorIntensity.a * attenuation * vis;

			const glm::vec3 H = glm::length(V + L) > 1e-5f ? glm::normalize(V + L) : N;
			const float NdotH = std::max(glm::dot(N, H), 0.0f);
			const float HdotV = std::max(glm::dot(H, V), 0.0f);

			// GGX Normal Distribution D
			const float a = clampedRoughness * clampedRoughness;
			const float a2 = a * a;
			const float denomD = (NdotH * NdotH * (a2 - 1.0f) + 1.0f);
			const float D = a2 / std::max(kPi * denomD * denomD, 1e-6f);

			// Smith-Schlick Geometry G
			const float r = clampedRoughness + 1.0f;
			const float k = (r * r) / 8.0f;
			const float g1V = NdotV / std::max(NdotV * (1.0f - k) + k, 1e-5f);
			const float g1L = NdotL / std::max(NdotL * (1.0f - k) + k, 1e-5f);
			const float G = g1V * g1L;

			// Schlick Fresnel F
			const glm::vec3 F = F0 + (glm::vec3(1.0f) - F0) * std::pow(1.0f - HdotV, 5.0f);

			const glm::vec3 specular = (D * G * F) / std::max(4.0f * NdotV * NdotL, 1e-4f);
			const glm::vec3 kD = (glm::vec3(1.0f) - F) * (1.0f - clampedMetallic);
			const glm::vec3 diffuse = kD * cleanAlbedo / kPi;

			litColor += (diffuse + specular) * radiance * NdotL;
		}

		// 3. Optional ACES Filmic Tonemapping
		if (uniforms.SkyIrradianceSH[2].w > 0.5f)
		{
			const glm::vec3 x = glm::max(litColor, glm::vec3(0.0f));
			litColor = glm::clamp((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f), glm::vec3(0.0f), glm::vec3(1.0f));
		}

		return glm::max(litColor, glm::vec3(0.0f));
	}


void Renderer3D::BuildClusteredLightGridCpu(const ClusterCullUniforms& uniforms, const std::vector<GpuLightEx>& lights, std::vector<glm::uvec4>& outGrid)
{
	outGrid.assign(ClusterGridTotalUvec4, glm::uvec4(0u));
	const float nearZ = std::max(uniforms.DepthParams.x, 0.05f);
	const float farZ = std::max(uniforms.DepthParams.y, nearZ + 1.0f);
	const float invLogRange = 1.0f / std::max(std::log(farZ / nearZ), 1e-4f);
	const uint32_t totalLights = static_cast<uint32_t>(std::min<size_t>(lights.size(), MaxDynamicLights));

	auto f2u = [](float f) -> uint32_t { uint32_t u = 0; std::memcpy(&u, &f, sizeof(uint32_t)); return u; };
	outGrid[0] = glm::uvec4(ClusterGridX, ClusterGridY, ClusterGridZ, uniforms.GridParams.w);
	outGrid[1] = glm::uvec4(f2u(nearZ), f2u(farZ), f2u(invLogRange), totalLights);
	outGrid[2] = glm::uvec4(f2u(uniforms.ScreenParams.x), f2u(uniforms.ScreenParams.y), f2u(uniforms.ScreenParams.z), f2u(uniforms.ScreenParams.w));
	outGrid[3] = glm::uvec4(f2u(uniforms.CamForward.x), f2u(uniforms.CamForward.y), f2u(uniforms.CamForward.z), 0u);

	auto screenToViewNear = [&](const glm::vec2& uv) -> glm::vec3
	{
		const glm::vec4 clip(uv.x * 2.0f - 1.0f, uv.y * 2.0f - 1.0f, 0.0f, 1.0f);
		const glm::vec4 vp = uniforms.InvProjection * clip;
		return glm::vec3(vp) / std::max(std::abs(vp.w), 1e-5f);
	};
	auto intersectZ = [](const glm::vec3& rayDir, float zNeg) -> glm::vec3
	{
		return rayDir * (zNeg / std::min(rayDir.z, -1e-5f));
	};

	std::vector<glm::vec3> lightViewPos(totalLights, glm::vec3(0.0f));
	std::vector<float> lightRadius(totalLights, 0.0f);
	std::vector<bool> lightIsDir(totalLights, false);
	for (uint32_t li = 0; li < totalLights; ++li)
	{
		const GpuLightEx& l = lights[li];
		if (l.PositionType.w > 0.5f && l.PositionType.w < 1.5f)
		{
			lightIsDir[li] = true;
		}
		else
		{
			lightViewPos[li] = glm::vec3(uniforms.View * glm::vec4(glm::vec3(l.PositionType), 1.0f));
			float r = std::max(l.DirectionRange.w, 0.25f);
			if (l.PositionType.w > 2.5f)
				r += glm::length(glm::vec2(l.Extra0.x, l.Extra0.y));
			lightRadius[li] = r;
		}
	}

	for (uint32_t cz = 0; cz < ClusterGridZ; ++cz)
	{
		const float zNearSlice = -nearZ * std::pow(farZ / nearZ, static_cast<float>(cz) / static_cast<float>(ClusterGridZ));
		const float zFarSlice  = -nearZ * std::pow(farZ / nearZ, static_cast<float>(cz + 1u) / static_cast<float>(ClusterGridZ));
		for (uint32_t cy = 0; cy < ClusterGridY; ++cy)
		{
			const float vMin = static_cast<float>(cy) / static_cast<float>(ClusterGridY);
			const float vMax = static_cast<float>(cy + 1u) / static_cast<float>(ClusterGridY);
			for (uint32_t cx = 0; cx < ClusterGridX; ++cx)
			{
				const float uMin = static_cast<float>(cx) / static_cast<float>(ClusterGridX);
				const float uMax = static_cast<float>(cx + 1u) / static_cast<float>(ClusterGridX);
				const glm::vec3 r00 = screenToViewNear({ uMin, vMin });
				const glm::vec3 r10 = screenToViewNear({ uMax, vMin });
				const glm::vec3 r01 = screenToViewNear({ uMin, vMax });
				const glm::vec3 r11 = screenToViewNear({ uMax, vMax });
				const glm::vec3 corners[8] = {
					intersectZ(r00, zNearSlice), intersectZ(r10, zNearSlice),
					intersectZ(r01, zNearSlice), intersectZ(r11, zNearSlice),
					intersectZ(r00, zFarSlice),  intersectZ(r10, zFarSlice),
					intersectZ(r01, zFarSlice),  intersectZ(r11, zFarSlice)
				};
				glm::vec3 bMin = corners[0], bMax = corners[0];
				for (int k = 1; k < 8; ++k) { bMin = glm::min(bMin, corners[k]); bMax = glm::max(bMax, corners[k]); }

				uint32_t words[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
				uint32_t hits = 0;
				for (uint32_t li = 0; li < totalLights && hits < 31u; ++li)
				{
					bool inter = lightIsDir[li];
					if (!inter)
					{
						const glm::vec3 closest = glm::clamp(lightViewPos[li], bMin, bMax);
						const glm::vec3 diff = lightViewPos[li] - closest;
						inter = glm::dot(diff, diff) <= (lightRadius[li] * lightRadius[li]);
					}
					if (inter)
					{
						const uint32_t byteSlot = 1u + hits;
						words[byteSlot >> 2u] |= ((li & 0xFFu) << ((byteSlot & 3u) * 8u));
						++hits;
					}
				}
				words[0] |= (hits & 0xFFu);
				const uint32_t baseU4 = 4u + ((cz * ClusterGridY + cy) * ClusterGridX + cx) * 2u;
				outGrid[baseU4 + 0u] = glm::uvec4(words[0], words[1], words[2], words[3]);
				outGrid[baseU4 + 1u] = glm::uvec4(words[4], words[5], words[6], words[7]);
			}
		}
	}
}
}
