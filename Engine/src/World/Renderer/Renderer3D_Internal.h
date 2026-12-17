#include "wldpch.h"
#include "World/Renderer/Renderer3D.h"
#include "World/Renderer/RenderSettings.h"

#include "World/Renderer/Renderer.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/Renderer/MaterialSurfaceRuntime.h"
#include "World/Renderer/MaterialSurfaceRuntimeInternal.h"
#include "World/RHI/Vulkan/VulkanResources.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Renderer/Skinning.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_access.hpp>

namespace World
{
namespace Renderer3DDetail {}
using namespace Renderer3DDetail;
	namespace Renderer3DDetail
	{
		//
		//
		constexpr uint32_t kObjectsPerFrame = 2048;

		constexpr uint32_t kDefaultParamBlockBytes = 1024;

		constexpr uint32_t kPaletteReservedBase = Renderer3D::MaxSkinnedDrawsPerFrame;
		constexpr uint32_t kPaletteSlotCount = kPaletteReservedBase + kObjectsPerFrame;

		struct ObjectUniforms
		{
			glm::mat4 Model { 1.0f };
			glm::vec4 BaseColor { 1.0f };
			glm::vec4 MetallicRoughness { 0.0f, 0.5f, 0.0f, 0.0f };
			glm::vec4 Emissive { 0.0f };
			glm::vec4 Flags { 0.0f };
			glm::ivec4 EntityId { -1, 0, 0, 0 };
			glm::vec4 MaterialEx0 { 0.0f, 0.08f, 0.0f, 0.5f };
			glm::vec4 SubsurfaceColor { 1.0f, 0.86f, 0.72f, 1.0f };
			glm::vec4 TexFlagsEx { 0.0f };
			glm::mat4 PrevModel { 1.0f };
			glm::vec4 MaterialEx1 { 0.35f, 0.12f, 0.45f, 0.0f };
		};
		static_assert(sizeof(ObjectUniforms) == 272, "ObjectUniforms must match Renderer3D_Solid.slang (272B)");

		struct MorphUniforms
		{
			glm::uvec4 MorphInfo { 0u, 0u, 0u, 0u };
			glm::vec4 Weights[16] {};
		};
		static_assert(sizeof(MorphUniforms) == 272, "MorphUniforms must be 272 bytes (std140)");
		static_assert(offsetof(MorphUniforms, MorphInfo) == 0, "MorphUniforms.MorphInfo at 0");
		static_assert(offsetof(MorphUniforms, Weights) == 16, "MorphUniforms.Weights at 16");

		struct BoneUniforms
		{
			GpuSkinBone Bones[Renderer3D::MaxBonePalette];
		};
		static_assert(sizeof(BoneUniforms) == Renderer3D::MaxBonePalette * sizeof(GpuSkinBone),
			"BoneUniforms SSBO must be MaxBonePalette x GpuSkinBone");

		struct InstanceData
		{
			glm::vec4 Row0 { 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec4 Row1 { 0.0f, 1.0f, 0.0f, 0.0f };
			glm::vec4 Row2 { 0.0f, 0.0f, 1.0f, 0.0f };
			glm::vec4 Row3 { 0.0f, 0.0f, 0.0f, 1.0f };
			glm::vec4 Color { 1.0f };
			glm::vec4 EntityId { -1.0f, 0.0f, 0.0f, 0.0f };
		};
		static_assert(sizeof(InstanceData) == 96, "InstanceData must match VS_INSTANCE_INPUT (96B)");

