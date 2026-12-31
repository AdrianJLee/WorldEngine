#include "wldpch.h"
#include "World/Renderer/PostProcess/LightingPostProcess.h"

#include "World/Core/Log.h"
#include "World/Renderer/GIProbeSolver.h"
#include "World/Renderer/PostProcess/PostProcessPasses.h"
#include "World/Renderer/Renderer.h"
#include "World/Renderer/RenderSettings.h"
#include "World/Renderer/ShaderUtils.h"
#include "World/Scene/Scene.h"

#include <algorithm>
#include <atomic>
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

	float LightingPostProcessMath::HaltonSequence(uint32_t index, uint32_t base)
	{
		float f = 1.0f;
		float r = 0.0f;
		uint32_t i = index;
		while (i > 0u)
		{
			f /= static_cast<float>(base);
			r += f * static_cast<float>(i % base);
			i /= base;
		}
		return r;
	}

	glm::vec2 LightingPostProcessMath::ComputeHaltonJitter(uint32_t frameIndex, uint32_t width, uint32_t height)
	{
		const uint32_t safeW = std::max(1u, width);
		const uint32_t safeH = std::max(1u, height);
		const uint32_t sampleIdx = (frameIndex % 16u) + 1u;
		const float hx = HaltonSequence(sampleIdx, 2u) - 0.5f;
		const float hy = HaltonSequence(sampleIdx, 3u) - 0.5f;
		return glm::vec2((hx * 2.0f) / static_cast<float>(safeW),
			(hy * 2.0f) / static_cast<float>(safeH));
	}

	float LightingPostProcessMath::ComputeAutoExposureMultiplier(float adaptedLogLuma, float keyValue, float minEv, float maxEv)
	{
		const float clampedLog = std::clamp(adaptedLogLuma, -8.0f, 6.0f);
		const float adaptedLuma = std::max(std::exp2(clampedLog), 0.012f);
		return std::clamp(keyValue / adaptedLuma, std::exp2(minEv), std::exp2(maxEv));
	}

	float LightingPostProcessMath::StepEyeAdaptation(float prevLogLuma, float targetLogLuma, float speed, float dt)
	{
		const float clampedSpeed = std::clamp(speed, 0.0f, 10.0f);
		if (clampedSpeed <= 0.001f)
			return targetLogLuma;
		const float safeDt = std::clamp(dt, 0.001f, 0.25f);
		const float rate = (targetLogLuma > prevLogLuma) ? (clampedSpeed * 1.55f) : (clampedSpeed * 0.72f);
		const float factor = std::clamp(1.0f - std::exp(-safeDt * rate), 0.0f, 1.0f);
		return prevLogLuma + (targetLogLuma - prevLogLuma) * factor;
	}
	glm::vec3 LightingPostProcessMath::EvaluatePhysicalSkyAtmosphere(const glm::vec3& rayDir, const glm::vec3& sunDir,
		const glm::vec3& sunColor, float sunIntensity, float altitudeKm, glm::vec3* outTransmittance)
	{
		constexpr float kPi = 3.14159265f;
		constexpr float kRe = 6360.0f;
		constexpr float kRa = 6460.0f;
		const glm::vec3 kRayleighBase(0.005802f, 0.013558f, 0.033100f);
		constexpr float kMieS = 0.003996f;
		constexpr float kMieA = 0.000440f;
		const glm::vec3 kOzoneBase(0.000650f, 0.001881f, 0.000085f);

		const glm::vec3 rd = glm::length(rayDir) > 1e-6f ? glm::normalize(rayDir) : glm::vec3(0.0f, 1.0f, 0.0f);
		const glm::vec3 sd = glm::length(sunDir) > 1e-6f ? glm::normalize(sunDir) : glm::vec3(0.0f, 1.0f, 0.0f);
		const glm::vec3 ro(0.0f, kRe + std::clamp(altitudeKm, 0.02f, 20.0f), 0.0f);

		auto raySphere = [](const glm::vec3& o, const glm::vec3& d, float r) -> glm::vec2
		{
			const float b = glm::dot(o, d);
			const float c = glm::dot(o, o) - r * r;
			const float disc = b * b - c;
			if (disc < 0.0f) return glm::vec2(-1.0f);
			const float s = std::sqrt(disc);
			return glm::vec2(-b - s, -b + s);
		};
		auto sampleMed = [&](float alt, glm::vec3& rS, glm::vec3& mS, glm::vec3& ext)
		{
			const float h = std::max(alt, 0.0f);
			const float rdDens = std::exp(-h / 8.0f);
			const float mdDens = std::exp(-h / 1.2f);
			const float ozDens = std::max(0.0f, 1.0f - std::abs(h - 25.0f) / 15.0f);
			rS = kRayleighBase * rdDens;
			mS = glm::vec3(kMieS * mdDens);
			ext = rS + glm::vec3((kMieS + kMieA) * mdDens) + kOzoneBase * ozDens;
		};
		auto computeTransmittance = [&](const glm::vec3& p0, const glm::vec3& dir) -> glm::vec3
		{
			if (raySphere(p0, dir, kRe).x > 0.0f)
				return glm::vec3(0.0f);
			const float tMax = std::max(raySphere(p0, dir, kRa).y, 0.0f);
			if (tMax <= 1e-4f) return glm::vec3(1.0f);
			glm::vec3 od(0.0f);
			constexpr int kS = 16;
			const float dt = tMax / static_cast<float>(kS);
			for (int i = 0; i < kS; ++i)
			{
				const glm::vec3 p = p0 + dir * ((static_cast<float>(i) + 0.5f) * dt);
				glm::vec3 rS, mS, ext;
				sampleMed(glm::length(p) - kRe, rS, mS, ext);
				od += ext * dt;
			}
			return glm::exp(-od);
		};

		if (outTransmittance)
			*outTransmittance = computeTransmittance(ro, rd);

		const glm::vec2 hitAtmo = raySphere(ro, rd, kRa);
		const glm::vec2 hitGround = raySphere(ro, rd, kRe);
		const float tMax = (hitGround.x > 0.0f) ? hitGround.x : std::max(hitAtmo.y, 0.0f);
		if (tMax <= 1e-4f)
			return glm::vec3(0.0f);

		const float cosTheta = glm::dot(rd, sd);
		const float phaseR = (3.0f / (16.0f * kPi)) * (1.0f + cosTheta * cosTheta);
		const float g = 0.80f;
		const float phaseM = (3.0f * (1.0f - g * g) * (1.0f + cosTheta * cosTheta)) /
			std::max(8.0f * kPi * (2.0f + g * g) * std::pow(std::max(1.0f + g * g - 2.0f * g * cosTheta, 1e-3f), 1.5f), 1e-5f);

		glm::vec3 accum(0.0f);
		glm::vec3 throughput(1.0f);
		float prevT = 0.0f;
		constexpr int kSteps = 20;
		for (int i = 1; i <= kSteps; ++i)
		{
			const float f = static_cast<float>(i) / static_cast<float>(kSteps);
			const float curT = f * f * tMax;
			const float dt = std::max(curT - prevT, 1e-4f);
			const float midT = 0.5f * (prevT + curT);
			prevT = curT;

			const glm::vec3 p = ro + rd * midT;
			glm::vec3 rS, mS, ext;
			sampleMed(glm::length(p) - kRe, rS, mS, ext);
			const glm::vec3 stepTrans = glm::exp(-ext * dt);
			const glm::vec3 sunTrans = computeTransmittance(p, sd);
			const glm::vec3 sInt = (rS * phaseR + mS * phaseM) * sunTrans * ((glm::vec3(1.0f) - stepTrans) / glm::max(ext, glm::vec3(1e-6f)));
			accum += throughput * sInt * glm::max(sunColor, glm::vec3(0.0f)) * std::max(sunIntensity, 0.0f);
			throughput *= stepTrans;
		}
		return glm::max(accum, glm::vec3(0.0f));
	}

	float LightingPostProcessMath::FroxelSliceToDepth(float sliceFrac, float startDist, float maxDist)
	{
		const float s = std::max(startDist, 0.1f);
		const float m = std::max(maxDist, s + 1.0f);
		return s * std::pow(m / s, std::clamp(sliceFrac, 0.0f, 1.0f));
	}

	float LightingPostProcessMath::DepthToFroxelSlice(float dist, float startDist, float maxDist)
	{
		const float s = std::max(startDist, 0.1f);
		const float m = std::max(maxDist, s + 1.0f);
		return std::clamp(std::log(std::max(dist, s) / s) / std::max(std::log(m / s), 1e-4f), 0.0f, 1.0f);
	}
	float LightingPostProcessMath::EvaluateLtcRectSolidAngle(const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3)
	{
		auto edgeVec = [](const glm::vec3& v1, const glm::vec3& v2) -> glm::vec3
		{
			const float x = std::clamp(glm::dot(v1, v2), -0.9999f, 0.9999f);
			const float y = std::abs(x);
			const float a = 0.8543985f + (0.4965155f + 0.0145206f * y) * y;
			const float b = 3.4175940f + (4.1616724f + y) * y;
			const float v = a / std::max(b, 1e-5f);
			const float thetaSin = (x > 0.0f) ? v : (0.5f / std::sqrt(std::max(1.0f - x * x, 1e-7f)) - v);
			return glm::cross(v1, v2) * thetaSin;
		};
		const int cfg = (p0.z > 0.0f ? 1 : 0) + (p1.z > 0.0f ? 2 : 0) + (p2.z > 0.0f ? 4 : 0) + (p3.z > 0.0f ? 8 : 0);
		if (cfg == 0 || cfg == 5 || cfg == 10) return 0.0f;
		glm::vec3 L[5] = { p0, p1, p2, p3, p0 };
		int n = 4;
		if (cfg == 1)       { n = 3; L[1] = -p1.z * p0 + p0.z * p1; L[2] = -p3.z * p0 + p0.z * p3; }
		else if (cfg == 2)  { n = 3; L[0] = -p0.z * p1 + p1.z * p0; L[2] = -p2.z * p1 + p1.z * p2; }
		else if (cfg == 3)  { n = 4; L[2] = -p2.z * p1 + p1.z * p2; L[3] = -p3.z * p0 + p0.z * p3; }
		else if (cfg == 4)  { n = 3; L[0] = -p3.z * p2 + p2.z * p3; L[1] = -p1.z * p2 + p2.z * p1; L[2] = p2; }
		else if (cfg == 6)  { n = 4; L[0] = -p0.z * p1 + p1.z * p0; L[3] = -p3.z * p2 + p2.z * p3; }
		else if (cfg == 7)  { n = 5; L[4] = -p3.z * p0 + p0.z * p3; L[3] = -p3.z * p2 + p2.z * p3; }
		else if (cfg == 8)  { n = 3; L[0] = -p0.z * p3 + p3.z * p0; L[1] = -p2.z * p3 + p3.z * p2; L[2] = p3; }
		else if (cfg == 9)  { n = 4; L[1] = -p1.z * p0 + p0.z * p1; L[2] = -p2.z * p3 + p3.z * p2; }
		else if (cfg == 11) { n = 5; L[4] = L[3]; L[3] = -p2.z * p3 + p3.z * p2; L[2] = -p2.z * p1 + p1.z * p2; }
		else if (cfg == 12) { n = 4; L[0] = -p0.z * p3 + p3.z * p0; L[1] = -p1.z * p2 + p2.z * p1; }
		else if (cfg == 13) { n = 5; L[4] = L[3]; L[3] = L[2]; L[2] = -p1.z * p2 + p2.z * p1; L[1] = -p1.z * p0 + p0.z * p1; }
		else if (cfg == 14) { n = 5; L[4] = -p0.z * p3 + p3.z * p0; L[0] = -p0.z * p1 + p1.z * p0; }
		for (int i = 0; i < n; ++i) L[i] = glm::normalize(L[i]);
		glm::vec3 vsum = edgeVec(L[0], L[1]) + edgeVec(L[1], L[2]);
		if (n == 3) vsum += edgeVec(L[2], L[0]);
		else if (n == 4) vsum += edgeVec(L[2], L[3]) + edgeVec(L[3], L[0]);
		else vsum += edgeVec(L[2], L[3]) + edgeVec(L[3], L[4]) + edgeVec(L[4], L[0]);
		return std::clamp(std::abs(vsum.z) / 6.2831853f, 0.0f, 1.0f);
	}

	float LightingPostProcessMath::ComputeBentNormalSpecAO(const glm::vec3& reflDir, const glm::vec3& bentNormal, float aoVis, float roughness)
	{
		const float specConeCos = std::clamp(1.0f - roughness * roughness * 0.85f, 0.05f, 0.995f);
		const float aoConeCos = std::clamp(1.0f - aoVis, 0.0f, 0.995f);
		const float align = std::clamp(glm::dot(glm::normalize(reflDir), glm::normalize(bentNormal)), 0.0f, 1.0f);
		const float e0 = aoConeCos - (1.0f - specConeCos);
		const float e1 = aoConeCos + (1.0f - specConeCos) + 0.15f;
		const float t = std::clamp((align - e0) / std::max(e1 - e0, 1e-4f), 0.0f, 1.0f);
		const float coneOverlap = t * t * (3.0f - 2.0f * t);
		return glm::mix(aoVis, coneOverlap, std::clamp(1.0f - roughness * 0.7f, 0.0f, 1.0f));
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
		ResolvedReflectionProbe resolved;
		if (!ResolveDominantReflectionProbeEx(scene, cameraPos, resolved))
			return false;
		outTintIntensity = glm::vec4(resolved.Tint, resolved.Intensity);
		outSkyParams = glm::vec4(resolved.SkyTint, resolved.BoxProjectionWeight);
		return true;
	}

	namespace
	{
		std::atomic<bool> s_ReflectionRecaptureRequested { false };
		std::atomic<uint32_t> s_ReflectionCaptureGeneration { 0u };
		std::atomic<uint32_t> s_ReflectionCaptureFaceRes { 0u };
		std::atomic<bool> s_ReflectionCaptureReady { false };
	}

	bool LightingPostProcessMath::ResolveDominantReflectionProbeEx(const Scene* scene, const glm::vec3& cameraPos,
		ResolvedReflectionProbe& outProbe)
	{
		outProbe = ResolvedReflectionProbe {};
		if (!scene)
			return false;

		const auto& reg = scene->GetRegistry();
		float bestScore = -1.0e9f;
		bool found = false;

		struct ActiveProbeSample
		{
			glm::vec3 Tint { 1.0f };
			glm::vec3 SkyTint { 1.0f };
			float Intensity = 1.0f;
			float BoxWeight = 0.0f;
			float Weight = 0.0f;
			uint8_t Priority = 1;
		};
		std::vector<ActiveProbeSample> overlapping;
		uint8_t maxActivePriority = 0;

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

			const glm::vec3 pTint = glm::max(probe.Tint, glm::vec3(0.0f));
			const glm::vec3 pSky = glm::max(probe.SkyTint, glm::vec3(0.0f));
			const float pInt = std::clamp(probe.Intensity, 0.0f, 8.0f);
			const float pBox = probe.UseBoxProjection() ? glm::clamp(probe.BoxProjectionWeight, 0.0f, 1.0f) : 0.0f;

			if (weight > 1e-4f)
			{
				overlapping.push_back({ pTint, pSky, pInt, pBox, weight, probe.Priority });
				if (probe.Priority > maxActivePriority)
					maxActivePriority = probe.Priority;
			}

			const float dist = glm::distance(cameraPos, center);
			const float score = static_cast<float>(probe.Priority) * 100.0f + weight * 1000.0f - dist * 0.1f;
			if (score > bestScore)
			{
				bestScore = score;
				outProbe.Center = center;
				outProbe.HalfExtents = halfExt;
				outProbe.Rotation = rot;
				outProbe.Tint = pTint;
				outProbe.SkyTint = pSky;
				outProbe.Intensity = pInt;
				outProbe.BoxProjectionWeight = pBox;
				outProbe.BlendWeight = std::max(weight, 0.35f);
				outProbe.NearClip = std::clamp(probe.NearClip, 0.02f, 5.0f);
				outProbe.FarClip = std::clamp(probe.FarClip, 5.0f, 2000.0f);
				outProbe.Resolution = probe.Resolution;
				outProbe.RealtimeUpdate = probe.IsRealtimeUpdate();
				outProbe.HasExplicitProbe = true;
				found = true;
			}
		}

		if (found)
		{
			outProbe.OverlappingProbeCount = static_cast<uint16_t>(std::min<size_t>(overlapping.size(), 65535u));
			if (overlapping.size() > 1u)
			{
				// Descending Priority-Tier Alpha-Over Compositing (C0 continuous across N overlapping priority tiers):
				std::sort(overlapping.begin(), overlapping.end(),
					[](const ActiveProbeSample& a, const ActiveProbeSample& b) { return a.Priority > b.Priority; });

				glm::vec3 accumTint(0.0f), accumSky(0.0f);
				float accumInt = 0.0f, accumBox = 0.0f;
				float remaining = 1.0f;
				float totalAlpha = 0.0f;

				size_t idx = 0;
				while (idx < overlapping.size() && remaining > 1e-5f)
				{
					const uint8_t tierPrio = overlapping[idx].Priority;
					glm::vec3 tierTint(0.0f), tierSky(0.0f);
					float tierInt = 0.0f, tierBox = 0.0f, tierW = 0.0f, tierMaxW = 0.0f;
					while (idx < overlapping.size() && overlapping[idx].Priority == tierPrio)
					{
						const auto& s = overlapping[idx];
						tierTint += s.Tint * s.Weight;
						tierSky += s.SkyTint * s.Weight;
						tierInt += s.Intensity * s.Weight;
						tierBox += s.BoxWeight * s.Weight;
						tierW += s.Weight;
						tierMaxW = std::max(tierMaxW, s.Weight);
						++idx;
					}
					if (tierW > 1e-5f)
					{
						const float invTierW = 1.0f / tierW;
						const float tierCov = std::clamp(tierMaxW, 0.0f, 1.0f);
						const float alpha = remaining * tierCov;
						accumTint += (tierTint * invTierW) * alpha;
						accumSky += (tierSky * invTierW) * alpha;
						accumInt += (tierInt * invTierW) * alpha;
						accumBox += (tierBox * invTierW) * alpha;
						totalAlpha += alpha;
						remaining *= (1.0f - tierCov);
					}
				}

				if (totalAlpha > 1e-5f)
				{
					const float invAlpha = 1.0f / totalAlpha;
					outProbe.Tint = accumTint * invAlpha;
					outProbe.SkyTint = accumSky * invAlpha;
					outProbe.Intensity = std::clamp(accumInt * invAlpha, 0.0f, 8.0f);
					outProbe.BoxProjectionWeight = std::clamp(accumBox * invAlpha, 0.0f, 1.0f);
				}
			}
		}
		return found;
	}

	glm::vec3 LightingPostProcessMath::EvaluateParallaxBoxProjection(const glm::vec3& worldPos, const glm::vec3& reflDir,
		const glm::vec3& probeCenter, const glm::vec3& halfExtents, const glm::mat3& rotation, float boxWeight)
	{
		const float lenR = glm::length(reflDir);
		const glm::vec3 normR = lenR > 1e-6f ? (reflDir / lenR) : glm::vec3(0.0f, 1.0f, 0.0f);
		const float w = std::clamp(boxWeight, 0.0f, 1.0f);
		if (w <= 0.001f)
			return normR;

		const glm::vec3 axisX = rotation[0];
		const glm::vec3 axisY = rotation[1];
		const glm::vec3 axisZ = rotation[2];
		const glm::vec3 halfExt = glm::max(halfExtents, glm::vec3(0.1f));
		const glm::vec3 rel = worldPos - probeCenter;
		const glm::vec3 localPos(glm::dot(rel, axisX), glm::dot(rel, axisY), glm::dot(rel, axisZ));
		const glm::vec3 localDir(glm::dot(normR, axisX), glm::dot(normR, axisY), glm::dot(normR, axisZ));

		const auto safeAxis = [](float v) { return std::abs(v) > 1e-5f ? v : (v >= 0.0f ? 1e-5f : -1e-5f); };
		const glm::vec3 safeDir(safeAxis(localDir.x), safeAxis(localDir.y), safeAxis(localDir.z));
		const glm::vec3 tPos = (halfExt - localPos) / safeDir;
		const glm::vec3 tNeg = (-halfExt - localPos) / safeDir;
		const glm::vec3 tMax = glm::max(tPos, tNeg);
		const float tHit = std::min({ tMax.x, tMax.y, tMax.z });
		if (tHit <= 0.0f)
			return normR;

		const glm::vec3 localHit = localPos + localDir * tHit;
		const glm::vec3 corrWorld = axisX * localHit.x + axisY * localHit.y + axisZ * localHit.z;
		const float corrLen = glm::length(corrWorld);
		if (corrLen <= 1e-6f)
			return normR;
		const glm::vec3 corrDir = corrWorld / corrLen;
		const glm::vec3 blended = glm::mix(normR, corrDir, w);
		const float bLen = glm::length(blended);
		return bLen > 1e-6f ? (blended / bLen) : corrDir;
	}

	glm::vec3 LightingPostProcessMath::EvaluateMultiScatterBrdf(const glm::vec3& f0, const glm::vec2& brdfLut)
	{
		const glm::vec3 safeF0 = glm::clamp(f0, glm::vec3(0.0f), glm::vec3(1.0f));
		const glm::vec3 fssEss = safeF0 * brdfLut.x + glm::vec3(brdfLut.y);
		const float ess = std::clamp(brdfLut.x + brdfLut.y, 0.0f, 1.0f);
		const float ems = std::clamp(1.0f - ess, 0.0f, 1.0f);
		const glm::vec3 fAvg = safeF0 + (glm::vec3(1.0f) - safeF0) * (1.0f / 21.0f);
		const glm::vec3 fmsEms = (fssEss * fAvg * ems) / glm::max(glm::vec3(1.0f) - fAvg * ems, glm::vec3(1e-4f));
		return glm::clamp(fssEss + fmsEms, glm::vec3(0.0f), glm::vec3(1.0f));
	}

	glm::vec3 LightingPostProcessMath::EvaluateAnisotropicGGXDirect(
		const glm::vec3& N, const glm::vec3& T, const glm::vec3& B,
		const glm::vec3& V, const glm::vec3& L, const glm::vec3& albedo,
		float metallic, float roughness, float anisotropy, const glm::vec3& radiance)
	{
		const float nDotL = std::max(glm::dot(N, L), 0.0f);
		const float nDotV = std::max(glm::dot(N, V), 1e-4f);
		if (nDotL <= 0.0f)
			return glm::vec3(0.0f);

		const glm::vec3 halfRaw = V + L;
		const glm::vec3 H = glm::dot(halfRaw, halfRaw) > 1e-10f ? glm::normalize(halfRaw) : N;
		const float nDotH = std::max(glm::dot(N, H), 0.0f);
		const float hDotV = std::max(glm::dot(H, V), 0.0f);
		const float tDotH = glm::dot(T, H);
		const float bDotH = glm::dot(B, H);
		const float tDotV = glm::dot(T, V);
		const float bDotV = glm::dot(B, V);
		const float tDotL = glm::dot(T, L);
		const float bDotL = glm::dot(B, L);

		const float clampedRough = std::clamp(roughness, 0.04f, 1.0f);
		const float clampedMetal = std::clamp(metallic, 0.0f, 1.0f);
		const float aniso = std::clamp(anisotropy, -0.95f, 0.95f);
		const float alpha = clampedRough * clampedRough;
		const float at = std::max(alpha * (1.0f + aniso), 0.002f);
		const float ab = std::max(alpha * (1.0f - aniso), 0.002f);

		const float a2 = at * ab;
		const glm::vec3 vAniso(ab * tDotH, at * bDotH, a2 * nDotH);
		const float v2 = glm::dot(vAniso, vAniso);
		const float w2 = a2 / std::max(v2, 1e-12f);
		const float D = a2 * w2 * w2 * (1.0f / kPi);

		const float lambdaV = nDotL * glm::length(glm::vec3(at * tDotV, ab * bDotV, nDotV));
		const float lambdaL = nDotV * glm::length(glm::vec3(at * tDotL, ab * bDotL, nDotL));
		const float Vis = 0.5f / std::max(lambdaV + lambdaL, 1e-5f);

		const glm::vec3 cleanAlbedo = glm::clamp(albedo, glm::vec3(0.0f), glm::vec3(1.0f));
		const glm::vec3 F0 = glm::mix(glm::vec3(0.04f), cleanAlbedo, clampedMetal);
		const float omv = std::clamp(1.0f - hDotV, 0.0f, 1.0f);
		const float omv5 = omv * omv * omv * omv * omv;
		const glm::vec3 F = F0 + (glm::vec3(1.0f) - F0) * omv5;

		const glm::vec3 specular = (D * Vis) * F;
		const glm::vec3 kD = (glm::vec3(1.0f) - F) * (1.0f - clampedMetal);
		const glm::vec3 diffuse = kD * cleanAlbedo * (1.0f / kPi);
		return (diffuse + specular) * glm::max(radiance, glm::vec3(0.0f)) * nDotL;
	}

	glm::vec3 LightingPostProcessMath::EvaluateClothSheenDirect(
		const glm::vec3& N, const glm::vec3& V, const glm::vec3& L,
		const glm::vec3& albedo, float roughness, float sheen,
		const glm::vec3& sheenColor, const glm::vec3& radiance)
	{
		const float nDotL = std::max(glm::dot(N, L), 0.0f);
		const float nDotV = std::max(glm::dot(N, V), 1e-4f);
		if (nDotL <= 0.0f)
			return glm::vec3(0.0f);

		const glm::vec3 halfRaw = V + L;
		const glm::vec3 H = glm::dot(halfRaw, halfRaw) > 1e-10f ? glm::normalize(halfRaw) : N;
		const float nDotH = std::clamp(glm::dot(N, H), 0.0f, 1.0f);

		const float r = std::clamp(roughness, 0.04f, 1.0f);
		const float sheenWeight = std::clamp(sheen, 0.0f, 1.0f);
		const float invR = 1.0f / r;
		const float sin2h = std::max(1.0f - nDotH * nDotH, 1e-5f);
		const float dCharlie = (2.0f + invR) * std::pow(sin2h, 0.5f * invR) / (2.0f * kPi);
		const float vAshikhmin = 1.0f / std::max(4.0f * (nDotL + nDotV - nDotL * nDotV), 1e-4f);

		const glm::vec3 cleanSheenCol = glm::clamp(sheenColor, glm::vec3(0.0f), glm::vec3(1.0f));
		const glm::vec3 sheenSpec = cleanSheenCol * (sheenWeight * dCharlie * vAshikhmin);
		const float maxSheen = std::max({ cleanSheenCol.r, cleanSheenCol.g, cleanSheenCol.b }) * sheenWeight;
		const float diffuseScale = std::clamp(1.0f - maxSheen * 0.25f, 0.2f, 1.0f);
		const glm::vec3 cleanAlbedo = glm::clamp(albedo, glm::vec3(0.0f), glm::vec3(1.0f));
		const glm::vec3 diffuse = cleanAlbedo * (diffuseScale / kPi);
		return (diffuse + sheenSpec) * glm::max(radiance, glm::vec3(0.0f)) * nDotL;
	}

	glm::vec3 LightingPostProcessMath::EvaluateSubsurfaceTransmissionDirect(
		const glm::vec3& N, const glm::vec3& V, const glm::vec3& L,
		const glm::vec3& albedo, const glm::vec3& subsurfaceColor,
		float roughness, float subsurface, const glm::vec3& radiance)
	{
		(void)roughness;
		const float sss = std::clamp(subsurface, 0.0f, 1.0f);
		const float rawNdotL = glm::dot(N, L);
		const float wrap = 0.45f * sss;
		const float wrapNdotL = std::max((rawNdotL + wrap) / ((1.0f + wrap) * (1.0f + wrap)), 0.0f);
		const float stdNdotL = std::max(rawNdotL, 0.0f);
		const float effNdotL = glm::mix(stdNdotL, wrapNdotL, sss);

		const glm::vec3 cleanAlbedo = glm::clamp(albedo, glm::vec3(0.0f), glm::vec3(1.0f));
		const glm::vec3 cleanSssCol = glm::clamp(subsurfaceColor, glm::vec3(0.0f), glm::vec3(1.0f));
		const glm::vec3 rawTrans = L + N * 0.40f; const glm::vec3 transHalf = glm::dot(rawTrans, rawTrans) > 1e-10f ? glm::normalize(rawTrans) : N;
		const float backDot = std::clamp(glm::dot(V, -transHalf), 0.0f, 1.0f);
		const float backLobe = backDot * backDot * backDot * 0.55f * sss;

		const glm::vec3 bodyTint = glm::mix(cleanAlbedo, cleanAlbedo * cleanSssCol, 0.5f * sss);
		const glm::vec3 diffuseTerm = bodyTint * (effNdotL / kPi);
		const glm::vec3 transTerm = cleanAlbedo * cleanSssCol * (backLobe / kPi);
		return (diffuseTerm + transTerm) * glm::max(radiance, glm::vec3(0.0f));
	}

	glm::vec3 LightingPostProcessMath::EvaluateClearcoatEnergyConservingDirect(
		const glm::vec3& N, const glm::vec3& V, const glm::vec3& L,
		const glm::vec3& albedo, float metallic, float roughness,
		float clearCoat, float clearCoatRoughness, const glm::vec3& radiance,
		float* outTotalReflectance)
	{
		const float nDotL = std::max(glm::dot(N, L), 0.0f);
		const float nDotV = std::max(glm::dot(N, V), 1e-4f);
		if (nDotL <= 0.0f)
		{
			if (outTotalReflectance) *outTotalReflectance = 0.0f;
			return glm::vec3(0.0f);
		}

		const glm::vec3 halfRaw = V + L;
		const glm::vec3 H = glm::dot(halfRaw, halfRaw) > 1e-10f ? glm::normalize(halfRaw) : N;
		const float nDotH = std::max(glm::dot(N, H), 0.0f);
		const float hDotV = std::max(glm::dot(H, V), 0.0f);

		const float clampedRough = std::clamp(roughness, 0.04f, 1.0f);
		const float clampedMetal = std::clamp(metallic, 0.0f, 1.0f);
		const float coatWeight = std::clamp(clearCoat, 0.0f, 1.0f);
		const float coatRough = std::clamp(clearCoatRoughness, 0.04f, 1.0f);

		const float omv = std::clamp(1.0f - hDotV, 0.0f, 1.0f);
		const float omv5 = omv * omv * omv * omv * omv;
		const float Fc = (0.04f + 0.96f * omv5) * coatWeight;

		const float coatAlpha = coatRough * coatRough;
		const float coatA2 = coatAlpha * coatAlpha;
		const float cDenom = nDotH * nDotH * (coatA2 - 1.0f) + 1.0f;
		const float Dc = coatA2 / std::max(kPi * cDenom * cDenom, 1e-12f);
		const float Gc = 0.25f / std::max(hDotV * hDotV, 0.05f);
		const glm::vec3 coatSpec = glm::vec3(Dc * Gc * Fc);

		const float alpha = clampedRough * clampedRough;
		const float alpha2 = alpha * alpha;
		const float denomD = nDotH * nDotH * (alpha2 - 1.0f) + 1.0f;
		const float D = alpha2 / std::max(kPi * denomD * denomD, 1e-12f);
		const float rPlusOne = clampedRough + 1.0f;
		const float kGeom = (rPlusOne * rPlusOne) / 8.0f;
		const float g1V = nDotV / std::max(nDotV * (1.0f - kGeom) + kGeom, 1e-5f);
		const float g1L = nDotL / std::max(nDotL * (1.0f - kGeom) + kGeom, 1e-5f);
		const float G = g1V * g1L;

		const glm::vec3 cleanAlbedo = glm::clamp(albedo, glm::vec3(0.0f), glm::vec3(1.0f));
		const glm::vec3 F0 = glm::mix(glm::vec3(0.04f), cleanAlbedo, clampedMetal);
		const glm::vec3 F = F0 + (glm::vec3(1.0f) - F0) * omv5;
		const float baseTransmission = std::clamp(1.0f - Fc, 0.0f, 1.0f);

		const glm::vec3 baseSpec = ((D * G * F) / std::max(4.0f * nDotV * nDotL, 1e-4f)) * baseTransmission;
		const glm::vec3 kD = (glm::vec3(1.0f) - F) * (1.0f - clampedMetal) * baseTransmission;
		const glm::vec3 baseDiff = kD * cleanAlbedo * (1.0f / kPi);

		if (outTotalReflectance)
		{
			const float maxBaseF = std::max({ F.r, F.g, F.b });
			const float baseRefl = (maxBaseF + (1.0f - maxBaseF) * (1.0f - clampedMetal)) * baseTransmission;
			*outTotalReflectance = Fc + baseRefl;
		}
		return (baseDiff + baseSpec + coatSpec) * glm::max(radiance, glm::vec3(0.0f)) * nDotL;
	}

	glm::vec3 LightingPostProcessMath::ComputeNormalOffsetShadowPosition(
		const glm::vec3& worldPos, const glm::vec3& worldNormal,
		const glm::vec3& toLightDir, uint32_t cascadeIndex, float baseOffsetScale)
	{
		const glm::vec3 N = glm::length(worldNormal) > 1e-6f ? glm::normalize(worldNormal) : glm::vec3(0.0f, 1.0f, 0.0f);
		const glm::vec3 L = glm::length(toLightDir) > 1e-6f ? glm::normalize(toLightDir) : glm::vec3(0.0f, 1.0f, 0.0f);
		const float cosTheta = std::clamp(glm::dot(N, L), 0.0f, 1.0f);
		const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
		const float cascadeScale = 1.0f + static_cast<float>(std::min(cascadeIndex, 3u)) * 0.85f;
		return worldPos + N * (sinTheta * std::max(baseOffsetScale, 0.0f) * cascadeScale);
	}

	glm::vec2 LightingPostProcessMath::ComputeDynamicMotionVectorUV(
		const glm::vec3& currWorldPos,
		const glm::vec3& prevWorldPos,
		const glm::mat4& currUnjitteredVP,
		const glm::mat4& prevUnjitteredVP)
	{
		const glm::vec4 currClip = currUnjitteredVP * glm::vec4(currWorldPos, 1.0f);
		const glm::vec4 prevClip = prevUnjitteredVP * glm::vec4(prevWorldPos, 1.0f);
		if (currClip.w <= 1e-5f || prevClip.w <= 1e-5f)
			return glm::vec2(0.0f);
		const glm::vec2 currUV = (glm::vec2(currClip.x, currClip.y) / currClip.w) * 0.5f + 0.5f;
		const glm::vec2 prevUV = (glm::vec2(prevClip.x, prevClip.y) / prevClip.w) * 0.5f + 0.5f;
		return currUV - prevUV;
	}

	glm::vec2 LightingPostProcessMath::ComputeDilatedTaaReprojectionUV(
		const glm::vec2& centerUV, const glm::vec2& closestUV, float closestDepth,
		const glm::mat4& unjitteredInvProj, const glm::mat4& invView,
		const glm::mat4& prevUnjitteredViewProj, bool glDepthConvention)
	{
		const float safeDepth = std::min(std::max(closestDepth, 0.0f), 0.9999f);
		const float ndcZ = glDepthConvention ? (safeDepth * 2.0f - 1.0f) : safeDepth;
		const glm::vec4 clip(closestUV.x * 2.0f - 1.0f, closestUV.y * 2.0f - 1.0f, ndcZ, 1.0f);
		const glm::vec4 vp = unjitteredInvProj * clip;
		const glm::vec3 viewPos = glm::vec3(vp) / std::max(std::abs(vp.w), 1e-6f);
		const glm::vec3 worldPos = glm::vec3(invView * glm::vec4(viewPos, 1.0f));
		const glm::vec4 prevClip = prevUnjitteredViewProj * glm::vec4(worldPos, 1.0f);
		if (prevClip.w <= 1e-4f)
			return glm::vec2(-10.0f, -10.0f);
		const glm::vec2 prevClosestUV = (glm::vec2(prevClip) / prevClip.w) * 0.5f + 0.5f;
		const glm::vec2 velocityUV = closestUV - prevClosestUV;
		return centerUV - velocityUV;
	}

	glm::vec3 LightingPostProcessMath::EvaluateFroxelDDGIInScattering(
		const glm::vec3& worldPos, const glm::vec3& baseAmbientFog,
		const GIBakeResult& bakedGI, float* outSkyVisibility)
	{
		float skyVis = 1.0f;
		glm::vec3 giIrr(0.0f);
		if (!bakedGI.Volumes.empty() && !bakedGI.Probes.empty())
		{
			// Sample isotropic 6-axis average irradiance and sky visibility from the baked DDGI grid
			const glm::vec3 dirs[6] = {
				{ 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
				{ 0.0f, 1.0f, 0.0f }, {  0.0f,-1.0f, 0.0f },
				{ 0.0f, 0.0f, 1.0f }, {  0.0f, 0.0f,-1.0f }
			};
			float skySum = 0.0f;
			float upSky = 1.0f;
			for (int d = 0; d < 6; ++d)
			{
				float dirSky = 1.0f;
				giIrr += GIProbeSolver::SampleBakedIrradiance(bakedGI, worldPos, dirs[d], &dirSky);
				skySum += dirSky;
				if (d == 2)
					upSky = dirSky;
			}
			giIrr *= (1.0f / 6.0f);
			skyVis = std::clamp(0.55f * upSky + 0.45f * (skySum * (1.0f / 6.0f)), 0.0f, 1.0f);
		}
		if (outSkyVisibility)
			*outSkyVisibility = skyVis;
		const glm::vec3 safeAmbient = glm::max(baseAmbientFog, glm::vec3(0.0f));
		return safeAmbient * glm::mix(0.18f, 1.0f, skyVis) + glm::max(giIrr, glm::vec3(0.0f)) * 0.42f;
	}

	void LightingPostProcessMath::GetReflectionProbeFaceBasis(uint32_t faceIndex, glm::vec3& outForward, glm::vec3& outUp, glm::vec3& outRight)
	{
		switch (faceIndex % 6u)
		{
			case 0u: outForward = {  1.0f,  0.0f,  0.0f }; outUp = { 0.0f,  1.0f,  0.0f }; outRight = {  0.0f, 0.0f,  1.0f }; break;
			case 1u: outForward = { -1.0f,  0.0f,  0.0f }; outUp = { 0.0f,  1.0f,  0.0f }; outRight = {  0.0f, 0.0f, -1.0f }; break;
			case 2u: outForward = {  0.0f,  1.0f,  0.0f }; outUp = { 0.0f,  0.0f,  1.0f }; outRight = {  1.0f, 0.0f,  0.0f }; break;
			case 3u: outForward = {  0.0f, -1.0f,  0.0f }; outUp = { 0.0f,  0.0f, -1.0f }; outRight = {  1.0f, 0.0f,  0.0f }; break;
			case 4u: outForward = {  0.0f,  0.0f,  1.0f }; outUp = { 0.0f,  1.0f,  0.0f }; outRight = { -1.0f, 0.0f,  0.0f }; break;
			default: outForward = {  0.0f,  0.0f, -1.0f }; outUp = { 0.0f,  1.0f,  0.0f }; outRight = {  1.0f, 0.0f,  0.0f }; break;
		}
	}

	void LightingPostProcessMath::RequestReflectionProbeRecapture()
	{
		s_ReflectionRecaptureRequested.store(true, std::memory_order_release);
	}

	bool LightingPostProcessMath::ConsumeReflectionProbeRecaptureRequest()
	{
		return s_ReflectionRecaptureRequested.exchange(false, std::memory_order_acq_rel);
	}

	void LightingPostProcessMath::ReportReflectionProbeCaptured(uint32_t faceRes)
	{
		s_ReflectionCaptureFaceRes.store(faceRes, std::memory_order_relaxed);
		s_ReflectionCaptureReady.store(true, std::memory_order_relaxed);
		s_ReflectionCaptureGeneration.fetch_add(1u, std::memory_order_acq_rel);
	}

	void LightingPostProcessMath::GetReflectionProbeStatus(uint32_t& outGeneration, uint32_t& outFaceRes, bool& outReady)
	{
		outGeneration = s_ReflectionCaptureGeneration.load(std::memory_order_acquire);
		outFaceRes = s_ReflectionCaptureFaceRes.load(std::memory_order_relaxed);
		outReady = s_ReflectionCaptureReady.load(std::memory_order_relaxed);
	}

	glm::vec3 LightingPostProcessMath::EvaluateSssssBilateralWeight(float tapOffsetWorld, float depthDeltaMeters, float scatterRadius)
	{
		const float r = std::clamp(scatterRadius, 0.0f, 1.0f);
		const float absTap = std::abs(tapOffsetWorld);
		const float absDepth = std::abs(depthDeltaMeters);
		const float depthWeight = std::exp(-absDepth * 45.0f);
		if (r <= 1e-4f)
			return (absTap <= 1e-6f) ? glm::vec3(depthWeight) : glm::vec3(0.0f);
		const glm::vec3 sigma = glm::vec3(0.018f, 0.010f, 0.005f) * r;
		const glm::vec3 u = glm::vec3(absTap) / sigma;
		return glm::exp(-0.5f * u * u) * depthWeight;
	}

	glm::vec3 LightingPostProcessGraph::EvaluateSssssBilateralWeight(float tapOffsetWorld, float depthDeltaMeters, float scatterRadius)
	{
		return LightingPostProcessMath::EvaluateSssssBilateralWeight(tapOffsetWorld, depthDeltaMeters, scatterRadius);
	}

	float LightingPostProcessMath::ComputeSssssUvStep(float projFocalScale, float linearDepthMeters,
		float scatterRadius, float maxUvStep, bool isOrthographic)
	{
		const float radius = std::clamp(scatterRadius, 0.0f, 1.0f);
		if (radius <= 1e-4f)
			return 0.0f;
		const float worldRadius = 0.018f * radius;
		const float focal = std::fabs(projFocalScale);
		float uvPerMeter = 0.0f;
		if (focal > 1e-4f)
			uvPerMeter = isOrthographic ? (0.5f * focal) : (0.5f * focal / std::max(linearDepthMeters, 0.05f));
		else
			uvPerMeter = 1.0f / std::max(linearDepthMeters, 0.15f);
		return std::min(worldRadius * uvPerMeter, std::max(0.0f, maxUvStep));
	}

	float LightingPostProcessMath::EvaluateSssssHighlightWeight(float centerLuma, float sampleLuma)
	{
		const float cLuma = std::max(0.0f, centerLuma);
		const float sLuma = std::max(0.0f, sampleLuma);
		const float lumaDiff = std::fabs(std::log2(1.0f + sLuma) - std::log2(1.0f + cLuma));
		const float lumaWeight = std::exp(-lumaDiff * lumaDiff * 0.85f);
		const float specularExcess = std::max(sLuma - std::max(cLuma * 1.75f, 1.5f), 0.0f);
		const float highlightGuard = 1.0f / (1.0f + specularExcess * specularExcess * 2.0f);
		return lumaWeight * highlightGuard;
	}
	void LightingPostProcessGraph::EnsureBrdfLut()
	{
		if (m_BrdfLutTexture || !m_Device)
			return;
		Rhi::TextureDesc lutDesc;
		lutDesc.Type = Rhi::TextureType::Texture2D;
		lutDesc.Format = Rhi::Format::R32G32_SFLOAT;
		lutDesc.Extent = { kBrdfLutSize, kBrdfLutSize, 1 };
		lutDesc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
		lutDesc.DebugName = "LightingPostProcess.BrdfLut";
		m_BrdfLutTexture = m_Device->CreateTexture(lutDesc);
		if (!m_BrdfLutTexture)
			return;
		std::vector<float> lutData(static_cast<size_t>(kBrdfLutSize) * kBrdfLutSize * 2u, 0.0f);
		for (uint32_t y = 0; y < kBrdfLutSize; ++y)
		{
			const float roughness = (static_cast<float>(y) + 0.5f) / static_cast<float>(kBrdfLutSize);
			for (uint32_t x = 0; x < kBrdfLutSize; ++x)
			{
				const float nDotV = (static_cast<float>(x) + 0.5f) / static_cast<float>(kBrdfLutSize);
				const glm::vec2 sample = LightingPostProcessMath::IntegrateBrdfLutSample(nDotV, roughness, 64u);
				const size_t i = (static_cast<size_t>(y) * kBrdfLutSize + x) * 2u;
				lutData[i + 0] = sample.x;
				lutData[i + 1] = sample.y;
			}
		}
		m_BrdfLutTexture->SetData(lutData.data(), lutData.size() * sizeof(float));
	}

	void LightingPostProcessGraph::ResetTemporalHistory()
	{
		m_HiZHistoryValid = false;
		m_DepthHistoryValid = false;
		m_SsgiHistoryValid = false;
		m_SsrHistoryValid = false;
		m_VolHistoryValid = false;
		m_TaaHistoryValid = false;
		m_ExposureHistoryValid = false;
		m_FroxelHistoryValid = false;
	}

	void LightingPostProcessGraph::Init(const Rhi::Handle<Rhi::Device>& device)
	{
		if (m_Initialized && m_Device == device)
			return;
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

		Rhi::TextureDesc neutralExpDesc;
		neutralExpDesc.Type = Rhi::TextureType::Texture2D;
		neutralExpDesc.Format = Rhi::Format::R32G32_SFLOAT;
		neutralExpDesc.Extent = { 1, 1, 1 };
		neutralExpDesc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
		neutralExpDesc.DebugName = "LightingPostProcess.NeutralExposureDummy";
		m_NeutralExposureDummy = m_Device->CreateTexture(neutralExpDesc);
		if (m_NeutralExposureDummy)
		{
			const float neutralExp[2] = { std::log2(0.18f), 1.0f };
			m_NeutralExposureDummy->SetData(neutralExp, sizeof(neutralExp));
		}

		Rhi::TextureDesc noVelDesc = neutralExpDesc;
		noVelDesc.DebugName = "LightingPostProcess.NoVelocityDummy";
		m_NoVelocityDummyTexture = m_Device->CreateTexture(noVelDesc);
		if (m_NoVelocityDummyTexture)
		{
			const float sentinel[2] = { -10.0f, -10.0f };
			m_NoVelocityDummyTexture->SetData(sentinel, sizeof(sentinel));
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
		for (uint32_t b = 1; b <= 13; ++b)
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

		Rhi::DescriptorSetLayoutDesc envDsl;
		envDsl.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer,
			Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		for (uint32_t b = 1; b <= 6; ++b)
		{
			envDsl.Bindings.push_back({ b, Rhi::DescriptorType::CombinedImageSampler,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
		}
		envDsl.DebugName = "LightingPostProcess.EnvPrefilterLayout";
		m_EnvPrefilterLayout = m_Device->CreateDescriptorSetLayout(envDsl);

		auto makeSingleColorPass = [&](Rhi::Format format, Rhi::LoadOp loadOp, const char* name,
			Rhi::SampleCount samples = Rhi::SampleCount::Count1)
		{
			Rhi::RenderPassDesc rp;
			Rhi::RenderPassAttachment att;
			att.Format = format;
			att.Samples = samples;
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

		m_AoRenderPass = makeSingleColorPass(Rhi::Format::R16G16B16A16_SFLOAT, Rhi::LoadOp::DontCare, "LightingPostProcess.AoPass");
		m_HiZRenderPass = makeSingleColorPass(Rhi::Format::R32G32_SFLOAT, Rhi::LoadOp::DontCare, "LightingPostProcess.HiZPass");
		m_HdrSinglePass = makeSingleColorPass(Rhi::Format::R16G16B16A16_SFLOAT, Rhi::LoadOp::DontCare, "LightingPostProcess.HdrSinglePass");
		m_BloomUpsampleRenderPass = makeSingleColorPass(Rhi::Format::R16G16B16A16_SFLOAT, Rhi::LoadOp::Load, "LightingPostProcess.BloomUpPass");
		m_CompositeRenderPass = makeSingleColorPass(Rhi::Format::R8G8B8A8_UNORM, Rhi::LoadOp::DontCare,
			"LightingPostProcess.CompositePass", static_cast<Rhi::SampleCount>(RenderSettings::Msaa()));

		{
			Rhi::DescriptorSetLayoutDesc depthResolveDsl;
			depthResolveDsl.Bindings.push_back({ 14, Rhi::DescriptorType::SampledImage,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			depthResolveDsl.DebugName = "LightingPostProcess.DepthResolveLayout";
			m_DepthResolveLayout = m_Device->CreateDescriptorSetLayout(depthResolveDsl);

			Rhi::RenderPassDesc depthRp;
			Rhi::RenderPassAttachment depthAtt;
			depthAtt.Format = Rhi::Format::D24_UNORM_S8_UINT;
			depthAtt.Samples = Rhi::SampleCount::Count1;
			depthAtt.Load = Rhi::LoadOp::Clear;
			depthAtt.Store = Rhi::StoreOp::Store;
			depthAtt.InitialLayout = Rhi::AttachmentLayout::Undefined;
			depthAtt.FinalLayout = Rhi::AttachmentLayout::DepthStencilAttachment;
			depthAtt.Clear.IsDepthStencil = true;
			depthAtt.Clear.DepthStencil.Depth = 1.0f;
			depthAtt.Clear.DepthStencil.Stencil = 0;
			depthRp.Attachments = { depthAtt };
			Rhi::SubpassDesc depthSub;
			depthSub.DepthStencilAttachment = { 0, Rhi::AttachmentLayout::DepthStencilAttachment };
			depthRp.Subpasses = { depthSub };
			depthRp.DebugName = "LightingPostProcess.DepthResolvePass";
			m_DepthResolvePass = m_Device->CreateRenderPass(depthRp);
		}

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
			m_DepthResolveSets[f] = m_DepthResolveLayout ? m_Device->CreateDescriptorSet(m_DepthResolveLayout) : nullptr;
			m_VolumetricUniformBuffers[f] = m_Device->CreateBuffer(volUboDesc);
			m_VolumetricDescriptorSets[f] = m_Device->CreateDescriptorSet(m_VolumetricPassLayout);
			for (uint32_t i = 0; i < kMaxPassUbosPerFrame; ++i)
			{
				m_UniformBuffers[f][i] = m_Device->CreateBuffer(uboDesc);
				m_DescriptorSets[f][i] = m_Device->CreateDescriptorSet(m_PassLayout);
			}
		}

		Rhi::BufferDesc envUboDesc;
		envUboDesc.Size = sizeof(glm::vec4);
		envUboDesc.Usage = Rhi::BufferUsageUniform;
		envUboDesc.Memory = Rhi::MemoryHint::HostVisible;
		envUboDesc.DebugName = "LightingPostProcess.EnvPrefilterUBO";
		m_EnvPrefilterUbo = m_Device->CreateBuffer(envUboDesc);

		Rhi::TextureDesc envAtlasDesc;
		envAtlasDesc.Type = Rhi::TextureType::Texture2D;
		envAtlasDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
		envAtlasDesc.Extent = { 384u, 256u, 1u };
		envAtlasDesc.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
		envAtlasDesc.DebugName = "LightingPostProcess.EnvPmremAtlas";
		m_EnvPrefilterAtlas = m_Device->CreateTexture(envAtlasDesc);
		if (m_EnvPrefilterAtlas && m_HdrSinglePass)
		{
			Rhi::FramebufferDesc envFbDesc;
			envFbDesc.RenderPass = m_HdrSinglePass;
			envFbDesc.Extent = { 384u, 256u };
			envFbDesc.Attachments = { m_EnvPrefilterAtlas };
			envFbDesc.DebugName = "LightingPostProcess.EnvPmremAtlasFB";
			m_EnvPrefilterFramebuffer = m_Device->CreateFramebuffer(envFbDesc);
		}
		for (uint32_t f = 0; f < kFramesInFlight; ++f)
		{
			m_EnvPrefilterSets[f] = m_Device->CreateDescriptorSet(m_EnvPrefilterLayout);
		}
		m_EnvPrefilterReady = false;

		// Hillaire (2020) Physical Sky Atmosphere LUT resources
		{
			Rhi::DescriptorSetLayoutDesc skyDsl;
			skyDsl.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			skyDsl.Bindings.push_back({ 1, Rhi::DescriptorType::CombinedImageSampler, Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			skyDsl.Bindings.push_back({ 2, Rhi::DescriptorType::CombinedImageSampler, Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			skyDsl.DebugName = "LightingPostProcess.SkyAtmoLayout";
			m_SkyAtmoLayout = m_Device->CreateDescriptorSetLayout(skyDsl);

			Rhi::BufferDesc skyUboDesc;
			skyUboDesc.Size = sizeof(SkyAtmosphereUniforms);
			skyUboDesc.Usage = Rhi::BufferUsageUniform;
			skyUboDesc.Memory = Rhi::MemoryHint::HostVisible;
			skyUboDesc.DebugName = "LightingPostProcess.SkyAtmoUBO";
			m_SkyAtmoUbo = m_Device->CreateBuffer(skyUboDesc);

			auto makeLut = [&](uint32_t w, uint32_t h, const char* name, Rhi::Handle<Rhi::Texture>& tex, Rhi::Handle<Rhi::Framebuffer>& fb)
			{
				Rhi::TextureDesc td;
				td.Type = Rhi::TextureType::Texture2D;
				td.Format = Rhi::Format::R16G16B16A16_SFLOAT;
				td.Extent = { w, h, 1u };
				td.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
				td.DebugName = name;
				tex = m_Device->CreateTexture(td);
				if (tex && m_HdrSinglePass)
				{
					Rhi::FramebufferDesc fbd;
					fbd.RenderPass = m_HdrSinglePass;
					fbd.Extent = { w, h };
					fbd.Attachments = { tex };
					fbd.DebugName = std::string(name) + ".FB";
					fb = m_Device->CreateFramebuffer(fbd);
				}
			};
			makeLut(256u, 64u, "LightingPostProcess.SkyTransmittanceLut", m_TransmittanceLut, m_TransmittanceFb);
			makeLut(32u, 32u, "LightingPostProcess.SkyMultiScatterLut", m_MultiScatterLut, m_MultiScatterFb);
			makeLut(192u, 108u, "LightingPostProcess.SkyViewLut", m_SkyViewLut, m_SkyViewFb);

			for (uint32_t f = 0; f < kFramesInFlight; ++f)
			{
				m_SkyAtmoTransSets[f] = m_Device->CreateDescriptorSet(m_SkyAtmoLayout);
				m_SkyAtmoMsSets[f] = m_Device->CreateDescriptorSet(m_SkyAtmoLayout);
				m_SkyAtmoViewSets[f] = m_Device->CreateDescriptorSet(m_SkyAtmoLayout);
			}
			m_StaticSkyLutsReady = false;
			m_SkyViewLutReady = false;
		}

		// True 160x90x64 3D Froxel Volumetric Fog compute + resolve resources
		{
			Rhi::DescriptorSetLayoutDesc fCompDsl;
			fCompDsl.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			fCompDsl.Bindings.push_back({ 1, Rhi::DescriptorType::StorageImage, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			fCompDsl.Bindings.push_back({ 2, Rhi::DescriptorType::CombinedImageSampler, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			fCompDsl.Bindings.push_back({ 3, Rhi::DescriptorType::CombinedImageSampler, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			fCompDsl.Bindings.push_back({ 4, Rhi::DescriptorType::CombinedImageSampler, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			fCompDsl.Bindings.push_back({ 5, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			fCompDsl.Bindings.push_back({ 6, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			fCompDsl.Bindings.push_back({ 7, Rhi::DescriptorType::StorageBuffer, Rhi::ShaderStageFlag(Rhi::ShaderStage::Compute), 1 });
			fCompDsl.DebugName = "LightingPostProcess.FroxelComputeLayout";
			m_FroxelComputeLayout = m_Device->CreateDescriptorSetLayout(fCompDsl);

			Rhi::BufferDesc defGiVolDesc;
			defGiVolDesc.Size = sizeof(GpuGIProbeVolume);
			defGiVolDesc.Usage = Rhi::BufferUsageStorage;
			defGiVolDesc.Memory = Rhi::MemoryHint::HostVisible;
			defGiVolDesc.DebugName = "LightingPostProcess.DefaultGIProbeVolumes";
			m_DefaultGIProbeVolumesBuffer = m_Device->CreateBuffer(defGiVolDesc);
			if (m_DefaultGIProbeVolumesBuffer)
			{
				const GpuGIProbeVolume zeroVol {};
				m_DefaultGIProbeVolumesBuffer->SetData(&zeroVol, sizeof(zeroVol));
			}

			Rhi::BufferDesc defGiGridDesc;
			defGiGridDesc.Size = sizeof(GpuGIProbeIrradiance);
			defGiGridDesc.Usage = Rhi::BufferUsageStorage;
			defGiGridDesc.Memory = Rhi::MemoryHint::HostVisible;
			defGiGridDesc.DebugName = "LightingPostProcess.DefaultGIProbeGrid";
			m_DefaultGIProbeGridBuffer = m_Device->CreateBuffer(defGiGridDesc);
			if (m_DefaultGIProbeGridBuffer)
			{
				const GpuGIProbeIrradiance zeroProbe {};
				m_DefaultGIProbeGridBuffer->SetData(&zeroProbe, sizeof(zeroProbe));
			}

			Rhi::DescriptorSetLayoutDesc fResDsl;
			fResDsl.Bindings.push_back({ 0, Rhi::DescriptorType::UniformBuffer,
				Rhi::ShaderStageFlag(Rhi::ShaderStage::Vertex) | Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			fResDsl.Bindings.push_back({ 1, Rhi::DescriptorType::CombinedImageSampler, Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			fResDsl.Bindings.push_back({ 2, Rhi::DescriptorType::CombinedImageSampler, Rhi::ShaderStageFlag(Rhi::ShaderStage::Fragment), 1 });
			fResDsl.DebugName = "LightingPostProcess.FroxelResolveLayout";
			m_FroxelResolveLayout = m_Device->CreateDescriptorSetLayout(fResDsl);

			Rhi::TextureDesc dummy3dDesc;
			dummy3dDesc.Type = Rhi::TextureType::Texture3D;
			dummy3dDesc.Format = Rhi::Format::R32G32B32A32_SFLOAT;
			dummy3dDesc.Extent = { 1u, 1u, 1u };
			dummy3dDesc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
			dummy3dDesc.DebugName = "LightingPostProcess.BlackDummy3D";
			m_BlackDummy3D = m_Device->CreateTexture(dummy3dDesc);
			if (m_BlackDummy3D)
			{
				const float z[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				m_BlackDummy3D->SetData(z, sizeof(z));
			}

			Rhi::TextureDesc froxelDesc;
			froxelDesc.Type = Rhi::TextureType::Texture3D;
			froxelDesc.Format = Rhi::Format::R16G16B16A16_SFLOAT;
			froxelDesc.Extent = { kFroxelX, kFroxelY, kFroxelZ };
			froxelDesc.Usage = Rhi::TextureUsageStorage | Rhi::TextureUsageSampled;
			froxelDesc.DebugName = "LightingPostProcess.FroxelScatter0";
			m_FroxelScatterVolumes[0] = m_Device->CreateTexture(froxelDesc);
			froxelDesc.DebugName = "LightingPostProcess.FroxelScatter1";
			m_FroxelScatterVolumes[1] = m_Device->CreateTexture(froxelDesc);
			froxelDesc.DebugName = "LightingPostProcess.FroxelIntegrated";
			m_FroxelIntegratedVolume = m_Device->CreateTexture(froxelDesc);

			Rhi::BufferDesc fUboDesc;
			fUboDesc.Size = sizeof(FroxelVolumetricUniforms);
			fUboDesc.Usage = Rhi::BufferUsageUniform;
			fUboDesc.Memory = Rhi::MemoryHint::HostVisible;
			fUboDesc.DebugName = "LightingPostProcess.FroxelUBO";

			Rhi::BufferDesc fResUboDesc;
			fResUboDesc.Size = sizeof(FroxelResolveUniforms);
			fResUboDesc.Usage = Rhi::BufferUsageUniform;
			fResUboDesc.Memory = Rhi::MemoryHint::HostVisible;
			fResUboDesc.DebugName = "LightingPostProcess.FroxelResolveUBO";

			for (uint32_t f = 0; f < kFramesInFlight; ++f)
			{
				m_FroxelUniformBuffers[f] = m_Device->CreateBuffer(fUboDesc);
				m_FroxelResolveUbos[f] = m_Device->CreateBuffer(fResUboDesc);
				m_FroxelInjectSets[f] = m_Device->CreateDescriptorSet(m_FroxelComputeLayout);
				m_FroxelIntegrateSets[f] = m_Device->CreateDescriptorSet(m_FroxelComputeLayout);
				m_FroxelResolveSets[f] = m_Device->CreateDescriptorSet(m_FroxelResolveLayout);
			}
		}

		ResetTemporalHistory();
		EnsurePipelines();
		m_Initialized = true;
	}

	void LightingPostProcessGraph::Shutdown()
	{
		DestroyTargets();
		m_HiZInitPipeline = nullptr;
		m_HiZDownsamplePipeline = nullptr;
		m_GtaoPipeline = nullptr;
		m_AoDenoisePipeline = nullptr;
		m_SsgiPipeline = nullptr;
		m_SsgiDenoisePipeline = nullptr;
		m_SsrPipeline = nullptr;
		m_SsrDenoisePipeline = nullptr;
		m_TemporalIndirectPipeline = nullptr;
		m_SssssHorizPipeline = nullptr;
		m_SssssVertPipeline = nullptr;
		m_DepthResolvePipeline = nullptr;
		m_ResolveHdrPipeline = nullptr;
		m_TaaResolvePipeline = nullptr;
		m_CopyDepthPipeline = nullptr;
		m_LumaDownsamplePipeline = nullptr;
		m_LumaReducePipeline = nullptr;
		m_LumaAdaptPipeline = nullptr;
		m_BloomPrefilterPipeline = nullptr;
		m_BloomDownsamplePipeline = nullptr;
		m_BloomUpsamplePipeline = nullptr;
		m_VolumetricPipeline = nullptr;
		m_CompositePipeline = nullptr;
		m_EnvPrefilterPipeline = nullptr;
		m_AoRenderPass = nullptr;
		m_HiZRenderPass = nullptr;
		m_HdrSinglePass = nullptr;
		m_BloomUpsampleRenderPass = nullptr;
		m_CompositeRenderPass = nullptr;
		m_DepthResolvePass = nullptr;
		m_DepthResolveLayout = nullptr;
		m_PassLayout = nullptr;
		m_VolumetricPassLayout = nullptr;
		m_EnvPrefilterLayout = nullptr;
		m_EnvPrefilterFramebuffer = nullptr;
		m_EnvPrefilterAtlas = nullptr;
		m_EnvPrefilterUbo = nullptr;
		m_EnvPrefilterReady = false;
		m_TransmittanceLutPipeline = nullptr;
		m_MultiScatterLutPipeline = nullptr;
		m_SkyViewLutPipeline = nullptr;
		m_TransmittanceFb = nullptr;
		m_MultiScatterFb = nullptr;
		m_SkyViewFb = nullptr;
		m_TransmittanceLut = nullptr;
		m_MultiScatterLut = nullptr;
		m_SkyViewLut = nullptr;
		m_SkyAtmoUbo = nullptr;
		m_SkyAtmoLayout = nullptr;
		m_StaticSkyLutsReady = false;
		m_SkyViewLutReady = false;
		m_FroxelInjectPipeline = nullptr;
		m_FroxelIntegratePipeline = nullptr;
		m_FroxelResolvePipeline = nullptr;
		m_FroxelScatterVolumes[0] = nullptr;
		m_FroxelScatterVolumes[1] = nullptr;
		m_FroxelIntegratedVolume = nullptr;
		m_BlackDummy3D = nullptr;
		m_DefaultGIProbeVolumesBuffer = nullptr;
		m_DefaultGIProbeGridBuffer = nullptr;
		m_FroxelHistoryValid = false;
		m_FroxelComputeLayout = nullptr;
		m_FroxelResolveLayout = nullptr;
		for (uint32_t f = 0; f < kFramesInFlight; ++f)
		{
			m_SkyAtmoTransSets[f] = nullptr;
			m_SkyAtmoMsSets[f] = nullptr;
			m_SkyAtmoViewSets[f] = nullptr;
			m_FroxelUniformBuffers[f] = nullptr;
			m_FroxelResolveUbos[f] = nullptr;
			m_FroxelInjectSets[f] = nullptr;
			m_FroxelIntegrateSets[f] = nullptr;
			m_FroxelResolveSets[f] = nullptr;
		}
		m_LinearClampSampler = nullptr;
		m_NearestClampSampler = nullptr;
		m_BlackDummyTexture = nullptr;
		m_BrdfLutTexture = nullptr;
		m_NeutralVolumetricDummy = nullptr;
		m_NeutralExposureDummy = nullptr;
		m_NoVelocityDummyTexture = nullptr;
		m_QuadVertexBuffer = nullptr;
		m_QuadIndexBuffer = nullptr;
		for (uint32_t f = 0; f < kFramesInFlight; ++f)
		{
			m_DepthResolveSets[f] = nullptr;
			m_VolumetricUniformBuffers[f] = nullptr;
			m_VolumetricDescriptorSets[f] = nullptr;
			m_EnvPrefilterSets[f] = nullptr;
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

		auto buildFullscreenPipeline = [&](const char* shaderPath, const char* psEntry,
			const Rhi::Handle<Rhi::RenderPass>& pass, bool additiveBlend, const char* debugName) -> Rhi::Handle<Rhi::Pipeline>
		{
			if (!pass)
				return nullptr;
			Rhi::ShaderStageSource vs, fs;
			std::string err;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, shaderPath, "VSMain", "vs_6_0", vs, &err))
			{
				WLD_CORE_ERROR("[LightingPostProcess] Failed to compile VS {0}: {1}", shaderPath, err);
				return nullptr;
			}
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, shaderPath, psEntry, "ps_6_0", fs, &err))
			{
				WLD_CORE_ERROR("[LightingPostProcess] Failed to compile PS {0}::{1}: {2}", shaderPath, psEntry, err);
				return nullptr;
			}

			Rhi::ShaderDesc shaderDesc;
			shaderDesc.DebugName = debugName;
			shaderDesc.Stages = { std::move(vs), std::move(fs) };
			auto shader = m_Device->CreateShader(shaderDesc);
			if (!shader)
				return nullptr;

			Rhi::PipelineDesc pipeDesc;
			pipeDesc.DebugName = debugName;
			pipeDesc.Shader = shader;
			pipeDesc.RenderPass = pass;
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
			pipeDesc.Samples = pass->GetDesc().Attachments.front().Samples;

			Rhi::BlendAttachmentState blend;
			if (additiveBlend)
			{
				blend.BlendEnable = true;
				blend.SrcColor = Rhi::BlendFactor::One;
				blend.DstColor = Rhi::BlendFactor::One;
				blend.ColorOp = Rhi::BlendOp::Add;
				blend.SrcAlpha = Rhi::BlendFactor::One;
				blend.DstAlpha = Rhi::BlendFactor::One;
				blend.AlphaOp = Rhi::BlendOp::Add;
			}
			pipeDesc.Blends = { blend };
			return m_Device->CreatePipeline(pipeDesc);
		};

		if (!m_HiZInitPipeline)
			m_HiZInitPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingHiZ.slang", "PSHiZInit", m_HiZRenderPass, false, "LightingPostProcess.HiZInit");
		if (!m_HiZDownsamplePipeline)
			m_HiZDownsamplePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingHiZ.slang", "PSHiZDownsample", m_HiZRenderPass, false, "LightingPostProcess.HiZDownsample");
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
		if (!m_TemporalIndirectPipeline)
			m_TemporalIndirectPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingTemporal.slang", "PSTemporalIndirect", m_HdrSinglePass, false, "LightingPostProcess.TemporalIndirect");
		if (!m_SssssHorizPipeline)
			m_SssssHorizPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingSSSSS.slang", "PSSssssHorizontal", m_HdrSinglePass, false, "LightingPostProcess.SssssHorizontal");
		if (!m_SssssVertPipeline)
			m_SssssVertPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingSSSSS.slang", "PSSssssVertical", m_HdrSinglePass, false, "LightingPostProcess.SssssVertical");
		if (!m_DepthResolvePipeline && m_DepthResolveLayout && m_DepthResolvePass)
		{
			Rhi::ShaderStageSource vsStage, fsStage;
			std::string err;
			if (ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, "assets/shaders/PostProcess/LightingSSSSS.slang", "VSMain", "vs_6_0", vsStage, &err) &&
			    ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, "assets/shaders/PostProcess/LightingSSSSS.slang", "PSDepthResolve", "ps_6_0", fsStage, &err))
			{
				Rhi::ShaderDesc sd;
				sd.DebugName = "LightingPostProcess.DepthResolve";
				sd.Stages = { std::move(vsStage), std::move(fsStage) };
				if (auto shader = m_Device->CreateShader(sd))
				{
					Rhi::PipelineDesc pd;
					pd.DebugName = "LightingPostProcess.DepthResolve";
					pd.Shader = shader;
					pd.RenderPass = m_DepthResolvePass;
					pd.DescriptorSetLayouts = { m_DepthResolveLayout };
					pd.VertexBindings = { { 0, sizeof(float) * 4, false } };
					pd.VertexAttributes = {
						{ 0, 0, Rhi::Format::R32G32_SFLOAT, 0 },
						{ 1, 0, Rhi::Format::R32G32_SFLOAT, sizeof(float) * 2 },
					};
					pd.Topology = Rhi::PrimitiveTopology::TriangleList;
					pd.Cull = Rhi::CullMode::None;
					pd.DepthStencil.DepthTest = true;
					pd.DepthStencil.DepthWrite = true;
					pd.DepthStencil.DepthCompare = Rhi::CompareOp::Always;
					pd.Samples = Rhi::SampleCount::Count1;
					m_DepthResolvePipeline = m_Device->CreatePipeline(pd);
				}
			}
			else
			{
				WLD_CORE_ERROR("[LightingPostProcess] Failed to compile DepthResolve shader: {0}", err);
			}
		}
		if (!m_ResolveHdrPipeline)
			m_ResolveHdrPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingComposite.slang", "PSResolveHdr", m_HdrSinglePass, false, "LightingPostProcess.ResolveHdr");
		if (!m_TaaResolvePipeline)
			m_TaaResolvePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingTemporal.slang", "PSTaaResolve", m_HdrSinglePass, false, "LightingPostProcess.TaaResolve");
		if (!m_CopyDepthPipeline)
			m_CopyDepthPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingTemporal.slang", "PSCopyDepth", m_HiZRenderPass, false, "LightingPostProcess.CopyDepth");
		if (!m_LumaDownsamplePipeline)
			m_LumaDownsamplePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingAutoExposure.slang", "PSLumaDownsample", m_HiZRenderPass, false, "LightingPostProcess.LumaDownsample");
		if (!m_LumaReducePipeline)
			m_LumaReducePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingAutoExposure.slang", "PSLumaReduce", m_HiZRenderPass, false, "LightingPostProcess.LumaReduce");
		if (!m_LumaAdaptPipeline)
			m_LumaAdaptPipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingAutoExposure.slang", "PSLumaAdapt", m_HiZRenderPass, false, "LightingPostProcess.LumaAdapt");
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
		if (!m_EnvPrefilterPipeline && m_EnvPrefilterLayout && m_HdrSinglePass)
		{
			Rhi::ShaderStageSource vs, fs;
			std::string err;
			if (ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, "assets/shaders/PostProcess/LightingEnvPrefilter.slang", "VSMain", "vs_6_0", vs, &err) &&
			    ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, "assets/shaders/PostProcess/LightingEnvPrefilter.slang", "PSMain", "ps_6_0", fs, &err))
			{
				Rhi::ShaderDesc sd;
				sd.DebugName = "LightingPostProcess.EnvPrefilter";
				sd.Stages = { std::move(vs), std::move(fs) };
				if (auto shader = m_Device->CreateShader(sd))
				{
					Rhi::PipelineDesc pd;
					pd.DebugName = "LightingPostProcess.EnvPrefilter";
					pd.Shader = shader;
					pd.RenderPass = m_HdrSinglePass;
					pd.DescriptorSetLayouts = { m_EnvPrefilterLayout };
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
					m_EnvPrefilterPipeline = m_Device->CreatePipeline(pd);
				}
			}
			else
			{
				WLD_CORE_ERROR("[LightingPostProcess] Failed to compile EnvPrefilter shader: {0}", err);
			}
		}
		auto buildCustomLayoutPipe = [&](const char* shaderPath, const char* psEntry,
			const Rhi::Handle<Rhi::DescriptorSetLayout>& layout, const Rhi::Handle<Rhi::RenderPass>& pass,
			const char* debugName) -> Rhi::Handle<Rhi::Pipeline>
		{
			if (!layout || !pass) return nullptr;
			Rhi::ShaderStageSource vs, fs;
			std::string err;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Vertex, shaderPath, "VSMain", "vs_6_0", vs, &err) ||
			    !ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Fragment, shaderPath, psEntry, "ps_6_0", fs, &err))
			{
				WLD_CORE_ERROR("[LightingPostProcess] Failed to compile {0}::{1}: {2}", shaderPath, psEntry, err);
				return nullptr;
			}
			Rhi::ShaderDesc sd;
			sd.DebugName = debugName;
			sd.Stages = { std::move(vs), std::move(fs) };
			auto shader = m_Device->CreateShader(sd);
			if (!shader) return nullptr;
			Rhi::PipelineDesc pd;
			pd.DebugName = debugName;
			pd.Shader = shader;
			pd.RenderPass = pass;
			pd.DescriptorSetLayouts = { layout };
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
			return m_Device->CreatePipeline(pd);
		};

		auto buildComputePipe = [&](const char* shaderPath, const char* csEntry,
			const Rhi::Handle<Rhi::DescriptorSetLayout>& layout, const char* debugName) -> Rhi::Handle<Rhi::Pipeline>
		{
			if (!layout) return nullptr;
			Rhi::ShaderStageSource cs;
			std::string err;
			if (!ShaderCompiler::TryCompileStage(Rhi::ShaderStage::Compute, shaderPath, csEntry, "cs_6_0", cs, &err))
			{
				WLD_CORE_WARN("[LightingPostProcess] Compute shader {0}::{1} unavailable: {2}", shaderPath, csEntry, err);
				return nullptr;
			}
			Rhi::ShaderDesc sd;
			sd.DebugName = debugName;
			sd.Stages = { std::move(cs) };
			auto shader = m_Device->CreateShader(sd);
			if (!shader) return nullptr;
			Rhi::PipelineDesc pd;
			pd.DebugName = debugName;
			pd.Shader = shader;
			pd.DescriptorSetLayouts = { layout };
			return m_Device->CreatePipeline(pd);
		};

		if (!m_TransmittanceLutPipeline && m_SkyAtmoLayout)
			m_TransmittanceLutPipeline = buildCustomLayoutPipe("assets/shaders/PostProcess/LightingSkyAtmosphere.slang", "PSTransmittanceLut", m_SkyAtmoLayout, m_HdrSinglePass, "LightingPostProcess.SkyTransmittance");
		if (!m_MultiScatterLutPipeline && m_SkyAtmoLayout)
			m_MultiScatterLutPipeline = buildCustomLayoutPipe("assets/shaders/PostProcess/LightingSkyAtmosphere.slang", "PSMultiScatteringLut", m_SkyAtmoLayout, m_HdrSinglePass, "LightingPostProcess.SkyMultiScatter");
		if (!m_SkyViewLutPipeline && m_SkyAtmoLayout)
			m_SkyViewLutPipeline = buildCustomLayoutPipe("assets/shaders/PostProcess/LightingSkyAtmosphere.slang", "PSSkyViewLut", m_SkyAtmoLayout, m_HdrSinglePass, "LightingPostProcess.SkyView");
		if (!m_FroxelInjectPipeline && m_FroxelComputeLayout)
			m_FroxelInjectPipeline = buildComputePipe("assets/shaders/PostProcess/LightingFroxelVolumetric.slang", "CSInjectAndReproject", m_FroxelComputeLayout, "LightingPostProcess.FroxelInject");
		if (!m_FroxelIntegratePipeline && m_FroxelComputeLayout)
			m_FroxelIntegratePipeline = buildComputePipe("assets/shaders/PostProcess/LightingFroxelVolumetric.slang", "CSIntegrateSlices", m_FroxelComputeLayout, "LightingPostProcess.FroxelIntegrate");
		if (!m_FroxelResolvePipeline && m_FroxelResolveLayout)
			m_FroxelResolvePipeline = buildCustomLayoutPipe("assets/shaders/PostProcess/LightingFroxelResolve.slang", "PSMain", m_FroxelResolveLayout, m_HdrSinglePass, "LightingPostProcess.FroxelResolve");

		if (!m_CompositePipeline)
			m_CompositePipeline = buildFullscreenPipeline("assets/shaders/PostProcess/LightingComposite.slang", "PSMain", m_CompositeRenderPass, false, "LightingPostProcess.Composite");
	}

	void LightingPostProcessGraph::DestroyTargets()
	{
		if (m_AoRawFramebuffer || m_AoFilteredFramebuffer || m_CompositeFramebuffer ||
			m_SsgiRawFramebuffer || m_SsgiFilteredFramebuffer ||
			m_SsrRawFramebuffer || m_SsrFilteredFramebuffer ||
			m_SssssTempFramebuffer || m_SssssOutFramebuffer ||
			m_ResolvedHdrFramebuffer || m_PrevDepthFramebuffer)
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
			auto oldHiZTex = m_HiZTextures;
			auto oldHiZFb = m_HiZFramebuffers;
			auto oldPrevDepth = m_PrevDepthTexture;
			auto oldPrevDepthFb = m_PrevDepthFramebuffer;
			auto oldSsgiHist = m_SsgiHistory;
			auto oldSsgiHistFb = m_SsgiHistoryFbs;
			auto oldSsrHist = m_SsrHistory;
			auto oldSsrHistFb = m_SsrHistoryFbs;
			auto oldVolHist = m_VolumetricHistory;
			auto oldVolHistFb = m_VolumetricHistoryFbs;
			auto oldSssssTempTex = m_SssssTempTex;
			auto oldSssssTempFb = m_SssssTempFramebuffer;
			auto oldSssssOutTex = m_SssssOutTex;
			auto oldSssssOutFb = m_SssssOutFramebuffer;
			auto oldResHdr = m_ResolvedHdrTexture;
			auto oldResHdrFb = m_ResolvedHdrFramebuffer;
			auto oldTaaHist = m_TaaHistory;
			auto oldTaaHistFb = m_TaaHistoryFbs;
			auto oldL64 = m_Luma64Texture;
			auto oldL64Fb = m_Luma64Framebuffer;
			auto oldL8 = m_Luma8Texture;
			auto oldL8Fb = m_Luma8Framebuffer;
			auto oldExpHist = m_ExposureHistory;
			auto oldExpHistFb = m_ExposureHistoryFbs;
			Renderer::QueueRelease([oldAoRawFb, oldAoFiltFb, oldSsgiRawFb, oldSsgiFiltFb,
				oldSsrRawFb, oldSsrFiltFb, oldCompFb, oldAoRaw, oldAoFilt,
				oldSsgiRaw, oldSsgiFilt, oldSsrRaw, oldSsrFilt, oldBloomTex, oldBloomDown, oldBloomUp,
				oldHiZTex, oldHiZFb, oldPrevDepth, oldPrevDepthFb, oldSsgiHist, oldSsgiHistFb,
				oldSsrHist, oldSsrHistFb, oldVolHist, oldVolHistFb,
				oldSssssTempTex, oldSssssTempFb, oldSssssOutTex, oldSssssOutFb, oldResHdr, oldResHdrFb,
				oldTaaHist, oldTaaHistFb, oldL64, oldL64Fb, oldL8, oldL8Fb, oldExpHist, oldExpHistFb]() {});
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
		if (m_VolumetricFullResFb || m_VolumetricFullResTexture) { auto a = m_VolumetricFullResFb; auto b = m_VolumetricFullResTexture; Renderer::QueueRelease([a, b]() {}); }
		m_VolumetricFullResFb = nullptr;
		m_VolumetricFullResTexture = nullptr;
		m_CompositeFramebuffer = nullptr;
		m_AoRawTexture = nullptr;
		m_AoFilteredTexture = nullptr;
		m_SsgiRawTexture = nullptr;
		m_SsgiFilteredTexture = nullptr;
		m_SsrRawTexture = nullptr;
		m_SsrFilteredTexture = nullptr;
		m_PrevDepthTexture = nullptr;
		m_PrevDepthFramebuffer = nullptr;
		m_SssssTempTex = nullptr;
		m_SssssTempFramebuffer = nullptr;
		m_SssssOutTex = nullptr;
		m_SssssOutFramebuffer = nullptr;
		if (m_DepthResolveFramebuffer)
		{
			auto oldDepthResolveFb = m_DepthResolveFramebuffer;
			Renderer::QueueRelease([oldDepthResolveFb]() {});
		}
		m_DepthResolveFramebuffer = nullptr;
		m_DepthResolveTarget = nullptr;
		m_DepthResolveExtent = {};
		m_ResolvedHdrTexture = nullptr;
		m_ResolvedHdrFramebuffer = nullptr;
		m_Luma64Texture = nullptr;
		m_Luma64Framebuffer = nullptr;
		m_Luma8Texture = nullptr;
		m_Luma8Framebuffer = nullptr;
		for (uint32_t i = 0; i < kHiZMipCount; ++i)
		{
			m_HiZTextures[i] = nullptr;
			m_HiZFramebuffers[i] = nullptr;
		}
		for (uint32_t i = 0; i < 2; ++i)
		{
			m_SsgiHistory[i] = nullptr;
			m_SsgiHistoryFbs[i] = nullptr;
			m_SsrHistory[i] = nullptr;
			m_SsrHistoryFbs[i] = nullptr;
			m_VolumetricHistory[i] = nullptr;
			m_VolumetricHistoryFbs[i] = nullptr;
			m_TaaHistory[i] = nullptr;
			m_TaaHistoryFbs[i] = nullptr;
			m_ExposureHistory[i] = nullptr;
			m_ExposureHistoryFbs[i] = nullptr;
		}
		for (uint32_t i = 0; i < kBloomMipCount; ++i)
		{
			m_BloomTextures[i] = nullptr;
			m_BloomDownFramebuffers[i] = nullptr;
			m_BloomUpFramebuffers[i] = nullptr;
		}
		m_BoundOutputLdr = nullptr;
		ResetTemporalHistory();
	}

	void LightingPostProcessGraph::CreateTargets(uint32_t width, uint32_t height, const Rhi::Handle<Rhi::Texture>& outputLdrColor)
	{
		DestroyTargets();
		m_Width = std::max(1u, width);
		m_Height = std::max(1u, height);
		m_BoundOutputLdr = outputLdrColor;
		if (!m_Device || !outputLdrColor)
			return;

		auto makeTexAndFb = [&](Rhi::Format fmt, uint32_t w, uint32_t h,
			const Rhi::Handle<Rhi::RenderPass>& pass, const std::string& name,
			Rhi::Handle<Rhi::Texture>& outTex, Rhi::Handle<Rhi::Framebuffer>& outFb)
		{
			Rhi::TextureDesc td;
			td.Type = Rhi::TextureType::Texture2D;
			td.Format = fmt;
			td.Extent = { std::max(1u, w), std::max(1u, h), 1 };
			td.Usage = Rhi::TextureUsageColorAttachment | Rhi::TextureUsageSampled;
			td.DebugName = name;
			outTex = m_Device->CreateTexture(td);

			Rhi::FramebufferDesc fbd;
			fbd.RenderPass = pass;
			fbd.Extent = { std::max(1u, w), std::max(1u, h) };
			fbd.Attachments = { outTex };
			fbd.DebugName = name + ".FB";
			outFb = m_Device->CreateFramebuffer(fbd);
		};

		{
			uint32_t hw = std::max(1u, m_Width / 2u);
			uint32_t hh = std::max(1u, m_Height / 2u);
			for (uint32_t i = 0; i < kHiZMipCount; ++i)
			{
				m_HiZExtents[i] = { hw, hh };
				makeTexAndFb(Rhi::Format::R32G32_SFLOAT, hw, hh, m_HiZRenderPass,
					"LightingPostProcess.HiZ" + std::to_string(i), m_HiZTextures[i], m_HiZFramebuffers[i]);
				hw = std::max(1u, hw / 2u);
				hh = std::max(1u, hh / 2u);
			}
		}

		makeTexAndFb(Rhi::Format::R32G32_SFLOAT, m_Width, m_Height, m_HiZRenderPass,
			"LightingPostProcess.PrevDepth", m_PrevDepthTexture, m_PrevDepthFramebuffer);
		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_AoRenderPass,
			"LightingPostProcess.AoRaw", m_AoRawTexture, m_AoRawFramebuffer);
		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_AoRenderPass,
			"LightingPostProcess.AoFiltered", m_AoFilteredTexture, m_AoFilteredFramebuffer);

		m_SsgiHalfExtent = { std::max(1u, m_Width / 2u), std::max(1u, m_Height / 2u) };
		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height, m_HdrSinglePass,
			"LightingPostProcess.SsgiRaw", m_SsgiRawTexture, m_SsgiRawFramebuffer);
		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
			"LightingPostProcess.SsgiFiltered", m_SsgiFilteredTexture, m_SsgiFilteredFramebuffer);
		for (uint32_t i = 0; i < 2; ++i)
		{
			makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
				"LightingPostProcess.SsgiHistory" + std::to_string(i), m_SsgiHistory[i], m_SsgiHistoryFbs[i]);
		}

		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
			"LightingPostProcess.SsrRaw", m_SsrRawTexture, m_SsrRawFramebuffer);
		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
			"LightingPostProcess.SsrFiltered", m_SsrFilteredTexture, m_SsrFilteredFramebuffer);
		for (uint32_t i = 0; i < 2; ++i)
		{
			makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
				"LightingPostProcess.SsrHistory" + std::to_string(i), m_SsrHistory[i], m_SsrHistoryFbs[i]);
		}

		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height, m_HdrSinglePass,
			"LightingPostProcess.Volumetric", m_VolumetricTexture, m_VolumetricFramebuffer);
		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
			"LightingPostProcess.VolumetricFullRes", m_VolumetricFullResTexture, m_VolumetricFullResFb);
		for (uint32_t i = 0; i < 2; ++i)
		{
			makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height, m_HdrSinglePass,
				"LightingPostProcess.VolumetricHistory" + std::to_string(i), m_VolumetricHistory[i], m_VolumetricHistoryFbs[i]);
		}

		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
			"LightingPostProcess.SssssTemp", m_SssssTempTex, m_SssssTempFramebuffer);
		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
			"LightingPostProcess.SssssOut", m_SssssOutTex, m_SssssOutFramebuffer);

		makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
			"LightingPostProcess.ResolvedHdr", m_ResolvedHdrTexture, m_ResolvedHdrFramebuffer);
		for (uint32_t i = 0; i < 2; ++i)
		{
			makeTexAndFb(Rhi::Format::R16G16B16A16_SFLOAT, m_Width, m_Height, m_HdrSinglePass,
				"LightingPostProcess.TaaHistory" + std::to_string(i), m_TaaHistory[i], m_TaaHistoryFbs[i]);
		}

		makeTexAndFb(Rhi::Format::R32G32_SFLOAT, 64u, 36u, m_HiZRenderPass,
			"LightingPostProcess.Luma64", m_Luma64Texture, m_Luma64Framebuffer);
		makeTexAndFb(Rhi::Format::R32G32_SFLOAT, 8u, 4u, m_HiZRenderPass,
			"LightingPostProcess.Luma8", m_Luma8Texture, m_Luma8Framebuffer);
		for (uint32_t i = 0; i < 2; ++i)
		{
			makeTexAndFb(Rhi::Format::R32G32_SFLOAT, 1u, 1u, m_HiZRenderPass,
				"LightingPostProcess.ExposureHistory" + std::to_string(i), m_ExposureHistory[i], m_ExposureHistoryFbs[i]);
		}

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
	bool LightingPostProcessGraph::UpdatePhysicalSkyAtmosphere(
		const Rhi::Handle<Rhi::CommandBuffer>& cmd,
		uint32_t frameSlot,
		const glm::vec3& sunDirToSun,
		const glm::vec3& sunColor,
		float sunIntensity,
		float cameraAltitudeKm)
	{
		if (!m_Initialized || !cmd || !m_SkyAtmoUbo || !m_TransmittanceFb || !m_MultiScatterFb || !m_SkyViewFb)
			return false;
		if (!m_SkyViewLutPipeline)
			EnsurePipelines();
		if (!m_TransmittanceLutPipeline || !m_MultiScatterLutPipeline || !m_SkyViewLutPipeline)
			return false;

		const uint32_t slot = frameSlot % kFramesInFlight;
		const glm::vec3 sDir = glm::length(sunDirToSun) > 1e-5f ? glm::normalize(sunDirToSun) : glm::vec3(0.0f, 1.0f, 0.0f);
		SkyAtmosphereUniforms ubo;
		ubo.SunDirIntensity = glm::vec4(sDir, std::clamp(sunIntensity * 5.0f, 0.4f, 18.0f));
		ubo.SunColor = glm::vec4(glm::max(sunColor, glm::vec3(0.0f)), std::clamp(cameraAltitudeKm, 0.02f, 20.0f));
		ubo.GroundAlbedoMie = glm::vec4(0.26f, 0.23f, 0.19f, 0.80f);
		ubo.AtmosphereScale = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
		m_SkyAtmoUbo->SetData(&ubo, sizeof(SkyAtmosphereUniforms));

		auto drawQuad = [&]()
		{
			cmd->BindVertexBuffer(0, m_QuadVertexBuffer);
			cmd->BindIndexBuffer(m_QuadIndexBuffer, 0, Rhi::IndexType::UInt32);
			cmd->DrawIndexed(6, 1, 0, 0, 0);
		};
		auto transRead = [&](const Rhi::Handle<Rhi::Texture>& tex)
		{
			Rhi::ResourceBarrier b;
			b.Texture = tex;
			b.Before = Rhi::ResourceState::ColorAttachment;
			b.After = Rhi::ResourceState::ShaderReadOnly;
			cmd->PipelineBarrier({ b });
		};

		if (!m_StaticSkyLutsReady)
		{
			// 1. Transmittance LUT (256x64)
			std::vector<Rhi::DescriptorWrite> wT(3);
			wT[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_SkyAtmoUbo, 0, 0, nullptr, nullptr };
			wT[1] = { 1, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_BlackDummyTexture, m_LinearClampSampler };
			wT[2] = { 2, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_BlackDummyTexture, m_LinearClampSampler };
			m_SkyAtmoTransSets[slot]->Update(wT);

			cmd->BeginRenderPass(m_HdrSinglePass, m_TransmittanceFb, {});
			cmd->SetViewport({ 0.0f, 0.0f, 256.0f, 64.0f, 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, 256u, 64u });
			cmd->BindPipeline(m_TransmittanceLutPipeline);
			cmd->BindDescriptorSet(m_SkyAtmoTransSets[slot], 0);
			drawQuad();
			cmd->EndRenderPass();
			transRead(m_TransmittanceLut);

			// 2. Multi-Scattering LUT (32x32)
			std::vector<Rhi::DescriptorWrite> wM(3);
			wM[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_SkyAtmoUbo, 0, 0, nullptr, nullptr };
			wM[1] = { 1, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_TransmittanceLut, m_LinearClampSampler };
			wM[2] = { 2, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_BlackDummyTexture, m_LinearClampSampler };
			m_SkyAtmoMsSets[slot]->Update(wM);

			cmd->BeginRenderPass(m_HdrSinglePass, m_MultiScatterFb, {});
			cmd->SetViewport({ 0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, 32u, 32u });
			cmd->BindPipeline(m_MultiScatterLutPipeline);
			cmd->BindDescriptorSet(m_SkyAtmoMsSets[slot], 0);
			drawQuad();
			cmd->EndRenderPass();
			transRead(m_MultiScatterLut);

			m_StaticSkyLutsReady = true;
		}

		// 3. Per-Frame Physical Sky-View LUT (192x108)
		std::vector<Rhi::DescriptorWrite> wV(3);
		wV[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_SkyAtmoUbo, 0, 0, nullptr, nullptr };
		wV[1] = { 1, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_TransmittanceLut, m_LinearClampSampler };
		wV[2] = { 2, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_MultiScatterLut, m_LinearClampSampler };
		m_SkyAtmoViewSets[slot]->Update(wV);

		cmd->BeginRenderPass(m_HdrSinglePass, m_SkyViewFb, {});
		cmd->SetViewport({ 0.0f, 0.0f, 192.0f, 108.0f, 0.0f, 1.0f });
		cmd->SetScissor({ 0, 0, 192u, 108u });
		cmd->BindPipeline(m_SkyViewLutPipeline);
		cmd->BindDescriptorSet(m_SkyAtmoViewSets[slot], 0);
		drawQuad();
		cmd->EndRenderPass();
		transRead(m_SkyViewLut);

		m_SkyViewLutReady = true;
		return true;
	}

	bool LightingPostProcessGraph::PrefilterEnvironmentFaces(
		const Rhi::Handle<Rhi::CommandBuffer>& cmd,
		uint32_t frameSlot,
		const std::array<Rhi::Handle<Rhi::Texture>, 6>& faceTextures,
		uint32_t faceResolution)
	{
		if (!m_Initialized || !cmd || !m_EnvPrefilterAtlas || !m_EnvPrefilterFramebuffer || !m_EnvPrefilterUbo)
			return false;
		if (!m_EnvPrefilterPipeline)
			EnsurePipelines();
		if (!m_EnvPrefilterPipeline)
			return false;

		const uint32_t slot = frameSlot % kFramesInFlight;
		if (!m_EnvPrefilterSets[slot])
			return false;

		const glm::vec4 params(384.0f, 256.0f, static_cast<float>(std::max(16u, faceResolution)), 64.0f);
		m_EnvPrefilterUbo->SetData(&params, sizeof(glm::vec4));

		std::vector<Rhi::DescriptorWrite> writes(7);
		writes[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_EnvPrefilterUbo, 0, 0, nullptr, nullptr };
		for (uint32_t f = 0; f < 6; ++f)
		{
			writes[1 + f] = { 1u + f, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0,
				faceTextures[f] ? faceTextures[f] : m_BlackDummyTexture, m_LinearClampSampler };
		}
		m_EnvPrefilterSets[slot]->Update(writes);

		cmd->BeginRenderPass(m_HdrSinglePass, m_EnvPrefilterFramebuffer, {});
		cmd->SetViewport({ 0.0f, 0.0f, 384.0f, 256.0f, 0.0f, 1.0f });
		cmd->SetScissor({ 0, 0, 384u, 256u });
		cmd->BindPipeline(m_EnvPrefilterPipeline);
		cmd->BindDescriptorSet(m_EnvPrefilterSets[slot], 0);
		cmd->BindVertexBuffer(0, m_QuadVertexBuffer);
		cmd->BindIndexBuffer(m_QuadIndexBuffer, 0, Rhi::IndexType::UInt32);
		cmd->DrawIndexed(6, 1, 0, 0, 0);
		cmd->EndRenderPass();

		Rhi::ResourceBarrier b;
		b.Texture = m_EnvPrefilterAtlas;
		b.Before = Rhi::ResourceState::ColorAttachment;
		b.After = Rhi::ResourceState::ShaderReadOnly;
		cmd->PipelineBarrier({ b });

		m_EnvPrefilterReady = true;
		return true;
	}

	bool LightingPostProcessGraph::ResolveMsaaDepth(
		const Rhi::Handle<Rhi::CommandBuffer>& cmd,
		const Rhi::Handle<Rhi::Texture>& depthMsaa,
		const Rhi::Handle<Rhi::Texture>& depthResolved,
		uint32_t width,
		uint32_t height,
		uint32_t frameSlot)
	{
		if (!m_Initialized || !m_Device || !cmd || !depthMsaa || !depthResolved || width == 0 || height == 0)
			return false;
		if (!m_DepthResolvePipeline)
			EnsurePipelines();
		if (!m_DepthResolvePipeline || !m_DepthResolvePass || !m_QuadVertexBuffer || !m_QuadIndexBuffer)
			return false;

		const uint32_t slot = frameSlot % kFramesInFlight;
		if (!m_DepthResolveSets[slot])
			return false;

		if (!m_DepthResolveFramebuffer ||
			m_DepthResolveTarget != depthResolved ||
			m_DepthResolveExtent.Width != width ||
			m_DepthResolveExtent.Height != height)
		{
			if (m_DepthResolveFramebuffer)
			{
				auto oldFb = m_DepthResolveFramebuffer;
				Renderer::QueueRelease([oldFb]() {});
			}
			Rhi::FramebufferDesc fbDesc;
			fbDesc.RenderPass = m_DepthResolvePass;
			fbDesc.Extent = { width, height };
			fbDesc.Attachments = { depthResolved };
			fbDesc.DebugName = "LightingPostProcess.DepthResolveFB";
			m_DepthResolveFramebuffer = m_Device->CreateFramebuffer(fbDesc);
			m_DepthResolveTarget = depthResolved;
			m_DepthResolveExtent = { width, height };
			if (!m_DepthResolveFramebuffer)
				return false;
		}

		Rhi::ResourceBarrier toRead;
		toRead.Texture = depthMsaa;
		toRead.Before = Rhi::ResourceState::DepthStencilAttachment;
		toRead.After = Rhi::ResourceState::ShaderReadOnly;
		cmd->PipelineBarrier({ toRead });

		m_DepthResolveSets[slot]->Update({
			{ 14, 0, Rhi::DescriptorType::SampledImage, nullptr, 0, 0, depthMsaa, nullptr }
		});

		Rhi::ClearValue depthClear;
		depthClear.IsDepthStencil = true;
		depthClear.DepthStencil.Depth = 1.0f;
		depthClear.DepthStencil.Stencil = 0;
		cmd->BeginRenderPass(m_DepthResolvePass, m_DepthResolveFramebuffer, { depthClear });
		cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f });
		cmd->SetScissor({ 0, 0, width, height });
		cmd->BindPipeline(m_DepthResolvePipeline);
		cmd->BindDescriptorSet(m_DepthResolveSets[slot], 0);
		cmd->BindVertexBuffer(0, m_QuadVertexBuffer);
		cmd->BindIndexBuffer(m_QuadIndexBuffer, 0, Rhi::IndexType::UInt32);
		cmd->DrawIndexed(6, 1, 0, 0, 0);
		cmd->EndRenderPass();

		Rhi::ResourceBarrier toDepth;
		toDepth.Texture = depthMsaa;
		toDepth.Before = Rhi::ResourceState::ShaderReadOnly;
		toDepth.After = Rhi::ResourceState::DepthStencilAttachment;
		cmd->PipelineBarrier({ toDepth });
		return true;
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

		if (inputs.ResetTemporalHistory)
			ResetTemporalHistory();

		const uint32_t slot = inputs.FrameSlot % kFramesInFlight;
		const uint32_t currIdx = m_HistoryParity;
		const uint32_t prevIdx = 1u - m_HistoryParity;
		uint32_t passIndex = 0;

		const Rhi::Handle<Rhi::Texture> depthTex = (inputs.DepthSampleable && inputs.Depth)
			? inputs.Depth : m_BlackDummyTexture;
		const Rhi::Handle<Rhi::Texture> albedoTex = inputs.Albedo ? inputs.Albedo : m_BlackDummyTexture;
		const Rhi::Handle<Rhi::Texture> brdfTex = m_BrdfLutTexture ? m_BrdfLutTexture : m_BlackDummyTexture;
		const Rhi::Handle<Rhi::Texture> prevDepthTex = m_DepthHistoryValid ? m_PrevDepthTexture : m_BlackDummyTexture;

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
			const Rhi::Handle<Rhi::Texture>& ssrTex,
			const Rhi::Handle<Rhi::Texture>& aux0,
			const Rhi::Handle<Rhi::Texture>& aux1,
			bool aux0Nearest = false,
			bool aux1Nearest = false) -> Rhi::Handle<Rhi::DescriptorSet>
		{
			const uint32_t idx = std::min(passIndex++, kMaxPassUbosPerFrame - 1u);
			m_UniformBuffers[slot][idx]->SetData(&u, sizeof(PostLightingUniforms));

			std::vector<Rhi::DescriptorWrite> writes(14);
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
			writes[11] = { 11, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, aux0 ? aux0 : m_BlackDummyTexture, aux0Nearest ? m_NearestClampSampler : m_LinearClampSampler };
			writes[12] = { 12, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, aux1 ? aux1 : m_BlackDummyTexture, aux1Nearest ? m_NearestClampSampler : m_LinearClampSampler };
			writes[13] = { 13, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0,
				inputs.VelocityTexture ? inputs.VelocityTexture : (m_NoVelocityDummyTexture ? m_NoVelocityDummyTexture : m_BlackDummyTexture),
				m_NearestClampSampler };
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
		const bool temporalEnabled = masterEnabled && inputs.DepthSampleable && ((passUbo.ModeFlags.z & 0x80u) != 0u);

		// 1. 5-Level Hi-Z Min/Max Depth Pyramid
		Rhi::Handle<Rhi::Texture> activeHiZ0 = m_BlackDummyTexture;
		Rhi::Handle<Rhi::Texture> activeHiZ2 = m_BlackDummyTexture;
		bool nextHiZValid = false;
		const bool needHiZ = inputs.DepthSampleable && m_HiZInitPipeline && m_HiZDownsamplePipeline && m_HiZFramebuffers[0] &&
			(masterEnabled || passUbo.ModeFlags.w == 9u);
		if (needHiZ)
		{
			uint32_t srcW = m_Width;
			uint32_t srcH = m_Height;
			Rhi::Handle<Rhi::Texture> srcTex = m_BlackDummyTexture;
			for (uint32_t mip = 0; mip < kHiZMipCount; ++mip)
			{
				PostLightingUniforms hizUbo = passUbo;
				hizUbo.ScreenParams = glm::vec4(
					static_cast<float>(srcW), static_cast<float>(srcH),
					1.0f / static_cast<float>(srcW), 1.0f / static_cast<float>(srcH));
				auto hizSet = bindPassSet(hizUbo, srcTex, m_BlackDummyTexture, m_BlackDummyTexture,
					m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, true, true);
				const Rhi::Extent2D dstExt = m_HiZExtents[mip];
				cmd->BeginRenderPass(m_HiZRenderPass, m_HiZFramebuffers[mip], {});
				cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(dstExt.Width), static_cast<float>(dstExt.Height), 0.0f, 1.0f });
				cmd->SetScissor({ 0, 0, dstExt.Width, dstExt.Height });
				cmd->BindPipeline(mip == 0 ? m_HiZInitPipeline : m_HiZDownsamplePipeline);
				cmd->BindDescriptorSet(hizSet, 0);
				drawFullscreenQuad();
				cmd->EndRenderPass();
				transitionTexture(m_HiZTextures[mip], Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
				srcTex = m_HiZTextures[mip];
				srcW = dstExt.Width;
				srcH = dstExt.Height;
			}
			activeHiZ0 = m_HiZTextures[0];
			activeHiZ2 = m_HiZTextures[std::min<uint32_t>(2u, kHiZMipCount - 1u)];
			nextHiZValid = true;
		}

		// 2. Temporally-Jittered GTAO + Contact Shadows -> Cross-Bilateral Denoise
		const bool runAo = masterEnabled && inputs.DepthSampleable &&
			(((passUbo.ModeFlags.z & 0x02u) != 0u && passUbo.AoParams.x > 0.001f) ||
			 ((passUbo.ModeFlags.z & 0x04u) != 0u && passUbo.AoParams.w > 0.001f) ||
			 passUbo.ModeFlags.w == 1u || passUbo.ModeFlags.w == 2u);

		Rhi::Handle<Rhi::Texture> activeAoTexture = m_BlackDummyTexture;
		if (runAo && m_GtaoPipeline && m_AoDenoisePipeline)
		{
			PostLightingUniforms aoUbo = passUbo;
			const bool compactAo = passUbo.ModeFlags.y < 2u;
			// The extra bit is pass-local, not part of the component's 8-bit flags.
			if (compactAo) aoUbo.ModeFlags.z |= 1u << 8u;
			auto gtaoSet = bindPassSet(aoUbo, inputs.HdrColor, m_BlackDummyTexture, m_BlackDummyTexture,
				m_BlackDummyTexture, m_BlackDummyTexture, activeHiZ0, activeHiZ2, true, true);
			cmd->BeginRenderPass(m_AoRenderPass, m_AoRawFramebuffer, {});
			// At low/medium quality trace one visibility sample per 2x2 tile.
			// Reuse the existing allocation so quality changes never need to stall
			// or replace framebuffers. Only the denoiser reads this subrectangle.
			const uint32_t aoWidth = compactAo ? (m_Width + 1u) / 2u : m_Width;
			const uint32_t aoHeight = compactAo ? (m_Height + 1u) / 2u : m_Height;
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(aoWidth), static_cast<float>(aoHeight), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, aoWidth, aoHeight });
			cmd->BindPipeline(m_GtaoPipeline);
			cmd->BindDescriptorSet(gtaoSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_AoRawTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			auto denoiseSet = bindPassSet(aoUbo, inputs.HdrColor, m_AoRawTexture, m_BlackDummyTexture,
				m_BlackDummyTexture, m_BlackDummyTexture, activeHiZ0, activeHiZ2, true, true);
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

		// 3. Hi-Z Accelerated SSGI -> Full-Res Cross-Bilateral Upsample -> Temporal Accumulation
		const bool runSsgi = masterEnabled && inputs.DepthSampleable &&
			(((passUbo.ModeFlags.z & 0x10u) != 0u && passUbo.IndirectParams.x > 0.001f) || passUbo.ModeFlags.w == 6u) &&
			m_SsgiPipeline && m_SsgiDenoisePipeline && m_SsgiRawFramebuffer && m_SsgiFilteredFramebuffer;

		Rhi::Handle<Rhi::Texture> activeSsgiTexture = m_BlackDummyTexture;
		bool nextSsgiValid = false;
		if (runSsgi)
		{
			PostLightingUniforms ssgiTraceUbo = passUbo;
			ssgiTraceUbo.ScreenParams = glm::vec4(
				static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height),
				1.0f / static_cast<float>(m_SsgiHalfExtent.Width), 1.0f / static_cast<float>(m_SsgiHalfExtent.Height));

			auto ssgiSet = bindPassSet(ssgiTraceUbo, inputs.HdrColor, activeAoTexture, m_BlackDummyTexture,
				m_BlackDummyTexture, m_BlackDummyTexture, activeHiZ0, activeHiZ2, true, true);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SsgiRawFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height });
			cmd->BindPipeline(m_SsgiPipeline);
			cmd->BindDescriptorSet(ssgiSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SsgiRawTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			auto ssgiDenoiseSet = bindPassSet(passUbo, inputs.HdrColor, activeAoTexture, m_BlackDummyTexture,
				m_SsgiRawTexture, m_BlackDummyTexture, activeHiZ0, activeHiZ2, true, true);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SsgiFilteredFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_SsgiDenoisePipeline);
			cmd->BindDescriptorSet(ssgiDenoiseSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SsgiFilteredTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			activeSsgiTexture = m_SsgiFilteredTexture;

			if (temporalEnabled && m_TemporalIndirectPipeline && m_SsgiHistoryFbs[currIdx])
			{
				const bool canAccum = m_SsgiHistoryValid && m_DepthHistoryValid;
				PostLightingUniforms tempUbo = passUbo;
				tempUbo.ExposureTemporalCtrl.z = 0.11f;
				tempUbo.ExposureTemporalCtrl.w = canAccum ? 1.0f : 0.0f;
				auto ssgiTempSet = bindPassSet(tempUbo, m_SsgiFilteredTexture, activeAoTexture, m_BlackDummyTexture,
					m_SsgiFilteredTexture, m_BlackDummyTexture,
					canAccum ? m_SsgiHistory[prevIdx] : m_BlackDummyTexture, prevDepthTex, false, true);
				cmd->BeginRenderPass(m_HdrSinglePass, m_SsgiHistoryFbs[currIdx], {});
				cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
				cmd->SetScissor({ 0, 0, m_Width, m_Height });
				cmd->BindPipeline(m_TemporalIndirectPipeline);
				cmd->BindDescriptorSet(ssgiTempSet, 0);
				drawFullscreenQuad();
				cmd->EndRenderPass();
				transitionTexture(m_SsgiHistory[currIdx], Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
				activeSsgiTexture = m_SsgiHistory[currIdx];
				nextSsgiValid = true;
			}
		}

		// 4. Hi-Z Accelerated SSR -> Roughness Cone Filter -> Temporal Accumulation
		const bool runSsr = masterEnabled && inputs.DepthSampleable &&
			(((passUbo.ModeFlags.z & 0x20u) != 0u && passUbo.IndirectParams.y > 0.001f) || passUbo.ModeFlags.w == 7u) &&
			m_SsrPipeline && m_SsrDenoisePipeline && m_SsrRawFramebuffer && m_SsrFilteredFramebuffer;

		Rhi::Handle<Rhi::Texture> activeSsrTexture = m_BlackDummyTexture;
		bool nextSsrValid = false;
		if (runSsr)
		{
			auto ssrSet = bindPassSet(passUbo, inputs.HdrColor, activeAoTexture, m_BlackDummyTexture,
				activeSsgiTexture, m_BlackDummyTexture, activeHiZ0, activeHiZ2, true, true);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SsrRawFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_SsrPipeline);
			cmd->BindDescriptorSet(ssrSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SsrRawTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			auto ssrFilterSet = bindPassSet(passUbo, inputs.HdrColor, activeAoTexture, m_BlackDummyTexture,
				activeSsgiTexture, m_SsrRawTexture, activeHiZ0, activeHiZ2, true, true);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SsrFilteredFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_SsrDenoisePipeline);
			cmd->BindDescriptorSet(ssrFilterSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SsrFilteredTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			activeSsrTexture = m_SsrFilteredTexture;

			if (temporalEnabled && m_TemporalIndirectPipeline && m_SsrHistoryFbs[currIdx])
			{
				const bool canAccum = m_SsrHistoryValid && m_DepthHistoryValid;
				PostLightingUniforms tempUbo = passUbo;
				tempUbo.ExposureTemporalCtrl.z = 0.14f;
				tempUbo.ExposureTemporalCtrl.w = canAccum ? 1.0f : 0.0f;
				auto ssrTempSet = bindPassSet(tempUbo, m_SsrFilteredTexture, activeAoTexture, m_BlackDummyTexture,
					activeSsgiTexture, m_SsrFilteredTexture,
					canAccum ? m_SsrHistory[prevIdx] : m_BlackDummyTexture, prevDepthTex, false, true);
				cmd->BeginRenderPass(m_HdrSinglePass, m_SsrHistoryFbs[currIdx], {});
				cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
				cmd->SetScissor({ 0, 0, m_Width, m_Height });
				cmd->BindPipeline(m_TemporalIndirectPipeline);
				cmd->BindDescriptorSet(ssrTempSet, 0);
				drawFullscreenQuad();
				cmd->EndRenderPass();
				transitionTexture(m_SsrHistory[currIdx], Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
				activeSsrTexture = m_SsrHistory[currIdx];
				nextSsrValid = true;
			}
		}

		// 5. True 160x90x64 3D Froxel Volumetric Fog (GPU Compute + Full-Res 3D Trilinear Resolve + Aerial Perspective)
		//    Falls back cleanly to half-res raymarcher if compute is unavailable.
		bool nextVolValid = false;
		bool nextFroxelValid = false;
		const bool useFroxelCompute = masterEnabled && inputs.VolumetricEnabled && inputs.DepthSampleable &&
			inputs.DynamicLightsBuffer && m_FroxelInjectPipeline && m_FroxelIntegratePipeline && m_FroxelResolvePipeline &&
			m_FroxelScatterVolumes[0] && m_FroxelScatterVolumes[1] && m_FroxelIntegratedVolume && m_VolumetricFullResFb;
		if (useFroxelCompute)
		{
			FroxelVolumetricUniforms fUbo = inputs.FroxelUniforms;
			const bool canReprojFroxel = temporalEnabled && m_FroxelHistoryValid;
			fUbo.TemporalParams = glm::vec4(
				passUbo.IndirectParams.z,
				canReprojFroxel ? 1.0f : 0.0f,
				m_PrevFroxelStartDist,
				m_PrevFroxelMaxDist);
			m_FroxelUniformBuffers[slot]->SetData(&fUbo, sizeof(FroxelVolumetricUniforms));

			const Rhi::Handle<Rhi::Texture> prevScatter3D = canReprojFroxel ? m_FroxelScatterVolumes[prevIdx] : m_BlackDummy3D;
			const Rhi::Handle<Rhi::Texture> currScatter3D = m_FroxelScatterVolumes[currIdx];

			// Transition target 3D storage volume to General for Compute write
			transitionTexture(currScatter3D, Rhi::ResourceState::ShaderReadOnly, Rhi::ResourceState::General);

			const Rhi::Handle<Rhi::Buffer> giVolBuf = inputs.GIProbeVolumesBuffer ? inputs.GIProbeVolumesBuffer : m_DefaultGIProbeVolumesBuffer;
			const Rhi::Handle<Rhi::Buffer> giGridBuf = inputs.GIProbeGridBuffer ? inputs.GIProbeGridBuffer : m_DefaultGIProbeGridBuffer;
			std::vector<Rhi::DescriptorWrite> injWrites(8);
			injWrites[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_FroxelUniformBuffers[slot], 0, 0, nullptr, nullptr };
			injWrites[1] = { 1, 0, Rhi::DescriptorType::StorageImage, nullptr, 0, 0, currScatter3D, nullptr };
			injWrites[2] = { 2, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, prevScatter3D, m_LinearClampSampler };
			injWrites[3] = { 3, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, inputs.CsmShadowMap ? inputs.CsmShadowMap : m_BlackDummyTexture, m_NearestClampSampler };
			injWrites[4] = { 4, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, inputs.LocalShadowAtlas ? inputs.LocalShadowAtlas : m_BlackDummyTexture, m_NearestClampSampler };
			injWrites[5] = { 5, 0, Rhi::DescriptorType::StorageBuffer, inputs.DynamicLightsBuffer, 0, 0, nullptr, nullptr };
			injWrites[6] = { 6, 0, Rhi::DescriptorType::StorageBuffer, giVolBuf, 0, 0, nullptr, nullptr };
			injWrites[7] = { 7, 0, Rhi::DescriptorType::StorageBuffer, giGridBuf, 0, 0, nullptr, nullptr };
			m_FroxelInjectSets[slot]->Update(injWrites);

			cmd->BindPipeline(m_FroxelInjectPipeline);
			cmd->BindDescriptorSet(m_FroxelInjectSets[slot], 0);
			cmd->Dispatch((kFroxelX + 7u) / 8u, (kFroxelY + 7u) / 8u, (kFroxelZ + 3u) / 4u);

			transitionTexture(currScatter3D, Rhi::ResourceState::General, Rhi::ResourceState::ShaderReadOnly);
			transitionTexture(m_FroxelIntegratedVolume, Rhi::ResourceState::ShaderReadOnly, Rhi::ResourceState::General);

			std::vector<Rhi::DescriptorWrite> intWrites(8);
			intWrites[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_FroxelUniformBuffers[slot], 0, 0, nullptr, nullptr };
			intWrites[1] = { 1, 0, Rhi::DescriptorType::StorageImage, nullptr, 0, 0, m_FroxelIntegratedVolume, nullptr };
			intWrites[2] = { 2, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, currScatter3D, m_LinearClampSampler };
			intWrites[3] = { 3, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_BlackDummyTexture, m_NearestClampSampler };
			intWrites[4] = { 4, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_BlackDummyTexture, m_NearestClampSampler };
			intWrites[5] = { 5, 0, Rhi::DescriptorType::StorageBuffer, inputs.DynamicLightsBuffer, 0, 0, nullptr, nullptr };
			intWrites[6] = { 6, 0, Rhi::DescriptorType::StorageBuffer, giVolBuf, 0, 0, nullptr, nullptr };
			intWrites[7] = { 7, 0, Rhi::DescriptorType::StorageBuffer, giGridBuf, 0, 0, nullptr, nullptr };
			m_FroxelIntegrateSets[slot]->Update(intWrites);

			cmd->BindPipeline(m_FroxelIntegratePipeline);
			cmd->BindDescriptorSet(m_FroxelIntegrateSets[slot], 0);
			cmd->Dispatch((kFroxelX + 7u) / 8u, (kFroxelY + 7u) / 8u, 1u);

			transitionTexture(m_FroxelIntegratedVolume, Rhi::ResourceState::General, Rhi::ResourceState::ShaderReadOnly);

			// Full-Res O(1) Hardware 3D Trilinear Resolve + Physical Aerial Perspective
			FroxelResolveUniforms resUbo;
			resUbo.InvProjection = passUbo.InvProjection;
			resUbo.RangeFlags = glm::vec4(fUbo.FogRangeParams.z, fUbo.FogRangeParams.w, passUbo.IndirectParams.w, 1.0f);
			resUbo.AerialColor = inputs.AerialPerspectiveColor;
			m_FroxelResolveUbos[slot]->SetData(&resUbo, sizeof(FroxelResolveUniforms));

			std::vector<Rhi::DescriptorWrite> resWrites(3);
			resWrites[0] = { 0, 0, Rhi::DescriptorType::UniformBuffer, m_FroxelResolveUbos[slot], 0, 0, nullptr, nullptr };
			resWrites[1] = { 1, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, depthTex, m_NearestClampSampler };
			resWrites[2] = { 2, 0, Rhi::DescriptorType::CombinedImageSampler, nullptr, 0, 0, m_FroxelIntegratedVolume, m_LinearClampSampler };
			m_FroxelResolveSets[slot]->Update(resWrites);

			cmd->BeginRenderPass(m_HdrSinglePass, m_VolumetricFullResFb, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_FroxelResolvePipeline);
			cmd->BindDescriptorSet(m_FroxelResolveSets[slot], 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_VolumetricFullResTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			activeVolumetricTexture = m_VolumetricFullResTexture;
			nextFroxelValid = true;
			m_PrevFroxelStartDist = fUbo.FogRangeParams.z;
			m_PrevFroxelMaxDist = fUbo.FogRangeParams.w;
		}
		else if (masterEnabled && inputs.VolumetricEnabled && inputs.DepthSampleable &&
			m_VolumetricPipeline && m_VolumetricFramebuffer && m_VolumetricUniformBuffers[slot] && m_VolumetricDescriptorSets[slot])
		{
			VolumetricFogUniforms volUbo = inputs.VolumetricUniforms;
			volUbo.ScreenParams = glm::vec4(
				static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height),
				1.0f / static_cast<float>(m_SsgiHalfExtent.Width), 1.0f / static_cast<float>(m_SsgiHalfExtent.Height));
			volUbo.TemporalParams = glm::vec4(passUbo.IndirectParams.z, temporalEnabled ? 1.0f : 0.0f, 0.0f, 0.0f);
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

			if (temporalEnabled && m_TemporalIndirectPipeline && m_VolumetricHistoryFbs[currIdx])
			{
				const bool canAccum = m_VolHistoryValid && m_DepthHistoryValid;
				PostLightingUniforms volTempUbo = passUbo;
				volTempUbo.ScreenParams = glm::vec4(
					static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height),
					1.0f / static_cast<float>(m_SsgiHalfExtent.Width), 1.0f / static_cast<float>(m_SsgiHalfExtent.Height));
				volTempUbo.ExposureTemporalCtrl.z = 0.12f;
				volTempUbo.ExposureTemporalCtrl.w = canAccum ? 1.0f : 0.0f;
				auto volTempSet = bindPassSet(volTempUbo, m_VolumetricTexture, activeAoTexture, m_BlackDummyTexture,
					activeSsgiTexture, activeSsrTexture,
					canAccum ? m_VolumetricHistory[prevIdx] : m_BlackDummyTexture, prevDepthTex, false, true);
				cmd->BeginRenderPass(m_HdrSinglePass, m_VolumetricHistoryFbs[currIdx], {});
				cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_SsgiHalfExtent.Width), static_cast<float>(m_SsgiHalfExtent.Height), 0.0f, 1.0f });
				cmd->SetScissor({ 0, 0, m_SsgiHalfExtent.Width, m_SsgiHalfExtent.Height });
				cmd->BindPipeline(m_TemporalIndirectPipeline);
				cmd->BindDescriptorSet(volTempSet, 0);
				drawFullscreenQuad();
				cmd->EndRenderPass();
				transitionTexture(m_VolumetricHistory[currIdx], Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
				activeVolumetricTexture = m_VolumetricHistory[currIdx];
				nextVolValid = true;
			}
		}

		// 5.5. Bilateral Separable Screen-Space Subsurface Scattering (SSSSS: Horizontal -> Vertical)
		Rhi::Handle<Rhi::Texture> activeHdrColor = inputs.HdrColor;
		const bool runSssss = masterEnabled && inputs.DepthSampleable && inputs.Albedo &&
			m_SssssHorizPipeline && m_SssssVertPipeline &&
			m_SssssTempFramebuffer && m_SssssOutFramebuffer;
		if (runSssss)
		{
			auto sssssHSet = bindPassSet(passUbo, inputs.HdrColor, m_BlackDummyTexture, m_BlackDummyTexture,
				m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, false, false);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SssssTempFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_SssssHorizPipeline);
			cmd->BindDescriptorSet(sssssHSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SssssTempTex, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			auto sssssVSet = bindPassSet(passUbo, m_SssssTempTex, m_BlackDummyTexture, m_BlackDummyTexture,
				m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, false, false);
			cmd->BeginRenderPass(m_HdrSinglePass, m_SssssOutFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_SssssVertPipeline);
			cmd->BindDescriptorSet(sssssVSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_SssssOutTex, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			activeHdrColor = m_SssssOutTex;
		}

		// 6. Unified Linear-HDR Lighting Resolve
		Rhi::Handle<Rhi::Texture> resolvedHdrTex = activeHdrColor;
		if (m_ResolveHdrPipeline && m_ResolvedHdrFramebuffer)
		{
			const Rhi::Handle<Rhi::Texture> activeEnvAtlas = (m_EnvPrefilterReady && m_EnvPrefilterAtlas) ? m_EnvPrefilterAtlas : m_BlackDummyTexture;
			auto resolveSet = bindPassSet(passUbo, activeHdrColor, activeAoTexture, m_BlackDummyTexture,
				activeSsgiTexture, activeSsrTexture, activeEnvAtlas, m_NeutralExposureDummy, false, true);
			cmd->BeginRenderPass(m_HdrSinglePass, m_ResolvedHdrFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_ResolveHdrPipeline);
			cmd->BindDescriptorSet(resolveSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_ResolvedHdrTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			resolvedHdrTex = m_ResolvedHdrTexture;
		}

		// 7. Filmic Linear-HDR TAA (Catmull-Rom + Karis YCoCg Variance Clip + CAS)
		Rhi::Handle<Rhi::Texture> postTaaHdrTex = resolvedHdrTex;
		bool nextTaaValid = false;
		if (temporalEnabled && m_TaaResolvePipeline && m_TaaHistoryFbs[currIdx])
		{
			const bool canTaa = m_TaaHistoryValid && m_DepthHistoryValid;
			PostLightingUniforms taaUbo = passUbo;
			taaUbo.ExposureTemporalCtrl.w = canTaa ? 1.0f : 0.0f;
			auto taaSet = bindPassSet(taaUbo, resolvedHdrTex, activeAoTexture, m_BlackDummyTexture,
				activeSsgiTexture, activeSsrTexture,
				canTaa ? m_TaaHistory[prevIdx] : m_BlackDummyTexture, prevDepthTex, false, true);
			cmd->BeginRenderPass(m_HdrSinglePass, m_TaaHistoryFbs[currIdx], {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_TaaResolvePipeline);
			cmd->BindDescriptorSet(taaSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_TaaHistory[currIdx], Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			postTaaHdrTex = m_TaaHistory[currIdx];
			nextTaaValid = true;
		}

		// 8. GPU Multi-Pass Log-Luminance Auto-Exposure & Eye Adaptation
		Rhi::Handle<Rhi::Texture> activeExposureTex = m_NeutralExposureDummy ? m_NeutralExposureDummy : m_BlackDummyTexture;
		bool nextExpValid = false;
		const bool runAutoExposure = masterEnabled &&
			(((passUbo.ModeFlags.z & 0x40u) != 0u && passUbo.ExposureTemporalCtrl.x > 0.001f) || passUbo.ModeFlags.w == 11u) &&
			m_LumaDownsamplePipeline && m_LumaReducePipeline && m_LumaAdaptPipeline &&
			m_Luma64Framebuffer && m_Luma8Framebuffer && m_ExposureHistoryFbs[currIdx];
		if (runAutoExposure)
		{
			auto luma64Set = bindPassSet(passUbo, postTaaHdrTex, activeAoTexture, m_BlackDummyTexture,
				activeSsgiTexture, activeSsrTexture, m_BlackDummyTexture, m_BlackDummyTexture);
			cmd->BeginRenderPass(m_HiZRenderPass, m_Luma64Framebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, 64.0f, 36.0f, 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, 64u, 36u });
			cmd->BindPipeline(m_LumaDownsamplePipeline);
			cmd->BindDescriptorSet(luma64Set, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_Luma64Texture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			auto luma8Set = bindPassSet(passUbo, m_Luma64Texture, activeAoTexture, m_BlackDummyTexture,
				activeSsgiTexture, activeSsrTexture, m_BlackDummyTexture, m_BlackDummyTexture);
			cmd->BeginRenderPass(m_HiZRenderPass, m_Luma8Framebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, 8.0f, 4.0f, 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, 8u, 4u });
			cmd->BindPipeline(m_LumaReducePipeline);
			cmd->BindDescriptorSet(luma8Set, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_Luma8Texture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);

			PostLightingUniforms expUbo = passUbo;
			expUbo.ExposureTemporalCtrl.w = m_ExposureHistoryValid ? 1.0f : 0.0f;
			auto expAdaptSet = bindPassSet(expUbo, m_Luma8Texture, activeAoTexture, m_BlackDummyTexture,
				activeSsgiTexture, activeSsrTexture,
				m_ExposureHistoryValid ? m_ExposureHistory[prevIdx] : m_NeutralExposureDummy, m_BlackDummyTexture, true, true);
			cmd->BeginRenderPass(m_HiZRenderPass, m_ExposureHistoryFbs[currIdx], {});
			cmd->SetViewport({ 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, 1u, 1u });
			cmd->BindPipeline(m_LumaAdaptPipeline);
			cmd->BindDescriptorSet(expAdaptSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_ExposureHistory[currIdx], Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			activeExposureTex = m_ExposureHistory[currIdx];
			nextExpValid = true;
		}

		// 9. 5-Mip Dual-Kawase Karis HDR Bloom (on TAA-stabilized HDR!)
		const bool runBloom = masterEnabled && ((passUbo.ModeFlags.z & 0x08u) != 0u) &&
			(passUbo.BloomParams.x > 0.0005f || passUbo.ModeFlags.w == 5u) &&
			m_BloomPrefilterPipeline && m_BloomDownsamplePipeline && m_BloomUpsamplePipeline &&
			m_Width >= 4 && m_Height >= 4;

		Rhi::Handle<Rhi::Texture> activeBloomTexture = m_BlackDummyTexture;
		if (runBloom)
		{
			Rhi::Handle<Rhi::Texture> srcTex = postTaaHdrTex;
			uint32_t srcW = m_Width;
			uint32_t srcH = m_Height;
			for (uint32_t mip = 0; mip < kBloomMipCount; ++mip)
			{
				PostLightingUniforms mipUbo = passUbo;
				mipUbo.ScreenParams = glm::vec4(
					static_cast<float>(srcW), static_cast<float>(srcH),
					1.0f / static_cast<float>(srcW), 1.0f / static_cast<float>(srcH));

				auto mipSet = bindPassSet(mipUbo, srcTex, activeAoTexture, m_BlackDummyTexture,
					activeSsgiTexture, activeSsrTexture, activeHiZ0, activeExposureTex, true, true);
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

				auto upSet = bindPassSet(upUbo, m_BloomTextures[mip], activeAoTexture, m_BlackDummyTexture,
					activeSsgiTexture, activeSsrTexture, activeHiZ0, activeExposureTex, true, true);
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

		// 10. Final Filmic Tonemapping, Auto-Exposure, Color Grading & 12 Debug Views
		const bool useEnvInDebug = (passUbo.ModeFlags.w == 12u) && m_EnvPrefilterReady && (m_EnvPrefilterAtlas != nullptr);
		auto compSet = bindPassSet(passUbo, postTaaHdrTex, activeAoTexture, activeBloomTexture,
			activeSsgiTexture, activeSsrTexture, useEnvInDebug ? m_EnvPrefilterAtlas : activeHiZ0, activeExposureTex, !useEnvInDebug, true);
		cmd->BeginRenderPass(m_CompositeRenderPass, m_CompositeFramebuffer, {});
		cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
		cmd->SetScissor({ 0, 0, m_Width, m_Height });
		cmd->BindPipeline(m_CompositePipeline);
		cmd->BindDescriptorSet(compSet, 0);
		drawFullscreenQuad();
		cmd->EndRenderPass();

		// 11. Snapshot Depth + LinearZ into PrevDepthTexture for Next Frame Reprojection
		bool nextDepthValid = false;
		if (inputs.DepthSampleable && m_CopyDepthPipeline && m_PrevDepthFramebuffer)
		{
			auto copyDepthSet = bindPassSet(passUbo, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture,
				m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, m_BlackDummyTexture, true, true);
			cmd->BeginRenderPass(m_HiZRenderPass, m_PrevDepthFramebuffer, {});
			cmd->SetViewport({ 0.0f, 0.0f, static_cast<float>(m_Width), static_cast<float>(m_Height), 0.0f, 1.0f });
			cmd->SetScissor({ 0, 0, m_Width, m_Height });
			cmd->BindPipeline(m_CopyDepthPipeline);
			cmd->BindDescriptorSet(copyDepthSet, 0);
			drawFullscreenQuad();
			cmd->EndRenderPass();
			transitionTexture(m_PrevDepthTexture, Rhi::ResourceState::ColorAttachment, Rhi::ResourceState::ShaderReadOnly);
			nextDepthValid = true;
		}

		if (inputs.DepthSampleable && inputs.Depth)
			transitionTexture(inputs.Depth, Rhi::ResourceState::ShaderReadOnly, Rhi::ResourceState::DepthStencilAttachment);

		m_HiZHistoryValid = nextHiZValid;
		m_DepthHistoryValid = nextDepthValid;
		m_SsgiHistoryValid = nextSsgiValid;
		m_SsrHistoryValid = nextSsrValid;
		m_VolHistoryValid = nextVolValid;
		m_TaaHistoryValid = nextTaaValid;
		m_ExposureHistoryValid = nextExpValid;
		m_FroxelHistoryValid = nextFroxelValid;
		m_HistoryParity = 1u - m_HistoryParity;

		return true;
	}
}




