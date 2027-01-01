#pragma once

#include "World/RHI/Rhi.h"
#include "World/Renderer/EditorCamera.h"
#include "World/Renderer/Legacy/Gfx/Framebuffer.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/AssetRegistry.h"
#include "World/Renderer/GIProbeSolver.h"
#include "World/Renderer/MeshletBuilder.h"
#include "World/Renderer/PostProcess/LightingPostProcess.h"
#include "World/Scene/Scene.h"

#include <glm/glm.hpp>

#include <array>
#include <unordered_set>
#include <atomic>
#include <chrono>
#include <future>
#include <unordered_map>

namespace World
{
	struct WeatherAtmosphereParams;
	class ClothRenderer;

	struct SceneOverlayPalette
	{
		glm::vec4 Warning { 0.824f, 0.600f, 0.133f, 1.0f };
		glm::vec4 Accent  { 0.298f, 0.553f, 1.000f, 1.0f };
		glm::vec4 Success { 0.247f, 0.725f, 0.314f, 1.0f };
		glm::vec4 Info    { 0.220f, 0.740f, 0.970f, 1.0f };
		glm::vec4 Border  { 0.169f, 0.192f, 0.220f, 1.0f };
	};

	struct SceneRendererOptions
	{
		bool ShowGrid = false;
		bool ShowDebugColliders = false;
		bool ShowDebugLights = false;
		bool ShowSelectionOutline = false;
		bool ShowNavMesh = false;
		bool ShowNavPolygons = true;
		bool ShowNavPaths = true;
		bool ShowNavObstacles = true;
		bool ShowNavOffMeshLinks = true;
		bool ShowNavAreaCosts = true;
		bool FillNavPolygons = true;
		bool ShowEditorWireframes = false;
		bool ShowAllColliders = false;
		bool ShowAllLights = false;
		bool ShowAllAudio = false;
		bool ShowLocalWindAll = false;
		bool ShowColliderOutlines = true;
		bool ShowWorldPartition = false;
		bool ShowOctreeBounds = false;
		bool ShowMeshletClusters = false;
		bool ShowPhysicsDebug = false;
		uint32_t PartitionGridCellSize = 64u;
		uint8_t PartitionGridPlane = 0u;
		float OverlayUiScale = 1.0f;
		SceneOverlayPalette OverlayPalette {};
	};

	class WLD_API SceneRenderer : public IRenderExtractSink
	{
	public:
		void Init();
		void Shutdown();

		void BeginScene(Scene* scene, const SceneRendererOptions& options);
		// Render a second camera from the already extracted frame. It owns all
		// its targets/history but cannot publish scene LOD, animation or GI state.
		void BeginSecondaryScene(Scene* scene, const SceneRendererOptions& options, const SceneRenderer& source);
		void EndScene();

		void ExtractScene(Scene& scene, float deltaSeconds) override;
		void OnExtractSceneDestroyed(Scene& scene) override;

		void SetEditorDisplay(int lightingDebug, bool lodColors, bool cascades)
		{
			m_EditorDisplay = true;
			m_LightingDebug = lightingDebug;
			m_LodColors = lodColors;
			m_CascadeDebug = cascades;
		}

		void SetDeltaSeconds(float deltaSeconds) { m_DeltaSeconds = deltaSeconds; }

		void SubmitScene(const Camera& camera, const glm::mat4& cameraTransform, Entity entity);
		void SubmitScene(const Camera& camera, const glm::mat4& cameraTransform);

		void OnResize(uint32_t width, uint32_t height);
		void WarmupSceneResources();
		void WarmupMeshletCache(const Ref<Mesh>& srcMesh, const std::string& clusterCacheKey,
			uint32_t meshIndex = 0u, uint32_t maxV = 64u, uint32_t maxT = 126u);

		Ref<Framebuffer> GetTargetFramebuffer() const { return m_FramebufferView; }
		Rhi::Handle<Rhi::Texture> GetColorTexture() const { return m_ColorTexture; }
		Rhi::Handle<Rhi::Framebuffer> GetRhiTarget() const { return m_Framebuffer; }
		uint32_t GetRequestedWidth() const { return m_RequestedWidth; }
		uint32_t GetRequestedHeight() const { return m_RequestedHeight; }
		uint32_t GetWidth() const { return m_Width; }
		uint32_t GetHeight() const { return m_Height; }

