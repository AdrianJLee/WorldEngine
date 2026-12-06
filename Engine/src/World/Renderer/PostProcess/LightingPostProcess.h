#pragma once

#include "World/Core/Export.h"
#include "World/RHI/Rhi.h"
#include "World/Scene/Components.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>

namespace World
{
	class Scene;
	struct GIBakeResult;

	// Unified std140 UBO shared across all fullscreen post-lighting passes
	// (Hi-Z, GTAO + Contact Shadows, SSGI, SSR, Denoisers, Temporal Accumulation,
	//  HDR Resolve, Filmic TAA, Auto-Exposure, Dual-Kawase Bloom, Final Composite).
	// Total size: 576 bytes (exact multiple of 16 bytes).
	struct WLD_API PostLightingUniforms
	{
		glm::mat4 InvProjection { 1.0f };                                          // offset 0   (64B)
		glm::mat4 Projection { 1.0f };                                             // offset 64  (64B)
		glm::mat4 View { 1.0f };                                                   // offset 128 (64B)
		glm::mat4 InvView { 1.0f };                                                // offset 192 (64B)
		glm::vec4 ScreenParams { 1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f }; // offset 256 (16B): width, height, invW, invH
		glm::vec4 AoParams { 1.0f, 0.85f, 0.35f, 0.70f };                          // offset 272 (16B): x=aoIntensity, y=aoRadius, z=contactLen, w=contactIntensity
		glm::vec4 BloomParams { 0.14f, 1.15f, 0.50f, 1.0f };                       // offset 288 (16B): x=bloomIntensity, y=bloomThreshold, z=bloomKnee, w=mipFilterRadius
		glm::vec4 GradingParams { 0.0f, 1.04f, 1.02f, 0.0f };                      // offset 304 (16B): x=exposureEV, y=saturation, z=contrast, w=temperature
		glm::vec4 LensParams { 0.0f, 0.0f, 0.0f, 0.0f };                           // offset 320 (16B): x=tint, y=vignette, z=chromaticAberration, w=flashWhite
		glm::vec4 SunDirView { 0.0f, 0.707f, 0.707f, 0.0f };                       // offset 336 (16B): xyz=viewSpaceDirToPrimarySun, w=hasDirectionalSun
		glm::vec4 IndirectParams { 1.0f, 1.0f, 0.0f, 1.0f };                       // offset 352 (16B): x=ssgiIntensity, y=ssrIntensity, z=frameIndex, w=glDepthConvention(1=GL,0=VK)
		glm::uvec4 ModeFlags { 0u, 2u, 0xBFu, 0u };                                // offset 368 (16B): x=tonemapMode, y=qualityPreset, z=flags, w=debugView
		glm::vec4 ProbeTintIntensity { 1.0f, 1.0f, 1.0f, 1.0f };                   // offset 384 (16B): rgb=active ReflectionProbe tint, w=reflection intensity
		glm::vec4 ProbeSkyParams { 0.85f, 0.92f, 1.0f, 0.0f };                     // offset 400 (16B): rgb=probe sky tint, w=boxProjectionWeight (>0 if probe active)
		glm::mat4 PrevViewProj { 1.0f };                                           // offset 416 (64B): previous frame unjittered Projection * View
		glm::mat4 UnjitteredViewProj { 1.0f };                                     // offset 480 (64B): current frame unjittered Projection * View
		glm::vec4 TemporalParams { 0.0f, 0.0f, 0.0f, 0.0f };                       // offset 544 (16B): xy=currJitterNDC, zw=prevJitterNDC
		glm::vec4 ExposureTemporalCtrl { 0.0f, 0.016f, 0.10f, 0.0f };              // offset 560 (16B): x=autoExposureSpeed, y=deltaTime, z=blendAlpha, w=historyValid(1/0)
		glm::vec4 ProbePosAndFlags { 0.0f, 0.0f, 0.0f, 0.0f };                     // offset 576 (16B): xyz=probeWorldPos, w=hasCapturedPmrem(1/0)
		glm::vec4 ProbeBoxExtents { 12.0f, 6.0f, 12.0f, 0.0f };                    // offset 592 (16B): xyz=probeHalfExtents, w=boxProjectionWeight
		glm::vec4 ProbeBoxAxisX { 1.0f, 0.0f, 0.0f, 0.0f };                        // offset 608 (16B): xyz=obbAxisX, w=probeSpatialBlendWeight
		glm::vec4 ProbeBoxAxisY { 0.0f, 1.0f, 0.0f, 1.0f };                        // offset 624 (16B): xyz=obbAxisY, w=skyIblScale
		glm::vec4 ProbeBoxAxisZ { 0.0f, 0.0f, 1.0f, 0.0f };                        // offset 640 (16B): xyz=obbAxisZ, w=0
	};

