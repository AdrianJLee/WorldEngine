#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/Renderer3D.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <vector>

namespace World
{
	class Scene;

	// GPU std430 multi-volume OBB GI probe volume descriptor (128 bytes = 8 x vec4)
	struct WLD_API GpuGIProbeVolume
	{
		glm::vec4 CenterBlend { 0.0f, 0.0f, 0.0f, 4.0f };       // offset 0:   xyz=worldCenter, w=blendDistance
		glm::vec4 HalfExtentsInt { 20.0f, 10.0f, 20.0f, 1.0f }; // offset 16:  xyz=worldHalfExtents, w=bounceIntensity
		glm::vec4 InvRotRow0 { 1.0f, 0.0f, 0.0f, 4.0f };        // offset 32:  xyz=worldToLocal row0, w=gridCountX
		glm::vec4 InvRotRow1 { 0.0f, 1.0f, 0.0f, 2.0f };        // offset 48:  xyz=worldToLocal row1, w=gridCountY
		glm::vec4 InvRotRow2 { 0.0f, 0.0f, 1.0f, 4.0f };        // offset 64:  xyz=worldToLocal row2, w=gridCountZ
		glm::vec4 SkyTintOffset { 0.85f, 0.92f, 1.0f, 0.0f };   // offset 80:  rgb=skyBounceTint, w=probeBaseIndex
		glm::vec4 GroundFlags { 0.32f, 0.28f, 0.22f, 0.0f };    // offset 96:  rgb=groundBounceColor, w=hasBakedGrid (1.0=yes)
		glm::vec4 Meta { 0.0f, 0.0f, 0.0f, 0.0f };              // offset 112: x=activeVolumeCount (stored on slot 0)
	};
	static_assert(sizeof(GpuGIProbeVolume) == 128, "GpuGIProbeVolume must be 128 bytes for std430 parity");
	static_assert(offsetof(GpuGIProbeVolume, CenterBlend) == 0, "CenterBlend offset mismatch");
	static_assert(offsetof(GpuGIProbeVolume, HalfExtentsInt) == 16, "HalfExtentsInt offset mismatch");
	static_assert(offsetof(GpuGIProbeVolume, InvRotRow0) == 32, "InvRotRow0 offset mismatch");
	static_assert(offsetof(GpuGIProbeVolume, InvRotRow1) == 48, "InvRotRow1 offset mismatch");
	static_assert(offsetof(GpuGIProbeVolume, InvRotRow2) == 64, "InvRotRow2 offset mismatch");
	static_assert(offsetof(GpuGIProbeVolume, SkyTintOffset) == 80, "SkyTintOffset offset mismatch");
	static_assert(offsetof(GpuGIProbeVolume, GroundFlags) == 96, "GroundFlags offset mismatch");
	static_assert(offsetof(GpuGIProbeVolume, Meta) == 112, "Meta offset mismatch");