		static_assert(offsetof(ObjectUniforms, Model) == 0, "ObjectUniforms.Model must stay first (std140)");
		static_assert(offsetof(ObjectUniforms, BaseColor) == 64, "ObjectUniforms.BaseColor at 64");
		static_assert(offsetof(ObjectUniforms, MetallicRoughness) == 80, "ObjectUniforms.MetallicRoughness at 80");
		static_assert(offsetof(ObjectUniforms, Emissive) == 96, "ObjectUniforms.Emissive at 96");
		static_assert(offsetof(ObjectUniforms, Flags) == 112, "ObjectUniforms.Flags at 112 (x=albedo,y=normal,z=doubleSided,w=BC5)");
		static_assert(offsetof(ObjectUniforms, EntityId) == 128, "ObjectUniforms.EntityId at 128 (SV_Target1 picking)");
		static_assert(offsetof(ObjectUniforms, MaterialEx0) == 144, "ObjectUniforms.MaterialEx0 at 144");
		static_assert(offsetof(ObjectUniforms, SubsurfaceColor) == 160, "ObjectUniforms.SubsurfaceColor at 160");
		static_assert(offsetof(ObjectUniforms, TexFlagsEx) == 176, "ObjectUniforms.TexFlagsEx at 176");
		static_assert(offsetof(ObjectUniforms, PrevModel) == 192, "ObjectUniforms.PrevModel at 192");
		static_assert(offsetof(ObjectUniforms, MaterialEx1) == 256, "ObjectUniforms.MaterialEx1 at 256");

		static_assert(offsetof(BoneUniforms, Bones) == 0, "BoneUniforms.Bones must start at 0 (set1 b3)");

		static_assert(offsetof(InstanceData, Row0) == 0, "InstanceData.Row0 at 0");
		static_assert(offsetof(InstanceData, Row1) == 16, "InstanceData.Row1 at 16");
		static_assert(offsetof(InstanceData, Row2) == 32, "InstanceData.Row2 at 32");
		static_assert(offsetof(InstanceData, Row3) == 48, "InstanceData.Row3 at 48");
		static_assert(offsetof(InstanceData, Color) == 64, "InstanceData.Color at 64");
		static_assert(offsetof(InstanceData, EntityId) == 80, "InstanceData.EntityId at 80 (float-carrying, not an integer attribute)");

		constexpr uint32_t kInstanceCapacity = 4096;

		struct MeshGpu
		{
			Rhi::Handle<Rhi::Buffer> VertexBuffer;
			Rhi::Handle<Rhi::Buffer> IndexBuffer;
			Rhi::Handle<Rhi::Buffer> VertexExtBuffer;
			Rhi::Handle<Rhi::Buffer> MorphDeltaBuffer;
			glm::vec4 ClothWeave { 0.0f };
			uint32_t IndexCount = 0;
			uint32_t VertexCount = 0;
			uint32_t MorphTargetCount = 0;
			bool HasSkin8 = false;
			bool ClothHistory = false;
			bool ClothEmptyProbeGrid = false;
			Ref<Mesh> Owner;
		};

		struct NextDrawOptionsState
		{
			bool Active = false;
			uint8_t SkinningMode = 0;
			uint8_t LodFadeByte = 0;
			uint32_t MorphWeightCount = 0;
			float MorphWeights[Renderer3D::MaxMorphTargets] {};
			bool HasPrevModel = false;
			glm::mat4 PrevModel { 1.0f };
			const glm::mat4* PrevPalette = nullptr;
			uint32_t PrevPaletteCount = 0;
		};