		static MeshletCullStats GetLastMeshletStats();
		static bool IsGpuMeshletCullingActive();
		int32_t ReadEntityIdAt(int32_t x, int32_t y);
		bool ReadEntityIdBuffer(std::vector<int32_t>& outIds);
		void CaptureFrame(const std::filesystem::path& path) const;

		static const glm::mat4* ResolveSpriteRenderMatrix(const Scene& scene, entt::entity entity,
			const glm::mat4& localMatrix);

	private:
		void RecreateTargets(uint32_t width, uint32_t height);
		void DetachExtractSink();
		void ApplyRenderScale();
		void RecordSubmit(const Camera& camera, const glm::mat4& cameraTransform, Entity selectedEntity);
		void RenderGeometry(const Camera& camera, const glm::mat4& cameraTransform);
		void RenderDecals(const Camera& camera, const glm::mat4& cameraTransform);
		void RenderParticles(const Camera& camera, const glm::mat4& cameraTransform);
		void RenderPrecipitation(const Camera& camera, const glm::mat4& cameraTransform, const WeatherAtmosphereParams& weather, float sceneTime);
		void Render2DLighting(const Camera& camera, const glm::mat4& cameraTransform);
		void RenderDebug(const Camera& camera, const glm::mat4& cameraTransform);
		void RenderGroundGrid(const Camera& camera, const glm::mat4& cameraTransform);
		void RenderNavMesh(const Camera& camera, const glm::mat4& cameraTransform);
		void RenderEditorWireframes(const Camera& camera, const glm::mat4& cameraTransform, Entity selectedEntity);
		void RenderTerrain(const Camera& camera, const glm::mat4& cameraTransform);
		void RenderFoliage(const Camera& camera, const glm::mat4& cameraTransform);
		void WarnOnce(const std::string& key, const std::string& message);
		Ref<Mesh> ResolveMeshAsset(const AssetRef& asset, std::string* error);
		Ref<Mesh> ResolveMeshNonBlocking(const AssetRef& asset, std::string* error = nullptr);
		Ref<Material> ResolveMaterialAsset(const AssetRef& asset, std::string* error);
		Rhi::Handle<Rhi::Texture> ResolveTextureAsset(const AssetRef& asset);

	private:
		Rhi::Handle<Rhi::Device> m_Device;
		static constexpr uint32_t kFramesInFlight = Renderer::FramesInFlight;
		Rhi::Handle<Rhi::CommandBuffer> m_CommandBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::RenderPass> m_HdrRenderPass;
		Rhi::Handle<Rhi::Framebuffer> m_HdrFramebuffer;
		Rhi::Handle<Rhi::Texture> m_HdrColorTexture;
		Rhi::Handle<Rhi::Texture> m_VelocityTexture;
		Rhi::Handle<Rhi::Framebuffer> m_VelocityFramebuffer;
		std::unordered_map<uint32_t, glm::mat4> m_PrevEntityModels;
		std::unordered_map<uint32_t, std::vector<glm::mat4>> m_PrevEntityPalettes;
		Rhi::Handle<Rhi::Texture> m_GBufferTexture;
		Rhi::Handle<Rhi::Texture> m_AlbedoTexture;
		Rhi::Handle<Rhi::Texture> m_HdrColorMsaaTexture;
		Rhi::Handle<Rhi::Texture> m_GBufferMsaaTexture;
		Rhi::Handle<Rhi::Texture> m_AlbedoMsaaTexture;

