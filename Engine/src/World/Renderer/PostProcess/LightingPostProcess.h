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

	// Unified std140 UBO shared across all fullscreen post-lighting passes
	// (GTAO + Contact Shadows, SSGI, SSR, Denoisers, Dual-Kawase Bloom, Final Composite).
	// Total size: 416 bytes (exact multiple of 16 bytes).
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
		glm::uvec4 ModeFlags { 0u, 2u, 0x3Fu, 0u };                                // offset 368 (16B): x=tonemapMode, y=qualityPreset, z=flags, w=debugView
		glm::vec4 ProbeTintIntensity { 1.0f, 1.0f, 1.0f, 1.0f };                   // offset 384 (16B): rgb=active ReflectionProbe tint, w=reflection intensity
		glm::vec4 ProbeSkyParams { 0.85f, 0.92f, 1.0f, 0.0f };                     // offset 400 (16B): rgb=probe sky tint, w=boxProjectionWeight (>0 if probe active)
	};

	static_assert(sizeof(PostLightingUniforms) == 416, "PostLightingUniforms must be exactly 416 bytes for std140 parity");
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

	// Raymarched Volumetric Fog & Sun/Spot God Rays std140 UBO (928 bytes)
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
		glm::vec4 FogQualityParams { 1.0f, 1.15f, 32.0f, 0.0f };                   // offset 784 (16B)
		glm::vec4 CameraPosFrame { 0.0f, 0.0f, 0.0f, 1.0f };                       // offset 800 (16B)
		glm::vec4 ScreenParams { 640.0f, 360.0f, 1.0f / 640.0f, 1.0f / 360.0f };   // offset 816 (16B)
		glm::vec4 SpotPosRange[2] { glm::vec4(0.0f), glm::vec4(0.0f) };            // offset 832 (32B)
		glm::vec4 SpotDirOuter[2] { glm::vec4(0.0f, -1.0f, 0.0f, 0.7f), glm::vec4(0.0f, -1.0f, 0.0f, 0.7f) }; // offset 864 (32B)
		glm::vec4 SpotColorInner[2] { glm::vec4(0.0f, 0.0f, 0.0f, -1.0f), glm::vec4(0.0f, 0.0f, 0.0f, -1.0f) }; // offset 896 (32B)
	};
	static_assert(sizeof(VolumetricFogUniforms) == 928, "VolumetricFogUniforms must be exactly 928 bytes for std140 parity");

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
		static bool ResolveActiveVolumetricFog(const Scene* scene, VolumetricFogComponent& outFog);
		static LightingSettingsComponent ResolveActiveSettings(const Scene* scene);
		static bool ResolveDominantReflectionProbe(const Scene* scene, const glm::vec3& cameraPos,
			glm::vec4& outTintIntensity, glm::vec4& outSkyParams);
	};

	struct LightingPostProcessInputs
	{
		Rhi::Handle<Rhi::Texture> HdrColor;
		Rhi::Handle<Rhi::Texture> GBuffer;
		Rhi::Handle<Rhi::Texture> Albedo;
		Rhi::Handle<Rhi::Texture> Depth;
		Rhi::Handle<Rhi::Texture> OutputLdrColor;
		Rhi::Handle<Rhi::Texture> CsmShadowMap;
		Rhi::Handle<Rhi::Texture> LocalShadowAtlas;
		bool VolumetricEnabled = false;
		VolumetricFogUniforms VolumetricUniforms;
		uint32_t Width = 0;
		uint32_t Height = 0;
		uint32_t FrameSlot = 0;
		bool DepthSampleable = true;
	};

	class WLD_API LightingPostProcessGraph
	{
	public:
		static constexpr uint32_t kBloomMipCount = 5;
		static constexpr uint32_t kFramesInFlight = 2;
		static constexpr uint32_t kBrdfLutSize = 128;

		void Init(const Rhi::Handle<Rhi::Device>& device);
		void Shutdown();
		void Resize(uint32_t width, uint32_t height, const Rhi::Handle<Rhi::Texture>& outputLdrColor);

		// Executes:
		//  1. GTAO + Contact Shadows -> Cross-Bilateral Denoise
		//  2. Half-Res Real-Time SSGI -> Cross-Bilateral Upsample Denoise
		//  3. Full-Res Real-Time SSR -> Roughness-Aware Cone Filter
		//  4. 5-Mip Dual-Kawase / 13-Tap Karis HDR Bloom
		//  5. Final Energy-Conserving Composite (Split-Sum BRDF + AgX/ACES/Neutral + Color Grading + Debug Views)
		bool Execute(
			const Rhi::Handle<Rhi::CommandBuffer>& cmd,
			const LightingPostProcessInputs& inputs,
			const PostLightingUniforms& uniforms);

		bool IsReady() const { return m_Initialized && m_CompositePipeline != nullptr; }
		Rhi::Handle<Rhi::Texture> GetBrdfLutTexture() const { return m_BrdfLutTexture; }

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
		Rhi::Handle<Rhi::Buffer> m_QuadVertexBuffer;
		Rhi::Handle<Rhi::Buffer> m_QuadIndexBuffer;

		Rhi::Handle<Rhi::DescriptorSetLayout> m_PassLayout;
		Rhi::Handle<Rhi::DescriptorSetLayout> m_VolumetricPassLayout;
		Rhi::Handle<Rhi::RenderPass> m_AoRenderPass;
		Rhi::Handle<Rhi::RenderPass> m_HdrSinglePass;
		Rhi::Handle<Rhi::RenderPass> m_BloomUpsampleRenderPass;
		Rhi::Handle<Rhi::RenderPass> m_CompositeRenderPass;

		Rhi::Handle<Rhi::Pipeline> m_GtaoPipeline;
		Rhi::Handle<Rhi::Pipeline> m_AoDenoisePipeline;
		Rhi::Handle<Rhi::Pipeline> m_SsgiPipeline;
		Rhi::Handle<Rhi::Pipeline> m_SsgiDenoisePipeline;
		Rhi::Handle<Rhi::Pipeline> m_SsrPipeline;
		Rhi::Handle<Rhi::Pipeline> m_SsrDenoisePipeline;
		Rhi::Handle<Rhi::Pipeline> m_BloomPrefilterPipeline;
		Rhi::Handle<Rhi::Pipeline> m_BloomDownsamplePipeline;
		Rhi::Handle<Rhi::Pipeline> m_BloomUpsamplePipeline;
		Rhi::Handle<Rhi::Pipeline> m_VolumetricPipeline;
		Rhi::Handle<Rhi::Pipeline> m_CompositePipeline;

		// AO Targets
		Rhi::Handle<Rhi::Texture> m_AoRawTexture;
		Rhi::Handle<Rhi::Framebuffer> m_AoRawFramebuffer;
		Rhi::Handle<Rhi::Texture> m_AoFilteredTexture;
		Rhi::Handle<Rhi::Framebuffer> m_AoFilteredFramebuffer;

		// SSGI Targets (half-res raw -> full-res bilateral denoised)
		Rhi::Handle<Rhi::Texture> m_SsgiRawTexture;
		Rhi::Handle<Rhi::Framebuffer> m_SsgiRawFramebuffer;
		Rhi::Extent2D m_SsgiHalfExtent {};
		Rhi::Handle<Rhi::Texture> m_SsgiFilteredTexture;
		Rhi::Handle<Rhi::Framebuffer> m_SsgiFilteredFramebuffer;

		// SSR Targets (full-res raw -> full-res roughness-aware cone filtered)
		Rhi::Handle<Rhi::Texture> m_SsrRawTexture;
		Rhi::Handle<Rhi::Framebuffer> m_SsrRawFramebuffer;
		Rhi::Handle<Rhi::Texture> m_SsrFilteredTexture;
		Rhi::Handle<Rhi::Framebuffer> m_SsrFilteredFramebuffer;

		// 5-Mip Dual-Kawase Bloom Chain
		std::array<Rhi::Handle<Rhi::Texture>, kBloomMipCount> m_BloomTextures;
		std::array<Rhi::Handle<Rhi::Framebuffer>, kBloomMipCount> m_BloomDownFramebuffers;
		std::array<Rhi::Handle<Rhi::Framebuffer>, kBloomMipCount> m_BloomUpFramebuffers;
		std::array<Rhi::Extent2D, kBloomMipCount> m_BloomExtents {};

		// Volumetric Fog & God Rays Half-Res Target
		Rhi::Handle<Rhi::Texture> m_VolumetricTexture;
		Rhi::Handle<Rhi::Framebuffer> m_VolumetricFramebuffer;
		std::array<Rhi::Handle<Rhi::Buffer>, kFramesInFlight> m_VolumetricUniformBuffers;
		std::array<Rhi::Handle<Rhi::DescriptorSet>, kFramesInFlight> m_VolumetricDescriptorSets;

		// Final LDR Composite Target
		Rhi::Handle<Rhi::Framebuffer> m_CompositeFramebuffer;
		Rhi::Handle<Rhi::Texture> m_BoundOutputLdr;

		// Per-frame UBO slots (enough slots for GTAO, AoDenoise, SSGI, SsgiDenoise, SSR, SsrDenoise, 9 Bloom passes, Composite = 16 -> use 20!)
		static constexpr uint32_t kMaxPassUbosPerFrame = 20;
		std::array<std::array<Rhi::Handle<Rhi::Buffer>, kMaxPassUbosPerFrame>, kFramesInFlight> m_UniformBuffers;
		std::array<std::array<Rhi::Handle<Rhi::DescriptorSet>, kMaxPassUbosPerFrame>, kFramesInFlight> m_DescriptorSets;
	};
}
