#pragma once

#include "World/Core/Export.h"
#include "World/Renderer/Renderer3D.h"

#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <atomic>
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

	// GPU std430 6-Face Directional Ambient Cube per 3D probe (96 bytes = 6 x vec4)
	// Faces: 0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=-Z; .rgb = linear irradiance, .a = skyVisibility [0..1]
	struct WLD_API GpuGIProbeIrradiance
	{
		glm::vec4 Faces[6] {
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f)
		};
	};
	static_assert(sizeof(GpuGIProbeIrradiance) == 96, "GpuGIProbeIrradiance must be 96 bytes for std430 parity");

	struct GIProxySurface
	{
		glm::vec3 Center { 0.0f };
		glm::vec3 HalfExtents { 0.5f };
		glm::mat3 Rotation { 1.0f };
		glm::mat3 InvRotation { 1.0f };
		glm::vec3 AlbedoLinear { 0.7f };
		glm::vec3 EmissiveLinear { 0.0f };
		bool IsSphere = false;
	};

	struct GIBakeResult
	{
		std::vector<GpuGIProbeVolume> Volumes;
		std::vector<GpuGIProbeIrradiance> Probes;
		uint64_t SceneHash = 0;
		uint32_t TotalProbeCount = 0;
		uint32_t RaysPerProbe = 64u;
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

		// Extracts opaque scene geometry proxies (OBBs & spheres with linear albedo/emissive).
		static std::vector<GIProxySurface> ExtractSceneProxies(const Scene& scene);

		// Computes a fast structural hash of proxies, probe volumes, and lighting to skip redundant bakes.
		static uint64_t ComputeSceneHash(
			const std::vector<GIProxySurface>& proxies,
			const std::vector<GIProbeVolumeData>& volumes,
			const LightRig& rig);

		// Traces 64 Fibonacci hemisphere rays per 3D probe with shadow rays + 2nd-bounce radiosity,
		// populating multi-volume OBB metadata and 6-face directional Ambient Cube irradiance.
		static GIBakeResult BakeProbes(
			const std::vector<GIProxySurface>& proxies,
			const std::vector<GIProbeVolumeData>& volumes,
			const LightRig& rig,
			uint32_t raysPerProbe = 64u,
			bool enableSecondBounce = true,
			std::atomic<float>* outProgress = nullptr);

		// Reference CPU trilinear multi-volume evaluation (matches shader bit-for-bit, used for tests).
		static glm::vec3 SampleBakedIrradiance(
			const GIBakeResult& baked,
			const glm::vec3& worldPosition,
			const glm::vec3& worldNormal,
			float* outSkyVisibility = nullptr);

		// Request a manual rebuild on the next frame (wired to Editor "Rebuild GI Probes" button).
		static void RequestForceRebuild();
		static bool ConsumeForceRebuild();
		static uint32_t GetLastBakedProbeCount();
		static float GetLastAverageSkyVisibility();
		static void ReportBakeStats(uint32_t probeCount, float avgSkyVis);

		// Async bake status, completion notification, and thread-safe live probe gizmo sampling
		static void SetBakingState(bool isBaking, float progress, uint32_t raysPerProbe = 64u);
		static void ReportBakeCompleted(uint32_t probeCount, uint32_t raysPerProbe,
			float avgSkyVis, float durationMs, bool wasManual);
		static GIBakeStatus GetBakeStatus();
		static bool ConsumeCompletedManualNotification(GIBakeStatus& outStatus);
		static void PublishLiveBakeResult(const GIBakeResult& result);
		static bool TrySampleLiveProbeColor(const glm::vec3& worldPosition, glm::vec3& outLinearColor);
	};
}