		struct State
		{
			Rhi::Handle<Rhi::RenderPass> RenderPass;
			Rhi::Handle<Rhi::Pipeline> Pipeline;
			Rhi::Handle<Rhi::Pipeline> PipelineDoubleSided;
			Rhi::Handle<Rhi::Pipeline> ClothOpaquePipeline;
			Rhi::Handle<Rhi::Pipeline> TransparentPipeline;
			Rhi::Handle<Rhi::Pipeline> TransparentPipelineDoubleSided;
			Rhi::Handle<Rhi::Pipeline> AdditivePipeline;
			Rhi::Handle<Rhi::Pipeline> AdditivePipelineDoubleSided;
			Rhi::Handle<Rhi::DescriptorSetLayout> ObjectLayout;
			Rhi::Handle<Rhi::DescriptorSetLayout> MaterialLayout;
			Rhi::Handle<Rhi::Sampler> MaterialSampler;
			Rhi::Handle<Rhi::CommandBuffer> CommandBuffer;
			Rhi::Handle<Rhi::Pipeline> InstancedPipeline;
			Rhi::Handle<Rhi::Pipeline> InstancedPipelineDoubleSided;
			Rhi::Handle<Rhi::Pipeline> InstancedShadowPipeline;
			Rhi::Handle<Rhi::Pipeline> InstancedShadowPipelineDoubleSided;
			Rhi::Handle<Rhi::Buffer> InstanceBuffers[Renderer::FramesInFlight];
			uint32_t InstanceCursor = 0;
			Rhi::Handle<Rhi::Buffer> ObjectUniformBuffers[Renderer::FramesInFlight][kObjectsPerFrame];
			Rhi::Handle<Rhi::DescriptorSet> ObjectSets[Renderer::FramesInFlight][kObjectsPerFrame];
			Rhi::Handle<Rhi::RenderPass> ShadowPass;
			Rhi::Handle<Rhi::Framebuffer> ShadowFramebuffer;
			Rhi::Handle<Rhi::Texture> ShadowMapTexture;
			Rhi::Handle<Rhi::Texture> ShadowColorTexture;
			Rhi::Handle<Rhi::Sampler> ShadowSampler;
			Rhi::Handle<Rhi::Framebuffer> LocalShadowFramebuffer;
			Rhi::Handle<Rhi::Texture> LocalShadowMapTexture;
			Rhi::Handle<Rhi::Texture> LocalShadowColorTexture;
			Rhi::Handle<Rhi::Pipeline> ShadowPipeline;
			Rhi::Handle<Rhi::Pipeline> ShadowPipelineDoubleSided;
			Rhi::Handle<Rhi::Pipeline> SkinnedPipeline;
			Rhi::Handle<Rhi::Pipeline> SkinnedPipelineDoubleSided;
			Rhi::Handle<Rhi::Pipeline> SkinnedTransparentPipeline;
			Rhi::Handle<Rhi::Pipeline> SkinnedTransparentPipelineDoubleSided;
			Rhi::Handle<Rhi::Pipeline> SkinnedAdditivePipeline;
			Rhi::Handle<Rhi::Pipeline> SkinnedAdditivePipelineDoubleSided;
			Rhi::Handle<Rhi::Pipeline> SkinnedShadowPipeline;
			Rhi::Handle<Rhi::Pipeline> SkinnedShadowPipelineDoubleSided;
			Rhi::Handle<Rhi::RenderPass> VelocityPass;
			Rhi::Handle<Rhi::DescriptorSetLayout> VelocityCameraLayout;
			Rhi::Handle<Rhi::Buffer> VelocityCameraBuffers[Renderer::FramesInFlight];
			Rhi::Handle<Rhi::DescriptorSet> VelocityCameraSets[Renderer::FramesInFlight];
			Rhi::Handle<Rhi::Pipeline> VelocityPipeline;
			Rhi::Handle<Rhi::Pipeline> VelocityClothPipeline;
			Rhi::Handle<Rhi::Pipeline> VelocitySkinnedPipeline;
			Rhi::Handle<Rhi::Buffer> VelocityUniformBuffers[Renderer::FramesInFlight][kObjectsPerFrame];
			Rhi::Handle<Rhi::DescriptorSet> VelocityObjectSets[Renderer::FramesInFlight][kObjectsPerFrame];
			uint32_t VelocityObjectIndex = 0;
			Rhi::Handle<Rhi::Buffer> DefaultVertexExtBuffer;
			Rhi::Handle<Rhi::Buffer> DefaultMorphDeltaBuffer;
			Rhi::Handle<Rhi::Buffer> DefaultMorphUniformBuffer;
			Rhi::Handle<Rhi::Buffer> MorphUniformBuffers[Renderer::FramesInFlight][kObjectsPerFrame];
			NextDrawOptionsState NextDraw;
			Rhi::Handle<Rhi::Buffer> ShadowUniformBuffers[Renderer::FramesInFlight][kObjectsPerFrame];
			Rhi::Handle<Rhi::DescriptorSet> ShadowObjectSets[Renderer::FramesInFlight][kObjectsPerFrame];
			uint32_t ShadowObjectIndex = 0;
			Rhi::Handle<Rhi::Buffer> DefaultPaletteBuffer;
			Rhi::Handle<Rhi::Buffer> PaletteBuffers[Renderer::FramesInFlight][kPaletteSlotCount];
			uint32_t PaletteCursor = 0;
			struct FramePaletteEntry
			{
				const glm::mat4* Curr = nullptr;
				uint32_t CurrCount = 0;
				const glm::mat4* Prev = nullptr;
				uint32_t PrevCount = 0;
				uint32_t Slot = 0;
				std::vector<glm::mat4> CurrCopy;
				std::vector<glm::mat4> PrevCopy;
			};
			std::vector<FramePaletteEntry> FramePaletteCache;
			// The level and all visible asset tabs submit into one frame slot.
			// Starting a view cannot reclaim resources still used by another.
			uint64_t UploadFrame = UINT64_MAX;
			void BeginUploads()
			{
				const auto frame = Renderer::FrameNumber();
				if (frame == UploadFrame) return;
				UploadFrame = frame;
				ObjectIndex = InstanceCursor = PaletteCursor = 0;
				FramePaletteCache.clear();
			}
			Rhi::Handle<Rhi::Buffer> DefaultLightBuffer;
			Rhi::Handle<Rhi::Buffer> DefaultDynamicLightsBuffer;
			Rhi::Handle<Rhi::Buffer> DefaultLocalShadowBuffer;
			Rhi::Handle<Rhi::Buffer> DefaultGIProbeVolumesBuffer;
			Rhi::Handle<Rhi::Buffer> DefaultGIProbeGridBuffer;
			Rhi::Handle<Rhi::Buffer> DefaultClusterGridBuffer;
			uint32_t LastLoggedDirectional = UINT32_MAX;
			uint32_t LastLoggedPoint = UINT32_MAX;
			uint32_t LastLoggedDropped = UINT32_MAX;
			int32_t LastLoggedShadow = -1;
			Rhi::Handle<Rhi::Texture> DefaultFlatNormalTexture;
			Rhi::Handle<Rhi::DescriptorSet> DefaultMaterialSets[Renderer::FramesInFlight];
			std::unordered_map<const Mesh*, MeshGpu> MeshCache;
			struct MaterialGpu
			{
				Rhi::Handle<Rhi::DescriptorSet> Sets[Renderer::FramesInFlight];
				uint32_t Revision[Renderer::FramesInFlight] = {};
				bool PendingTextures[Renderer::FramesInFlight] = {};
			};
			std::unordered_map<const Material*, MaterialGpu> MaterialCache;
			Rhi::Handle<Rhi::DescriptorSetLayout> SurfaceMaterialLayout;
			Rhi::Handle<Rhi::DescriptorSet> SurfaceDefaultSets[Renderer::FramesInFlight];
			Rhi::Handle<Rhi::Buffer> SurfaceDefaultParamBuffer;
			struct SurfaceMaterialGpu
			{
				Ref<Material> Owner;
				std::string Key;
				uint32_t KeyRevision = 0;
				size_t Version = 0;
				MaterialParamLayout Layout;
				bool HasLayout = false;
				uint32_t ParamSize = 0;
				Rhi::Handle<Rhi::Buffer> ParamBuffers[Renderer::FramesInFlight];
				Rhi::Handle<Rhi::DescriptorSet> Sets[Renderer::FramesInFlight];
				uint32_t WrittenMask[Renderer::FramesInFlight] = {};
				uint32_t ParamRevision[Renderer::FramesInFlight] = {};
				uint32_t DescRevision[Renderer::FramesInFlight] = {};
				bool PendingTextures[Renderer::FramesInFlight] = {};
			};
			std::unordered_map<const Material*, SurfaceMaterialGpu> SurfaceCache;
			std::vector<std::pair<const Material*, Ref<Material>>> PendingSurfaceUpdates;
			std::vector<uint32_t> PendingSurfaceSlots;
			std::vector<uint8_t> PendingSurfaceNonBlocking;
			Rhi::Handle<Rhi::DescriptorSet> GlobalSet;
			std::vector<std::pair<const Material*, Ref<Material>>> PendingMaterialUpdates;
			std::vector<uint32_t> PendingMaterialSlots;
			std::vector<uint8_t> PendingMaterialNonBlocking;
			bool NonBlockingTextures = false;
			uint32_t ObjectIndex = 0;
			Renderer3D::Statistics Stats;
			Renderer3D::SceneStatistics SceneStats;
			uint32_t ShadowMapSize = Renderer3D::DefaultShadowMapSize;
			uint32_t CurrentShadowCascade = 0;
			bool CascadeDebugVisualization = false;
		};
State& GetState();

Rhi::Handle<Rhi::Shader> CreateSolidShader(const char* path, const char* debugName, const char* vertexEntry = "VSMain", const char* pixelEntry = "PSMain");

Rhi::Handle<Rhi::Shader> TryCreateSolidShader(const char* path, const char* debugName, const char* vertexEntry, std::string* error, const char* pixelEntry = "PSMain");

MeshVertexLayout WithInstanceBinding(const MeshVertexLayout& layout);


