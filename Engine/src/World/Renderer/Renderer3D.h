#pragma once

#include "World/Core/Export.h"
#include "World/RHI/Rhi.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Mesh.h"

#include <cstddef>
#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace World
{
		class Scene;
	struct LightUniforms
	{
		struct Light
		{
			glm::vec4 PositionType { 0.0f, 0.0f, 0.0f, 0.0f };
			glm::vec4 ColorIntensity { 1.0f, 1.0f, 1.0f, 1.0f };
			glm::vec4 DirectionRange { 0.0f, -1.0f, 0.0f, 0.0f };
			glm::vec4 SpotAngles { 0.0f, 0.0f, 0.0f, 0.0f };
		};

		glm::mat4 ShadowViewProjections[4] { glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) };
		glm::vec4 CascadeSplits { 10.0f, 30.0f, 80.0f, 200.0f };
		glm::vec4 ShadowParams { 0.0f, 0.0f, 2048.0f, 1.0f };
		glm::vec4 Ambient { 0.25f, 0.25f, 0.25f, 1.0f };
		glm::uvec4 LightCounts { 0u, 0u, 0u, 0u };
		Light Lights[8];
		glm::vec4 CameraPositionAO { 0.0f, 0.0f, 10.0f, 0.55f };
		glm::vec4 SkyIrradianceSH[3] {
			glm::vec4(0.28f, 0.34f, 0.45f, 1.0f),
			glm::vec4(0.32f, 0.35f, 0.40f, 0.35f),
			glm::vec4(0.18f, 0.16f, 0.14f, 1.0f)
		};
		glm::vec4 GIProbeVolumeBounds[2] {
			glm::vec4(0.0f, 0.0f, 0.0f, 4.0f),
			glm::vec4(20.0f, 10.0f, 20.0f, 0.0f)
		};
		glm::vec4 GIProbeBounceColor[2] {
			glm::vec4(0.85f, 0.92f, 1.0f, 4.0f),
			glm::vec4(0.32f, 0.28f, 0.22f, 0.0f)
		};
	};
	static_assert(sizeof(LightUniforms) == 960, "LightUniforms must match Renderer3D_Solid.slang (std140, 960 bytes)");
	static_assert(offsetof(LightUniforms, ShadowViewProjections) == 0, "std140: ShadowViewProjections at 0 (256B)");
	static_assert(offsetof(LightUniforms, CascadeSplits) == 256, "std140: CascadeSplits at 256");
	static_assert(offsetof(LightUniforms, ShadowParams) == 272, "std140: ShadowParams at 272");
	static_assert(offsetof(LightUniforms, Ambient) == 288, "std140: Ambient at 288");
	static_assert(offsetof(LightUniforms, LightCounts) == 304, "std140: LightCounts at 304");
	static_assert(offsetof(LightUniforms, Lights) == 320, "std140: Lights[8] at 320 (8 x 64 = 512B)");
	static_assert(offsetof(LightUniforms, CameraPositionAO) == 832, "std140: CameraPositionAO at 832");
	static_assert(offsetof(LightUniforms, SkyIrradianceSH) == 848, "std140: SkyIrradianceSH at 848 (48B)");
	static_assert(offsetof(LightUniforms, GIProbeVolumeBounds) == 896, "std140: GIProbeVolumeBounds at 896 (32B)");
	static_assert(offsetof(LightUniforms, GIProbeBounceColor) == 928, "std140: GIProbeBounceColor at 928 (32B)");
	static_assert(sizeof(LightUniforms::Light) == 64, "std140: one Light is 64 bytes (4 x vec4)");
	static_assert(offsetof(LightUniforms::Light, PositionType) == 0, "std140: Light.PositionType at 0");
	static_assert(offsetof(LightUniforms::Light, ColorIntensity) == 16, "std140: Light.ColorIntensity at 16");
	static_assert(offsetof(LightUniforms::Light, DirectionRange) == 32, "std140: Light.DirectionRange at 32");
	static_assert(offsetof(LightUniforms::Light, SpotAngles) == 48, "std140: Light.SpotAngles at 48");

	struct DirectionalLightData
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 1.0f;
		glm::vec3 Direction { 0.35f, -0.7f, 0.6f };
		bool CastShadow = false;
	};

	struct PointLightData
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 1.0f;
		glm::vec3 Position { 0.0f, 0.0f, 0.0f };
		float Range = 10.0f;
		bool CastShadow = false;
	};

	struct SpotLightData
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 1.0f;
		glm::vec3 Position { 0.0f, 0.0f, 0.0f };
		float Range = 20.0f;
		glm::vec3 Direction { 0.0f, -1.0f, 0.0f };
		float InnerConeAngle = 30.0f;
		float OuterConeAngle = 45.0f;
		bool CastShadow = false;
	};
	struct AreaLightData
	{
		glm::vec3 Color { 1.0f, 0.96f, 0.90f };
		float Intensity = 4.0f;
		glm::vec3 Position { 0.0f, 3.0f, 0.0f };
		glm::vec3 Direction { 0.0f, -1.0f, 0.0f };
		glm::vec3 Right { 1.0f, 0.0f, 0.0f };
		float Width = 3.0f;
		float Height = 1.5f;
		float Range = 20.0f;
		float SpecularScale = 1.0f;
		float Softness = 0.5f;
		uint8_t Shape = 0; // 0=Rectangle, 1=Disk, 2=Tube
		bool TwoSided = false;
		bool CastShadow = false;
	};

	struct GpuLightEx
	{
		glm::vec4 PositionType { 0.0f, 0.0f, 0.0f, 0.0f };    // xyz=worldPos, w=type (0=Point,1=Dir,2=Spot,3=AreaRect,4=AreaDisk,5=AreaTube)
		glm::vec4 ColorIntensity { 1.0f, 1.0f, 1.0f, 1.0f };  // rgb=linearColor, a=intensity
		glm::vec4 DirectionRange { 0.0f, -1.0f, 0.0f, 10.0f };// xyz=worldForwardDir, w=range
		glm::vec4 Extra0 { 0.0f, 0.0f, -1.0f, 0.002f };       // Spot:(cosInner,cosOuter,shadowSlot,bias) | Area:(halfW,halfH,twoSided,softness)
		glm::vec4 Extra1 { 1.0f, 0.0f, 0.0f, 1.0f };          // Area:(rightAxis.xyz, specScale) | Point/Spot:(sourceRadius,0,0,0)
	};
	static_assert(sizeof(GpuLightEx) == 80, "GpuLightEx must be exactly 80 bytes for std430 SSBO parity");
	static_assert(offsetof(GpuLightEx, PositionType) == 0, "GpuLightEx.PositionType offset mismatch");
	static_assert(offsetof(GpuLightEx, ColorIntensity) == 16, "GpuLightEx.ColorIntensity offset mismatch");
	static_assert(offsetof(GpuLightEx, DirectionRange) == 32, "GpuLightEx.DirectionRange offset mismatch");
	static_assert(offsetof(GpuLightEx, Extra0) == 48, "GpuLightEx.Extra0 offset mismatch");
	static_assert(offsetof(GpuLightEx, Extra1) == 64, "GpuLightEx.Extra1 offset mismatch");

	struct LocalShadowUniforms
	{
		glm::mat4 LocalShadowViewProjections[16] {
			glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f),
			glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f),
			glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f),
			glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)
		};
		glm::vec4 LocalShadowParams[16] {
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f)
		};
	};
	static_assert(sizeof(LocalShadowUniforms) == 1280, "LocalShadowUniforms must be exactly 1280 bytes (std140)");
	static_assert(offsetof(LocalShadowUniforms, LocalShadowViewProjections) == 0, "LocalShadowViewProjections offset mismatch");
	static_assert(offsetof(LocalShadowUniforms, LocalShadowParams) == 1024, "LocalShadowParams offset mismatch");

	struct ClusterCullUniforms
	{
		glm::mat4 InvProjection { 1.0f };                                          // offset 0   (64B)
		glm::mat4 View { 1.0f };                                                   // offset 64  (64B)
		glm::vec4 DepthParams { 0.1f, 250.0f, 1.0f / 7.824046f, 0.0f };            // offset 128 (16B): nearZ, farZ, invLogRange, lightCount
		glm::vec4 ScreenParams { 1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f }; // offset 144 (16B)
		glm::uvec4 GridParams { 16u, 9u, 16u, 1u };                                // offset 160 (16B)
		glm::vec4 CamForward { 0.0f, 0.0f, -1.0f, 0.0f };                          // offset 176 (16B)
	};
	static_assert(sizeof(ClusterCullUniforms) == 192, "ClusterCullUniforms must be exactly 192 bytes (std140)");

	struct AmbientLightData
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 0.25f;
	};

	struct GIProbeVolumeData
	{
		glm::vec3 Center { 0.0f, 0.0f, 0.0f };
		glm::vec3 WorldHalfExtents { 20.0f, 10.0f, 20.0f };
		glm::mat3 Rotation { 1.0f };
		float BlendDistance = 4.0f;
		glm::vec3 SkyBounceTint { 0.85f, 0.92f, 1.0f };
		float BounceIntensity = 1.0f;
		glm::vec3 GroundBounceColor { 0.32f, 0.28f, 0.22f };
		uint8_t GridCountX = 4;
		uint8_t GridCountY = 2;
		uint8_t GridCountZ = 4;
		bool Enabled = true;
		bool AutoSyncWeather = true;
	};

	struct LightRig
	{
		LightUniforms Uniforms;
		LocalShadowUniforms LocalShadows;
		std::vector<GpuLightEx> DynamicLights;
		uint32_t DirectionalLights = 0;
		uint32_t PointLights = 0;
		uint32_t SpotLights = 0;
		uint32_t AreaLights = 0;
		uint32_t SpotShadowCount = 0;
		uint32_t PointShadowCount = 0;
		uint32_t TotalLocalShadowTiles = 0;
		uint32_t TotalLights = 0;
		uint32_t DroppedLights = 0;
		bool ShadowCaster = false;
	};

	//
	class WLD_API Renderer3D
	{
	public:
		static void Init();
		static uint32_t ReloadShaders(std::string* error);
		static void Shutdown();

		// `rendering.max_directional_lights` / `max_point_lights` / `shadow_map_size`
		static constexpr uint32_t MaxDirectionalLightCapacity = 2;
		static constexpr uint32_t MaxPointLightCapacity = 7;
		static constexpr uint32_t MaxLights = 8;
		static constexpr uint32_t MaxDynamicLights = 256;
		static constexpr uint32_t MaxLocalShadowCasters = 16;
		static constexpr uint32_t ClusterGridX = 16;
		static constexpr uint32_t ClusterGridY = 9;
		static constexpr uint32_t ClusterGridZ = 16;
		static constexpr uint32_t ClusterGridCellCount = ClusterGridX * ClusterGridY * ClusterGridZ;
		static constexpr uint32_t ClusterGridTotalUvec4 = 4u + ClusterGridCellCount * 2u;
		static constexpr uint32_t ClusterGridTotalBytes = ClusterGridTotalUvec4 * 16u;
		static constexpr uint32_t DefaultShadowMapSize = 2048;
		static constexpr uint32_t MaxBonePalette = 256;
		static constexpr uint32_t MaxSkinnedDrawsPerFrame = 1024;
		static constexpr uint32_t MaxMorphTargets = 64;
		static uint32_t GetShadowMapSize();
		static uint32_t GetMaxDirectionalLights();
		static uint32_t GetMaxPointLights();

		static LightRig BuildLightRig(const std::vector<DirectionalLightData>& directionalLights,
			const std::vector<PointLightData>& pointLights, const AmbientLightData* ambient,
			bool glDepthConvention);
		static LightRig BuildLightRig(const std::vector<DirectionalLightData>& directionalLights,
			const std::vector<PointLightData>& pointLights, const std::vector<SpotLightData>& spotLights, const AmbientLightData* ambient,
			bool glDepthConvention);
		static LightRig BuildLightRig(const std::vector<DirectionalLightData>& directionalLights,
			const std::vector<PointLightData>& pointLights, const std::vector<SpotLightData>& spotLights,
			const std::vector<AreaLightData>& areaLights, const AmbientLightData* ambient,
			bool glDepthConvention);
		static void ApplyShadowCaster(LightRig& rig, const glm::mat4& lightViewProjection);
		static void ApplyShadowCascades(LightRig& rig, const glm::mat4 cascades[4], const glm::vec4& splits);
		static void ExtractSceneLighting(const Scene& scene, LightRig& outLights, std::vector<GIProbeVolumeData>* outProbeVolumes = nullptr);
		static void ConfigureGlobalIllumination(
			LightRig& rig,
			const glm::vec3& cameraPosition,
			float aoIntensity,
			const glm::vec3& skyZenithColor,
			const glm::vec3& skyHorizonColor,
			const glm::vec3& skyGroundColor,
			const std::vector<GIProbeVolumeData>& probeVolumes,
			float iblSpecularIntensity = 1.0f,
			float tonemapMode = 1.0f);
		static float ComputeGIProbeVolumeWeight(const GIProbeVolumeData& volume, const glm::vec3& worldPosition);
		static glm::vec3 EvaluateGIIrradianceAt(
			const LightUniforms& uniforms,
			const glm::vec3& worldPosition,
			const glm::vec3& worldNormal,
			const std::vector<GIProbeVolumeData>* activeVolumes = nullptr);
		static glm::vec3 EvaluatePBRSurfaceLighting(
			const LightUniforms& uniforms,
			const glm::vec3& worldPosition,
			const glm::vec3& worldNormal,
			const glm::vec3& albedo,
			float metallic,
			float roughness,
			float shadowVisibility = 1.0f,
			float surfaceAO = 1.0f);
		static void SetShadowCascade(uint32_t cascade);
		static uint32_t GetShadowCascade();
		static void SetCascadeDebugVisualization(bool enabled);
		static bool IsCascadeDebugVisualization();
		static void ReportLighting(const LightRig& rig, double shadowPassMilliseconds);

		static Rhi::Handle<Rhi::RenderPass> GetShadowRenderPass();
		static Rhi::Handle<Rhi::Framebuffer> GetShadowFramebuffer();
		static Rhi::Handle<Rhi::Texture> GetShadowMapTexture();
		static Rhi::Handle<Rhi::Sampler> GetShadowMapSampler();
		static Rhi::Handle<Rhi::Framebuffer> GetLocalShadowFramebuffer();
		static Rhi::Handle<Rhi::Texture> GetLocalShadowAtlasTexture();
		static uint32_t GetLocalShadowMapSize();
		static void BeginShadowPass(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer);
		static void BeginShadowSubPass(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer);
		static void BuildClusteredLightGridCpu(const ClusterCullUniforms& uniforms, const std::vector<GpuLightEx>& lights, std::vector<glm::uvec4>& outGrid);
		static void SetNextDrawOptions(uint8_t skinningMode,
			const float* morphWeights = nullptr, uint32_t morphWeightCount = 0,
			const glm::mat4* prevModel = nullptr,
			const glm::mat4* prevPalette = nullptr, uint32_t prevPaletteCount = 0);
		static void ClearNextDrawOptions();
		static void SetNextDrawLodFade(uint8_t lodFadeByte);

		static Rhi::Handle<Rhi::RenderPass> GetVelocityRenderPass();
		static void BeginVelocityPass(const glm::mat4& currJitteredVP,
			const glm::mat4& currUnjitteredVP, const glm::mat4& prevUnjitteredVP,
			const Rhi::Handle<Rhi::Framebuffer>& framebuffer,
			const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer,
			uint32_t width, uint32_t height);
		static void SubmitVelocity(const Ref<Mesh>& mesh, uint32_t submeshIndex,
			const glm::mat4& currModel, const glm::mat4& prevModel,
			const float* morphWeights = nullptr, uint32_t morphWeightCount = 0);
		static void SubmitVelocitySkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex,
			const glm::mat4& currModel, const glm::mat4& prevModel,
			const glm::mat4* currPalette, uint32_t currPaletteCount,
			const glm::mat4* prevPalette, uint32_t prevPaletteCount,
			const float* morphWeights = nullptr, uint32_t morphWeightCount = 0);
		static void EndVelocityPass();
		static uint32_t SubmitShadow(const Ref<Mesh>& mesh, const glm::mat4& transform);
		static uint32_t SubmitShadow(const Ref<Mesh>& mesh, const Ref<Material>& material, const glm::mat4& transform);
		static void EndShadowPass();
		static void PurgeMeshGpu(const Mesh* mesh);
		static bool WarmupMeshBuffers(const Ref<Mesh>& mesh);
		static bool UpdateMeshDynamicBuffers(const Ref<Mesh>& mesh);

		static std::vector<Rhi::DescriptorWrite> MakeGlobalLightingWrites(
			const Rhi::Handle<Rhi::Buffer>& lightUniformBuffer = nullptr,
			const Rhi::Handle<Rhi::Buffer>& dynamicLightStorageBuffer = nullptr,
			const Rhi::Handle<Rhi::Buffer>& localShadowUniformBuffer = nullptr,
			const Rhi::Handle<Rhi::Buffer>& giProbeVolumesBuffer = nullptr,
			const Rhi::Handle<Rhi::Buffer>& giProbeGridBuffer = nullptr,
			const Rhi::Handle<Rhi::Buffer>& clusterGridBuffer = nullptr);

		static void BeginScene(const glm::mat4& viewProjection, const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer);
		static void BeginSubPass(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer);
		static void BindPipelineForCurrentPass();
		static void SetGlobalDescriptorSet(const Rhi::Handle<Rhi::DescriptorSet>& set);
		static uint32_t Submit(const Ref<Mesh>& mesh, const glm::mat4& transform,
			const glm::vec4& baseColor = glm::vec4(1.0f), int32_t entityId = -1);

		static uint32_t Submit(const Ref<Mesh>& mesh, const Ref<Material>& material, const glm::mat4& transform,
			int32_t entityId = -1);
		static uint32_t SubmitSubmesh(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material,
			const glm::mat4& transform, int32_t entityId = -1);
		static uint32_t SubmitSubmesh(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::vec4& baseColor,
			const glm::mat4& transform, int32_t entityId = -1);
		static uint32_t SubmitShadowSubmesh(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::mat4& transform);
		static uint32_t SubmitShadowSubmesh(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material, const glm::mat4& transform);

		static uint32_t SubmitSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material,
			const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId = -1);
		static uint32_t SubmitSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::vec4& baseColor,
			const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId = -1);
		static uint32_t SubmitShadowSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex,
			const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount);
		static uint32_t SubmitShadowSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material,
			const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount);
		static uint32_t SubmitAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, const Ref<Material>& material,
			const glm::mat4& transform, int32_t entityId = -1);
		static uint32_t SubmitSubmeshAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, uint32_t submeshIndex,
			const Ref<Material>& material, const glm::mat4& transform, int32_t entityId = -1);
		//
		//
		static uint32_t SubmitSkinnedAtSlot(uint32_t slotBase, const Ref<Mesh>& mesh, uint32_t submeshIndex,
			const Ref<Material>& material, const glm::mat4& transform, const glm::mat4* palette,
			uint32_t paletteCount, int32_t entityId = -1);
		static uint32_t ReserveSlotBase(uint32_t identity, uint32_t span = 1);

		static uint32_t SubmitInstanced(const Ref<Mesh>& mesh, uint32_t submeshIndex,
			const Ref<Material>& material, const glm::mat4* transforms, const glm::vec4* colors,
			const int32_t* entityIds, uint32_t count);
		static uint32_t SubmitShadowInstanced(const Ref<Mesh>& mesh, uint32_t submeshIndex,
			const glm::mat4* transforms, uint32_t count);
		static uint32_t SubmitMeshletIndirect(const Ref<Mesh>& mesh, const Ref<Material>& material,
			const glm::vec4& baseColor, const glm::mat4& transform,
			const Rhi::Handle<Rhi::Buffer>& indirectArgsBuffer, uint32_t drawCount,
			int32_t entityId = -1, bool multiDrawIndirect = true);

		static void SetNonBlockingTextures(bool enabled);
		static void InvalidateMaterialCache();
		static void EndScene();

		struct Statistics
		{
			uint32_t DrawCalls = 0;
			uint32_t Triangles = 0;
			uint32_t InstancedBatches = 0;
			uint32_t InstancedObjects = 0;
			uint32_t DroppedObjects = 0;
			uint32_t Lights = 0;
			uint32_t MaxLights = Renderer3D::MaxLights;
			uint32_t DroppedLights = 0;
			double ShadowPassMilliseconds = 0.0;
		};
		static Statistics GetStats();
		static void ResetStats();

		//
		struct SceneStatistics
		{
			uint32_t Objects = 0;
			uint32_t Submitted = 0;
			uint32_t Culled = 0;
			uint32_t ShadowCasters = 0;
			uint32_t DrawCalls = 0;
			uint32_t Triangles = 0;
			uint32_t DroppedObjects = 0;
			bool CullingEnabled = true;
			bool InstancingEnabled = true;
			uint32_t InstancedBatches = 0;
			uint32_t InstancedObjects = 0;
			double GpuMilliseconds = 0.0;
			double CullMilliseconds = 0.0;
			double SceneMilliseconds = 0.0;
		};
		static void ReportSceneStatistics(const SceneStatistics& statistics);
		static SceneStatistics GetSceneStatistics();

		static uint32_t GetObjectsPerFrameLimit();

	private:
		static void EnsureMeshBuffers(const Ref<Mesh>& mesh);
		static uint32_t SubmitSkinnedInternal(const Ref<Mesh>& mesh, uint32_t submeshIndex,
			const Ref<Material>& material, const glm::vec4* baseColor, const glm::mat4& transform,
			const glm::mat4* palette, uint32_t paletteCount, int32_t entityId, bool shadow,
			bool reservedPalette = false);
	};
}