		Rhi::Handle<Rhi::RenderPass> m_RenderPass;
		Rhi::Handle<Rhi::Framebuffer> m_Framebuffer;
		Rhi::Handle<Rhi::Texture> m_ColorTexture;
		Rhi::Handle<Rhi::Texture> m_EntityTexture;
		Rhi::Handle<Rhi::Texture> m_DepthTexture;
		uint32_t m_Samples = 1;
		Rhi::Handle<Rhi::Texture> m_ColorMsaaTexture;
		Rhi::Handle<Rhi::Texture> m_EntityMsaaTexture;
		Rhi::Handle<Rhi::Texture> m_DepthMsaaTexture;
		LightingPostProcessGraph m_LightingPostProcess;
		uint32_t m_FrameCounter = 0;
		glm::mat4 m_PrevUnjitteredViewProj { 1.0f };
		glm::vec3 m_PrevCameraPos { 0.0f };
		glm::vec3 m_PrevCameraForward { 0.0f, 0.0f, -1.0f };
		glm::vec2 m_PrevJitterNdc { 0.0f, 0.0f };
		bool m_HasPrevCameraState = false;
		uint32_t m_StationaryFrameCount = 0;
		const Scene* m_LastTemporalScene = nullptr;
		Rhi::Handle<Rhi::Buffer> m_CameraBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_UnjitteredCameraBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_LightBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_DynamicLightBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_LocalShadowBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_GIProbeVolumesBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_GIProbeGridBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_ClusterGridBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::DescriptorSetLayout> m_ClusterCullLayout;
		Rhi::Handle<Rhi::Pipeline> m_ClusterCullPipeline;
		Rhi::Handle<Rhi::Buffer> m_ClusterCullUbos[kFramesInFlight];
		Rhi::Handle<Rhi::DescriptorSet> m_ClusterCullSets[kFramesInFlight];
		GpuMeshletCuller m_GpuMeshletCuller;
		struct MeshletGpuCacheEntry
		{
			uint32_t MaxV = 64u;
			uint32_t MaxT = 126u;
			uint32_t VertexCount = 0u;
			uint32_t TriangleCount = 0u;
			bool DoubleSided = false;
			std::string SourceSignature;
			Ref<Mesh> ClusteredMesh;
			Ref<Material> MaterialAsset;
			glm::vec4 Color { 1.0f };
			glm::mat4 ModelMatrix { 1.0f };
			std::vector<GpuMeshlet> Clusters;
			Rhi::Handle<Rhi::Buffer> ClusterSsbo;
			Rhi::Handle<Rhi::Buffer> VisibleSsbo[kFramesInFlight];
			Rhi::Handle<Rhi::Buffer> StatsSsbo[kFramesInFlight];
			Rhi::Handle<Rhi::Buffer> IndirectArgsBuffer[kFramesInFlight];
			bool StatsPending[kFramesInFlight] = {};
			uint32_t LastGpuStats[4] = {};
			bool HasGpuStats = false;
		};
		struct SharedClusteredMeshEntry
		{
			std::vector<GpuMeshlet> Clusters;
			Ref<Mesh> ClusteredMesh;
			Rhi::Handle<Rhi::Buffer> ClusterSsbo;
			uint32_t VertexCount = 0u;
			uint32_t TriangleCount = 0u;
		};
		std::unordered_map<uint32_t, MeshletGpuCacheEntry> m_MeshletGpuCache;
		std::unordered_map<std::string, SharedClusteredMeshEntry> m_SharedClusteredMeshes;
		Rhi::Handle<Rhi::DescriptorSet> m_GlobalDescriptorSets[kFramesInFlight];
		Rhi::Handle<Rhi::DescriptorSet> m_ShadowGlobalDescriptorSets[kFramesInFlight];
		Rhi::Handle<Rhi::DescriptorSet> m_UnjitteredGlobalDescriptorSets[kFramesInFlight];
		GIBakeResult m_LastGIBake;
		uint64_t m_LastGISceneHash = 0;
		bool m_GIBakeUploaded[kFramesInFlight] = {};
		std::future<GIBakeResult> m_AsyncGIBakeFuture;
		std::shared_ptr<std::atomic<float>> m_AsyncGIProgress;
		bool m_AsyncGIBakeRunning = false;
		bool m_AsyncGIBakeManual = false;
		uint32_t m_AsyncGIRays = 64u;
		uint64_t m_AsyncGITargetHash = 0;

		uint32_t FrameSlot() const;