		struct EnginePipelineSet
		{
			Rhi::Handle<Rhi::Pipeline> Solid;
			Rhi::Handle<Rhi::Pipeline> SolidDoubleSided;
			Rhi::Handle<Rhi::Pipeline> ClothOpaque;
			Rhi::Handle<Rhi::Pipeline> Instanced;
			Rhi::Handle<Rhi::Pipeline> InstancedDoubleSided;
			Rhi::Handle<Rhi::Pipeline> Transparent;
			Rhi::Handle<Rhi::Pipeline> TransparentDoubleSided;
			Rhi::Handle<Rhi::Pipeline> Additive;
			Rhi::Handle<Rhi::Pipeline> AdditiveDoubleSided;
			Rhi::Handle<Rhi::Pipeline> Shadow;
			Rhi::Handle<Rhi::Pipeline> ShadowDoubleSided;
			Rhi::Handle<Rhi::Pipeline> InstancedShadow;
			Rhi::Handle<Rhi::Pipeline> InstancedShadowDoubleSided;
			Rhi::Handle<Rhi::Pipeline> Skinned;
			Rhi::Handle<Rhi::Pipeline> SkinnedDoubleSided;
			Rhi::Handle<Rhi::Pipeline> SkinnedTransparent;
			Rhi::Handle<Rhi::Pipeline> SkinnedTransparentDoubleSided;
			Rhi::Handle<Rhi::Pipeline> SkinnedAdditive;
			Rhi::Handle<Rhi::Pipeline> SkinnedAdditiveDoubleSided;
			Rhi::Handle<Rhi::Pipeline> SkinnedShadow;
			Rhi::Handle<Rhi::Pipeline> SkinnedShadowDoubleSided;
			Rhi::Handle<Rhi::Pipeline> Velocity;
			Rhi::Handle<Rhi::Pipeline> VelocityCloth;
			Rhi::Handle<Rhi::Pipeline> VelocitySkinned;
		};
bool CreateEnginePipelines(State& state, Rhi::FrontFace frontFace, Rhi::SampleCount sceneSamples, bool reload, EnginePipelineSet& out, std::string* error);


