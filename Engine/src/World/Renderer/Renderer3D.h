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
	};
	static_assert(sizeof(LightUniforms) == 832, "LightUniforms must match Renderer3D_Solid.slang (std140, 832 bytes)");
	static_assert(offsetof(LightUniforms, ShadowViewProjections) == 0, "std140: ShadowViewProjections at 0 (256B)");
	static_assert(offsetof(LightUniforms, CascadeSplits) == 256, "std140: CascadeSplits at 256");
	static_assert(offsetof(LightUniforms, ShadowParams) == 272, "std140: ShadowParams at 272");
	static_assert(offsetof(LightUniforms, Ambient) == 288, "std140: Ambient at 288");
	static_assert(offsetof(LightUniforms, LightCounts) == 304, "std140: LightCounts at 304");
	static_assert(offsetof(LightUniforms, Lights) == 320, "std140: Lights[8] at 320 (8 x 64 = 512B)");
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
	struct AmbientLightData
	{
		glm::vec3 Color { 1.0f, 1.0f, 1.0f };
		float Intensity = 0.25f;
	};

	struct LightRig
	{
		LightUniforms Uniforms;
		uint32_t DirectionalLights = 0;
		uint32_t PointLights = 0;
		uint32_t SpotLights = 0;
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
		static constexpr uint32_t DefaultShadowMapSize = 2048;
		static constexpr uint32_t MaxBonePalette = 128;
		static constexpr uint32_t MaxSkinnedDrawsPerFrame = 256;
		static uint32_t GetShadowMapSize();
		static uint32_t GetMaxDirectionalLights();
		static uint32_t GetMaxPointLights();

		static LightRig BuildLightRig(const std::vector<DirectionalLightData>& directionalLights,
			const std::vector<PointLightData>& pointLights, const AmbientLightData* ambient,
			bool glDepthConvention);
		static LightRig BuildLightRig(const std::vector<DirectionalLightData>& directionalLights,
			const std::vector<PointLightData>& pointLights, const std::vector<SpotLightData>& spotLights, const AmbientLightData* ambient,
			bool glDepthConvention);
		static void ApplyShadowCaster(LightRig& rig, const glm::mat4& lightViewProjection);
		static void ApplyShadowCascades(LightRig& rig, const glm::mat4 cascades[4], const glm::vec4& splits);
		static void SetShadowCascade(uint32_t cascade);
		static uint32_t GetShadowCascade();
		static void SetCascadeDebugVisualization(bool enabled);
		static bool IsCascadeDebugVisualization();
		static void ReportLighting(const LightRig& rig, double shadowPassMilliseconds);

		static Rhi::Handle<Rhi::RenderPass> GetShadowRenderPass();
		static Rhi::Handle<Rhi::Framebuffer> GetShadowFramebuffer();
		static Rhi::Handle<Rhi::Texture> GetShadowMapTexture();
		static Rhi::Handle<Rhi::Sampler> GetShadowMapSampler();
		static void BeginShadowPass(const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer);
		static uint32_t SubmitShadow(const Ref<Mesh>& mesh, const glm::mat4& transform);
		static void EndShadowPass();
		static void PurgeMeshGpu(const Mesh* mesh);

		static std::vector<Rhi::DescriptorWrite> MakeGlobalLightingWrites(
			const Rhi::Handle<Rhi::Buffer>& lightUniformBuffer = nullptr);

		static void BeginScene(const glm::mat4& viewProjection, const Rhi::Handle<Rhi::CommandBuffer>& commandBuffer);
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

		static uint32_t SubmitSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const Ref<Material>& material,
			const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId = -1);
		static uint32_t SubmitSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex, const glm::vec4& baseColor,
			const glm::mat4& transform, const glm::mat4* palette, uint32_t paletteCount, int32_t entityId = -1);
		static uint32_t SubmitShadowSkinned(const Ref<Mesh>& mesh, uint32_t submeshIndex,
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