		void InitGpuTiming();
		void BeginGpuTiming(uint32_t slot);
		void EndGpuTiming(uint32_t slot);
		double ReadGpuTiming(uint32_t slot);
		bool m_GpuTiming = false;
		Rhi::Handle<Rhi::QueryPool> m_TimestampPools[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_TimestampBuffers[kFramesInFlight];
		bool m_TimestampPending[kFramesInFlight] = {};
		double m_LastGpuMilliseconds = 0.0;

		uint32_t m_Width = 1280;
		uint32_t m_Height = 720;
		uint32_t m_RequestedWidth = 1280;
		uint32_t m_RequestedHeight = 720;
		float m_AppliedRenderScale = 0.0f;
		float m_DeltaSeconds = 0.0f;
		Scene* m_ExtractSinkScene = nullptr;
		Scene* m_ActiveScene = nullptr;
		bool m_SecondaryView = false;
		bool m_EditorDisplay = false, m_LodColors = false, m_CascadeDebug = false;
		int m_LightingDebug = -1;
		std::unordered_map<entt::entity, uint8_t> m_ViewLodHistory;
		uint64_t m_GIBakeRevision = 0;
		SceneRendererOptions m_Options;
		Ref<Framebuffer> m_FramebufferView;
		Ref<Mesh> m_DebugCube;
		Ref<Mesh> m_DebugPlane;
		Ref<Mesh> m_DebugSphere;
		AssetRegistry* m_AssetRegistry = nullptr;
		std::unordered_set<std::string> m_WarnedPaths;

		Ref<Mesh> GetOrCreateWhiteboxMesh(const struct WhiteboxComponent& comp);
		Ref<Mesh> GetOrCreateSplineMesh(Scene& scene, entt::entity entity, const struct SplineComponent& comp);

		struct WhiteboxCacheKey
		{
			uint8_t Shape = 0;
			uint8_t Subdivisions = 0;
			uint8_t Steps = 0;
			uint8_t _pad = 0;
			float Dimensions[3] = { 0.0f, 0.0f, 0.0f };
			float BevelSize = 0.0f;

			bool operator==(const WhiteboxCacheKey& o) const
			{
				return Shape == o.Shape && Subdivisions == o.Subdivisions && Steps == o.Steps &&
					Dimensions[0] == o.Dimensions[0] && Dimensions[1] == o.Dimensions[1] &&
					Dimensions[2] == o.Dimensions[2] && BevelSize == o.BevelSize;
			}
		};

		struct WhiteboxKeyHash
		{
			size_t operator()(const WhiteboxCacheKey& k) const noexcept
			{
				size_t h = 17;
				h = h * 31 + k.Shape;
				h = h * 31 + k.Subdivisions;
				h = h * 31 + k.Steps;
				h = h * 31 + std::hash<float>()(k.Dimensions[0]);
				h = h * 31 + std::hash<float>()(k.Dimensions[1]);
				h = h * 31 + std::hash<float>()(k.Dimensions[2]);
				h = h * 31 + std::hash<float>()(k.BevelSize);
				return h;
			}
		};

		struct SplineCacheEntry
		{
			uint64_t Hash = 0;
			Ref<Mesh> MeshAsset;
		};

		std::unordered_map<WhiteboxCacheKey, Ref<Mesh>, WhiteboxKeyHash> m_WhiteboxMeshCache;
		std::unordered_map<uint32_t, SplineCacheEntry> m_SplineMeshCache;

		struct MeshletWireEdge
		{
			glm::vec3 A { 0.0f };
			glm::vec3 B { 0.0f };
			uint32_t ClusterIdx = 0u;
		};
		struct MeshletWireClusterBox
		{
			glm::vec3 Min { 0.0f };
			glm::vec3 Max { 0.0f };
			glm::vec3 Center { 0.0f };
			float Radius = 0.0f;
			glm::vec3 ConeAxis { 0.0f, 1.0f, 0.0f };
			uint32_t ClusterIdx = 0u;
		};
		struct MeshletWireCacheEntry
		{
			std::string SourceSig;
			uint32_t MaxV = 64u;
			uint32_t MaxT = 126u;
			size_t ClusterCount = 0;
			bool DenseMode = false;
			std::vector<MeshletWireEdge> Edges;
			std::vector<MeshletWireClusterBox> ClusterBoxes;
		};
		struct ConvexWireCacheEntry
		{
			glm::vec3 BoundsMin { -0.5f };
			glm::vec3 BoundsMax {  0.5f };
			bool HasBounds = false;
			bool HasHulls = false;
			std::vector<std::vector<std::pair<glm::vec3, glm::vec3>>> HullEdges;
		};
		std::unordered_map<uint32_t, MeshletWireCacheEntry> m_MeshletWireCache;
		std::unordered_map<std::string, ConvexWireCacheEntry> m_ConvexWireCache;

		float m_WaterAccumulatedTime = 0.0f;
		std::unordered_map<uint32_t, Ref<Mesh>> m_WaterMeshCache;
		std::unordered_map<uint32_t, Ref<Mesh>> m_SoftBodyMeshCache;
		struct ClothMeshRing
		{
			std::array<Ref<Mesh>, kFramesInFlight> Slots;
			std::array<uint64_t, kFramesInFlight> SlotRevisions {};
			bool HasAny() const
			{
				for (const Ref<Mesh>& m : Slots)
					if (m) return true;
				return false;
			}
			bool Contains(const Mesh* mesh) const
			{
				if (!mesh) return false;
				for (const Ref<Mesh>& m : Slots)
					if (m.get() == mesh) return true;
				return false;
			}
		};
		struct EntityLodRefCache
		{
			PathId BasePath;
			std::array<AssetRef, 8> Levels;
		};
		std::unordered_map<uint32_t, ClothMeshRing> m_ClothMeshCache;
		std::unordered_map<uint32_t, EntityLodRefCache> m_EntityLodCache;
		Ref<Material> m_DefaultClothMaterial;
		std::unordered_map<uint32_t, glm::mat4> m_WaterModelMatrices;

		struct SkyDomeUniforms
		{
			glm::mat4 InvViewProjection;
			glm::vec4 SkyZenithColor;
			glm::vec4 SkyHorizonColor;
			glm::vec4 SkyGroundColor;
			glm::vec4 SunDirectionIntensity;
			glm::vec4 SunColorDisc;
			glm::vec4 MoonDirectionIntensity;
			glm::vec4 MoonColorDisc;
			glm::vec4 CloudParams;
			glm::vec4 CloudColor;
			glm::vec4 WindDriftTime;
			glm::vec4 CameraPosition;
			glm::vec4 PhysicalSkyParams;
		};

		void EnsureSkyDomeResources();
		void RenderSkyDome(uint32_t slot, const glm::mat4& viewProjection, const glm::vec3& cameraPos, const struct WeatherAtmosphereParams& weather);
		void RenderSkyDomeCustom(uint32_t slot, const glm::mat4& viewProjection, const glm::vec3& cameraPos,
			const struct WeatherAtmosphereParams& weather,
			const Rhi::Handle<Rhi::DescriptorSet>& globalSet,
			const Rhi::Handle<Rhi::Buffer>& skyUbo,
			const Rhi::Handle<Rhi::DescriptorSet>& skySet);
		void EnsureProbeCaptureResources();
		void DestroyProbeCaptureResources();

		static constexpr uint32_t kProbeCaptureRes = 128;
		std::array<Rhi::Handle<Rhi::Texture>, 6> m_ProbeFaceHdr;
		Rhi::Handle<Rhi::Texture> m_ProbeCaptureEntity;
		Rhi::Handle<Rhi::Texture> m_ProbeCaptureGBuffer;
		Rhi::Handle<Rhi::Texture> m_ProbeCaptureAlbedo;
		Rhi::Handle<Rhi::Texture> m_ProbeCaptureDepth;
		std::array<Rhi::Handle<Rhi::Framebuffer>, 6> m_ProbeCaptureFbs;
		Rhi::Handle<Rhi::Buffer> m_ProbeCameraBuffers[kFramesInFlight][6];
		Rhi::Handle<Rhi::Buffer> m_ProbeLightBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::DescriptorSet> m_ProbeGlobalDescriptorSets[kFramesInFlight][6];
		Rhi::Handle<Rhi::Buffer> m_ProbeSkyUniformBuffers[kFramesInFlight][6];
		Rhi::Handle<Rhi::DescriptorSet> m_ProbeSkyDescriptorSets[kFramesInFlight][6];
		uint64_t m_LastProbeCaptureHash = 0;
		bool m_ProbeFacesReady = false;
		uint32_t m_ProbeRealtimeFaceCursor = 0;
		const Scene* m_LastProbeScene = nullptr;

		Rhi::Handle<Rhi::Pipeline> m_SkyDomePipeline;
		Rhi::Handle<Rhi::DescriptorSetLayout> m_SkyDescriptorSetLayout;
		Rhi::Handle<Rhi::DescriptorSet> m_SkyDescriptorSets[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_SkyUniformBuffers[kFramesInFlight];
		Rhi::Handle<Rhi::Buffer> m_SkyVertexBuffer;
		Rhi::Handle<Rhi::Buffer> m_SkyIndexBuffer;
		Rhi::Handle<Rhi::Sampler> m_SkyLutSampler;
		friend class ClothRenderer;
		Ref<ClothRenderer> m_ClothRenderer;
	};
}