		void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms,
			Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set,
			Rhi::Handle<Rhi::Buffer>& boneBuffer, const Rhi::Handle<Rhi::Buffer>& paramBuffer);
		void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms,
			Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set,
			Rhi::Handle<Rhi::Buffer>& boneBuffer);

		Rhi::Handle<Rhi::DescriptorSet> MaterialSetFor(State& state, const Ref<Material>& material,
			uint32_t slot);
void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set, Rhi::Handle<Rhi::Buffer>& boneBuffer, const Rhi::Handle<Rhi::Buffer>& paramBuffer);

void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set, Rhi::Handle<Rhi::Buffer>& boneBuffer);

void WriteObjectUniforms(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms, Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set);

void WriteObjectUniformsEx(State& state, uint32_t slot, uint32_t index, const ObjectUniforms& uniforms,
	Rhi::Handle<Rhi::Buffer>& buffer, Rhi::Handle<Rhi::DescriptorSet>& set,
	const Rhi::Handle<Rhi::Buffer>& boneBuffer, const Rhi::Handle<Rhi::Buffer>& paramBuffer,
	const MeshGpu* meshGpu, const MorphUniforms* morphUniforms);

void FillMaterialObjectUniforms(ObjectUniforms& uniforms, const MaterialDesc* desc,
	const glm::vec4* fallbackColor, const MeshGpu& meshGpu, bool useDqs, uint8_t lodFadeByte = 0,
	bool hasActiveMorph = false, float maxActiveMorphWeight = 0.0f);

