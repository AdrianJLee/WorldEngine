#include "Renderer3D_Internal.h"
#include "World/Renderer/GIProbeSolver.h"
#include "World/Renderer/LocalVolumeSurface.h"

namespace World
{

using namespace Renderer3DDetail;

namespace Renderer3DDetail
{

const char* SurfaceVariantLabel(SurfacePipelineVariant variant){
			switch (variant)
			{
				case SurfacePipelineVariant::Solid: return "solid";
				case SurfacePipelineVariant::Transparent: return "transparent";
				case SurfacePipelineVariant::Additive: return "additive";
				case SurfacePipelineVariant::Instanced: return "instanced";
				case SurfacePipelineVariant::Skinned: return "skinned";
				default: return "unknown";
			}
		}


void WarnSurfaceFallbackOnce(const std::string& key, SurfacePipelineVariant variant, const std::string& reason){
			static std::vector<std::string> warned;
			const std::string tag = key + "|" + SurfaceVariantLabel(variant);
			for (const std::string& existing : warned)
				if (existing == tag)
					return;
			if (warned.size() >= 16)
				return;
			warned.push_back(tag);
			WLD_CORE_WARN("Renderer3D: Surface pipeline variant '{0}' unavailable (key '{1}'), fallback to engine pipeline: {2}",
				SurfaceVariantLabel(variant), key, reason);
		}


uint32_t ParamTypeByteSize(ParamType type){
			switch (type)
			{
				case ParamType::Float:
				case ParamType::Int:
				case ParamType::Bool:  return 4;
				case ParamType::Vec2:  return 8;
				case ParamType::Vec3:  return 12;
				case ParamType::Vec4:
				case ParamType::Color: return 16;
				default:               return 0;
			}
		}


void PackSurfaceParamBytes(const Ref<Material>& material, const MaterialParamLayout& layout, std::vector<uint8_t>* out){
			const std::vector<MaterialParamDecl>& table = material->Params();
			MaterialParamLayout packable = layout;
			packable.Fields.clear();
			std::vector<std::string> skipped;
			for (const MaterialParamLayoutField& field : layout.Fields)
			{
				const MaterialParamDecl* decl = FindParamDecl(table, field.Name);
				if (!decl)
				{
					skipped.push_back(field.Name + "(missing annotation)");
					continue;
				}
				if (!IsReflectedTypeCompatible(decl->Type, field.ReflectedType)
					|| ParamTypeByteSize(decl->Type) != field.Size)
				{
					skipped.push_back(field.Name + "(annotation type does not match layout)");
					continue;
				}
				if (field.Offset + field.Size > layout.CbufferSize)
				{
					skipped.push_back(field.Name + "(field out of bounds)");
					continue;
				}
				packable.Fields.push_back(field);
			}
			if (!skipped.empty())
			{
				std::string names;
				for (const std::string& name : skipped)
					names += (names.empty() ? "" : ", ") + name;
				WLD_CORE_WARN("Renderer3D: Material '{0}' parameter block mismatch with annotation, skipping {1} fields (padded with 0): {2}",
					material->GetPath(), skipped.size(), names);
			}
			std::vector<MaterialParamOverride> resolved;
			resolved.reserve(table.size());
			for (const MaterialParamDecl& decl : table)
			{
				if (IsTextureParamType(decl.Type))
					continue;
				resolved.push_back(MaterialParamOverride { decl.Name, material->ResolvedParamValue(decl.Name) });
			}
			std::string error;
			if (PackParamValues(packable, table, resolved, out, &error))
				return;
			WLD_CORE_WARN("Renderer3D: Material parameter packing failed, falling back to annotated defaults: {0}", error);
			resolved.clear();
			if (PackParamValues(packable, table, resolved, out, &error))
				return;
			WLD_CORE_WARN("Renderer3D: Material parameter defaults packing failed, writing zero bytes: {0}", error);
			out->assign(layout.CbufferSize, 0);
		}


void QueueSurfaceUpdate(State& state, const Ref<Material>& material, uint32_t slot){
			state.PendingSurfaceUpdates.emplace_back(material.get(), material);
			state.PendingSurfaceSlots.push_back(slot);
			state.PendingSurfaceNonBlocking.push_back(state.NonBlockingTextures ? 1u : 0u);
		}


SurfaceDrawState PrepareSurfaceDraw(State& state, const Ref<Material>& material, SurfacePipelineVariant variant, uint32_t slot){
			SurfaceDrawState draw;
			if (!material)
				return draw;
			const std::string key = material->SurfaceKey();
			if (key.empty())
				return draw;
			size_t version = SurfacePublishedVersion(key);
			if (version == 0)
			{
				MaterialLibrary::Get().EnsureCookedSurfacePipeline(*material);
				version = SurfacePublishedVersion(key);
			}
			if (version == 0)
				return draw;
			Rhi::Handle<Rhi::Pipeline> pipeline;
			if (!FetchSurfacePipeline(key, variant, &pipeline, material->GetDesc().DoubleSided))
			{
				WarnSurfaceFallbackOnce(key, variant,
					"The vertex stage for this variant did not build a pipeline (keep VSMain/VSMainInstanced/VSMainSkinned when editing the material shader source)");
				return draw;
			}

			State::SurfaceMaterialGpu& gpu = state.SurfaceCache[material.get()];
			const uint32_t revision = material->GetRevision();
			if (gpu.Owner != material)
			{
				gpu = State::SurfaceMaterialGpu {};
				gpu.Owner = material;
			}
			if (gpu.Key != key || gpu.Version != version)
			{
				MaterialParamLayout layout;
				const bool hasLayout = FetchSurfaceParamLayout(key, &layout);
				const uint32_t previousMask = SurfaceNeededBindings(gpu.Layout, gpu.HasLayout);
				const uint32_t nextMask = SurfaceNeededBindings(layout, hasLayout);
				const uint32_t nextSize = hasLayout ? layout.CbufferSize : 0;
				const bool invalidate = previousMask != nextMask || gpu.ParamSize != nextSize;
				gpu.Key = key;
				gpu.KeyRevision = revision;
				gpu.Version = version;
				gpu.Layout = layout;
				gpu.HasLayout = hasLayout;
				gpu.ParamSize = nextSize;
				if (invalidate)
				{
					for (uint32_t index = 0; index < Renderer::FramesInFlight; ++index)
					{
						gpu.WrittenMask[index] = 0;
						gpu.ParamRevision[index] = 0;
						gpu.DescRevision[index] = 0;
					}
				}
			}

			if (gpu.HasLayout && gpu.ParamSize > 0)
			{
				Rhi::Handle<Rhi::Buffer>& buffer = gpu.ParamBuffers[slot];
				if (!buffer)
				{
					Rhi::BufferDesc desc;
					desc.Size = gpu.ParamSize;
					desc.Usage = Rhi::BufferUsageUniform;
					desc.Memory = Rhi::MemoryHint::HostVisible;
					desc.DebugName = "Renderer3D.SurfaceParamUBO";
					buffer = Renderer::GetDevice()->CreateBuffer(desc);
				}
				if (buffer && gpu.ParamRevision[slot] != revision)
				{
					std::vector<uint8_t> bytes;
					PackSurfaceParamBytes(material, gpu.Layout, &bytes);
					if (bytes.size() == gpu.ParamSize)
						buffer->SetData(bytes.data(), bytes.size());
					gpu.ParamRevision[slot] = revision;
				}
				draw.ParamBuffer = buffer;
			}

			Rhi::Handle<Rhi::DescriptorSet>& set = gpu.Sets[slot];
			if (!set)
				set = Renderer::GetDevice()->CreateDescriptorSet(state.SurfaceMaterialLayout);
			const uint32_t needed = SurfaceNeededBindings(gpu.Layout, gpu.HasLayout);
			const bool written = (gpu.WrittenMask[slot] & needed) == needed;
			if (!written || gpu.DescRevision[slot] != revision || gpu.PendingTextures[slot])
			{
				gpu.PendingTextures[slot] = false;
				QueueSurfaceUpdate(state, material, slot);
				gpu.DescRevision[slot] = revision;
			}
			draw.SurfaceSet = written ? set : state.SurfaceDefaultSets[slot % Renderer::FramesInFlight];
			draw.Active = true;
			draw.Pipeline = pipeline;
			return draw;
		}


float NormalBc5Flag(const MaterialDesc* desc){
			if (!desc || desc->NormalTexture.empty())
				return 0.0f;
			static const bool s_Disabled = []()
			{
				const char* value = std::getenv("WLD_ENGINE_NORMAL_BC5");
				return value && value[0] != '\0' && std::strcmp(value, "0") == 0;
			}();
			if (s_Disabled)
				return 0.0f;
			return TextureLibrary::Get().IsBc5Artifact(desc->NormalTexture, /*srgb*/ false)
				? 1.0f : 0.0f;
		}

float WrinkleNormalBc5Flag(const MaterialDesc* desc){
			if (!desc || desc->WrinkleNormalTexture.empty())
				return 0.0f;
			static const bool s_Disabled = []()
			{
				const char* value = std::getenv("WLD_ENGINE_NORMAL_BC5");
				return value && value[0] != '\0' && std::strcmp(value, "0") == 0;
			}();
			if (s_Disabled)
				return 0.0f;
			return TextureLibrary::Get().IsBc5Artifact(desc->WrinkleNormalTexture, /*srgb*/ false)
				? 1.0f : 0.0f;
		}


Rhi::Handle<Rhi::Sampler> TextureSamplerFor(const std::string& path, bool srgb, const Rhi::Handle<Rhi::Sampler>& shared){
			Rhi::Handle<Rhi::Sampler> sampler = TextureLibrary::Get().GetSampler(path, srgb);
			return sampler ? sampler : shared;
		}


void FlushSurfaceUpdates(State& state){
			for (size_t index = 0; index < state.PendingSurfaceUpdates.size(); ++index)
			{
				const Ref<Material>& material = state.PendingSurfaceUpdates[index].second;
				const uint32_t slot = state.PendingSurfaceSlots[index] % Renderer::FramesInFlight;
				const auto cached = state.SurfaceCache.find(material.get());
				if (cached == state.SurfaceCache.end())
					continue;
				State::SurfaceMaterialGpu& gpu = cached->second;
				Rhi::Handle<Rhi::DescriptorSet>& set = gpu.Sets[slot];
				if (!set)
					continue;

				const bool nonBlocking = index < state.PendingSurfaceNonBlocking.size()
					&& state.PendingSurfaceNonBlocking[index] != 0;
				bool anyPending = false;
				const auto fetchTex = [&](const std::string& p, bool srgb)
				{
					if (!nonBlocking)
						return TextureLibrary::Get().Get(p, srgb);
					bool pending = false;
					Rhi::Handle<Rhi::Texture> tex = TextureLibrary::Get().GetOrRequestAsync(p, srgb, &pending);
					anyPending |= pending;
					return tex;
				};
				const MaterialDesc& desc = material->GetDesc();
				std::vector<Rhi::DescriptorWrite> writes;
				writes.reserve(2 + gpu.Layout.Textures.size());
				Rhi::DescriptorWrite albedo;
				albedo.Binding = 1;
				albedo.Type = Rhi::DescriptorType::CombinedImageSampler;
				albedo.Texture = fetchTex(desc.AlbedoTexture, /*srgb*/ true);
				albedo.Sampler = TextureSamplerFor(desc.AlbedoTexture, /*srgb*/ true, state.MaterialSampler);
				writes.push_back(albedo);
				Rhi::DescriptorWrite normal;
				normal.Binding = 2;
				normal.Type = Rhi::DescriptorType::CombinedImageSampler;
				normal.Texture = fetchTex(desc.NormalTexture, /*srgb*/ false);
				normal.Sampler = TextureSamplerFor(desc.NormalTexture, /*srgb*/ false, state.MaterialSampler);
				writes.push_back(normal);
				for (const MaterialParamTextureSlot& texture : gpu.Layout.Textures)
				{
					const std::string& tp = material->ResolvedParamValue(texture.Name);
					Rhi::DescriptorWrite write;
					write.Binding = texture.Binding;
					write.Type = Rhi::DescriptorType::CombinedImageSampler;
					write.Texture = fetchTex(tp, /*srgb*/ true);
					write.Sampler = TextureSamplerFor(tp, /*srgb*/ true, state.MaterialSampler);
					writes.push_back(write);
				}
				set->Update(writes);
				gpu.WrittenMask[slot] |= SurfaceNeededBindings(gpu.Layout, gpu.HasLayout);
				gpu.DescRevision[slot] = material->GetRevision();
				gpu.PendingTextures[slot] = anyPending;
			}
			state.PendingSurfaceUpdates.clear();
			state.PendingSurfaceSlots.clear();
			state.PendingSurfaceNonBlocking.clear();
		}


bool BuildMorphUniformsForDraw(const State& state, const MeshGpu& mesh, MorphUniforms& outMorph)
{
	outMorph = MorphUniforms{};
	if (mesh.MorphTargetCount == 0u || !mesh.MorphDeltaBuffer || mesh.VertexCount == 0u)
		return false;
	const uint32_t targetCount = std::min(mesh.MorphTargetCount, Renderer3D::MaxMorphTargets);
	bool anyNonZero = false;
	if (state.NextDraw.Active && state.NextDraw.MorphWeightCount > 0u)
	{
		const uint32_t count = std::min(targetCount, state.NextDraw.MorphWeightCount);
		for (uint32_t i = 0; i < count; ++i)
		{
			const float w = state.NextDraw.MorphWeights[i];
			outMorph.Weights[i >> 2u][i & 3u] = w;
			if (std::fabs(w) > 1e-5f) anyNonZero = true;
		}
	}
	else if (mesh.Owner)
	{
		const auto& defaults = mesh.Owner->GetDefaultMorphWeights();
		const uint32_t count = std::min<uint32_t>(targetCount, static_cast<uint32_t>(defaults.size()));
		for (uint32_t i = 0; i < count; ++i)
		{
			const float w = defaults[i];
			outMorph.Weights[i >> 2u][i & 3u] = w;
			if (std::fabs(w) > 1e-5f) anyNonZero = true;
		}
	}
	if (!anyNonZero)
		return false;
	outMorph.MorphInfo = glm::uvec4(targetCount, mesh.VertexCount, 0u, 0u);
	return true;
}

void DrawSkinnedObject(State& state, const MeshGpu& mesh, const glm::mat4& transform, int32_t entityId, const glm::vec4* baseColor, const glm::mat4* palette, uint32_t paletteCount, uint32_t objectIndex, uint32_t paletteSlot, uint32_t indexCount, uint32_t firstIndex, const Rhi::Handle<Rhi::Pipeline>& pipeline, const Ref<Material>& material, uint32_t slot, bool shadow, bool uploadBones){
			if (!mesh.VertexBuffer || !pipeline)
				return;
			const bool useDqs = state.NextDraw.Active && (state.NextDraw.SkinningMode == 1u);
			const glm::mat4* prevPal = state.NextDraw.Active ? state.NextDraw.PrevPalette : nullptr;
			const uint32_t prevPalCount = state.NextDraw.Active ? state.NextDraw.PrevPaletteCount : 0u;
			Rhi::Handle<Rhi::Buffer>& boneBuffer = state.PaletteBuffers[slot][paletteSlot];
			if (uploadBones || !boneBuffer)
				WriteBoneUniforms(state, slot, palette, paletteCount, boneBuffer, prevPal, prevPalCount);

			Rhi::Handle<Rhi::Buffer>& objectBuffer = shadow
				? state.ShadowUniformBuffers[slot][objectIndex]
				: state.ObjectUniformBuffers[slot][objectIndex];
			Rhi::Handle<Rhi::DescriptorSet>& objectSet = shadow
				? state.ShadowObjectSets[slot][objectIndex]
				: state.ObjectSets[slot][objectIndex];
			ObjectUniforms uniforms;
			uniforms.Model = transform;
			uniforms.PrevModel = (state.NextDraw.Active && state.NextDraw.HasPrevModel)
				? state.NextDraw.PrevModel : transform;
			uniforms.EntityId = { entityId, 0, 0, 0 };
			const MaterialDesc* desc = material ? &material->GetDesc() : nullptr;
			const uint8_t lodFade = state.NextDraw.Active ? state.NextDraw.LodFadeByte : 0u;
			MorphUniforms morphUniforms;
			const bool hasMorph = BuildMorphUniformsForDraw(state, mesh, morphUniforms);
			float maxActiveMorphWeight = 0.0f;
			if (hasMorph)
			{
				for (uint32_t m = 0; m < morphUniforms.MorphInfo.x; ++m)
					maxActiveMorphWeight = std::max(maxActiveMorphWeight, std::fabs(morphUniforms.Weights[m >> 2u][m & 3u]));
			}
			const bool hasMorphChannel = hasMorph || (mesh.MorphTargetCount > 0u && state.NextDraw.Active && state.NextDraw.MorphWeightCount > 0u);
			FillMaterialObjectUniforms(uniforms, desc, baseColor, mesh, useDqs, lodFade, hasMorphChannel, maxActiveMorphWeight);
			state.NextDraw = {};

			SurfaceDrawState surface;
			if (!shadow && material)
				surface = PrepareSurfaceDraw(state, material, SurfacePipelineVariant::Skinned, slot);
			WriteObjectUniformsEx(state, slot, objectIndex, uniforms, objectBuffer, objectSet, boneBuffer,
				surface.ParamBuffer, &mesh, hasMorph ? &morphUniforms : nullptr);

			Rhi::Handle<Rhi::DescriptorSet> materialSet;
			if (material)
				materialSet = (!shadow && surface.Active) ? surface.SurfaceSet : MaterialSetFor(state, material, slot);
			const Rhi::Handle<Rhi::Pipeline>& effectivePipeline =
				(!shadow && surface.Active) ? surface.Pipeline : pipeline;

			state.CommandBuffer->BindPipeline(effectivePipeline);
			state.CommandBuffer->BindDescriptorSet(objectSet, 1);
			if (materialSet)
				state.CommandBuffer->BindDescriptorSet(materialSet, 2);
			else if (state.DefaultMaterialSets[slot])
				state.CommandBuffer->BindDescriptorSet(state.DefaultMaterialSets[slot], 2);
			state.CommandBuffer->BindVertexBuffer(0, mesh.VertexBuffer);
			state.CommandBuffer->BindIndexBuffer(mesh.IndexBuffer);
			state.CommandBuffer->DrawIndexed(indexCount, 1, firstIndex);
			state.Stats.DrawCalls++;
			state.Stats.Triangles += indexCount / 3;
		}


Rhi::Handle<Rhi::DescriptorSet> MaterialSetFor(State& state, const Ref<Material>& material, uint32_t slot){
			const MaterialDesc& desc = material->GetDesc();
			State::MaterialGpu& gpu = state.MaterialCache[material.get()];
			if (gpu.Revision[slot] != material->GetRevision() || gpu.PendingTextures[slot] || !gpu.Sets[slot])
			{
				if (!gpu.Sets[slot])
					gpu.Sets[slot] = Renderer::GetDevice()->CreateDescriptorSet(state.MaterialLayout);
				gpu.Revision[slot] = material->GetRevision();
				gpu.PendingTextures[slot] = false;
				state.PendingMaterialUpdates.emplace_back(material.get(), material);
				state.PendingMaterialSlots.push_back(slot);
				state.PendingMaterialNonBlocking.push_back(state.NonBlockingTextures ? 1u : 0u);
			}
			return gpu.Sets[slot];
		}


void FlushMaterialUpdates(State& state){
			for (size_t i = 0; i < state.PendingMaterialUpdates.size(); ++i)
			{
				const Ref<Material>& material = state.PendingMaterialUpdates[i].second;
				const uint32_t slot = state.PendingMaterialSlots[i];
				State::MaterialGpu& gpu = state.MaterialCache[material.get()];
				if (!gpu.Sets[slot])
					continue;
				const bool nonBlocking = i < state.PendingMaterialNonBlocking.size()
					&& state.PendingMaterialNonBlocking[i] != 0;
				bool anyPending = false;
				const MaterialDesc& desc = material->GetDesc();
				const auto makeTexWrite = [&](uint32_t binding, const std::string& path, bool srgb)
				{
					Rhi::DescriptorWrite w;
					w.Binding = binding;
					w.Type = Rhi::DescriptorType::CombinedImageSampler;
					if (nonBlocking)
					{
						bool pending = false;
						w.Texture = TextureLibrary::Get().GetOrRequestAsync(path, srgb, &pending);
						anyPending |= pending;
					}
					else
					{
						w.Texture = TextureLibrary::Get().Get(path, srgb);
					}
					w.Sampler = TextureSamplerFor(path, srgb, state.MaterialSampler);
					return w;
				};
				Rhi::DescriptorWrite wrinkleWrite;
				wrinkleWrite.Binding = 9;
				wrinkleWrite.Type = Rhi::DescriptorType::CombinedImageSampler;
				if (desc.WrinkleNormalTexture.empty())
				{
					wrinkleWrite.Texture = state.DefaultFlatNormalTexture
						? state.DefaultFlatNormalTexture
						: TextureLibrary::Get().Get(std::string(), false);
					wrinkleWrite.Sampler = TextureSamplerFor(std::string(), false, state.MaterialSampler);
				}
				else if (nonBlocking)
				{
					bool wrinklePending = false;
					wrinkleWrite.Texture = TextureLibrary::Get().GetOrRequestAsync(desc.WrinkleNormalTexture, false, &wrinklePending);
					anyPending |= wrinklePending;
					if (wrinklePending && state.DefaultFlatNormalTexture)
						wrinkleWrite.Texture = state.DefaultFlatNormalTexture;
					wrinkleWrite.Sampler = TextureSamplerFor(desc.WrinkleNormalTexture, false, state.MaterialSampler);
				}
				else
				{
					wrinkleWrite.Texture = TextureLibrary::Get().Get(desc.WrinkleNormalTexture, false);
					wrinkleWrite.Sampler = TextureSamplerFor(desc.WrinkleNormalTexture, false, state.MaterialSampler);
				}
				gpu.Sets[slot]->Update({
					makeTexWrite(1, desc.AlbedoTexture, true),
					makeTexWrite(2, desc.NormalTexture, false),
					makeTexWrite(5, desc.MetallicRoughnessTexture, false),
					makeTexWrite(6, desc.OcclusionTexture, false),
					makeTexWrite(7, desc.EmissiveTexture, true),
					makeTexWrite(8, desc.HeightTexture, false),
					wrinkleWrite,
				});
				gpu.Revision[slot] = material->GetRevision();
				gpu.PendingTextures[slot] = anyPending;
			}
			state.PendingMaterialUpdates.clear();
			state.PendingMaterialSlots.clear();
			state.PendingMaterialNonBlocking.clear();
		}


void TraceSubmit(uint32_t index, uint32_t slot, uint32_t indexCount, const glm::mat4& transform, const glm::vec4& color){
			if (!std::getenv("WLD_TRACE_3D"))
				return;
			static int traced = 0;
			if (traced >= 12)
				return;
			traced++;
			WLD_CORE_INFO("[3d] submit#{0} slot={1} index={2} indices={3} model=[{4} {5} {6}] color=({7},{8},{9},{10})",
				traced, slot, index, indexCount,
				transform[3][0], transform[3][1], transform[3][2],
				color.r, color.g, color.b, color.a);
		}


void EnsureMeshBuffersFor(State& state, const Ref<Mesh>& mesh){
			if (!mesh || state.MeshCache.find(mesh.get()) != state.MeshCache.end())
				return;

			const MeshDesc& desc = mesh->GetDesc();
			if (desc.VertexData.empty() || desc.Indices.empty())
				return; // GPU-only streams are registered by their owner.
			Rhi::BufferDesc vertexDesc;
			vertexDesc.Size = desc.VertexData.size();
			vertexDesc.Usage = Rhi::BufferUsageVertex;
			vertexDesc.InitialData = desc.VertexData.data();
			vertexDesc.DebugName = desc.DebugName + ".VB";
			Rhi::BufferDesc indexDesc;
			indexDesc.Size = desc.Indices.size() * sizeof(uint32_t);
			indexDesc.Usage = Rhi::BufferUsageIndex;
			indexDesc.InitialData = desc.Indices.data();
			indexDesc.DebugName = desc.DebugName + ".IB";

			MeshGpu gpu;
			// A volume changes neither topology nor vertex IDs. Reuse the
			// immutable source buffers across all instances and in-flight slots.
			if (const auto& source = LocalVolumeSurface::Source(*mesh))
			{
				EnsureMeshBuffersFor(state, source);
				const auto base = state.MeshCache.find(source.get());
				if (base == state.MeshCache.end() || !base->second.IndexBuffer ||
					(source->HasMorphTargets() && !base->second.MorphDeltaBuffer))
					return;
				gpu.IndexBuffer = base->second.IndexBuffer;
				gpu.MorphDeltaBuffer = base->second.MorphDeltaBuffer;
			}
			gpu.VertexBuffer = Renderer::GetDevice()->CreateBuffer(vertexDesc);
			if (!gpu.IndexBuffer)
				gpu.IndexBuffer = Renderer::GetDevice()->CreateBuffer(indexDesc);
			gpu.IndexCount = mesh->GetIndexCount();
			gpu.VertexCount = mesh->GetVertexCount();
			gpu.HasSkin8 = mesh->HasSkin8();
			gpu.MorphTargetCount = mesh->GetMorphTargetCount();
			if (mesh->HasVertexExt())
			{
				const auto& ext = mesh->GetVertexExt();
				Rhi::BufferDesc extDesc;
				extDesc.Size = ext.size() * sizeof(GpuVertexExt);
				extDesc.Usage = Rhi::BufferUsageStorage;
				extDesc.InitialData = ext.data();
				extDesc.DebugName = desc.DebugName + ".VertexExtSSBO";
				gpu.VertexExtBuffer = Renderer::GetDevice()->CreateBuffer(extDesc);
			}
			if (!gpu.MorphDeltaBuffer && mesh->HasMorphTargets() && !mesh->GetPackedMorphDeltas().empty())
			{
				const auto& deltas = mesh->GetPackedMorphDeltas();
				Rhi::BufferDesc morphDesc;
				morphDesc.Size = deltas.size() * sizeof(GpuMorphDelta);
				morphDesc.Usage = Rhi::BufferUsageStorage;
				morphDesc.InitialData = deltas.data();
				morphDesc.DebugName = desc.DebugName + ".MorphDeltaSSBO";
				gpu.MorphDeltaBuffer = Renderer::GetDevice()->CreateBuffer(morphDesc);
			}
			gpu.Owner = mesh;
			state.MeshCache.emplace(mesh.get(), gpu);
		}


uint32_t SubmitObject(State& state, const Ref<Mesh>& mesh, const Ref<Material>& material, const glm::vec4& baseColor, const glm::mat4& transform, int32_t entityId, uint32_t indexCount, uint32_t firstIndex){
			if (!mesh || !state.CommandBuffer || !state.Pipeline)
				return UINT32_MAX;
			if (state.ObjectIndex >= kObjectsPerFrame)
			{
				state.Stats.DroppedObjects++;
				return UINT32_MAX;
			}
			if (indexCount == 0)
				return UINT32_MAX;

			EnsureMeshBuffersFor(state, mesh);
			const auto cached = state.MeshCache.find(mesh.get());
			if (cached == state.MeshCache.end() || !cached->second.VertexBuffer)
				return UINT32_MAX;

			const MaterialDesc* desc = material ? &material->GetDesc() : nullptr;
			const uint32_t slot = Renderer::FrameSlot() % Renderer::FramesInFlight;
			const uint32_t index = state.ObjectIndex++;

			SurfaceDrawState surface;
			if (desc)
			{
				const SurfacePipelineVariant surfVar = (desc->BlendMode == MaterialBlendMode::Additive)
					? SurfacePipelineVariant::Additive
					: (desc->BlendMode == MaterialBlendMode::Transparent
						? SurfacePipelineVariant::Transparent : SurfacePipelineVariant::Solid);
				surface = PrepareSurfaceDraw(state, material, surfVar, slot);
			}

			const Rhi::Handle<Rhi::Pipeline>* pipeline = &state.Pipeline;
			ObjectUniforms uniforms;
			uniforms.Model = transform;
			uniforms.PrevModel = (state.NextDraw.Active && state.NextDraw.HasPrevModel)
				? state.NextDraw.PrevModel : transform;
			uniforms.EntityId = { entityId, 0, 0, 0 };
			const uint8_t lodFade = state.NextDraw.Active ? state.NextDraw.LodFadeByte : 0u;
			MorphUniforms morphUniforms;
			const bool hasMorph = BuildMorphUniformsForDraw(state, cached->second, morphUniforms);
			float maxActiveMorphWeight = 0.0f;
			if (hasMorph)
			{
				for (uint32_t m = 0; m < morphUniforms.MorphInfo.x; ++m)
					maxActiveMorphWeight = std::max(maxActiveMorphWeight, std::fabs(morphUniforms.Weights[m >> 2u][m & 3u]));
			}
			const bool hasMorphChannel = hasMorph || (cached->second.MorphTargetCount > 0u && state.NextDraw.Active && state.NextDraw.MorphWeightCount > 0u);
			FillMaterialObjectUniforms(uniforms, desc, &baseColor, cached->second, false, lodFade, hasMorphChannel, maxActiveMorphWeight);
			if (!desc)
			{
				uniforms.MetallicRoughness.y = 0.25f;
				if (baseColor.a < 0.999f)
					pipeline = &state.TransparentPipeline;
			}
			state.NextDraw = {};
			WriteObjectUniformsEx(state, slot, index, uniforms,
				state.ObjectUniformBuffers[slot][index], state.ObjectSets[slot][index],
				state.DefaultPaletteBuffer, surface.ParamBuffer, &cached->second,
				hasMorph ? &morphUniforms : nullptr);

			Rhi::Handle<Rhi::DescriptorSet> materialSet;
			if (desc)
			{
				if (surface.Active)
				{
					pipeline = &surface.Pipeline;
					materialSet = surface.SurfaceSet;
				}
				else
				{
					materialSet = MaterialSetFor(state, material, slot);
					if (desc->BlendMode == MaterialBlendMode::Additive)
						pipeline = (desc->DoubleSided && state.AdditivePipelineDoubleSided)
							? &state.AdditivePipelineDoubleSided : &state.AdditivePipeline;
					else if (desc->BlendMode == MaterialBlendMode::Transparent)
						pipeline = (desc->DoubleSided && state.TransparentPipelineDoubleSided)
							? &state.TransparentPipelineDoubleSided : &state.TransparentPipeline;
					else if (desc->BlendMode == MaterialBlendMode::Opaque && desc->DoubleSided && !lodFade &&
						(uniforms.EntityId.z & (1 << 18)) != 0 && cached->second.ClothEmptyProbeGrid)
						pipeline = &state.ClothOpaquePipeline;
					else if (desc->DoubleSided && state.PipelineDoubleSided)
						pipeline = &state.PipelineDoubleSided;
				}
			}
			BindObject(state, slot, index, cached->second, *pipeline, state.ObjectSets[slot][index],
				materialSet, indexCount, firstIndex);
			TraceSubmit(index, slot, indexCount, transform, uniforms.BaseColor);
			return index;
		}

}

bool Renderer3D::WarmupMeshBuffers(const Ref<Mesh>& mesh){
		if (!mesh || !Renderer::GetDevice())
			return false;
		State& state = GetState();
		EnsureMeshBuffersFor(state, mesh);
		const auto it = state.MeshCache.find(mesh.get());
		return it != state.MeshCache.end() && it->second.VertexBuffer != nullptr;
	}

bool LocalVolumeSurface::Upload(const Ref<Mesh>& mesh, const VertexRanges& ranges)
{
	// The first use of a slot needs the entire bind stream. Afterwards,
	// only the sampled patch and its normal/tangent one-ring can change.
	auto& cache = GetState().MeshCache;
	const auto found = cache.find(mesh.get());
	if (found == cache.end() || ranges.size() > 32)
		return Renderer3D::UpdateMeshDynamicBuffers(mesh);

	const auto& gpu = found->second;
	const auto& desc = mesh->GetDesc();
	const auto& ext = mesh->GetVertexExt();
	if (!gpu.VertexBuffer || !gpu.IndexBuffer || gpu.VertexCount != mesh->GetVertexCount() ||
		(!ext.empty() && (!gpu.VertexExtBuffer || ext.size() != gpu.VertexCount)))
		return false;
	const size_t stride = desc.Layout.GetStride();
	for (const auto& [first, end] : ranges)
	{
		gpu.VertexBuffer->SetData(desc.VertexData.data() + first * stride, (end - first) * stride, first * stride);
		if (!ext.empty())
			gpu.VertexExtBuffer->SetData(ext.data() + first, (end - first) * sizeof(GpuVertexExt), first * sizeof(GpuVertexExt));
	}
	return true;
}

bool Renderer3D::UpdateMeshDynamicBuffers(const Ref<Mesh>& mesh){
		if (!mesh || !Renderer::GetDevice())
			return false;
		State& state = GetState();
		auto it = state.MeshCache.find(mesh.get());
		if (it == state.MeshCache.end())
		{
			EnsureMeshBuffersFor(state, mesh);
			it = state.MeshCache.find(mesh.get());
			return it != state.MeshCache.end() && it->second.VertexBuffer != nullptr;
		}
		MeshGpu& gpu = it->second;
		const MeshDesc& desc = mesh->GetDesc();
		if (gpu.VertexCount == mesh->GetVertexCount() && gpu.IndexCount == mesh->GetIndexCount()
			&& gpu.VertexBuffer && !desc.VertexData.empty())
		{
			gpu.VertexBuffer->SetData(desc.VertexData.data(), desc.VertexData.size(), 0);
			if (mesh->HasVertexExt() && gpu.VertexExtBuffer && mesh->GetVertexExt().size() == gpu.VertexCount)
			{
				const auto& ext = mesh->GetVertexExt();
				gpu.VertexExtBuffer->SetData(ext.data(), ext.size() * sizeof(GpuVertexExt), 0);
			}
			return true;
		}
		PurgeMeshGpu(mesh.get());
		EnsureMeshBuffersFor(state, mesh);
		const auto rebuilt = state.MeshCache.find(mesh.get());
		return rebuilt != state.MeshCache.end() && rebuilt->second.VertexBuffer != nullptr;
	}

void Renderer3D::Init(){
		WLD_TRACE_FUNCTION();
		State& state = GetState();
		RenderSettings::LoadFromProject(std::filesystem::current_path());
		state.ShadowMapSize = RenderSettings::Get().ShadowMapSize;
		const Rhi::SampleCount sceneSamples = static_cast<Rhi::SampleCount>(RenderSettings::Msaa());
		const bool multisampled = sceneSamples != Rhi::SampleCount::Count1;

		Rhi::DescriptorSetLayoutDesc objectLayoutDesc;
		objectLayoutDesc.Bindings.push_back({ 1, Rhi::DescriptorType::UniformBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		objectLayoutDesc.Bindings.push_back({ 3, Rhi::DescriptorType::StorageBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex), 1 });
		objectLayoutDesc.Bindings.push_back({ 4, Rhi::DescriptorType::UniformBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		objectLayoutDesc.Bindings.push_back({ 8, Rhi::DescriptorType::StorageBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex), 1 });
		objectLayoutDesc.Bindings.push_back({ 9, Rhi::DescriptorType::StorageBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex), 1 });
		objectLayoutDesc.Bindings.push_back({ 10, Rhi::DescriptorType::UniformBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex), 1 });
		objectLayoutDesc.DebugName = "Renderer3D.Object";
		state.ObjectLayout = Renderer::GetDevice()->CreateDescriptorSetLayout(objectLayoutDesc);

		Rhi::DescriptorSetLayoutDesc materialLayoutDesc;
		for (uint32_t texBinding : { 1u, 2u, 5u, 6u, 7u, 8u, 9u })
		{
			materialLayoutDesc.Bindings.push_back({ texBinding, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		}
		materialLayoutDesc.DebugName = "Renderer3D.Material";
		state.MaterialLayout = Renderer::GetDevice()->CreateDescriptorSetLayout(materialLayoutDesc);

		{
			Rhi::DescriptorSetLayoutDesc surfaceLayoutDesc;
			surfaceLayoutDesc.Bindings.push_back({ 1, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			surfaceLayoutDesc.Bindings.push_back({ 2, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			for (uint32_t index = 0; index < kMaxMaterialTextureSlots; ++index)
			{
				surfaceLayoutDesc.Bindings.push_back({ ParamTextureBaseBinding() + index,
					Rhi::DescriptorType::CombinedImageSampler,
					Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			}
			surfaceLayoutDesc.DebugName = "Renderer3D.SurfaceMaterial";
			state.SurfaceMaterialLayout = Renderer::GetDevice()->CreateDescriptorSetLayout(surfaceLayoutDesc);
		}

		Rhi::SamplerDesc materialSamplerDesc;
		materialSamplerDesc.MinFilter = Rhi::Filter::Linear;
		materialSamplerDesc.MagFilter = Rhi::Filter::Linear;
		materialSamplerDesc.AddressU = Rhi::SamplerAddressMode::Repeat;
		materialSamplerDesc.AddressV = Rhi::SamplerAddressMode::Repeat;
		{
			const float requested = static_cast<float>(RenderSettings::Get().Anisotropy);
			float anisotropy = std::max(1.0f, std::min(16.0f, requested));
			const Rhi::Capabilities& capabilities = Renderer::GetDevice()->GetCapabilities();
			if (anisotropy > 1.0f && !capabilities.AnisotropicFiltering)
			{
				static bool s_AnisotropyWarned = false;
				if (!s_AnisotropyWarned)
				{
					s_AnisotropyWarned = true;
					WLD_CORE_WARN("Renderer3D: Device does not support anisotropic filtering, rendering.anisotropy={0} clamped to 1",
						requested);
				}
				anisotropy = 1.0f;
			}
			else if (anisotropy > capabilities.MaxSamplerAnisotropy)
			{
				static bool s_AnisotropyClampWarned = false;
				if (!s_AnisotropyClampWarned)
				{
					s_AnisotropyClampWarned = true;
					WLD_CORE_WARN("Renderer3D: rendering.anisotropy={0} exceeds device limit {1}, clamped to device max",
						requested, capabilities.MaxSamplerAnisotropy);
				}
				anisotropy = std::max(1.0f, capabilities.MaxSamplerAnisotropy);
			}
			materialSamplerDesc.MaxAnisotropy = anisotropy;
		}
		materialSamplerDesc.DebugName = "Renderer3D.MaterialSampler";
		state.MaterialSampler = Renderer::GetDevice()->CreateSampler(materialSamplerDesc);

		{
			Rhi::TextureDesc flatNormalDesc;
			flatNormalDesc.Type = Rhi::TextureType::Texture2D;
			flatNormalDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
			flatNormalDesc.Extent = { 1, 1, 1 };
			flatNormalDesc.SynchronousUpload = true;
			flatNormalDesc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
			flatNormalDesc.DebugName = "Renderer3D.DefaultFlatNormal";
			state.DefaultFlatNormalTexture = Renderer::GetDevice()->CreateTexture(flatNormalDesc);
			if (state.DefaultFlatNormalTexture)
			{
				static const uint8_t flatNormal[4] = { 128, 128, 255, 255 };
				state.DefaultFlatNormalTexture->SetData(flatNormal, sizeof(flatNormal));
			}
		}

		for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
		{
			state.DefaultMaterialSets[slot] = Renderer::GetDevice()->CreateDescriptorSet(state.MaterialLayout);
			if (!state.DefaultMaterialSets[slot])
				continue;
			const auto makeDefaultWrite = [&](uint32_t binding, bool srgb)
			{
				Rhi::DescriptorWrite w;
				w.Binding = binding;
				w.Type = Rhi::DescriptorType::CombinedImageSampler;
				w.Texture = TextureLibrary::Get().Get(std::string(), srgb);
				w.Sampler = TextureSamplerFor(std::string(), srgb, state.MaterialSampler);
				return w;
			};
			Rhi::DescriptorWrite flatNormalWrite;
			flatNormalWrite.Binding = 9;
			flatNormalWrite.Type = Rhi::DescriptorType::CombinedImageSampler;
			flatNormalWrite.Texture = state.DefaultFlatNormalTexture
				? state.DefaultFlatNormalTexture
				: TextureLibrary::Get().Get(std::string(), false);
			flatNormalWrite.Sampler = TextureSamplerFor(std::string(), false, state.MaterialSampler);
			state.DefaultMaterialSets[slot]->Update({
				makeDefaultWrite(1, true),
				makeDefaultWrite(2, false),
				makeDefaultWrite(5, false),
				makeDefaultWrite(6, false),
				makeDefaultWrite(7, true),
				makeDefaultWrite(8, false),
				flatNormalWrite,
			});
		}

		{
			Rhi::BufferDesc paramDesc;
			paramDesc.Size = kDefaultParamBlockBytes;
			paramDesc.Usage = Rhi::BufferUsageUniform;
			paramDesc.Memory = Rhi::MemoryHint::HostVisible;
			paramDesc.DebugName = "Renderer3D.SurfaceDefaultParamUBO";
			state.SurfaceDefaultParamBuffer = Renderer::GetDevice()->CreateBuffer(paramDesc);
			if (state.SurfaceDefaultParamBuffer)
			{
				const std::vector<uint8_t> zeros(kDefaultParamBlockBytes, 0);
				state.SurfaceDefaultParamBuffer->SetData(zeros.data(), zeros.size());
			}
			for (uint32_t slot = 0; slot < Renderer::FramesInFlight; ++slot)
			{
				if (!state.SurfaceMaterialLayout)
					break;
				state.SurfaceDefaultSets[slot] =
					Renderer::GetDevice()->CreateDescriptorSet(state.SurfaceMaterialLayout);
				if (!state.SurfaceDefaultSets[slot])
					continue;
				Rhi::DescriptorWrite albedo;
				albedo.Binding = 1;
				albedo.Type = Rhi::DescriptorType::CombinedImageSampler;
				albedo.Texture = TextureLibrary::Get().Get(std::string(), /*srgb*/ true);
				albedo.Sampler = TextureSamplerFor(std::string(), /*srgb*/ true, state.MaterialSampler);
				Rhi::DescriptorWrite normal;
				normal.Binding = 2;
				normal.Type = Rhi::DescriptorType::CombinedImageSampler;
				normal.Texture = TextureLibrary::Get().Get(std::string(), /*srgb*/ false);
				normal.Sampler = TextureSamplerFor(std::string(), /*srgb*/ false, state.MaterialSampler);
				std::vector<Rhi::DescriptorWrite> writes { albedo, normal };
				for (uint32_t index = 0; index < kMaxMaterialTextureSlots; ++index)
				{
					Rhi::DescriptorWrite texture;
					texture.Binding = ParamTextureBaseBinding() + index;
					texture.Type = Rhi::DescriptorType::CombinedImageSampler;
					texture.Texture = TextureLibrary::Get().Get(std::string(), /*srgb*/ true);
					texture.Sampler = TextureSamplerFor(std::string(), /*srgb*/ true, state.MaterialSampler);
					writes.push_back(texture);
				}
				state.SurfaceDefaultSets[slot]->Update(writes);
			}
		}

		{
			std::vector<GpuSkinBone> identityPalette(Renderer3D::MaxBonePalette);
			for (uint32_t joint = 0; joint < Renderer3D::MaxBonePalette; ++joint)
				identityPalette[joint] = BuildGpuSkinBone(glm::mat4(1.0f), glm::mat4(1.0f));
			Rhi::BufferDesc paletteDesc;
			paletteDesc.Size = identityPalette.size() * sizeof(GpuSkinBone);
			paletteDesc.Usage = Rhi::BufferUsageStorage;
			paletteDesc.Memory = Rhi::MemoryHint::HostVisible;
			paletteDesc.DebugName = "Renderer3D.DefaultBoneSSBO";
			paletteDesc.InitialData = identityPalette.data();
			state.DefaultPaletteBuffer = Renderer::GetDevice()->CreateBuffer(paletteDesc);

			GpuVertexExt defaultExt;
			Rhi::BufferDesc extDesc;
			extDesc.Size = sizeof(GpuVertexExt);
			extDesc.Usage = Rhi::BufferUsageStorage;
			extDesc.Memory = Rhi::MemoryHint::HostVisible;
			extDesc.DebugName = "Renderer3D.DefaultVertexExtSSBO";
			extDesc.InitialData = &defaultExt;
			state.DefaultVertexExtBuffer = Renderer::GetDevice()->CreateBuffer(extDesc);

			GpuMorphDelta defaultMorphDelta;
			Rhi::BufferDesc morphDeltaDesc;
			morphDeltaDesc.Size = sizeof(GpuMorphDelta);
			morphDeltaDesc.Usage = Rhi::BufferUsageStorage;
			morphDeltaDesc.Memory = Rhi::MemoryHint::HostVisible;
			morphDeltaDesc.DebugName = "Renderer3D.DefaultMorphDeltaSSBO";
			morphDeltaDesc.InitialData = &defaultMorphDelta;
			state.DefaultMorphDeltaBuffer = Renderer::GetDevice()->CreateBuffer(morphDeltaDesc);

			MorphUniforms zeroMorph;
			Rhi::BufferDesc morphUboDesc;
			morphUboDesc.Size = sizeof(MorphUniforms);
			morphUboDesc.Usage = Rhi::BufferUsageUniform;
			morphUboDesc.Memory = Rhi::MemoryHint::HostVisible;
			morphUboDesc.DebugName = "Renderer3D.DefaultMorphUBO";
			morphUboDesc.InitialData = &zeroMorph;
			state.DefaultMorphUniformBuffer = Renderer::GetDevice()->CreateBuffer(morphUboDesc);
		}

		Rhi::RenderPassDesc passDesc;
		Rhi::RenderPassAttachment color;
		color.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		color.Samples = sceneSamples;
		color.Load = Rhi::LoadOp::Clear;
		color.Store = Rhi::StoreOp::Store;
		color.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		color.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		Rhi::RenderPassAttachment entityId;
		entityId.Format = Rhi::Format::R32_SINT;
		entityId.Samples = sceneSamples;
		entityId.Load = Rhi::LoadOp::Clear;
		entityId.Store = Rhi::StoreOp::Store;
		entityId.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		entityId.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		Rhi::RenderPassAttachment gbuffer;
		gbuffer.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		gbuffer.Samples = sceneSamples;
		gbuffer.Load = Rhi::LoadOp::Clear;
		gbuffer.Store = Rhi::StoreOp::Store;
		gbuffer.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		gbuffer.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		Rhi::RenderPassAttachment depth;
		depth.Format = Rhi::Format::D24_UNORM_S8_UINT;
		depth.Samples = sceneSamples;
		depth.Load = Rhi::LoadOp::Clear;
		depth.Store = Rhi::StoreOp::Store;
		depth.InitialLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
		depth.FinalLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
		Rhi::RenderPassAttachment albedoAtt;
		albedoAtt.Format = Rhi::Format::R8G8B8A8_UNORM;
		albedoAtt.Samples = sceneSamples;
		albedoAtt.Load = Rhi::LoadOp::Clear;
		albedoAtt.Store = Rhi::StoreOp::Store;
		albedoAtt.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
		albedoAtt.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		passDesc.Attachments = { color, entityId, gbuffer, albedoAtt, depth };
		Rhi::SubpassDesc subpass;
		subpass.ColorAttachments = {
			{ 0, Rhi::AttachmentLayout::ColorAttachment },
			{ 1, Rhi::AttachmentLayout::ColorAttachment },
			{ 2, Rhi::AttachmentLayout::ColorAttachment },
			{ 3, Rhi::AttachmentLayout::ColorAttachment },
		};
		subpass.DepthStencilAttachment = { 4, Rhi::AttachmentLayout::DepthStencilAttachment };
		if (multisampled)
		{
			Rhi::RenderPassAttachment colorResolve;
			colorResolve.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			colorResolve.Samples = Rhi::SampleCount::Count1;
			colorResolve.Load = Rhi::LoadOp::DontCare;
			colorResolve.Store = Rhi::StoreOp::Store;
			colorResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			colorResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			Rhi::RenderPassAttachment entityResolve;
			entityResolve.Format = Rhi::Format::R32_SINT;
			entityResolve.Samples = Rhi::SampleCount::Count1;
			entityResolve.Load = Rhi::LoadOp::DontCare;
			entityResolve.Store = Rhi::StoreOp::Store;
			entityResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			entityResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			Rhi::RenderPassAttachment gbufferResolve;
			gbufferResolve.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			gbufferResolve.Samples = Rhi::SampleCount::Count1;
			gbufferResolve.Load = Rhi::LoadOp::DontCare;
			gbufferResolve.Store = Rhi::StoreOp::Store;
			gbufferResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			gbufferResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			Rhi::RenderPassAttachment albedoResolve;
			albedoResolve.Format = Rhi::Format::R8G8B8A8_UNORM;
			albedoResolve.Samples = Rhi::SampleCount::Count1;
			albedoResolve.Load = Rhi::LoadOp::DontCare;
			albedoResolve.Store = Rhi::StoreOp::Store;
			albedoResolve.InitialLayout = Rhi::AttachmentLayout::ColorAttachment;
			albedoResolve.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			passDesc.Attachments.push_back(colorResolve);
			passDesc.Attachments.push_back(entityResolve);
			passDesc.Attachments.push_back(gbufferResolve);
			passDesc.Attachments.push_back(albedoResolve);
			subpass.ResolveAttachments = { 5, 6, 7, 8 };
		}
		passDesc.Subpasses = { subpass };
		state.RenderPass = Renderer::GetDevice()->CreateRenderPass(passDesc);

		const MeshVertexLayout meshLayout = Mesh::MakeStandardLayout();

		Rhi::TextureDesc shadowColorDesc;
		shadowColorDesc.Type = Rhi::TextureType::Texture2D;
		shadowColorDesc.Format = Rhi::Format::R8G8B8A8_UNORM;
		shadowColorDesc.Extent = { state.ShadowMapSize, state.ShadowMapSize, 1 };
		shadowColorDesc.Usage = Rhi::TextureUsageColorAttachment;
		shadowColorDesc.DebugName = "Renderer3D.ShadowColor";
		state.ShadowColorTexture = Renderer::GetDevice()->CreateTexture(shadowColorDesc);

		Rhi::TextureDesc shadowDepthDesc;
		shadowDepthDesc.Type = Rhi::TextureType::Texture2D;
		shadowDepthDesc.Format = Rhi::Format::D32_SFLOAT;
		shadowDepthDesc.Extent = { state.ShadowMapSize, state.ShadowMapSize, 1 };
		shadowDepthDesc.Usage = Rhi::TextureUsageDepthStencilAttachment | Rhi::TextureUsageSampled;
		shadowDepthDesc.DebugName = "Renderer3D.ShadowMap";
		state.ShadowMapTexture = Renderer::GetDevice()->CreateTexture(shadowDepthDesc);

		Rhi::SamplerDesc shadowSamplerDesc;
		shadowSamplerDesc.MinFilter = Rhi::Filter::Nearest;
		shadowSamplerDesc.MagFilter = Rhi::Filter::Nearest;
		shadowSamplerDesc.MipmapMode = Rhi::SamplerMipmapMode::Nearest;
		shadowSamplerDesc.AddressU = Rhi::SamplerAddressMode::ClampToEdge;
		shadowSamplerDesc.AddressV = Rhi::SamplerAddressMode::ClampToEdge;
		shadowSamplerDesc.AddressW = Rhi::SamplerAddressMode::ClampToEdge;
		shadowSamplerDesc.DebugName = "Renderer3D.ShadowSampler";
		state.ShadowSampler = Renderer::GetDevice()->CreateSampler(shadowSamplerDesc);

		Rhi::RenderPassDesc shadowPassDesc;
		Rhi::RenderPassAttachment shadowColor;
		shadowColor.Format = Rhi::Format::R8G8B8A8_UNORM;
		shadowColor.Samples = Rhi::SampleCount::Count1;
		shadowColor.Load = Rhi::LoadOp::DontCare;
		shadowColor.Store = Rhi::StoreOp::DontCare;
		shadowColor.InitialLayout = Rhi::AttachmentLayout::Undefined;
		shadowColor.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
		Rhi::RenderPassAttachment shadowDepth;
		shadowDepth.Format = Rhi::Format::D32_SFLOAT;
		shadowDepth.Samples = Rhi::SampleCount::Count1;
		shadowDepth.Load = Rhi::LoadOp::Clear;
		shadowDepth.Store = Rhi::StoreOp::Store;
		shadowDepth.InitialLayout = Rhi::AttachmentLayout::Undefined;
		shadowDepth.FinalLayout = Rhi::AttachmentLayout::ShaderReadOnly;
		shadowDepth.Clear.IsDepthStencil = true;
		shadowDepth.Clear.DepthStencil.Depth = 1.0f;
		shadowPassDesc.Attachments = { shadowColor, shadowDepth };
		Rhi::SubpassDesc shadowSubpass;
		shadowSubpass.ColorAttachments = { { 0, Rhi::AttachmentLayout::ColorAttachment } };
		shadowSubpass.DepthStencilAttachment = { 1, Rhi::AttachmentLayout::DepthStencilAttachment };
		shadowPassDesc.Subpasses = { shadowSubpass };
		shadowPassDesc.DebugName = "Renderer3D.ShadowPass";
		state.ShadowPass = Renderer::GetDevice()->CreateRenderPass(shadowPassDesc);

		Rhi::FramebufferDesc shadowFramebufferDesc;
		shadowFramebufferDesc.RenderPass = state.ShadowPass;
		shadowFramebufferDesc.Extent = { state.ShadowMapSize, state.ShadowMapSize };
		shadowFramebufferDesc.Attachments = { state.ShadowColorTexture, state.ShadowMapTexture };
		shadowFramebufferDesc.DebugName = "Renderer3D.ShadowFramebuffer";
		state.ShadowFramebuffer = Renderer::GetDevice()->CreateFramebuffer(shadowFramebufferDesc);

		// 2048x2048 2x2 Local Shadow Atlas (4x 1024x1024 real-time SpotLight shadow tiles)
		Rhi::TextureDesc localShadowColorDesc = shadowColorDesc;
		localShadowColorDesc.DebugName = "Renderer3D.LocalShadowColor";
		state.LocalShadowColorTexture = Renderer::GetDevice()->CreateTexture(localShadowColorDesc);

		Rhi::TextureDesc localShadowDepthDesc = shadowDepthDesc;
		localShadowDepthDesc.DebugName = "Renderer3D.LocalShadowAtlas";
		state.LocalShadowMapTexture = Renderer::GetDevice()->CreateTexture(localShadowDepthDesc);

		Rhi::FramebufferDesc localShadowFbDesc;
		localShadowFbDesc.RenderPass = state.ShadowPass;
		localShadowFbDesc.Extent = { state.ShadowMapSize, state.ShadowMapSize };
		localShadowFbDesc.Attachments = { state.LocalShadowColorTexture, state.LocalShadowMapTexture };
		localShadowFbDesc.DebugName = "Renderer3D.LocalShadowFramebuffer";
		state.LocalShadowFramebuffer = Renderer::GetDevice()->CreateFramebuffer(localShadowFbDesc);

		// Dynamic/Skinned Velocity RenderPass (RG16F cleared to sentinel -10,-10 + loaded main depth)
		{
			Rhi::RenderPassDesc velPassDesc;
			Rhi::RenderPassAttachment velColor;
			velColor.Format = Rhi::Format::R16G16_SFLOAT;
			velColor.Samples = Rhi::SampleCount::Count1;
			velColor.Load = Rhi::LoadOp::Clear;
			velColor.Store = Rhi::StoreOp::Store;
			velColor.InitialLayout = Rhi::AttachmentLayout::Undefined;
			velColor.FinalLayout = Rhi::AttachmentLayout::ShaderReadOnly;
			velColor.Clear.Color = { -10.0f, -10.0f, 0.0f, 0.0f };

			Rhi::RenderPassAttachment velDepth;
			velDepth.Format = Rhi::Format::D24_UNORM_S8_UINT;
			velDepth.Samples = Rhi::SampleCount::Count1;
			velDepth.Load = Rhi::LoadOp::Load;
			velDepth.Store = Rhi::StoreOp::Store;
			velDepth.InitialLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
			velDepth.FinalLayout = Rhi::AttachmentLayout::DepthStencilAttachment;

			velPassDesc.Attachments = { velColor, velDepth };
			Rhi::SubpassDesc velSubpass;
			velSubpass.ColorAttachments = { { 0, Rhi::AttachmentLayout::ColorAttachment } };
			velSubpass.DepthStencilAttachment = { 1, Rhi::AttachmentLayout::DepthStencilAttachment };
			velPassDesc.Subpasses = { velSubpass };
			velPassDesc.DebugName = "Renderer3D.VelocityPass";
			state.VelocityPass = Renderer::GetDevice()->CreateRenderPass(velPassDesc);

			Rhi::DescriptorSetLayoutDesc velCamDsl;
			velCamDsl.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex), 1 });
			velCamDsl.DebugName = "Renderer3D.VelocityCamera";
			state.VelocityCameraLayout = Renderer::GetDevice()->CreateDescriptorSetLayout(velCamDsl);

			for (uint32_t f = 0; f < Renderer::FramesInFlight; ++f)
			{
				Rhi::BufferDesc cbDesc;
				cbDesc.Size = sizeof(glm::mat4) * 3u;
				cbDesc.Usage = Rhi::BufferUsageUniform;
				cbDesc.Memory = Rhi::MemoryHint::HostVisible;
				cbDesc.DebugName = "Renderer3D.VelocityCamUBO";
				state.VelocityCameraBuffers[f] = Renderer::GetDevice()->CreateBuffer(cbDesc);
				state.VelocityCameraSets[f] = Renderer::GetDevice()->CreateDescriptorSet(state.VelocityCameraLayout);
				if (state.VelocityCameraSets[f] && state.VelocityCameraBuffers[f])
				{
					state.VelocityCameraSets[f]->Update({
						{ 0, 0, Rhi::DescriptorType::UniformBuffer, state.VelocityCameraBuffers[f], 0, 0, nullptr, nullptr }
					});
				}
			}
		}

		const Rhi::FrontFace frontFace = Renderer::GetBackendName() == "vulkan"
			? Rhi::FrontFace::Clockwise : Rhi::FrontFace::CounterClockwise;
		EnginePipelineSet pipelines;
		{
			std::string pipelineError;
			if (!CreateEnginePipelines(state, frontFace, sceneSamples, /*reload*/ false, pipelines, &pipelineError))
			{
				WLD_CORE_ERROR("Renderer3D: engine pipeline creation failed: {0}", pipelineError);
			}
		}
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
		state.VelocityPipeline = pipelines.Velocity;
		state.VelocityClothPipeline = pipelines.VelocityCloth;
		state.VelocitySkinnedPipeline = pipelines.VelocitySkinned;

		{
			const bool glDepthConvention = Renderer::GetBackendName() != "vulkan";
			LightRig previewRig = BuildLightRig({ DirectionalLightData {} }, {}, nullptr, glDepthConvention);
			Rhi::BufferDesc lightDesc;
			lightDesc.Size = sizeof(LightUniforms);
			lightDesc.Usage = Rhi::BufferUsageUniform;
			lightDesc.Memory = Rhi::MemoryHint::HostVisible;
			lightDesc.DebugName = "Renderer3D.DefaultLightUBO";
			state.DefaultLightBuffer = Renderer::GetDevice()->CreateBuffer(lightDesc);
			if (state.DefaultLightBuffer)
				state.DefaultLightBuffer->SetData(&previewRig.Uniforms, sizeof(previewRig.Uniforms));

			Rhi::BufferDesc ssboDesc;
			ssboDesc.Size = sizeof(GpuLightEx) * MaxDynamicLights;
			ssboDesc.Usage = Rhi::BufferUsageStorage;
			ssboDesc.Memory = Rhi::MemoryHint::HostVisible;
			ssboDesc.DebugName = "Renderer3D.DefaultDynamicLightsSSBO";
			state.DefaultDynamicLightsBuffer = Renderer::GetDevice()->CreateBuffer(ssboDesc);
			if (state.DefaultDynamicLightsBuffer && !previewRig.DynamicLights.empty())
			{
				state.DefaultDynamicLightsBuffer->SetData(previewRig.DynamicLights.data(),
					previewRig.DynamicLights.size() * sizeof(GpuLightEx));
			}

			Rhi::BufferDesc localShadowUboDesc;
			localShadowUboDesc.Size = sizeof(LocalShadowUniforms);
			localShadowUboDesc.Usage = Rhi::BufferUsageUniform;
			localShadowUboDesc.Memory = Rhi::MemoryHint::HostVisible;
			localShadowUboDesc.DebugName = "Renderer3D.DefaultLocalShadowUBO";
			state.DefaultLocalShadowBuffer = Renderer::GetDevice()->CreateBuffer(localShadowUboDesc);
			if (state.DefaultLocalShadowBuffer)
				state.DefaultLocalShadowBuffer->SetData(&previewRig.LocalShadows, sizeof(LocalShadowUniforms));

						Rhi::BufferDesc clusterBufDesc;
			clusterBufDesc.Size = Renderer3D::ClusterGridTotalBytes;
			clusterBufDesc.Usage = Rhi::BufferUsageStorage;
			clusterBufDesc.Memory = Rhi::MemoryHint::HostVisible;
			clusterBufDesc.DebugName = "Renderer3D.DefaultClusterGridSSBO";
			state.DefaultClusterGridBuffer = Renderer::GetDevice()->CreateBuffer(clusterBufDesc);
			if (state.DefaultClusterGridBuffer)
			{
				const std::vector<glm::uvec4> zeroCluster(Renderer3D::ClusterGridTotalUvec4, glm::uvec4(0u));
				state.DefaultClusterGridBuffer->SetData(zeroCluster.data(), zeroCluster.size() * sizeof(glm::uvec4));
			}
			Rhi::BufferDesc giVolDesc;
			giVolDesc.Size = sizeof(GpuGIProbeVolume) * GIProbeSolver::MaxProbeVolumes;
			giVolDesc.Usage = Rhi::BufferUsageStorage;
			giVolDesc.Memory = Rhi::MemoryHint::HostVisible;
			giVolDesc.DebugName = "Renderer3D.DefaultGIProbeVolumesSSBO";
			state.DefaultGIProbeVolumesBuffer = Renderer::GetDevice()->CreateBuffer(giVolDesc);
			if (state.DefaultGIProbeVolumesBuffer)
			{
				std::vector<GpuGIProbeVolume> zeroVols(GIProbeSolver::MaxProbeVolumes);
				state.DefaultGIProbeVolumesBuffer->SetData(zeroVols.data(), zeroVols.size() * sizeof(GpuGIProbeVolume));
			}

			Rhi::BufferDesc giGridDesc;
			giGridDesc.Size = sizeof(GpuGIProbeIrradiance) * 64u;
			giGridDesc.Usage = Rhi::BufferUsageStorage;
			giGridDesc.Memory = Rhi::MemoryHint::HostVisible;
			giGridDesc.DebugName = "Renderer3D.DefaultGIProbeGridSSBO";
			state.DefaultGIProbeGridBuffer = Renderer::GetDevice()->CreateBuffer(giGridDesc);
			if (state.DefaultGIProbeGridBuffer)
			{
				std::vector<GpuGIProbeIrradiance> zeroProbes(64u);
				state.DefaultGIProbeGridBuffer->SetData(zeroProbes.data(), zeroProbes.size() * sizeof(GpuGIProbeIrradiance));
			}
		}

		{
			SurfacePipelineEnvironment surfaceEnvironment;
			surfaceEnvironment.Valid = true;
			surfaceEnvironment.RenderPass = state.RenderPass;
			surfaceEnvironment.GlobalLayout = Renderer::GetGlobalDescriptorSetLayout();
			surfaceEnvironment.ObjectLayout = state.ObjectLayout;
			surfaceEnvironment.SurfaceMaterialLayout = state.SurfaceMaterialLayout;
			surfaceEnvironment.SolidLayout = meshLayout;
			surfaceEnvironment.InstancedLayout = WithInstanceBinding(meshLayout);
			surfaceEnvironment.SkinnedLayout = Mesh::MakeSkinnedLayout();
			surfaceEnvironment.Samples = sceneSamples;
			surfaceEnvironment.Front = frontFace;
			RegisterSurfacePipelineEnvironment(surfaceEnvironment);
		}
	}

}