	// GPU std430 DDGI 6-Face Directional Ambient Cube + Chebyshev Depth Visibility Moments (144 bytes = 9 x vec4)
	// Faces[0..5]: +X, -X, +Y, -Y, +Z, -Z (.rgb = linear irradiance, .a = skyVisibility [0..1])
	// DepthPos   : xyz = mean ray hit distance along (+X,+Y,+Z), w = backfaceRatio [0..1] (wall-embedded detection)
	// DepthNeg   : xyz = mean ray hit distance along (-X,-Y,-Z), w = minHitDist
	// DepthVar   : xyz = directional distance variance along (X,Y,Z), w = hasDepthMoments (1.0=active)
	struct WLD_API GpuGIProbeIrradiance
	{
		glm::vec4 Faces[6] {
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f)
		};
		glm::vec4 DepthPos { 45.0f, 45.0f, 45.0f, 0.0f };
		glm::vec4 DepthNeg { 45.0f, 45.0f, 45.0f, 45.0f };
		glm::vec4 DepthVar { 1.0f, 1.0f, 1.0f, 0.0f };
	};
	static_assert(sizeof(GpuGIProbeIrradiance) == 144, "GpuGIProbeIrradiance must be 144 bytes for std430 DDGI parity");
	static_assert(offsetof(GpuGIProbeIrradiance, Faces) == 0, "Faces offset mismatch");
	static_assert(offsetof(GpuGIProbeIrradiance, DepthPos) == 96, "DepthPos offset mismatch");
	static_assert(offsetof(GpuGIProbeIrradiance, DepthNeg) == 112, "DepthNeg offset mismatch");
	static_assert(offsetof(GpuGIProbeIrradiance, DepthVar) == 128, "DepthVar offset mismatch");

	struct GITriangle
	{
		glm::vec3 V0 { 0.0f };
		glm::vec3 V1 { 0.0f };
		glm::vec3 V2 { 0.0f };
		glm::vec3 Normal { 0.0f, 1.0f, 0.0f };
	};

	struct GIProxySurface
	{
		glm::vec3 Center { 0.0f };
		glm::vec3 HalfExtents { 0.5f };
		glm::mat3 Rotation { 1.0f };
		glm::mat3 InvRotation { 1.0f };
		glm::vec3 AlbedoLinear { 0.7f };
		glm::vec3 EmissiveLinear { 0.0f };
		bool IsSphere = false;
		// Optional world-space triangle soup (populated for loaded .wmodel/custom meshes & terrain)
		std::vector<GITriangle> Triangles;
	};

	struct GIBakeResult
	{
		std::vector<GpuGIProbeVolume> Volumes;
		std::vector<GpuGIProbeIrradiance> Probes;
		uint64_t SceneHash = 0;
		uint32_t TotalProbeCount = 0;
		uint32_t RaysPerProbe = 64u;
		uint32_t TriangleCount = 0u;
		float AverageSkyVisibility = 1.0f;
		float BakeDurationMs = 0.0f;
	};

	struct GIBakeStatus
	{
		bool IsBaking = false;
		float Progress = 1.0f;
		uint32_t Generation = 0;
		uint32_t ProbeCount = 0;
		uint32_t RaysPerProbe = 64u;
		float AverageSkyVisibility = 1.0f;
		float LastDurationMs = 0.0f;
		bool LastWasManual = false;
	};

	class WLD_API GIProbeSolver
	{
	public:
		static constexpr uint32_t MaxProbeVolumes = 16;
		static constexpr uint32_t MaxTotalProbes = 4096;

		// Extracts opaque scene geometry (real triangle meshes + OBB/sphere primitives with linear albedo/emissive).
		static std::vector<GIProxySurface> ExtractSceneProxies(const Scene& scene);

		// Computes a fast structural hash of geometry, probe volumes, and lighting to skip redundant bakes.
		static uint64_t ComputeSceneHash(
			const std::vector<GIProxySurface>& proxies,
			const std::vector<GIProbeVolumeData>& volumes,
			const LightRig& rig);

		// Builds a Binned SAH-BVH over triangles + primitives and traces Fibonacci sphere rays with shadow rays,
		// 2nd-bounce radiosity, Chebyshev directional depth moments, and backface probe classification.
		static GIBakeResult BakeProbes(
			const std::vector<GIProxySurface>& proxies,
			const std::vector<GIProbeVolumeData>& volumes,
			const LightRig& rig,
			uint32_t raysPerProbe = 64u,
			bool enableSecondBounce = true,
			std::atomic<float>* outProgress = nullptr);

		// Reference CPU DDGI Chebyshev-weighted multi-volume evaluation (matches shader bit-for-bit).
		static glm::vec3 SampleBakedIrradiance(
			const GIBakeResult& baked,
			const glm::vec3& worldPosition,
			const glm::vec3& worldNormal,
			float* outSkyVisibility = nullptr);

		static void RequestForceRebuild();
		static bool ConsumeForceRebuild();
		static uint32_t GetLastBakedProbeCount();
		static float GetLastAverageSkyVisibility();
		static void ReportBakeStats(uint32_t probeCount, float avgSkyVis);

		static void SetBakingState(bool isBaking, float progress, uint32_t raysPerProbe = 64u);
		static void ReportBakeCompleted(uint32_t probeCount, uint32_t raysPerProbe,
			float avgSkyVis, float durationMs, bool wasManual);
		static GIBakeStatus GetBakeStatus();
		static bool ConsumeCompletedManualNotification(GIBakeStatus& outStatus);
		static void PublishLiveBakeResult(const GIBakeResult& result);
		static bool TrySampleLiveProbeColor(const glm::vec3& worldPosition, glm::vec3& outLinearColor);
	};
}