void WriteBoneUniforms(State& state, uint32_t slot, const glm::mat4* palette, uint32_t paletteCount,
	Rhi::Handle<Rhi::Buffer>& buffer, const glm::mat4* prevPalette = nullptr, uint32_t prevPaletteCount = 0);
bool AcquireBonePaletteSlot(State& state, uint32_t slot, const glm::mat4* palette, uint32_t paletteCount,
	const glm::mat4* prevPalette, uint32_t prevPaletteCount, uint32_t& outPaletteSlot);

void BindObject(State& state, uint32_t slot, uint32_t index, const MeshGpu& mesh, const Rhi::Handle<Rhi::Pipeline>& pipeline, const Rhi::Handle<Rhi::DescriptorSet>& objectSet, const Rhi::Handle<Rhi::DescriptorSet>& materialSet, uint32_t indexCount, uint32_t firstIndex);

uint32_t SurfaceNeededBindings(const MaterialParamLayout& layout, bool hasLayout);

const char* SurfaceVariantLabel(SurfacePipelineVariant variant);

void WarnSurfaceFallbackOnce(const std::string& key, SurfacePipelineVariant variant, const std::string& reason);

uint32_t ParamTypeByteSize(ParamType type);

void PackSurfaceParamBytes(const Ref<Material>& material, const MaterialParamLayout& layout, std::vector<uint8_t>* out);


		struct SurfaceDrawState
		{
			bool Active = false;
			Rhi::Handle<Rhi::Pipeline> Pipeline;
			Rhi::Handle<Rhi::DescriptorSet> SurfaceSet;      // set 2
			Rhi::Handle<Rhi::Buffer> ParamBuffer;            // set 1 binding 4(register b4, space1)
		};
void QueueSurfaceUpdate(State& state, const Ref<Material>& material, uint32_t slot);

SurfaceDrawState PrepareSurfaceDraw(State& state, const Ref<Material>& material, SurfacePipelineVariant variant, uint32_t slot);

float NormalBc5Flag(const MaterialDesc* desc);

float WrinkleNormalBc5Flag(const MaterialDesc* desc);

Rhi::Handle<Rhi::Sampler> TextureSamplerFor(const std::string& path, bool srgb, const Rhi::Handle<Rhi::Sampler>& shared);

void FlushSurfaceUpdates(State& state);

bool BuildMorphUniformsForDraw(const State& state, const MeshGpu& mesh, MorphUniforms& outMorph);

void DrawSkinnedObject(State& state, const MeshGpu& mesh, const glm::mat4& transform, int32_t entityId, const glm::vec4* baseColor, const glm::mat4* palette, uint32_t paletteCount, uint32_t objectIndex, uint32_t paletteSlot, uint32_t indexCount, uint32_t firstIndex, const Rhi::Handle<Rhi::Pipeline>& pipeline, const Ref<Material>& material, uint32_t slot, bool shadow, bool uploadBones = true);

Rhi::Handle<Rhi::DescriptorSet> MaterialSetFor(State& state, const Ref<Material>& material, uint32_t slot);

void FlushMaterialUpdates(State& state);

void TraceSubmit(uint32_t index, uint32_t slot, uint32_t indexCount, const glm::mat4& transform, const glm::vec4& color);

void EnsureMeshBuffersFor(State& state, const Ref<Mesh>& mesh);

uint32_t SubmitObject(State& state, const Ref<Mesh>& mesh, const Ref<Material>& material, const glm::vec4& baseColor, const glm::mat4& transform, int32_t entityId, uint32_t indexCount, uint32_t firstIndex);

	}

	namespace Renderer3DDetail
	{
bool UploadInstances(State& state, uint32_t slot, const glm::mat4* transforms, const glm::vec4* colors, const int32_t* entityIds, uint32_t count, uint64_t* outOffset);

void DrawInstancedBatch(State& state, const MeshGpu& mesh, uint32_t indexCount, uint32_t firstIndex, const Rhi::Handle<Rhi::Buffer>& instanceBuffer, uint64_t instanceOffset, uint32_t count, const Rhi::Handle<Rhi::Pipeline>& pipeline, const Rhi::Handle<Rhi::DescriptorSet>& objectSet, const Rhi::Handle<Rhi::DescriptorSet>& materialSet, uint32_t slot, bool bindMaterialStates);

	}
}