	static_assert(sizeof(PostLightingUniforms) == 656, "PostLightingUniforms must be exactly 656 bytes for std140 parity");
	static_assert(offsetof(PostLightingUniforms, InvProjection) == 0, "InvProjection offset mismatch");
	static_assert(offsetof(PostLightingUniforms, Projection) == 64, "Projection offset mismatch");
	static_assert(offsetof(PostLightingUniforms, View) == 128, "View offset mismatch");
	static_assert(offsetof(PostLightingUniforms, InvView) == 192, "InvView offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ScreenParams) == 256, "ScreenParams offset mismatch");
	static_assert(offsetof(PostLightingUniforms, AoParams) == 272, "AoParams offset mismatch");
	static_assert(offsetof(PostLightingUniforms, BloomParams) == 288, "BloomParams offset mismatch");
	static_assert(offsetof(PostLightingUniforms, GradingParams) == 304, "GradingParams offset mismatch");
	static_assert(offsetof(PostLightingUniforms, LensParams) == 320, "LensParams offset mismatch");
	static_assert(offsetof(PostLightingUniforms, SunDirView) == 336, "SunDirView offset mismatch");
	static_assert(offsetof(PostLightingUniforms, IndirectParams) == 352, "IndirectParams offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ModeFlags) == 368, "ModeFlags offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ProbeTintIntensity) == 384, "ProbeTintIntensity offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ProbeSkyParams) == 400, "ProbeSkyParams offset mismatch");
	static_assert(offsetof(PostLightingUniforms, PrevViewProj) == 416, "PrevViewProj offset mismatch");
	static_assert(offsetof(PostLightingUniforms, UnjitteredViewProj) == 480, "UnjitteredViewProj offset mismatch");
	static_assert(offsetof(PostLightingUniforms, TemporalParams) == 544, "TemporalParams offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ExposureTemporalCtrl) == 560, "ExposureTemporalCtrl offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ProbePosAndFlags) == 576, "ProbePosAndFlags offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ProbeBoxExtents) == 592, "ProbeBoxExtents offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ProbeBoxAxisX) == 608, "ProbeBoxAxisX offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ProbeBoxAxisY) == 624, "ProbeBoxAxisY offset mismatch");
	static_assert(offsetof(PostLightingUniforms, ProbeBoxAxisZ) == 640, "ProbeBoxAxisZ offset mismatch");

