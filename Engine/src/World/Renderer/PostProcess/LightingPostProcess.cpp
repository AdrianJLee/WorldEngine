#include "wldpch.h"
#include "World/Renderer/PostProcess/LightingPostProcess.h"

#include "World/Core/Log.h"
#include "World/Renderer/PostProcess/PostProcessPasses.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace World
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;

		glm::vec2 OctWrapCpu(const glm::vec2& v)
		{
			return (glm::vec2(1.0f) - glm::abs(glm::vec2(v.y, v.x)))
				* glm::vec2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
		}

		glm::vec3 AgXDefaultContrastApprox(const glm::vec3& x)
		{
			const glm::vec3 x2 = x * x;
			const glm::vec3 x4 = x2 * x2;
			return +15.5f * x4 * x2 - 40.14f * x4 * x + 31.96f * x4
				- 6.868f * x2 * x + 0.4298f * x2 + 0.1191f * x - 0.00232f;
		}

		float RadicalInverseVdC(uint32_t bits)
		{
			bits = (bits << 16u) | (bits >> 16u);
			bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
			bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
			bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
			bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
			return static_cast<float>(bits) * 2.3283064365386963e-10f;
		}

		glm::vec2 Hammersley2D(uint32_t i, uint32_t count)
		{
			return glm::vec2(static_cast<float>(i) / static_cast<float>(count), RadicalInverseVdC(i));
		}

		glm::vec3 ImportanceSampleGGX(const glm::vec2& xi, float roughness)
		{
			const float a = roughness * roughness;
			const float phi = 2.0f * kPi * xi.x;
			const float cosTheta = std::sqrt(std::max(0.0f, (1.0f - xi.y) / std::max(1.0f + (a * a - 1.0f) * xi.y, 1e-6f)));
			const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
			return glm::vec3(std::cos(phi) * sinTheta, std::sin(phi) * sinTheta, cosTheta);
		}

		float GeometrySchlickGGX_IBL(float nDotV, float roughness)
		{
			const float k = (roughness * roughness) * 0.5f;
			return nDotV / std::max(nDotV * (1.0f - k) + k, 1e-6f);
		}

		float GeometrySmith_IBL(float nDotV, float nDotL, float roughness)
		{
			return GeometrySchlickGGX_IBL(nDotV, roughness) * GeometrySchlickGGX_IBL(nDotL, roughness);
		}

		const std::vector<float>& GetCachedBrdfLutData(uint32_t size)
		{
			static std::vector<float> s_Lut;
			static uint32_t s_Size = 0;
			if (s_Size == size && !s_Lut.empty())
				return s_Lut;

			s_Size = size;
			s_Lut.resize(static_cast<size_t>(size) * size * 2u);
			for (uint32_t y = 0; y < size; ++y)
			{
				const float roughness = (static_cast<float>(y) + 0.5f) / static_cast<float>(size);
				for (uint32_t x = 0; x < size; ++x)
				{
					const float nDotV = (static_cast<float>(x) + 0.5f) / static_cast<float>(size);
					const glm::vec2 sample = LightingPostProcessMath::IntegrateBrdfLutSample(nDotV, roughness, 64u);
					const size_t idx = (static_cast<size_t>(y) * size + x) * 2u;
					s_Lut[idx + 0] = sample.x;
					s_Lut[idx + 1] = sample.y;
				}
			}
			return s_Lut;
		}
	}

	glm::vec2 LightingPostProcessMath::OctEncodeNormal(const glm::vec3& normal)
	{
		const float lenSq = glm::dot(normal, normal);
		glm::vec3 v = lenSq > 1e-10f ? glm::normalize(normal) : glm::vec3(0.0f, 1.0f, 0.0f);
		const float invL1 = 1.0f / std::max(std::abs(v.x) + std::abs(v.y) + std::abs(v.z), 1e-6f);
		v *= invL1;
		if (v.z < 0.0f)
		{
			const glm::vec2 wrapped = OctWrapCpu(glm::vec2(v.x, v.y));
			v.x = wrapped.x;
			v.y = wrapped.y;
		}
		return glm::vec2(v.x, v.y);
	}

	glm::vec3 LightingPostProcessMath::OctDecodeNormal(const glm::vec2& oct)
	{
		glm::vec3 n(oct.x, oct.y, 1.0f - std::abs(oct.x) - std::abs(oct.y));
		const float t = glm::clamp(-n.z, 0.0f, 1.0f);
		n.x += (n.x >= 0.0f) ? -t : t;
		n.y += (n.y >= 0.0f) ? -t : t;
		const float lenSq = glm::dot(n, n);
		return lenSq > 1e-10f ? glm::normalize(n) : glm::vec3(0.0f, 1.0f, 0.0f);
	}

	glm::vec3 LightingPostProcessMath::EvaluateAgXTonemap(const glm::vec3& linearHdr)
	{
		const glm::vec3 safe = glm::max(linearHdr, glm::vec3(0.0f));
		const glm::mat3 inset(
			glm::vec3(0.842479062253094f, 0.0423282422610123f, 0.0423756549057051f),
			glm::vec3(0.0784335999999992f, 0.878468636469772f, 0.0784336f),
			glm::vec3(0.0792237451477643f, 0.0791661274605434f, 0.879142973793104f));
		const glm::mat3 outset(
			glm::vec3(1.19687900512017f, -0.0528968517574562f, -0.0529716355144438f),
			glm::vec3(-0.0980208811401368f, 1.15190312990417f, -0.0980434501171241f),
			glm::vec3(-0.0990297440797205f, -0.0989611768448433f, 1.15107367264116f));

		constexpr float kMinEv = -12.47393f;
		constexpr float kMaxEv = 4.026069f;

		glm::vec3 val = inset * safe;
		val = glm::max(val, glm::vec3(1e-10f));
		val = glm::vec3(std::log2(val.r), std::log2(val.g), std::log2(val.b));
		val = glm::clamp((val - glm::vec3(kMinEv)) / (kMaxEv - kMinEv), glm::vec3(0.0f), glm::vec3(1.0f));
		val = AgXDefaultContrastApprox(val);
		val = outset * val;
		val = glm::clamp(val, glm::vec3(0.0f), glm::vec3(1.0f));
		const float luma = glm::dot(val, glm::vec3(0.2126f, 0.7152f, 0.0722f));
		val = glm::vec3(
			std::pow(std::max(val.r, 1e-6f), 1.16f),
			std::pow(std::max(val.g, 1e-6f), 1.16f),
			std::pow(std::max(val.b, 1e-6f), 1.16f));
		val = glm::clamp(glm::mix(glm::vec3(luma), val, 1.20f), glm::vec3(0.0f), glm::vec3(1.0f));
		return glm::vec3(std::pow(val.r, 2.2f), std::pow(val.g, 2.2f), std::pow(val.b, 2.2f));
	}

	glm::vec3 LightingPostProcessMath::EvaluateAcesTonemap(const glm::vec3& linearHdr)
	{
		const glm::vec3 x = glm::max(linearHdr, glm::vec3(0.0f));
		return glm::clamp(
			(x * (2.51f * x + glm::vec3(0.03f))) / (x * (2.43f * x + glm::vec3(0.59f)) + glm::vec3(0.14f)),
			glm::vec3(0.0f), glm::vec3(1.0f));
	}

	glm::vec3 LightingPostProcessMath::EvaluatePbrNeutralTonemap(const glm::vec3& linearHdr)
	{
		glm::vec3 color = glm::max(linearHdr, glm::vec3(0.0f));
		constexpr float startCompression = 0.8f - 0.04f;
		constexpr float desaturation = 0.15f;

		const float x = std::min(color.r, std::min(color.g, color.b));
		const float offset = x < 0.08f ? x - 6.25f * x * x : 0.04f;
		color -= glm::vec3(offset);

		const float peak = std::max(color.r, std::max(color.g, color.b));
		if (peak < startCompression)
			return glm::clamp(color, glm::vec3(0.0f), glm::vec3(1.0f));

		const float d = 1.0f - startCompression;
		const float newPeak = 1.0f - d * d / (peak + d - startCompression);
		color *= newPeak / std::max(peak, 1e-6f);

		const float g = 1.0f - 1.0f / (desaturation * (peak - newPeak) + 1.0f);
		return glm::clamp(glm::mix(color, glm::vec3(newPeak), g), glm::vec3(0.0f), glm::vec3(1.0f));
	}

	glm::vec3 LightingPostProcessMath::LinearToSrgbExact(const glm::vec3& linear)
	{
		const auto encodeChannel = [](float c) -> float
		{
			const float clamped = std::clamp(c, 0.0f, 1.0f);
			if (clamped <= 0.0031308f)
				return clamped * 12.92f;
			return 1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f;
		};
		return glm::vec3(encodeChannel(linear.r), encodeChannel(linear.g), encodeChannel(linear.b));
	}

	glm::vec3 LightingPostProcessMath::MultiBounceGtao(float visibility, const glm::vec3& albedo)
	{
		const float x = std::clamp(visibility, 0.0f, 1.0f);
		const glm::vec3 a = 2.0404f * albedo - glm::vec3(0.3324f);
		const glm::vec3 b = -4.7951f * albedo + glm::vec3(0.6417f);
		const glm::vec3 c = 2.7552f * albedo + glm::vec3(0.6903f);
		return glm::clamp(glm::vec3(x) * (glm::vec3(x) * (a * x + b) + c), glm::vec3(0.0f), glm::vec3(1.0f));
	}

	glm::vec3 LightingPostProcessMath::ApplyBloomSoftKnee(const glm::vec3& color, float threshold, float knee)
	{
		const glm::vec3 safe = glm::clamp(color, glm::vec3(0.0f), glm::vec3(64.0f));
		const float brightness = std::max(safe.r, std::max(safe.g, safe.b));
		const float safeKnee = std::max(threshold * std::clamp(knee, 0.0f, 1.0f), 1e-4f);
		float soft = brightness - threshold + safeKnee;
		soft = std::clamp(soft, 0.0f, 2.0f * safeKnee);
		soft = (soft * soft) / (4.0f * safeKnee + 1e-5f);
		const float contribution = std::max(soft, brightness - threshold) / std::max(brightness, 1e-5f);
		return safe * std::max(contribution, 0.0f);
	}

	float LightingPostProcessMath::KarisLuminanceWeight(const glm::vec3& color)
	{
		const float luma = glm::dot(glm::max(color, glm::vec3(0.0f)), glm::vec3(0.2126f, 0.7152f, 0.0722f));
		return 1.0f / (1.0f + luma);
	}

	glm::vec2 LightingPostProcessMath::IntegrateBrdfLutSample(float nDotV, float roughness, uint32_t sampleCount)
	{
		const float safeNdotV = std::clamp(nDotV, 1e-3f, 1.0f);
		const float safeRough = std::clamp(roughness, 0.02f, 1.0f);
		const glm::vec3 V(std::sqrt(std::max(0.0f, 1.0f - safeNdotV * safeNdotV)), 0.0f, safeNdotV);
		float scaleA = 0.0f;
		float biasB = 0.0f;
		const uint32_t count = std::max(1u, sampleCount);

		for (uint32_t i = 0; i < count; ++i)
		{
			const glm::vec2 xi = Hammersley2D(i, count);
			const glm::vec3 H = ImportanceSampleGGX(xi, safeRough);
			const glm::vec3 L = glm::normalize(2.0f * glm::dot(V, H) * H - V);

			const float nDotL = std::max(L.z, 0.0f);
			const float nDotH = std::max(H.z, 0.0f);
			const float vDotH = std::max(glm::dot(V, H), 0.0f);

			if (nDotL > 0.0f)
			{
				const float G = GeometrySmith_IBL(safeNdotV, nDotL, safeRough);
				const float G_Vis = (G * vDotH) / std::max(nDotH * safeNdotV, 1e-6f);
				const float omv = std::clamp(1.0f - vDotH, 0.0f, 1.0f);
				const float omv2 = omv * omv;
				const float Fc = omv2 * omv2 * omv;

				scaleA += (1.0f - Fc) * G_Vis;
				biasB += Fc * G_Vis;
			}
		}

		const float invCount = 1.0f / static_cast<float>(count);
		return glm::clamp(glm::vec2(scaleA * invCount, biasB * invCount), glm::vec2(0.0f), glm::vec2(1.0f));
	}

	float LightingPostProcessMath::EvaluateHenyeyGreenstein(float cosTheta, float g)
	{
		const float gc = glm::clamp(g, -0.85f, 0.94f);
		const float g2 = gc * gc;
		const float denom = std::max(1.0f + g2 - 2.0f * gc * glm::clamp(cosTheta, -1.0f, 1.0f), 0.02f);
		return (1.0f - g2) / (4.0f * kPi * denom * std::sqrt(denom));
	}

	bool LightingPostProcessMath::ResolveActiveVolumetricFog(const Scene* scene, VolumetricFogComponent& outFog)
	{
		if (!scene)
			return false;
		const auto& reg = scene->GetRegistry();
		for (auto entity : reg.view<VolumetricFogComponent>())
		{
			if (!scene->IsEntityInActiveDataLayers(entity))
				continue;
			const auto& comp = reg.get<VolumetricFogComponent>(entity);
			if (!comp.IsEnabled() || comp.Density <= 1e-5f)
				continue;
			outFog = comp;
			return true;
		}
		return false;
	}

	LightingSettingsComponent LightingPostProcessMath::ResolveActiveSettings(const Scene* scene)
	{
		LightingSettingsComponent active;
		if (!scene)
			return active;

		const auto& reg = scene->GetRegistry();
		bool foundLightingSettings = false;
		for (auto entity : reg.view<LightingSettingsComponent>())
		{
			if (!scene->IsEntityInActiveDataLayers(entity))
				continue;
			const auto& comp = reg.get<LightingSettingsComponent>(entity);
			if (!comp.IsEnabled())
				continue;
			active = comp;
			foundLightingSettings = true;
			break;
		}

		if (!foundLightingSettings)
		{
			const PostProcessUniforms pp = PostProcessPipeline::GetActiveUniforms(*scene);
			if (pp.Enabled && pp.BloomIntensity > 0.001f)
			{
				active.BloomIntensity = pp.BloomIntensity;
				active.BloomThreshold = pp.BloomThreshold;
			}
		}
		return active;
	}

	bool LightingPostProcessMath::ResolveDominantReflectionProbe(const Scene* scene, const glm::vec3& cameraPos,
		glm::vec4& outTintIntensity, glm::vec4& outSkyParams)
	{
		outTintIntensity = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
		outSkyParams = glm::vec4(0.85f, 0.92f, 1.0f, 0.0f);
		if (!scene)
			return false;

		const auto& reg = scene->GetRegistry();
		float bestScore = -1.0e9f;
		bool found = false;

		for (auto entity : reg.view<ReflectionProbeComponent>())
		{
			if (!scene->IsEntityInActiveDataLayers(entity))
				continue;
			const auto& probe = reg.get<ReflectionProbeComponent>(entity);
			if (!probe.IsEnabled() || probe.Intensity <= 0.0f)
				continue;

			glm::mat4 worldMat(1.0f);
			if (const auto* world = reg.try_get<WorldTransformComponent>(entity))
				worldMat = world->Matrix;
			else if (const auto* tr = reg.try_get<TransformComponent>(entity))
				worldMat = tr->GetTransform();

			const glm::vec3 center = glm::vec3(worldMat[3]);
			const glm::vec3 scale(
				std::max(glm::length(glm::vec3(worldMat[0])), 1e-4f),
				std::max(glm::length(glm::vec3(worldMat[1])), 1e-4f),
				std::max(glm::length(glm::vec3(worldMat[2])), 1e-4f));
			const glm::mat3 rot(
				glm::vec3(worldMat[0]) / scale.x,
				glm::vec3(worldMat[1]) / scale.y,
				glm::vec3(worldMat[2]) / scale.z);
			const glm::vec3 halfExt = glm::max(glm::abs(probe.Extents) * scale, glm::vec3(0.1f));
			const glm::vec3 localPos = glm::transpose(rot) * (cameraPos - center);
			const glm::vec3 excess = glm::max(glm::abs(localPos) - halfExt, glm::vec3(0.0f));
			const float outsideDist = glm::length(excess);
			const float blend = std::max(0.05f, probe.BlendDistance);
			float weight = 0.0f;
			if (outsideDist < blend)
			{
				const float t = glm::clamp(outsideDist / blend, 0.0f, 1.0f);
				weight = 1.0f - t * t * (3.0f - 2.0f * t);
			}
			const float dist = glm::distance(cameraPos, center);
			const float score = static_cast<float>(probe.Priority) * 100.0f + weight * 1000.0f - dist * 0.1f;
			if (score > bestScore)
			{
				bestScore = score;
				found = true;
				outTintIntensity = glm::vec4(probe.Tint, std::max(0.0f, probe.Intensity));
				outSkyParams = glm::vec4(probe.SkyTint, probe.UseBoxProjection() ? glm::clamp(probe.BoxProjectionWeight, 0.0f, 1.0f) : 0.0f);
			}
		}
		return found;
	}

	void LightingPostProcessGraph::EnsureBrdfLut()
	{
		if (m_BrdfLutTexture || !m_Device)
			return;

		const std::vector<float>& lutData = GetCachedBrdfLutData(kBrdfLutSize);
		Rhi::TextureDesc lutDesc;
		lutDesc.Type = Rhi::TextureType::Texture2D;
		lutDesc.Format = Rhi::Format::R32G32_SFLOAT;
		lutDesc.Extent = { kBrdfLutSize, kBrdfLutSize, 1 };
		lutDesc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
		lutDesc.DebugName = "LightingPostProcess.BrdfLut";
		m_BrdfLutTexture = m_Device->CreateTexture(lutDesc);
		if (m_BrdfLutTexture)
			m_BrdfLutTexture->SetData(lutData.data(), lutData.size() * sizeof(float));
	}

	void LightingPostProcessGraph::Init(const Rhi::Handle<Rhi::Device>& device)
	{
		if (m_Initialized)
			Shutdown();
		m_Device = device;
		if (!m_Device)
			return;

		Rhi::SamplerDesc linearDesc;
		linearDesc.MinFilter = Rhi::Filter::Linear;
		linearDesc.MagFilter = Rhi::Filter::Linear;
		linearDesc.MipmapMode = Rhi::SamplerMipmapMode::Nearest;
		linearDesc.AddressU = Rhi::SamplerAddressMode::ClampToEdge;
		linearDesc.AddressV = Rhi::SamplerAddressMode::ClampToEdge;
		linearDesc.AddressW = Rhi::SamplerAddressMode::ClampToEdge;
		linearDesc.DebugName = "LightingPostProcess.LinearClamp";
		m_LinearClampSampler = m_Device->CreateSampler(linearDesc);

		Rhi::SamplerDesc nearestDesc = linearDesc;
		nearestDesc.MinFilter = Rhi::Filter::Nearest;
		nearestDesc.MagFilter = Rhi::Filter::Nearest;
		nearestDesc.DebugName = "LightingPostProcess.NearestClamp";
		m_NearestClampSampler = m_Device->CreateSampler(nearestDesc);

		Rhi::TextureDesc blackDesc;
		blackDesc.Type = Rhi::TextureType::Texture2D;
		blackDesc.Format = Rhi::Format::R32G32B32A32_SFLOAT;
		blackDesc.Extent = { 1, 1, 1 };
		blackDesc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
		blackDesc.DebugName = "LightingPostProcess.BlackDummy";
		m_BlackDummyTexture = m_Device->CreateTexture(blackDesc);
		if (m_BlackDummyTexture)
		{
			const float zeros[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			m_BlackDummyTexture->SetData(zeros, sizeof(zeros));
		}

		EnsureBrdfLut();

		Rhi::TextureDesc neutralVolDesc = blackDesc;
		neutralVolDesc.DebugName = "LightingPostProcess.NeutralVolumetricDummy";
		m_NeutralVolumetricDummy = m_Device->CreateTexture(neutralVolDesc);
		if (m_NeutralVolumetricDummy)
		{
			const float neutral[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			m_NeutralVolumetricDummy->SetData(neutral, sizeof(neutral));
		}

		{
			struct QuadVertex { float Pos[2]; float UV[2]; };
			const QuadVertex verts[4] = {
				{ { -1.0f, -1.0f }, { 0.0f, 0.0f } },
				{ {  1.0f, -1.0f }, { 1.0f, 0.0f } },
				{ {  1.0f,  1.0f }, { 1.0f, 1.0f } },
				{ { -1.0f,  1.0f }, { 0.0f, 1.0f } },
			};
			Rhi::BufferDesc vbDesc;
			vbDesc.Size = sizeof(verts);
			vbDesc.Usage = Rhi::BufferUsageVertex;
			vbDesc.Memory = Rhi::MemoryHint::DeviceLocal;
			vbDesc.InitialData = verts;
			vbDesc.DebugName = "LightingPostProcess.QuadVB";
			m_QuadVertexBuffer = m_Device->CreateBuffer(vbDesc);

			const uint32_t indices[6] = { 0, 1, 2, 2, 3, 0 };
			Rhi::BufferDesc ibDesc;
			ibDesc.Size = sizeof(indices);
			ibDesc.Usage = Rhi::BufferUsageIndex;
			ibDesc.Memory = Rhi::MemoryHint::DeviceLocal;
			ibDesc.InitialData = indices;
			ibDesc.DebugName = "LightingPostProcess.QuadIB";
			m_QuadIndexBuffer = m_Device->CreateBuffer(ibDesc);
		}

		Rhi::DescriptorSetLayoutDesc dslDesc;
		dslDesc.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		for (uint32_t b = 1; b <= 10; ++b)
		{
			dslDesc.Bindings.push_back({ b, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		}
		dslDesc.DebugName = "LightingPostProcess.PassLayout";
		m_PassLayout = m_Device->CreateDescriptorSetLayout(dslDesc);

		Rhi::DescriptorSetLayoutDesc volDsl;
		volDsl.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		for (uint32_t b = 1; b <= 3; ++b)
		{
			volDsl.Bindings.push_back({ b, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		}
		volDsl.DebugName = "LightingPostProcess.VolumetricLayout";
		m_VolumetricPassLayout = m_Device->CreateDescriptorSetLayout(volDsl);

		auto makeSingleColorPass = [&](Rhi::Format format, Rhi::LoadOp loadOp, const char* name)
		{
			Rhi::RenderPassDesc rp;
			Rhi::RenderPassAttachment att;
			att.Format = format;
			att.Samples = Rhi::SampleCount::Count1;
			att.Load = loadOp;
			att.Store = Rhi::StoreOp::Store;
			att.InitialLayout = (loadOp == Rhi::LoadOp::Load)
				? Rhi::AttachmentLayout::ColorAttachment
				: Rhi::AttachmentLayout::Undefined;
			att.FinalLayout = Rhi::AttachmentLayout::ColorAttachment;
			rp.Attachments = { att };
			Rhi::SubpassDesc sub;
			sub.ColorAttachments = { { 0, Rhi::AttachmentLayout::ColorAttachment } };
			rp.Subpasses = { sub };
			rp.DebugName = name;
			return m_Device->CreateRenderPass(rp);
		};

		m_AoRenderPass = makeSingleColorPass(Rhi::Format::R16G16_SFLOAT, Rhi::LoadOp::DontCare, "LightingPostProcess.AoPass");
		m_HdrSinglePass = makeSingleColorPass(Rhi::Format::R16G16B16A16_SFLOAT, Rhi::LoadOp::DontCare, "LightingPostProcess.HdrSinglePass");
		m_BloomUpsampleRenderPass = makeSingleColorPass(Rhi::Format::R16G16B16A16_SFLOAT, Rhi::LoadOp::Load, "LightingPostProcess.BloomUpPass");
		m_CompositeRenderPass = makeSingleColorPass(Rhi::Format::R8G8B8A8_UNORM, Rhi::LoadOp::DontCare, "LightingPostProcess.CompositePass");

		Rhi::BufferDesc uboDesc;
		uboDesc.Size = sizeof(PostLightingUniforms);
		uboDesc.Usage = Rhi::BufferUsageUniform;
		uboDesc.Memory = Rhi::MemoryHint::HostVisible;
		uboDesc.DebugName = "LightingPostProcess.UBO";

		Rhi::BufferDesc volUboDesc;
		volUboDesc.Size = sizeof(VolumetricFogUniforms);
		volUboDesc.Usage = Rhi::BufferUsageUniform;
		volUboDesc.Memory = Rhi::MemoryHint::HostVisible;
		volUboDesc.DebugName = "LightingPostProcess.VolumetricUBO";

		for (uint32_t f = 0; f < kFramesInFlight; ++f)
		{
			m_VolumetricUniformBuffers[f] = m_Device->CreateBuffer(volUboDesc);
			m_VolumetricDescriptorSets[f] = m_Device->CreateDescriptorSet(m_VolumetricPassLayout);
			for (uint32_t i = 0; i < kMaxPassUbosPerFrame; ++i)
			{
				m_UniformBuffers[f][i] = m_Device->CreateBuffer(uboDesc);
				m_DescriptorSets[f][i] = m_Device->CreateDescriptorSet(m_PassLayout);
			}
		}

		EnsurePipelines();
		m_Initialized = true;
	}

	void LightingPostProcessGraph::Shutdown()
	{
		DestroyTargets();
		m_GtaoPipeline = nullptr;
		m_AoDenoisePipeline = nullptr;
		m_SsgiPipeline = nullptr;
		m_SsgiDenoisePipeline = nullptr;
		m_SsrPipeline = nullptr;
		m_SsrDenoisePipeline = nullptr;
		m_BloomPrefilterPipeline = nullptr;
		m_BloomDownsamplePipeline = nullptr;
		m_BloomUpsamplePipeline = nullptr;
		m_VolumetricPipeline = nullptr;
		m_CompositePipeline = nullptr;
		m_AoRenderPass = nullptr;
		m_HdrSinglePass = nullptr;
		m_BloomUpsampleRenderPass = nullptr;
		m_CompositeRenderPass = nullptr;
		m_PassLayout = nullptr;
		m_VolumetricPassLayout = nullptr;
		m_LinearClampSampler = nullptr;
		m_NearestClampSampler = nullptr;
		m_BlackDummyTexture = nullptr;
		m_BrdfLutTexture = nullptr;
		m_NeutralVolumetricDummy = nullptr;
		m_QuadVertexBuffer = nullptr;
		m_QuadIndexBuffer = nullptr;
		for (uint32_t f = 0; f < kFramesInFlight; ++f)
		{
			m_VolumetricUniformBuffers[f] = nullptr;
			m_VolumetricDescriptorSets[f] = nullptr;
		}
		for (uint32_t f = 0; f < kFramesInFlight; ++f)
			for (uint32_t i = 0; i < kMaxPassUbosPerFrame; ++i)
			{
				m_UniformBuffers[f][i] = nullptr;
				m_DescriptorSets[f][i] = nullptr;
			}
		m_Width = 0;
		m_Height = 0;
		m_BoundOutputLdr = nullptr;
		m_Device = nullptr;
		m_Initialized = false;
	}

	void LightingPostProcessGraph::EnsurePipelines()
	{
		if (!m_Device || !m_PassLayout)
			return;

		auto buildFullscreenPipeline = [&](const std::string& shaderPath, const std::string& fragEntry,
			const Rhi::Handle<Rhi::RenderPass>& renderPass, bool additiveBlend, const char* debugName) -> Rhi::Handle<Rhi::Pipeline>
		{
			Rhi::ShaderStageSource vs;
			Rhi::ShaderStageSource fs;
			std::string error;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, shaderPath, "VSMain", "vs_6_0", vs, &error))
			{
				WLD_CORE_ERROR("[LightingPostProcess] Failed to compile VS '{0}': {1}", shaderPath, error);
				return nullptr;
			}
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, shaderPath, fragEntry, "ps_6_0", fs, &error))
			{
				WLD_CORE_ERROR("[LightingPostProcess] Failed to compile FS '{0}' ({1}): {2}", shaderPath, fragEntry, error);
				return nullptr;
			}

			Rhi::ShaderDesc shaderDesc;
			shaderDesc.DebugName = debugName;
			shaderDesc.Stages = { std::move(vs), std::move(fs) };
			Rhi::Handle<Rhi::Shader> shader = m_Device->CreateShader(shaderDesc);
			if (!shader)
				return nullptr;

			Rhi::PipelineDesc pipeDesc;
			pipeDesc.DebugName = debugName;
			pipeDesc.Shader = shader;
			pipeDesc.RenderPass = renderPass;
			pipeDesc.DescriptorSetLayouts = { m_PassLayout };
			pipeDesc.VertexBindings = { { 0, sizeof(float) * 4, false } };
			pipeDesc.VertexAttributes = {
				{ 0, 0, Rhi::Format::R32G32_SFLOAT, 0 },
				{ 1, 0, Rhi::Format::R32G32_SFLOAT, sizeof(float) * 2 },
			};
			pipeDesc.Topology = Rhi::PrimitiveTopology::TriangleList;
			pipeDesc.Cull = Rhi::CullMode::None;
			pipeDesc.DepthStencil.DepthTest = false;
			pipeDesc.DepthStencil.DepthWrite = false;
			pipeDesc.Samples = Rhi::SampleCount::Count1;

			Rhi::BlendAttachmentState blend;
			if (additiveBlend)
			{
				blend.BlendEnable = true;
				blend.SrcColor = Rhi::BlendFactor::One;
				blend.DstColor = Rhi::BlendFactor::One;
				blend.ColorOp = Rhi::BlendOp::Add;
				blend.SrcAlpha = Rhi::BlendFactor::One;
				blend.DstAlpha = Rhi::BlendFactor::Zero;
				blend.AlphaOp = Rhi::BlendOp::Add;
			}
			pipeDesc.Blends = { blend };
			return m_Device->CreatePipeline(pipeDesc);
		};

		if (!m_GtaoPipeline)
			m_GtaoPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingGTAO.slang", "PSMain", m_AoRenderPass, false, "LightingPostProcess.GTAO");
		if (!m_AoDenoisePipeline)
			m_AoDenoisePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingAoDenoise.slang", "PSMain", m_AoRenderPass, false, "LightingPostProcess.AoDenoise");
		if (!m_SsgiPipeline)
			m_SsgiPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingSSGI.slang", "PSMain", m_HdrSinglePass, false, "LightingPostProcess.SSGI");
		if (!m_SsgiDenoisePipeline)
			m_SsgiDenoisePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingIndirectDenoise.slang", "PSSsgiDenoise", m_HdrSinglePass, false, "LightingPostProcess.SsgiDenoise");
		if (!m_SsrPipeline)
			m_SsrPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingSSR.slang", "PSMain", m_HdrSinglePass, false, "LightingPostProcess.SSR");
		if (!m_SsrDenoisePipeline)
			m_SsrDenoisePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingIndirectDenoise.slang", "PSSsrFilter", m_HdrSinglePass, false, "LightingPostProcess.SsrFilter");
		if (!m_BloomPrefilterPipeline)
			m_BloomPrefilterPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingBloom.slang", "PSPrefilterDownsample", m_HdrSinglePass, false, "LightingPostProcess.BloomPrefilter");
		if (!m_BloomDownsamplePipeline)
			m_BloomDownsamplePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingBloom.slang", "PSDownsample", m_HdrSinglePass, false, "LightingPostProcess.BloomDownsample");
		if (!m_BloomUpsamplePipeline)
			m_BloomUpsamplePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingBloom.slang", "PSUpsample", m_BloomUpsampleRenderPass, true, "LightingPostProcess.BloomUpsample");
		if (!m_VolumetricPipeline && m_VolumetricPassLayout)
		{
			Rhi::ShaderStageSource vs, fs;
			std::string err;
			if (ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, "assets/shaders/PostProcess/LightingVolumetric.slang", "VSMain", "vs_6_0", vs, &err) &&
			    ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, "assets/shaders/PostProcess/LightingVolumetric.slang", "PSMain", "ps_6_0", fs, &err))
			{
				Rhi::ShaderDesc sd;
				sd.DebugName = "LightingPostProcess.Volumetric";
				sd.Stages = { std::move(vs), std::move(fs) };
				if (auto shader = m_Device->CreateShader(sd))
				{
					Rhi::PipelineDesc pd;
					pd.DebugName = "LightingPostProcess.Volumetric";
					pd.Shader = shader;
					pd.RenderPass = m_HdrSinglePass;
					pd.DescriptorSetLayouts = { m_VolumetricPassLayout };
					pd.VertexBindings = { { 0, sizeof(float) * 4, false } };
					pd.VertexAttributes = {
						{ 0, 0, Rhi::Format::R32G32_SFLOAT, 0 },
						{ 1, 0, Rhi::Format::R32G32_SFLOAT, sizeof(float) * 2 },
					};
					pd.Topology = Rhi::PrimitiveTopology::TriangleList;
					pd.Cull = Rhi::CullMode::None;
					pd.DepthStencil.DepthTest = false;
					pd.DepthStencil.DepthWrite = false;
					pd.Samples = Rhi::SampleCount::Count1;
					pd.Blends = { Rhi::BlendAttachmentState {} };
					m_VolumetricPipeline = m_Device->CreatePipeline(pd);
				}
			}
			else
			{
				WLD_CORE_ERROR("[LightingPostProcess] Failed to compile Volumetric shader: {0}", err);
			}
		}
		if (!m_CompositePipeline)
			m_CompositePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingComposite.slang", "PSMain", m_CompositeRenderPass, false, "LightingPostProcess.Composite");
	}

	void LightingPostProcessGraph::DestroyTargets()
	{
		if (m_AoRawFramebuffer || m_AoFilteredFramebuffer || m_CompositeFramebuffer ||
			m_SsgiRawFramebuffer || m_SsgiFilteredFramebuffer ||
			m_SsrRawFramebuffer || m_SsrFilteredFramebuffer)
		{
			auto oldAoRawFb = m_AoRawFramebuffer;
			auto oldAoFiltFb = m_AoFilteredFramebuffer;
			auto oldSsgiRawFb = m_SsgiRawFramebuffer;
			auto oldSsgiFiltFb = m_SsgiFilteredFramebuffer;
			auto oldSsrRawFb = m_SsrRawFramebuffer;
			auto oldSsrFiltFb = m_SsrFilteredFramebuffer;
			auto oldCompFb = m_CompositeFramebuffer;
			auto oldAoRaw = m_AoRawTexture;
			auto oldAoFilt = m_AoFilteredTexture;
			auto oldSsgiRaw = m_SsgiRawTexture;
			auto oldSsgiFilt = m_SsgiFilteredTexture;
			auto oldSsrRaw = m_SsrRawTexture;
			auto oldSsrFilt = m_SsrFilteredTexture;
			auto oldBloomTex = m_BloomTextures;
			auto oldBloomDown = m_BloomDownFramebuffers;
			auto oldBloomUp = m_BloomUpFramebuffers;
			Renderer::QueueRelease([oldAoRawFb, oldAoFiltFb, oldSsgiRawFb, oldSsgiFiltFb,
				oldSsrRawFb, oldSsrFiltFb, oldCompFb, oldAoRaw, oldAoFilt,
				oldSsgiRaw, oldSsgiFilt, oldSsrRaw, oldSsrFilt, oldBloomTex, oldBloomDown, oldBloomUp]() {});
		}

		m_AoRawFramebuffer = nullptr;
		m_AoFilteredFramebuffer = nullptr;
		m_SsgiRawFramebuffer = nullptr;
		m_SsgiFilteredFramebuffer = nullptr;
		m_SsrRawFramebuffer = nullptr;
		m_SsrFilteredFramebuffer = nullptr;
		if (m_VolumetricFramebuffer || m_VolumetricTexture)
		{
			auto oldVolFb = m_VolumetricFramebuffer;
			auto oldVolTex = m_VolumetricTexture;
			Renderer::QueueRelease([oldVolFb, oldVolTex]() {});
		}
		m_VolumetricFramebuffer = nullptr;
		m_VolumetricTexture = nullptr;
		m_CompositeFramebuffer = nullptr;
		m_AoRawTexture = nullptr;
		m_AoFilteredTexture = nullptr;
		m_SsgiRawTexture = nullptr;
		m_SsgiFilteredTexture = nullptr;
		m_SsrRawTexture = nullptr;
		m_SsrFilteredTexture = nullptr;
		for (uint32_t i = 0; i < kBloomMipCount; ++i)
		{
			m_BloomTextures[i] = nullptr;
			m_BloomDownFramebuffers[i] = nullptr;
			m_BloomUpFramebuffers[i] = nullptr;
		}
		m_BoundOutputLdr = nullptr;
	}

	void LightingPostProcessGraph::CreateTargets(uint32_t width, uint32_t height, const Rhi::Handle<Rhi::Texture>& outputLdrColor)
	{
		DestroyTargets();
		m_Width = std::max(1u, width);
		m_Height = std::max(1u, height);
		m_BoundOutputLdr = outputLdrColor;
		if (!m_Device || !outputLdrColor)
			return;

		Rhi::TextureDesc aoDesc;
		aoDesc.Type = Rhi::TextureType::Texture2D;
		aoDesc.Format = Rhi::Format::R16G16_SFLOAT;
		aoDesc.Extent = { m_Width, m_Height, 1 };
		aoDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
		aoDesc.DebugName = "LightingPostProcess.AoRaw";
		m_AoRawTexture = m_Device->CreateTexture(aoDesc);

		aoDesc.DebugName = "LightingPostProcess.AoFiltered";
		m_AoFilteredTexture = m_Device->CreateTexture(aoDesc);

		Rhi::FramebufferDesc aoFbDesc;
		aoFbDesc.RenderPass = m_AoRenderPass;
		aoFbDesc.Extent = { m_Width, m_Height };
		aoFbDesc.Attachments = { m_AoRawTexture };
		aoFbDesc.DebugName = "LightingPostProcess.AoRawFB";
		m_AoRawFramebuffer = m_Device->CreateFramebuffer(aoFbDesc);

		aoFbDesc.Attachments = { m_AoFilteredTexture };
		aoFbDesc.DebugName = "LightingPostProcess.AoFilteredFB";
		m_AoFilteredFramebuffer = m_Device->CreateFramebuffer(aoFbDesc);

		m_SsgiHalfExtent = { std::max(1u, m_Width / 2u), std::max(1u, m_Height / 2u) };
		Rhi::TextureDesc hdrDesc;
		hdrDesc.Type = Rhi::TextureType::Texture2D;
		hdrDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		hdrDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;

		hdrDesc.Extent = { m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height, 1 };
		hdrDesc.DebugName = "LightingPostProcess.SsgiRaw";
		m_SsgiRawTexture = m_Device->CreateTexture(hdrDesc);

		hdrDesc.Extent = { m_Width, m_Height, 1 };
		hdrDesc.DebugName = "LightingPostProcess.SsgiFiltered";
		m_SsgiFilteredTexture = m_Device->CreateTexture(hdrDesc);

		Rhi::FramebufferDesc hdrFbDesc;
		hdrFbDesc.RenderPass = m_HdrSinglePass;
		hdrFbDesc.Extent = m_SsgiHalfExtent;
		hdrFbDesc.Attachments = { m_SsgiRawTexture };
		hdrFbDesc.DebugName = "LightingPostProcess.SsgiRawFB";
		m_SsgiRawFramebuffer = m_Device->CreateFramebuffer(hdrFbDesc);

		hdrFbDesc.Extent = { m_Width, m_Height };
		hdrFbDesc.Attachments = { m_SsgiFilteredTexture };
		hdrFbDesc.DebugName = "LightingPostProcess.SsgiFilteredFB";
		m_SsgiFilteredFramebuffer = m_Device->CreateFramebuffer(hdrFbDesc);

		hdrDesc.Extent = { m_Width, m_Height, 1 };
		hdrDesc.DebugName = "LightingPostProcess.SsrRaw";
		m_SsrRawTexture = m_Device->CreateTexture(hdrDesc);

		hdrDesc.DebugName = "LightingPostProcess.SsrFiltered";
		m_SsrFilteredTexture = m_Device->CreateTexture(hdrDesc);

		hdrFbDesc.Extent = { m_Width, m_Height };
		hdrFbDesc.Attachments = { m_SsrRawTexture };
		hdrFbDesc.DebugName = "LightingPostProcess.SsrRawFB";
		m_SsrRawFramebuffer = m_Device->CreateFramebuffer(hdrFbDesc);

		hdrFbDesc.Attachments = { m_SsrFilteredTexture };
		hdrFbDesc.DebugName = "LightingPostProcess.SsrFilteredFB";
		m_SsrFilteredFramebuffer = m_Device->CreateFramebuffer(hdrFbDesc);

		uint32_t mipW = std::max(1u, m_Width / 2u);
		uint32_t mipH = std::max(1u, m_Height / 2u);
		for (uint32_t i = 0; i < kBloomMipCount; ++i)
		{
			m_BloomExtents[i] = { mipW, mipH };
			Rhi::TextureDesc bloomDesc;
			bloomDesc.Type = Rhi::TextureType::Texture2D;
			bloomDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			bloomDesc.Extent = { mipW, mipH, 1 };
			bloomDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
			bloomDesc.DebugName = "LightingPostProcess.BloomMip" + std::to_string(i);
			m_BloomTextures[i] = m_Device->CreateTexture(bloomDesc);

			Rhi::FramebufferDesc downFb;
			downFb.RenderPass = m_HdrSinglePass;
			downFb.Extent = { mipW, mipH };
			downFb.Attachments = { m_BloomTextures[i] };
			downFb.DebugName = "LightingPostProcess.BloomDownFB" + std::to_string(i);
			m_BloomDownFramebuffers[i] = m_Device->CreateFramebuffer(downFb);

			Rhi::FramebufferDesc upFb;
			upFb.RenderPass = m_BloomUpsampleRenderPass;
			upFb.Extent = { mipW, mipH };
			upFb.Attachments = { m_BloomTextures[i] };
			upFb.DebugName = "LightingPostProcess.BloomUpFB" + std::to_string(i);
			m_BloomUpFramebuffers[i] = m_Device->CreateFramebuffer(upFb);

			mipW = std::max(1u, mipW / 2u);
			mipH = std::max(1u, mipH / 2u);
		}

		hdrDesc.Extent = { m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height, 1 };
		hdrDesc.DebugName = "LightingPostProcess.Volumetric";
		m_VolumetricTexture = m_Device->CreateTexture(hdrDesc);

		Rhi::FramebufferDesc volFb;
		volFb.RenderPass = m_HdrSinglePass;
		volFb.Extent = m_SsgiHalfExtent;
		volFb.Attachments = { m_VolumetricTexture };
		volFb.DebugName = "LightingPostProcess.VolumetricFB";
		m_VolumetricFramebuffer = m_Device->CreateFramebuffer(volFb);

		Rhi::FramebufferDesc compFb;
		compFb.RenderPass = m_CompositeRenderPass;
		compFb.Extent = { m_Width, m_Height };
		compFb.Attachments = { outputLdrColor };
		compFb.DebugName = "LightingPostProcess.CompositeFB";
		m_CompositeFramebuffer = m_Device->CreateFramebuffer(compFb);
	}

	void LightingPostProcessGraph::Resize(uint32_t width, uint32_t height, const Rhi::Handle<Rhi::Texture>& outputLdrColor)
	{
		if (!m_Initialized)
			return;
		const uint32_t safeW = std::max(1u, width);
		const uint32_t safeH = std::max(1u, height);
		if (m_Width == safeW && m_Height == safeH && m_BoundOutputLdr == outputLdrColor && m_CompositeFramebuffer)
			return;
		CreateTargets(safeW, safeH, outputLdrColor);
	}

	bool LightingPostProcessGraph::Execute(
		const Rhi::Handle<Rhi::CommandBuffer>& cmd,
		const LightingPostProcessInputs& inputs,
		const PostLightingUniforms& baseUniforms)
	{
		if (!m_Initialized || !cmd || !inputs.HdrColor || !inputs.GBuffer || !inputs.OutputLdrColor ||
			inputs.Width == 0 || inputs.Height == 0)
			return false;

		if (!m_CompositePipeline)
			EnsurePipelines();
		if (!m_CompositePipeline)
			return false;

		Resize(inputs.Width, inputs.Height, inputs.OutputLdrColor);
		if (!m_CompositeFramebuffer || !m_AoRawFramebuffer || !m_AoFilteredFramebuffer)
			return false;

		const uint32_t slot = inputs.FrameSlot % kFramesInFlight;
		uint32_t passIndex = 0;

		const Rhi::Handle<Rhi::Texture> depthTex = (inputs.DepthSampleable && inputs.Depth)
			? inputs.Depth : m_BlackDummyTexture;
		const Rhi::Handle<Rhi::Texture> albedoTex = inputs.Albedo ? inputs.Albedo : m_BlackDummyTexture;
		const Rhi::Handle<Rhi::Texture> brdfTex = m_BrdfLutTexture ? m_BrdfLutTexture : m_BlackDummyTexture;

		auto transitionTexture = [&](const Rhi::Handle<Rhi::Texture>& tex, Rhi::ResourceState before, Rhi::ResourceState after)
		{
			if (!tex)
				return;
			Rhi::ResourceBarrier b;
			b.Texture = tex;
			b.Before = before;
			b.After = after;
			cmd->PipelineBarrier({ b });
		};

		Rhi::Handle<Rhi::Texture> activeVolumetricTexture = m_NeutralVolumetricDummy ? m_NeutralVolumetricDummy : m_BlackDummyTexture;
		auto bindPassSet = [&](const PostLightingUniforms& u,
			const Rhi::Handle<Rhi::Texture>& srcColor,
			const Rhi::Handle<Rhi::Texture>& aoTex,
			const Rhi::Handle<Rhi::Texture>& bloomTex,
			const Rhi::Handle<Rhi::Texture>& ssgiTex,
			const Rhi::Handle<Rhi::Texture>& ssrTex) -> Rhi::Handle<Rhi::DescriptorSet>
		{
			const uint32_t idx = std::min(passIndex++, kMaxPassUbosPerFrame - 1u);
			m_UniformBuffers[slot][idx]->SetData(&u, sizeof(PostLightingUniforms));

			std::vector<Rhi::DescriptorWrite> writes(11);
			writes[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_UniformBuffers[slot][idx], 0, 0, nullptr, nullptr };
			writes[1] = { 1, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, srcColor ? srcColor : m_BlackDummyTexture, m_LinearClampSampler };
			writes[2] = { 2, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, depthTex, m_NearestClampSampler };
			writes[3] = { 3, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, inputs.GBuffer, m_NearestClampSampler };
			writes[4] = { 4, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, aoTex ? aoTex : m_BlackDummyTexture, m_LinearClampSampler };
			writes[5] = { 5, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, bloomTex ? bloomTex : m_BlackDummyTexture, m_LinearClampSampler };
			writes[6] = { 6, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, ssgiTex ? ssgiTex : m_BlackDummyTexture, m_LinearClampSampler };
			writes[7] = { 7, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, ssrTex ? ssrTex : m_BlackDummyTexture, m_LinearClampSampler };
			writes[8] = { 8, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, albedoTex, m_NearestClampSampler };
			writes[9] = { 9, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, brdfTex, m_LinearClampSampler };
			writes[10] = { 10, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, activeVolumetricTexture, m_LinearClampSampler };

			m_DescriptorSets[slot][idx]->Update(writes);
			return m_DescriptorSets[slot][idx];
		};

		auto drawFullscreenQuad = [&]()
		{
			cmd->BindVertexBuffer(0, m_QuadVertexBuffer);
			cmd->BindIndexBuffer(m_QuadIndexBuffer, 0, Rhi::IndexType::UInt32);
			cmd->DrawIndexed(6, 1, 0, 0, 0);
		};

		transitionTexture(inputs.HdrColor, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
		transitionTexture(inputs.GBuffer, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
		if (inputs.Albedo)
			transitionTexture(inputs.Albedo, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
		if (inputs.DepthSampleable && inputs.Depth)
			transitionTexture(inputs.Depth, Rhi::ResourceState::DepthStencilAttachment, Rhi::ResourceState::ShaderReadOnly);

		PostLightingUniforms passUbo = baseUniforms;
		passUbo.ScreenParams = glm::vec4(
			static_cast<float>(m_Width), static_cast<float>(m_Height),
			1.0f / static_cast<float>(m_Width), 1.0f / static_cast<float>(m_Height));

		const bool masterEnabled = (passUbo.ModeFlags.z & 0x01u) != 0u;
		const bool runAo = masterEnabled && inputs.DepthSampleable &&
			(((passUbo.ModeFlags.z & 0x02u) != 0u && passUbo.AoParams.x > 0.001f) ||
			 ((passUbo.ModeFlags.z & 0x04u) != 0u && passUbo.AoParams.w > 0.001f) ||
			 passUbo.ModeFlags.w == 1u || passUbo.ModeFlags.w == 2u);

		Rhi::Handle<Rhi::Texture> activeAoTexture = m_BlackDummyTexture;
		if (runAo && m_GtaoPipeline && m_AoDenoisePipeline)
		{
			auto gtaoSet = bindPassSet(passUbo, inputs.HdrColor, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture);
			cmd->BeginRenderPass(m_AoRenderPass, m_AoRawFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_GtaoPipeline);
			cmd->BindDescriptorSet(gtaoSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_AoRawTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			auto denoiseSet = bindPassSet(passUbo, inputs.HdrColor, m_AoRawTexture, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture);
			cmd->BeginRenderPass(m_AoRenderPass, m_AoFilteredFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_AoDenoisePipeline);
			cmd->BindDescriptorSet(denoiseSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_AoFilteredTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			activeAoTexture = m_AoFilteredTexture;
		}
		else
		{
			passUbo.AoParams.x = 0.0f;
			passUbo.AoParams.w = 0.0f;
		}

		// Real-Time SSGI (Half-Res Raymarch -> Full-Res Cross-Bilateral Upsample Denoise)
		const bool runSsgi = masterEnabled && inputs.DepthSampleable &&
			(((passUbo.ModeFlags.z & 0x10u) != 0u && passUbo.IndirectParams.x > 0.001f) || passUbo.ModeFlags.w == 6u) &&
			m_SsgiPipeline && m_SsgiDenoisePipeline && m_SsgiRawFramebuffer && m_SsgiFilteredFramebuffer;

		Rhi::Handle<Rhi::Texture> activeSsgiTexture = m_BlackDummyTexture;
		if (runSsgi)
		{
			PostLightingUniforms ssgiTraceUbo = passUbo;
			ssgiTraceUbo.ScreenParams = glm::vec4(
				static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height),
				1.0f / static_cast<float>(m_SsgiHalfExtent.Width), 1.0f / static_cast<float>(m_SsgiHalfExtent.Height));

			auto ssgiSet = bindPassSet(ssgiTraceUbo, inputs.HdrColor, activeAoTexture, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SsgiRawFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height });
			cmd->BindPipeline(m_SsgiPipeline);
			cmd->BindDescriptorSet(ssgiSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SsgiRawTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			auto ssgiDenoiseSet = bindPassSet(ssgiTraceUbo, inputs.HdrColor, activeAoTexture, m_BlackDummyTexture, m_SsgiRawTexture, m_BlackDummyTexture);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SsgiFilteredFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_SsgiDenoisePipeline);
			cmd->BindDescriptorSet(ssgiDenoiseSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SsgiFilteredTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			activeSsgiTexture = m_SsgiFilteredTexture;
		}

		// Real-Time SSR (Full-Res GGX Raymarch -> Roughness-Aware Cone Filter)
		const bool runSsr = masterEnabled && inputs.DepthSampleable &&
			(((passUbo.ModeFlags.z & 0x20u) != 0u && passUbo.IndirectParams.y > 0.001f) || passUbo.ModeFlags.w == 7u) &&
			m_SsrPipeline && m_SsrDenoisePipeline && m_SsrRawFramebuffer && m_SsrFilteredFramebuffer;

		Rhi::Handle<Rhi::Texture> activeSsrTexture = m_BlackDummyTexture;
		if (runSsr)
		{
			auto ssrSet = bindPassSet(passUbo, inputs.HdrColor, activeAoTexture, m_BlackDummyTexture, activeSsgiTexture, m_BlackDummyTexture);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SsrRawFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_SsrPipeline);
			cmd->BindDescriptorSet(ssrSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SsrRawTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			auto ssrFilterSet = bindPassSet(passUbo, inputs.HdrColor, activeAoTexture, m_BlackDummyTexture, activeSsgiTexture, m_SsrRawTexture);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SsrFilteredFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_SsrDenoisePipeline);
			cmd->BindDescriptorSet(ssrFilterSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SsrFilteredTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			activeSsrTexture = m_SsrFilteredTexture;
		}

		// 5-Mip Physically-Based Dual-Kawase / 13-Tap Karis HDR Bloom
		const bool runBloom = masterEnabled && ((passUbo.ModeFlags.z & 0x08u) != 0u) &&
			(passUbo.BloomParams.x > 0.0005f || passUbo.ModeFlags.w == 5u) &&
			m_BloomPrefilterPipeline && m_BloomDownsamplePipeline && m_BloomUpsamplePipeline &&
			m_Width >= 4 && m_Height >= 4;

		Rhi::Handle<Rhi::Texture> activeBloomTexture = m_BlackDummyTexture;
		if (runBloom)
		{
			Rhi::Handle<Rhi::Texture> srcTex = inputs.HdrColor;
			uint32_t srcW = m_Width;
			uint32_t srcH = m_Height;
			for (uint32_t mip = 0; mip < kBloomMipCount; ++mip)
			{
				PostLightingUniforms mipUbo = passUbo;
				mipUbo.ScreenParams = glm::vec4(
					static_cast<float>(srcW), static_cast<float>(srcH),
					1.0f / static_cast<float>(srcW), 1.0f / static_cast<float>(srcH));

				auto mipSet = bindPassSet(mipUbo, srcTex, activeAoTexture, m_BlackDummyTexture, activeSsgiTexture, activeSsrTexture);
				const Rhi::Extent2D dstExt = m_BloomExtents[mip];
				cmd->BeginRenderPass(m_HdrSinglePass, m_BloomDownFramebuffers[mip], {});
				cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(dstExt.Width), static_cast<float>(dstExt.Height), 0.0f, 1.0f });
				cmd->SetScissor({ 0, 0, dstExt.Width, dstExt.Height });
				cmd->BindPipeline(mip == 0 ? m_BloomPrefilterPipeline : m_BloomDownsamplePipeline);
				cmd->BindDescriptorSet(mipSet, 0);
				drawFullscreenQuad();
				cmd->EndRenderPass();
				transitionTexture(m_BloomTextures[mip], Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

				srcTex = m_BloomTextures[mip];
				srcW = dstExt.Width;
				srcH = dstExt.Height;
			}

			for (uint32_t mip = kBloomMipCount - 1; mip > 0; --mip)
			{
				const Rhi::Extent2D srcExt = m_BloomExtents[mip];
				const Rhi::Extent2D dstExt = m_BloomExtents[mip - 1];
				transitionTexture(m_BloomTextures[mip - 1], Rhi::ResourceState::ShaderReadOnly, Rhi::ResourceState::ColorAttachment);

				PostLightingUniforms upUbo = passUbo;
				upUbo.ScreenParams = glm::vec4(
					static_cast<float>(srcExt.Width), static_cast<float>(srcExt.Height),
					1.0f / static_cast<float>(srcExt.Width), 1.0f / static_cast<float>(srcExt.Height));
				upUbo.BloomParams.w = 1.0f;

				auto upSet = bindPassSet(upUbo, m_BloomTextures[mip], activeAoTexture, m_BlackDummyTexture, activeSsgiTexture, activeSsrTexture);
				cmd->BeginRenderPass(m_BloomUpsampleRenderPass, m_BloomUpFramebuffers[mip - 1], {});
				cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(dstExt.Width), static_cast<float>(dstExt.Height), 0.0f, 1.0f });
				cmd->SetScissor({ 0, 0, dstExt.Width, dstExt.Height });
				cmd->BindPipeline(m_BloomUpsamplePipeline);
				cmd->BindDescriptorSet(upSet, 0);
				drawFullscreenQuad();
				cmd->EndRenderPass();
				transitionTexture(m_BloomTextures[mip - 1], Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			}

			activeBloomTexture = m_BloomTextures[0];
		}

		// Raymarched Volumetric Fog & Sun/Spot God Rays (Half-Res)
		if (masterEnabled && inputs.VolumetricEnabled && inputs.DepthSampleable &&
		    m_VolumetricPipeline && m_VolumetricFramebuffer && m_VolumetricUniformBuffers[slot] && m_VolumetricDescriptorSets[slot])
		{
			VolumetricFogUniforms volUbo = inputs.VolumetricUniforms;
			volUbo.ScreenParams = glm::vec4(
				static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height),
				1.0f / static_cast<float>(m_SsgiHalfExtent.Width), 1.0f / static_cast<float>(m_SsgiHalfExtent.Height));
			m_VolumetricUniformBuffers[slot]->SetData(&volUbo, sizeof(VolumetricFogUniforms));

			std::vector<Rhi::DescriptorWrite> volWrites(4);
			volWrites[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_VolumetricUniformBuffers[slot], 0, 0, nullptr, nullptr };
			volWrites[1] = { 1, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, depthTex, m_NearestClampSampler };
			volWrites[2] = { 2, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, inputs.CsmShadowMap ? inputs.CsmShadowMap : m_BlackDummyTexture, m_NearestClampSampler };
			volWrites[3] = { 3, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, inputs.LocalShadowAtlas ? inputs.LocalShadowAtlas : m_BlackDummyTexture, m_NearestClampSampler };
			m_VolumetricDescriptorSets[slot]->Update(volWrites);

			cmd->BeginRenderPass(m_HdrSinglePass, m_VolumetricFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height });
			cmd->BindPipeline(m_VolumetricPipeline);
			cmd->BindDescriptorSet(m_VolumetricDescriptorSets[slot], 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_VolumetricTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			activeVolumetricTexture = m_VolumetricTexture;
		}

		// Final Composite & Cinematic Tonemapping -> OutputLdrColor (R8G8B8A8_UNORM)
		auto compSet = bindPassSet(passUbo, inputs.HdrColor, activeAoTexture, activeBloomTexture, activeSsgiTexture, activeSsrTexture);
		cmd->BeginRenderPass(m_CompositeRenderPass, m_CompositeFramebuffer, {});
		cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
		cmd->SetScissor({ 0, 0, m_Width, m_Height });
		cmd->BindPipeline(m_CompositePipeline);
		cmd->BindDescriptorSet(compSet, 0);
		drawFullscreenQuad();
		cmd->EndRenderPass();

		if (inputs.DepthSampleable && inputs.Depth)
			transitionTexture(inputs.Depth, Rhi::ResourceState::ShaderReadOnly, Rhi::ResourceState::DepthStencilAttachment);

		return true;
	}
}