	// Raymarched Volumetric Fog & Sun/Spot God Rays std140 UBO (944 bytes)
	struct WLD_API VolumetricFogUniforms
	{
		glm::mat4 InvProjection { 1.0f };                                          // offset 0   (64B)
		glm::mat4 InvView { 1.0f };                                                // offset 64  (64B)
		glm::mat4 ShadowVPs[4] { glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) };      // offset 128 (256B)
		glm::mat4 LocalShadowVPs[4] { glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) }; // offset 384 (256B)
		glm::vec4 LocalShadowParams[4] { glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f) }; // offset 640 (64B)
		glm::vec4 SunDirIntensity { 0.0f, 1.0f, 0.0f, 0.0f };                      // offset 704 (16B)
		glm::vec4 SunColorShaft { 1.0f, 0.95f, 0.85f, 1.4f };                      // offset 720 (16B)
		glm::vec4 FogScatterDensity { 0.90f, 0.93f, 0.98f, 0.0f };                 // offset 736 (16B)
		glm::vec4 FogAmbientFalloff { 0.07f, 0.09f, 0.14f, 0.14f };                // offset 752 (16B)
		glm::vec4 FogRangeParams { 0.0f, 0.70f, 1.2f, 110.0f };                    // offset 768 (16B)
		glm::vec4 FogQualityParams { 1.0f, 1.15f, 32.0f, 15.0f };                  // offset 784 (16B)
		glm::vec4 CameraPosFrame { 0.0f, 0.0f, 0.0f, 1.0f };                       // offset 800 (16B)
		glm::vec4 ScreenParams { 640.0f, 360.0f, 1.0f / 640.0f, 1.0f / 360.0f };   // offset 816 (16B)
		glm::vec4 SpotPosRange[2] { glm::vec4(0.0f), glm::vec4(0.0f) };            // offset 832 (32B)
		glm::vec4 SpotDirOuter[2] { glm::vec4(0.0f, -1.0f, 0.0f, 0.7f), glm::vec4(0.0f, -1.0f, 0.0f, 0.7f) }; // offset 864 (32B)
		glm::vec4 SpotColorInner[2] { glm::vec4(0.0f, 0.0f, 0.0f, -1.0f), glm::vec4(0.0f, 0.0f, 0.0f, -1.0f) }; // offset 896 (32B)
		glm::vec4 TemporalParams { 0.0f, 1.0f, 0.0f, 0.0f };                       // offset 928 (16B): x=frameIndex, y=temporalEnabled
	};
		static_assert(sizeof(VolumetricFogUniforms) == 944, "VolumetricFogUniforms must be exactly 944 bytes for std140 parity");

	// Hillaire (2020) Physical Sky Atmosphere LUT UBO (64 bytes)
	struct WLD_API SkyAtmosphereUniforms
	{
		glm::vec4 SunDirIntensity { 0.0f, 0.707f, 0.707f, 20.0f }; // xyz=worldDirToSun, w=sunIlluminance
		glm::vec4 SunColor { 1.0f, 0.96f, 0.90f, 0.10f };          // rgb=sunColor, w=cameraAltitudeKm
		glm::vec4 GroundAlbedoMie { 0.25f, 0.22f, 0.18f, 0.80f };  // rgb=groundAlbedo, w=mieAnisotropyG
		glm::vec4 AtmosphereScale { 1.0f, 1.0f, 1.0f, 0.0f };      // x=rayleigh, y=mie, z=ozone
	};
	static_assert(sizeof(SkyAtmosphereUniforms) == 64, "SkyAtmosphereUniforms must be exactly 64 bytes");

	// True 160x90x64 3D Froxel Volumetric Fog Compute UBO (1856 bytes)
	struct WLD_API FroxelVolumetricUniforms
	{
		glm::mat4 InvProjection { 1.0f };                                          // offset 0    (64B)
		glm::mat4 InvView { 1.0f };                                                // offset 64   (64B)
		glm::mat4 PrevViewProj { 1.0f };                                           // offset 128  (64B)
		glm::mat4 ShadowVPs[4] { glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) }; // offset 192 (256B)
		glm::mat4 LocalShadowVPs[16] {
			glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f),
			glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f),
			glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f),
			glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)
		};                                                                         // offset 448  (1024B)
		glm::vec4 LocalShadowParams[16] {
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
			glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f)
		};                                                                         // offset 1472 (256B)
		glm::vec4 SunDirIntensity { 0.0f, 1.0f, 0.0f, 0.0f };                      // offset 1728 (16B)
		glm::vec4 SunColorShaft { 1.0f, 0.95f, 0.85f, 1.4f };                      // offset 1744 (16B)
		glm::vec4 FogScatterDensity { 0.90f, 0.93f, 0.98f, 0.0f };                 // offset 1760 (16B)
		glm::vec4 FogAmbientFalloff { 0.07f, 0.09f, 0.14f, 0.14f };                // offset 1776 (16B)
		glm::vec4 FogRangeParams { 0.0f, 0.70f, 1.2f, 110.0f };                    // offset 1792 (16B)
		glm::vec4 FogQualityParams { 1.0f, 1.15f, 0.0f, 15.0f };                   // offset 1808 (16B)
		glm::vec4 CameraPosFrame { 0.0f, 0.0f, 0.0f, 1.0f };                       // offset 1824 (16B)
		glm::vec4 TemporalParams { 0.0f, 0.0f, 1.2f, 110.0f };                     // offset 1840 (16B)
	};
	static_assert(sizeof(FroxelVolumetricUniforms) == 1856, "FroxelVolumetricUniforms must be exactly 1856 bytes");

	struct WLD_API FroxelResolveUniforms
	{
		glm::mat4 InvProjection { 1.0f };
		glm::vec4 RangeFlags { 1.2f, 110.0f, 1.0f, 0.0f };
		glm::vec4 AerialColor { 0.45f, 0.62f, 0.88f, 0.25f };
	};
	static_assert(sizeof(FroxelResolveUniforms) == 96, "FroxelResolveUniforms must be exactly 96 bytes");

		struct WLD_API ResolvedReflectionProbe
	{
		glm::vec3 Center { 0.0f, 2.0f, 0.0f };
		glm::vec3 HalfExtents { 12.0f, 6.0f, 12.0f };
		glm::mat3 Rotation { 1.0f };
		glm::vec3 Tint { 1.0f, 1.0f, 1.0f };
		glm::vec3 SkyTint { 0.85f, 0.92f, 1.0f };
		float Intensity = 1.0f;
		float BoxProjectionWeight = 0.0f;
		float BlendWeight = 0.0f;
		float NearClip = 0.1f;
		float FarClip = 120.0f;
		uint16_t Resolution = 128;
		uint16_t OverlappingProbeCount = 0;
		bool RealtimeUpdate = false;
		bool HasExplicitProbe = false;
	};

	// Reference CPU math parity utilities (shared with shader math and objective unit tests).
	class WLD_API LightingPostProcessMath
	{
	public:
		static glm::vec2 OctEncodeNormal(const glm::vec3& normal);
		static glm::vec3 OctDecodeNormal(const glm::vec2& oct);
		static glm::vec3 EvaluateAgXTonemap(const glm::vec3& linearHdr);
		static glm::vec3 EvaluateAcesTonemap(const glm::vec3& linearHdr);
		static glm::vec3 EvaluatePbrNeutralTonemap(const glm::vec3& linearHdr);
		static glm::vec3 LinearToSrgbExact(const glm::vec3& linear);
		static glm::vec3 MultiBounceGtao(float visibility, const glm::vec3& albedo);
		static glm::vec3 ApplyBloomSoftKnee(const glm::vec3& color, float threshold, float knee);
		static float KarisLuminanceWeight(const glm::vec3& color);
		static glm::vec2 IntegrateBrdfLutSample(float nDotV, float roughness, uint32_t sampleCount = 128);
		static float EvaluateHenyeyGreenstein(float cosTheta, float g);
		static glm::vec3 EvaluatePhysicalSkyAtmosphere(const glm::vec3& rayDir, const glm::vec3& sunDir,
			const glm::vec3& sunColor, float sunIntensity, float altitudeKm = 0.1f, glm::vec3* outTransmittance = nullptr);
		static float FroxelSliceToDepth(float sliceFrac, float startDist, float maxDist);
		static float DepthToFroxelSlice(float dist, float startDist, float maxDist);
		static float EvaluateLtcRectSolidAngle(const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3);
		static float ComputeBentNormalSpecAO(const glm::vec3& reflDir, const glm::vec3& bentNormal, float aoVis, float roughness);
		static float HaltonSequence(uint32_t index, uint32_t base);
		static glm::vec2 ComputeHaltonJitter(uint32_t frameIndex, uint32_t width, uint32_t height);
		static float ComputeAutoExposureMultiplier(float adaptedLogLuma, float keyValue = 0.18f, float minEv = -4.0f, float maxEv = 4.0f);
		static float StepEyeAdaptation(float prevLogLuma, float targetLogLuma, float speed, float dt);
		static bool ResolveActiveVolumetricFog(const Scene* scene, VolumetricFogComponent& outFog);
		static LightingSettingsComponent ResolveActiveSettings(const Scene* scene);
		static bool ResolveDominantReflectionProbe(const Scene* scene, const glm::vec3& cameraPos,
			glm::vec4& outTintIntensity, glm::vec4& outSkyParams);
		static bool ResolveDominantReflectionProbeEx(const Scene* scene, const glm::vec3& cameraPos,
			ResolvedReflectionProbe& outProbe);
		static glm::vec3 EvaluateParallaxBoxProjection(const glm::vec3& worldPos, const glm::vec3& reflDir,
			const glm::vec3& probeCenter, const glm::vec3& halfExtents, const glm::mat3& rotation, float boxWeight);
		static glm::vec3 EvaluateMultiScatterBrdf(const glm::vec3& f0, const glm::vec2& brdfLut);
		static glm::vec3 EvaluateAnisotropicGGXDirect(const glm::vec3& N, const glm::vec3& T, const glm::vec3& B,
			const glm::vec3& V, const glm::vec3& L, const glm::vec3& albedo, float metallic, float roughness,
			float anisotropy, const glm::vec3& radiance);
		static glm::vec3 EvaluateClothSheenDirect(const glm::vec3& N, const glm::vec3& V, const glm::vec3& L,
			const glm::vec3& albedo, float roughness, float sheen, const glm::vec3& sheenColor, const glm::vec3& radiance);
		static glm::vec3 EvaluateSubsurfaceTransmissionDirect(const glm::vec3& N, const glm::vec3& V, const glm::vec3& L,
			const glm::vec3& albedo, const glm::vec3& subsurfaceColor, float roughness, float subsurface, const glm::vec3& radiance);
		static glm::vec3 EvaluateClearcoatEnergyConservingDirect(const glm::vec3& N, const glm::vec3& V, const glm::vec3& L,
			const glm::vec3& albedo, float metallic, float roughness, float clearCoat, float clearCoatRoughness,
			const glm::vec3& radiance, float* outTotalReflectance = nullptr);
		static glm::vec3 ComputeNormalOffsetShadowPosition(const glm::vec3& worldPos, const glm::vec3& worldNormal,
			const glm::vec3& toLightDir, uint32_t cascadeIndex, float baseOffsetScale = 0.018f);
		static glm::vec2 ComputeDynamicMotionVectorUV(
			const glm::vec3& currWorldPos,
			const glm::vec3& prevWorldPos,
			const glm::mat4& currUnjitteredVP,
			const glm::mat4& prevUnjitteredVP);

		static glm::vec2 ComputeDilatedTaaReprojectionUV(const glm::vec2& centerUV, const glm::vec2& closestUV,
			float closestDepth, const glm::mat4& unjitteredInvProj, const glm::mat4& invView,
			const glm::mat4& prevUnjitteredViewProj, bool glDepthConvention = true);
		static glm::vec3 EvaluateFroxelDDGIInScattering(const glm::vec3& worldPos, const glm::vec3& baseAmbientFog,
			const GIBakeResult& bakedGI, float* outSkyVisibility = nullptr);
		static void GetReflectionProbeFaceBasis(uint32_t faceIndex, glm::vec3& outForward, glm::vec3& outUp, glm::vec3& outRight);
		static void RequestReflectionProbeRecapture();
		static bool ConsumeReflectionProbeRecaptureRequest();
		static void ReportReflectionProbeCaptured(uint32_t faceRes);
		static void GetReflectionProbeStatus(uint32_t& outGeneration, uint32_t& outFaceRes, bool& outReady);
		static glm::vec3 EvaluateSssssBilateralWeight(float tapOffsetWorld, float depthDeltaMeters, float scatterRadius);
		static float ComputeSssssUvStep(float projFocalScale, float linearDepthMeters, float scatterRadius,
			float maxUvStep = 0.06f, bool isOrthographic = false);
		static float EvaluateSssssHighlightWeight(float centerLuma, float sampleLuma);
	};

	struct LightingPostProcessInputs
	{
		Rhi::Handle<Rhi::Texture> HdrColor;
		Rhi::Handle<Rhi::Texture> GBuffer;
		Rhi::Handle<Rhi::Texture> Albedo;
		Rhi::Handle<Rhi::Texture> Depth;
		Rhi::Handle<Rhi::Texture> VelocityTexture;
		Rhi::Handle<Rhi::Texture> OutputLdrColor;
		Rhi::Handle<Rhi::Texture> CsmShadowMap;
		Rhi::Handle<Rhi::Texture> LocalShadowAtlas;
		bool VolumetricEnabled = false;
		VolumetricFogUniforms VolumetricUniforms;
		uint32_t Width = 0;
		uint32_t Height = 0;
		uint32_t FrameSlot = 0;
		bool DepthSampleable = true;
		bool ResetTemporalHistory = false;
		Rhi::Handle<Rhi::Buffer> DynamicLightsBuffer;
		Rhi::Handle<Rhi::Buffer> GIProbeVolumesBuffer;
		Rhi::Handle<Rhi::Buffer> GIProbeGridBuffer;
		FroxelVolumetricUniforms FroxelUniforms;
		glm::vec4 AerialPerspectiveColor { 0.45f, 0.62f, 0.88f, 0.22f };
	};

	class WLD_API LightingPostProcessGraph
	{
	public:
		static constexpr uint32_t kBloomMipCount = 5;
		static constexpr uint32_t kHiZMipCount = 5;
		static constexpr uint32_t kFramesInFlight = 3;
		static constexpr uint32_t kBrdfLutSize = 128;

		void Init(const Rhi::Handle<Rhi::Device>& device);
		void Shutdown();
		void Resize(uint32_t width, uint32_t height, const Rhi::Handle<Rhi::Texture>& outputLdrColor);
		void ResetTemporalHistory();

		// Executes full AAA Post-Lighting Graph:
		//  1. 5-Level Hi-Z Min/Max Depth Pyramid
		//  2. Temporally-Jittered GTAO + Contact Shadows -> Cross-Bilateral Denoise
		//  3. Hi-Z Accelerated SSGI -> Full-Res Cross-Bilateral Upsample -> Temporal Accumulation
		//  4. Hi-Z Accelerated SSR -> Roughness-Aware Cone Filter -> Temporal Accumulation
		//  5. Temporally-Jittered Volumetric Fog & God Rays -> Temporal Accumulation
		//  6. Unified Linear-HDR Lighting Resolve
		//  7. Filmic Linear-HDR TAA (Catmull-Rom + Karis YCoCg Variance Clip + CAS)
		//  8. Multi-Pass GPU Auto-Exposure & Asymmetric Eye Adaptation
		//  9. 5-Mip Dual-Kawase Karis HDR Bloom (on TAA-stabilized HDR)
		// 10. Final Filmic Tonemapping, Color Grading & 12 Viewport Debug Views
		// 11. Previous-Frame Depth + LinearZ History Snapshot
		bool Execute(
			const Rhi::Handle<Rhi::CommandBuffer>& cmd,
			const LightingPostProcessInputs& inputs,
			const PostLightingUniforms& uniforms);
		bool ResolveMsaaDepth(
			const Rhi::Handle<Rhi::CommandBuffer>& cmd,
			const Rhi::Handle<Rhi::Texture>& depthMsaa,
			const Rhi::Handle<Rhi::Texture>& depthResolved,
			uint32_t width,
			uint32_t height,
			uint32_t frameSlot);

		bool IsReady() const { return m_Initialized && m_CompositePipeline != nullptr; }
		Rhi::Handle<Rhi::Texture> GetBrdfLutTexture() const { return m_BrdfLutTexture; }
		bool PrefilterEnvironmentFaces(const Rhi::Handle<Rhi::CommandBuffer>& cmd, uint32_t frameSlot,
			const std::array<Rhi::Handle<Rhi::Texture>, 6>& faceTextures, uint32_t faceResolution);
		bool HasPrefilteredEnv() const { return m_EnvPrefilterReady && m_EnvPrefilterAtlas != nullptr; }
		Rhi::Handle<Rhi::Texture> GetPrefilteredEnvAtlas() const { return m_EnvPrefilterAtlas; }
		void InvalidatePrefilteredEnv() { m_EnvPrefilterReady = false; }
		bool UpdatePhysicalSkyAtmosphere(const Rhi::Handle<Rhi::CommandBuffer>& cmd, uint32_t frameSlot,
			const glm::vec3& sunDirToSun, const glm::vec3& sunColor, float sunIntensity, float cameraAltitudeKm = 0.1f);
		Rhi::Handle<Rhi::Texture> GetSkyViewLutTexture() const { return m_SkyViewLutReady && m_SkyViewLut ? m_SkyViewLut : m_BlackDummyTexture; }
		bool HasSkyViewLut() const { return m_SkyViewLutReady && m_SkyViewLut != nullptr; }
		Rhi::Handle<Rhi::Texture> GetHiZTexture(uint32_t mip) const { return (m_HiZHistoryValid && mip < kHiZMipCount) ? m_HiZTextures[mip] : nullptr; }
		Rhi::Extent2D GetHiZExtent(uint32_t mip) const { return (m_HiZHistoryValid && mip < kHiZMipCount) ? m_HiZExtents[mip] : Rhi::Extent2D{}; }
		static glm::vec3 EvaluateSssssBilateralWeight(float tapOffsetWorld, float depthDeltaMeters, float scatterRadius);
		void WarmupPipelines() { EnsurePipelines(); }

	private:
		void EnsurePipelines();
		void EnsureBrdfLut();
		void DestroyTargets();
		void CreateTargets(uint32_t width, uint32_t height, const Rhi::Handle<Rhi::Texture>& outputLdrColor);

		Rhi::Handle<Rhi::Device> m_Device;
		bool m_Initialized = false;
		uint32_t m_Width = 0;
		uint32_t m_Height = 0;

		Rhi::Handle<Rhi::Sampler> m_LinearClampSampler;
		Rhi::Handle<Rhi::Sampler> m_NearestClampSampler;
		Rhi::Handle<Rhi::Texture> m_BlackDummyTexture;
		Rhi::Handle<Rhi::Texture> m_BrdfLutTexture;
		Rhi::Handle<Rhi::Texture> m_NeutralVolumetricDummy;
		Rhi::Handle<Rhi::Texture> m_NeutralExposureDummy;
		Rhi::Handle<Rhi::Texture> m_NoVelocityDummyTexture;
		Rhi::Handle<Rhi::Buffer> m_QuadVertexBuffer;
		Rhi::Handle<Rhi::Buffer> m_QuadIndexBuffer;

		Rhi::Handle<Rhi::DescriptorSetLayout> m_PassLayout;
		Rhi::Handle<Rhi::DescriptorSetLayout> m_VolumetricPassLayout;
		Rhi::Handle<Rhi::DescriptorSetLayout> m_EnvPrefilterLayout;
		Rhi::Handle<Rhi::RenderPass> m_AoRenderPass;
		Rhi::Handle<Rhi::RenderPass> m_HiZRenderPass;
		Rhi::Handle<Rhi::RenderPass> m_HdrSinglePass;
		Rhi::Handle<Rhi::RenderPass> m_BloomUpsampleRenderPass;
		Rhi::Handle<Rhi::RenderPass> m_CompositeRenderPass;
		Rhi::Handle<Rhi::RenderPass> m_DepthResolvePass;
		Rhi::Handle<Rhi::DescriptorSetLayout> m_DepthResolveLayout;
		Rhi::Handle<Rhi::Pipeline> m_DepthResolvePipeline;
		Rhi::Handle<Rhi::Framebuffer> m_DepthResolveFramebuffer;
		Rhi::Handle<Rhi::Texture> m_DepthResolveTarget;
		Rhi::Extent2D m_DepthResolveExtent {};
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_DepthResolveSets;

		Rhi::Handle<Rhi::Pipeline> m_HiZInitPipeline;
		Rhi::Handle<Rhi::Pipeline> m_HiZDownsamplePipeline;
		Rhi::Handle<Rhi::Pipeline> m_GtaoPipeline;
		Rhi::Handle<Rhi::Pipeline> m_AoDenoisePipeline;
		Rhi::Handle<Rhi::Pipeline> m_SsgiPipeline;
		Rhi::Handle<Rhi::Pipeline> m_SsgiDenoisePipeline;
		Rhi::Handle<Rhi::Pipeline> m_SsrPipeline;
		Rhi::Handle<Rhi::Pipeline> m_SsrDenoisePipeline;
		Rhi::Handle<Rhi::Pipeline> m_TemporalIndirectPipeline;
		Rhi::Handle<Rhi::Pipeline> m_SssssHorizPipeline;
		Rhi::Handle<Rhi::Pipeline> m_SssssVertPipeline;
		Rhi::Handle<Rhi::Pipeline> m_ResolveHdrPipeline;
		Rhi::Handle<Rhi::Pipeline> m_TaaResolvePipeline;
		Rhi::Handle<Rhi::Pipeline> m_CopyDepthPipeline;
		Rhi::Handle<Rhi::Pipeline> m_LumaDownsamplePipeline;
		Rhi::Handle<Rhi::Pipeline> m_LumaReducePipeline;
		Rhi::Handle<Rhi::Pipeline> m_LumaAdaptPipeline;
		Rhi::Handle<Rhi::Pipeline> m_BloomPrefilterPipeline;
		Rhi::Handle<Rhi::Pipeline> m_BloomDownsamplePipeline;
		Rhi::Handle<Rhi::Pipeline> m_BloomUpsamplePipeline;
		Rhi::Handle<Rhi::Pipeline> m_VolumetricPipeline;
		Rhi::Handle<Rhi::Pipeline> m_CompositePipeline;
		Rhi::Handle<Rhi::Pipeline> m_EnvPrefilterPipeline;

		// 5-Level Hi-Z Min/Max Depth Pyramid (R32G32_SFLOAT)
		std::array<Rhi::Handle<Rhi::Texture>, kHiZMipCount> m_HiZTextures;
		std::array<Rhi::Handle<Rhi::Framebuffer>, kHiZMipCount> m_HiZFramebuffers;
		std::array<Rhi::Extent2D, kHiZMipCount> m_HiZExtents {};

		// Previous-Frame Depth Snapshot (R32G32_SFLOAT: rawDepth, linearViewZ)
		Rhi::Handle<Rhi::Texture> m_PrevDepthTexture;
		Rhi::Handle<Rhi::Framebuffer> m_PrevDepthFramebuffer;

		// AO Targets (R16G16_SFLOAT)
		Rhi::Handle<Rhi::Texture> m_AoRawTexture;
		Rhi::Handle<Rhi::Framebuffer> m_AoRawFramebuffer;
		Rhi::Handle<Rhi::Texture> m_AoFilteredTexture;
		Rhi::Handle<Rhi::Framebuffer> m_AoFilteredFramebuffer;

		// SSGI Targets (half-res raw -> full-res bilateral upsample -> temporal history ping-pong)
		Rhi::Handle<Rhi::Texture> m_SsgiRawTexture;
		Rhi::Handle<Rhi::Framebuffer> m_SsgiRawFramebuffer;
		Rhi::Extent2D m_SsgiHalfExtent {};
		Rhi::Handle<Rhi::Texture> m_SsgiFilteredTexture;
		Rhi::Handle<Rhi::Framebuffer> m_SsgiFilteredFramebuffer;
		std::array<Rhi::Handle<Rhi::Texture>, 2> m_SsgiHistory;
		std::array<Rhi::Handle<Rhi::Framebuffer>, 2> m_SsgiHistoryFbs;

		// SSR Targets (full-res raw -> cone filter -> temporal history ping-pong)
		Rhi::Handle<Rhi::Texture> m_SsrRawTexture;
		Rhi::Handle<Rhi::Framebuffer> m_SsrRawFramebuffer;
		Rhi::Handle<Rhi::Texture> m_SsrFilteredTexture;
		Rhi::Handle<Rhi::Framebuffer> m_SsrFilteredFramebuffer;
		std::array<Rhi::Handle<Rhi::Texture>, 2> m_SsrHistory;
		std::array<Rhi::Handle<Rhi::Framebuffer>, 2> m_SsrHistoryFbs;

		// Volumetric Fog & God Rays Half-Res Target + Temporal History Ping-Pong
		Rhi::Handle<Rhi::Texture> m_VolumetricTexture;
		Rhi::Handle<Rhi::Framebuffer> m_VolumetricFramebuffer;
		std::array<Rhi::Handle<Rhi::Texture>, 2> m_VolumetricHistory;
		std::array<Rhi::Handle<Rhi::Framebuffer>, 2> m_VolumetricHistoryFbs;
		std::array<Rhi::Handle<Rhi::Buffer>, kFramesInFlight> m_VolumetricUniformBuffers;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_VolumetricDescriptorSets;

		// Bilateral Separable SSSSS Full-Res Targets (RGBA16F)
		Rhi::Handle<Rhi::Texture> m_SssssTempTex;
		Rhi::Handle<Rhi::Framebuffer> m_SssssTempFramebuffer;
		Rhi::Handle<Rhi::Texture> m_SssssOutTex;
		Rhi::Handle<Rhi::Framebuffer> m_SssssOutFramebuffer;

		// Unified Pre-TAA Resolved HDR + TAA Ping-Pong History (full-res RGBA16F)
		Rhi::Handle<Rhi::Texture> m_ResolvedHdrTexture;
		Rhi::Handle<Rhi::Framebuffer> m_ResolvedHdrFramebuffer;
		std::array<Rhi::Handle<Rhi::Texture>, 2> m_TaaHistory;
		std::array<Rhi::Handle<Rhi::Framebuffer>, 2> m_TaaHistoryFbs;

		// GPU Auto-Exposure Reduction Pyramid (64x36 -> 8x4 -> 1x1 ping-pong, R16G16_SFLOAT)
		Rhi::Handle<Rhi::Texture> m_Luma64Texture;
		Rhi::Handle<Rhi::Framebuffer> m_Luma64Framebuffer;
		Rhi::Handle<Rhi::Texture> m_Luma8Texture;
		Rhi::Handle<Rhi::Framebuffer> m_Luma8Framebuffer;
		std::array<Rhi::Handle<Rhi::Texture>, 2> m_ExposureHistory;
		std::array<Rhi::Handle<Rhi::Framebuffer>, 2> m_ExposureHistoryFbs;

		// 5-Mip Dual-Kawase Bloom Chain
		std::array<Rhi::Handle<Rhi::Texture>, kBloomMipCount> m_BloomTextures;
		std::array<Rhi::Handle<Rhi::Framebuffer>, kBloomMipCount> m_BloomDownFramebuffers;
		std::array<Rhi::Handle<Rhi::Framebuffer>, kBloomMipCount> m_BloomUpFramebuffers;
		std::array<Rhi::Extent2D, kBloomMipCount> m_BloomExtents {};

		// GPU GGX PMREM Octahedral Reflection Probe Atlas (384x256 RGBA16F)
		Rhi::Handle<Rhi::Texture> m_EnvPrefilterAtlas;
		Rhi::Handle<Rhi::Framebuffer> m_EnvPrefilterFramebuffer;
		Rhi::Handle<Rhi::Buffer> m_EnvPrefilterUbo;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_EnvPrefilterSets;
		bool m_EnvPrefilterReady = false;

		// Hillaire (2020) Physical Sky Atmosphere LUTs (Transmittance 256x64, MultiScattering 32x32, SkyView 192x108)
		Rhi::Handle<Rhi::DescriptorSetLayout> m_SkyAtmoLayout;
		Rhi::Handle<Rhi::Pipeline> m_TransmittanceLutPipeline;
		Rhi::Handle<Rhi::Pipeline> m_MultiScatterLutPipeline;
		Rhi::Handle<Rhi::Pipeline> m_SkyViewLutPipeline;
		Rhi::Handle<Rhi::Texture> m_TransmittanceLut;
		Rhi::Handle<Rhi::Framebuffer> m_TransmittanceFb;
		Rhi::Handle<Rhi::Texture> m_MultiScatterLut;
		Rhi::Handle<Rhi::Framebuffer> m_MultiScatterFb;
		Rhi::Handle<Rhi::Texture> m_SkyViewLut;
		Rhi::Handle<Rhi::Framebuffer> m_SkyViewFb;
		Rhi::Handle<Rhi::Buffer> m_SkyAtmoUbo;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_SkyAtmoTransSets;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_SkyAtmoMsSets;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_SkyAtmoViewSets;
		bool m_StaticSkyLutsReady = false;
		bool m_SkyViewLutReady = false;

		// True 160x90x64 3D Froxel Volumetric Fog (GPU Compute + Full-Res Trilinear Resolve)
		static constexpr uint32_t kFroxelX = 160;
		static constexpr uint32_t kFroxelY = 90;
		static constexpr uint32_t kFroxelZ = 64;
		Rhi::Handle<Rhi::DescriptorSetLayout> m_FroxelComputeLayout;
		Rhi::Handle<Rhi::DescriptorSetLayout> m_FroxelResolveLayout;
		Rhi::Handle<Rhi::Pipeline> m_FroxelInjectPipeline;
		Rhi::Handle<Rhi::Pipeline> m_FroxelIntegratePipeline;
		Rhi::Handle<Rhi::Pipeline> m_FroxelResolvePipeline;
		std::array<Rhi::Handle<Rhi::Texture>, 2> m_FroxelScatterVolumes;
		Rhi::Handle<Rhi::Texture> m_FroxelIntegratedVolume;
		Rhi::Handle<Rhi::Texture> m_BlackDummy3D;
		Rhi::Handle<Rhi::Buffer> m_DefaultGIProbeVolumesBuffer;
		Rhi::Handle<Rhi::Buffer> m_DefaultGIProbeGridBuffer;
		Rhi::Handle<Rhi::Texture> m_VolumetricFullResTexture;
		Rhi::Handle<Rhi::Framebuffer> m_VolumetricFullResFb;
		std::array<Rhi::Handle<Rhi::Buffer>, kFramesInFlight> m_FroxelUniformBuffers;
		std::array<Rhi::Handle<Rhi::Buffer>, kFramesInFlight> m_FroxelResolveUbos;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_FroxelInjectSets;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_FroxelIntegrateSets;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_FroxelResolveSets;
		bool m_FroxelHistoryValid = false;
		float m_PrevFroxelStartDist = 1.2f;
		float m_PrevFroxelMaxDist = 110.0f;

		// Final LDR Composite Target
		Rhi::Handle<Rhi::Framebuffer> m_CompositeFramebuffer;
		Rhi::Handle<Rhi::Texture> m_BoundOutputLdr;

		// Temporal history state (strictly guarded against UNDEFINED Vulkan image reads)
		uint32_t m_HistoryParity = 0;
		bool m_HiZHistoryValid = false;
		bool m_DepthHistoryValid = false;
		bool m_SsgiHistoryValid = false;
		bool m_SsrHistoryValid = false;
		bool m_VolHistoryValid = false;
		bool m_TaaHistoryValid = false;
		bool m_ExposureHistoryValid = false;

		// Per-frame UBO slots (enough for Hi-Z 5 + AO 2 + SSGI 3 + SSR 3 + Vol 2 + Resolve + TAA + AutoExp 3 + Bloom 9 + Comp + CopyDepth = 31 -> 44)
		static constexpr uint32_t kMaxPassUbosPerFrame = 44;
		std::array<std::array<Rhi::Handle<Rhi::Buffer>, kMaxPassUbosPerFrame>, kFramesInFlight> m_UniformBuffers;
		std::array<std::array<Rhi::Handle<Rhi::DescriptorSet>, kMaxPassUbosPerFrame>, kFramesInFlight> m_DescriptorSets;
	};
}


