#include "wldpch.h"
#include "World/Renderer/GIProbeSolver.h"

#include "World/Renderer/MaterialLibrary.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstring>
#include <mutex>

namespace World
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kGoldenAngle = 2.39996322972865332f;

		std::atomic<bool> s_ForceRebuild { false };
		std::atomic<bool> s_IsBaking { false };
		std::atomic<float> s_BakeProgress { 1.0f };
		std::atomic<uint32_t> s_BakeGeneration { 0u };
		std::atomic<uint32_t> s_LastProbeCount { 0u };
		std::atomic<uint32_t> s_LastRaysPerProbe { 64u };
		std::atomic<float> s_LastAvgSkyVis { 1.0f };
		std::atomic<float> s_LastDurationMs { 0.0f };
		std::atomic<bool> s_LastWasManual { false };
		std::atomic<bool> s_PendingManualToast { false };

		std::mutex s_LiveBakeMutex;
		GIBakeResult s_LiveBakeSnapshot;

		uint64_t FnvMix(uint64_t h, const void* data, size_t bytes)
		{
			const auto* p = static_cast<const uint8_t*>(data);
			for (size_t i = 0; i < bytes; ++i)
			{
				h ^= static_cast<uint64_t>(p[i]);
				h *= 1099511628211ull;
			}
			return h;
		}

		struct RayHit
		{
			float Distance = 1.0e9f;
			glm::vec3 Position { 0.0f };
			glm::vec3 Normal { 0.0f, 1.0f, 0.0f };
			int ProxyIndex = -1;
		};

		bool IntersectRayOBB(const glm::vec3& origin, const glm::vec3& dir,
			const GIProxySurface& surf, float maxDist, float& outT, glm::vec3& outNormal)
		{
			const glm::vec3 localO = surf.InvRotation * (origin - surf.Center);
			const glm::vec3 localD = surf.InvRotation * dir;

			if (surf.IsSphere)
			{
				const float r = std::max(surf.HalfExtents.x, std::max(surf.HalfExtents.y, surf.HalfExtents.z));
				const float b = glm::dot(localO, localD);
				const float c = glm::dot(localO, localO) - r * r;
				const float disc = b * b - c;
				if (disc < 0.0f)
					return false;
				const float sqrtD = std::sqrt(disc);
				float t = -b - sqrtD;
				if (t < 0.02f)
					t = -b + sqrtD;
				if (t < 0.02f || t >= maxDist)
					return false;
				outT = t;
				const glm::vec3 hitLocal = localO + localD * t;
				const float len = glm::length(hitLocal);
				outNormal = surf.Rotation * (len > 1e-5f ? (hitLocal / len) : glm::vec3(0.0f, 1.0f, 0.0f));
				return true;
			}

			float tMin = 0.02f;
			float tMax = maxDist;
			int hitAxis = -1;
			float hitSign = 1.0f;

			for (int axis = 0; axis < 3; ++axis)
			{
				const float ext = surf.HalfExtents[axis];
				const float d = localD[axis];
				const float o = localO[axis];
				if (std::abs(d) < 1e-6f)
				{
					if (o < -ext || o > ext)
						return false;
					continue;
				}
				const float invD = 1.0f / d;
				float t1 = (-ext - o) * invD;
				float t2 = (ext - o) * invD;
				float s1 = -1.0f;
				if (t1 > t2)
				{
					std::swap(t1, t2);
					s1 = 1.0f;
				}
				if (t1 > tMin)
				{
					tMin = t1;
					hitAxis = axis;
					hitSign = s1;
				}
				tMax = std::min(tMax, t2);
				if (tMin > tMax)
					return false;
			}

			if (hitAxis < 0 || tMin >= maxDist)
				return false;

			outT = tMin;
			glm::vec3 localN(0.0f);
			localN[hitAxis] = hitSign;
			outNormal = glm::normalize(surf.Rotation * localN);
			return true;
		}

		bool TraceSceneRay(const std::vector<GIProxySurface>& proxies,
			const glm::vec3& origin, const glm::vec3& dir, float maxDist, RayHit& outHit)
		{
			outHit.Distance = maxDist;
			outHit.ProxyIndex = -1;
			for (size_t i = 0; i < proxies.size(); ++i)
			{
				float t = 0.0f;
				glm::vec3 n(0.0f, 1.0f, 0.0f);
				if (IntersectRayOBB(origin, dir, proxies[i], outHit.Distance, t, n))
				{
					outHit.Distance = t;
					outHit.Normal = n;
					outHit.Position = origin + dir * t;
					outHit.ProxyIndex = static_cast<int>(i);
				}
			}
			return outHit.ProxyIndex >= 0;
		}

		bool TraceSceneShadow(const std::vector<GIProxySurface>& proxies,
			const glm::vec3& origin, const glm::vec3& dir, float maxDist)
		{
			for (size_t i = 0; i < proxies.size(); ++i)
			{
				float t = 0.0f;
				glm::vec3 n;
				if (IntersectRayOBB(origin, dir, proxies[i], maxDist, t, n))
					return true;
			}
			return false;
		}

		glm::vec3 EvaluateSkySH(const LightUniforms& u, const glm::vec3& dir)
		{
			const float up = glm::clamp(dir.y * 0.5f + 0.5f, 0.0f, 1.0f);
			const float horizon = 1.0f - std::abs(dir.y);
			return glm::max(
				glm::mix(glm::vec3(u.SkyIrradianceSH[2]), glm::vec3(u.SkyIrradianceSH[0]), up)
				+ glm::vec3(u.SkyIrradianceSH[1]) * (horizon * 0.45f),
				glm::vec3(0.0f));
		}

		glm::vec3 EvaluateAmbientCube(const GpuGIProbeIrradiance& probe, const glm::vec3& n, float* outSkyVis = nullptr)
		{
			const glm::vec3 nSq = n * n;
			const int ix = (n.x >= 0.0f) ? 0 : 1;
			const int iy = (n.y >= 0.0f) ? 2 : 3;
			const int iz = (n.z >= 0.0f) ? 4 : 5;
			if (outSkyVis)
			{
				*outSkyVis = nSq.x * probe.Faces[ix].a + nSq.y * probe.Faces[iy].a + nSq.z * probe.Faces[iz].a;
			}
			return nSq.x * glm::vec3(probe.Faces[ix])
				+ nSq.y * glm::vec3(probe.Faces[iy])
				+ nSq.z * glm::vec3(probe.Faces[iz]);
		}

		glm::vec3 EvaluateDirectAtSurface(
			const std::vector<GIProxySurface>& proxies,
			const LightRig& rig,
			const glm::vec3& pos,
			const glm::vec3& normal,
			const glm::vec3& albedoLinear)
		{
			glm::vec3 accum(0.0f);
			const glm::vec3 shadowOrigin = pos + normal * 0.04f;
			const auto& lights = rig.DynamicLights;

			for (const GpuLightEx& l : lights)
			{
				const float type = l.PositionType.w;
				const glm::vec3 lightCol = glm::vec3(l.ColorIntensity) * l.ColorIntensity.a;
				if (type > 0.5f && type < 1.5f)
				{
					const glm::vec3 rawDir(l.DirectionRange);
					const glm::vec3 toLight = glm::length(rawDir) > 1e-5f ? -glm::normalize(rawDir) : glm::vec3(0.0f, 1.0f, 0.0f);
					const float nDotL = std::max(glm::dot(normal, toLight), 0.0f);
					if (nDotL <= 0.0f)
						continue;
					if (TraceSceneShadow(proxies, shadowOrigin, toLight, 80.0f))
						continue;
					accum += (albedoLinear / kPi) * lightCol * nDotL;
				}
				else if (type > 2.5f)
				{
					// Area light diffuse contribution at probe hit
					const glm::vec3 offset = glm::vec3(l.PositionType) - pos;
					const float dist = glm::length(offset);
					const float range = std::max(l.DirectionRange.w, 0.1f);
					if (dist >= range || dist < 1e-4f)
						continue;
					const glm::vec3 toLight = offset / dist;
					const float nDotL = std::max(glm::dot(normal, toLight), 0.0f);
					if (nDotL <= 0.0f)
						continue;
					const glm::vec3 lFwd = glm::normalize(glm::vec3(l.DirectionRange));
					const float emitCos = (l.Extra0.z > 0.5f) ? std::abs(glm::dot(lFwd, -toLight)) : std::max(glm::dot(lFwd, -toLight), 0.0f);
					if (emitCos <= 0.0f)
						continue;
					const float falloff = glm::clamp(1.0f - dist / range, 0.0f, 1.0f);
					accum += (albedoLinear / kPi) * lightCol * (nDotL * emitCos * falloff * falloff / (1.0f + dist * dist * 0.12f));
				}
				else
				{
					// Point or Spot light
					const glm::vec3 offset = glm::vec3(l.PositionType) - pos;
					const float dist = glm::length(offset);
					const float range = std::max(l.DirectionRange.w, 0.1f);
					if (dist >= range || dist < 1e-4f)
						continue;
					const glm::vec3 toLight = offset / dist;
					const float nDotL = std::max(glm::dot(normal, toLight), 0.0f);
					if (nDotL <= 0.0f)
						continue;
					float atten = glm::clamp(1.0f - dist / range, 0.0f, 1.0f);
					atten *= atten;
					if (type > 1.5f)
					{
						const glm::vec3 sDir = glm::normalize(glm::vec3(l.DirectionRange));
						const float sf = glm::clamp((glm::dot(sDir, -toLight) - l.Extra0.y) / std::max(l.Extra0.x - l.Extra0.y, 1e-4f), 0.0f, 1.0f);
						atten *= sf * sf;
					}
					if (atten <= 1e-4f)
						continue;
					if (TraceSceneShadow(proxies, shadowOrigin, toLight, dist - 0.06f))
						continue;
					accum += (albedoLinear / kPi) * lightCol * (nDotL * atten);
				}
			}
			return accum;
		}
	}

	std::vector<GIProxySurface> GIProbeSolver::ExtractSceneProxies(const Scene& scene)
	{
		std::vector<GIProxySurface> proxies;
		const auto& reg = scene.GetRegistry();

		for (auto entity : reg.view<MeshRendererComponent>())
		{
			if (!scene.IsEntityInActiveDataLayers(entity))
				continue;
			const auto& mr = reg.get<MeshRendererComponent>(entity);
			if (mr.Color.a < 0.85f)
				continue;

			glm::mat4 worldMat(1.0f);
			if (const auto* w = reg.try_get<WorldTransformComponent>(entity))
				worldMat = w->Matrix;
			else if (const auto* tr = reg.try_get<TransformComponent>(entity))
				worldMat = tr->GetTransform();

			const glm::vec3 col0(worldMat[0]);
			const glm::vec3 col1(worldMat[1]);
			const glm::vec3 col2(worldMat[2]);
			const float sx = glm::length(col0);
			const float sy = glm::length(col1);
			const float sz = glm::length(col2);
			if (sx < 1e-4f || sy < 1e-4f || sz < 1e-4f)
				continue;

			GIProxySurface surf;
			surf.Center = glm::vec3(worldMat[3]);
			surf.HalfExtents = glm::vec3(sx * 0.5f, sy * 0.5f, sz * 0.5f);
			surf.Rotation = glm::mat3(col0 / sx, col1 / sy, col2 / sz);
			surf.InvRotation = glm::transpose(surf.Rotation);
			surf.IsSphere = (!mr.Mesh.HasPath() && mr.Primitive == MeshRendererComponent::PrimitiveShape::Sphere);

			glm::vec3 srgbColor(mr.Color.r, mr.Color.g, mr.Color.b);
			glm::vec3 emissive(0.0f);
			if (mr.Material.HasPath())
			{
				if (Ref<Material> mat = MaterialLibrary::Get().Load(mr.Material.Path))
				{
					srgbColor *= glm::vec3(mat->GetDesc().BaseColor);
					emissive = mat->GetDesc().Emissive;
				}
			}

			surf.AlbedoLinear = glm::vec3(
				std::pow(glm::clamp(srgbColor.r, 0.0f, 1.0f), 2.2f),
				std::pow(glm::clamp(srgbColor.g, 0.0f, 1.0f), 2.2f),
				std::pow(glm::clamp(srgbColor.b, 0.0f, 1.0f), 2.2f));
			surf.EmissiveLinear = glm::vec3(
				std::pow(std::max(emissive.r, 0.0f), 2.2f),
				std::pow(std::max(emissive.g, 0.0f), 2.2f),
				std::pow(std::max(emissive.b, 0.0f), 2.2f));
			proxies.push_back(surf);
		}
		return proxies;
	}

	uint64_t GIProbeSolver::ComputeSceneHash(
		const std::vector<GIProxySurface>& proxies,
		const std::vector<GIProbeVolumeData>& volumes,
		const LightRig& rig)
	{
		uint64_t h = 14695981039346656037ull;
		const uint32_t proxyCount = static_cast<uint32_t>(proxies.size());
		const uint32_t volCount = static_cast<uint32_t>(volumes.size());
		const uint32_t lightCount = static_cast<uint32_t>(rig.DynamicLights.size());
		h = FnvMix(h, &proxyCount, sizeof(proxyCount));
		h = FnvMix(h, &volCount, sizeof(volCount));
		h = FnvMix(h, &lightCount, sizeof(lightCount));
		for (const auto& p : proxies)
		{
			h = FnvMix(h, &p.Center, sizeof(p.Center));
			h = FnvMix(h, &p.HalfExtents, sizeof(p.HalfExtents));
			h = FnvMix(h, &p.AlbedoLinear, sizeof(p.AlbedoLinear));
			h = FnvMix(h, &p.EmissiveLinear, sizeof(p.EmissiveLinear));
		}
		for (const auto& v : volumes)
		{
			h = FnvMix(h, &v.Center, sizeof(v.Center));
			h = FnvMix(h, &v.WorldHalfExtents, sizeof(v.WorldHalfExtents));
			h = FnvMix(h, &v.SkyBounceTint, sizeof(v.SkyBounceTint));
			h = FnvMix(h, &v.GroundBounceColor, sizeof(v.GroundBounceColor));
			h = FnvMix(h, &v.BounceIntensity, sizeof(v.BounceIntensity));
			h = FnvMix(h, &v.GridCountX, 3);
			h = FnvMix(h, &v.Enabled, 1);
		}
		h = FnvMix(h, &rig.Uniforms.SkyIrradianceSH[0], sizeof(glm::vec4) * 3);
		for (const auto& l : rig.DynamicLights)
		{
			h = FnvMix(h, &l.PositionType, sizeof(glm::vec4) * 3);
		}
		return h;
	}

	GIBakeResult GIProbeSolver::BakeProbes(
		const std::vector<GIProxySurface>& proxies,
		const std::vector<GIProbeVolumeData>& volumes,
		const LightRig& rig,
		uint32_t raysPerProbe,
		bool enableSecondBounce,
		std::atomic<float>* outProgress)
	{
		const auto bakeStart = std::chrono::steady_clock::now();
		GIBakeResult result;
		result.SceneHash = ComputeSceneHash(proxies, volumes, rig);
		const uint32_t rayCount = std::clamp(raysPerProbe, 16u, 256u);
		result.RaysPerProbe = rayCount;
		if (outProgress)
			outProgress->store(0.02f, std::memory_order_relaxed);

		// Precompute uniform Fibonacci sphere ray directions
		std::vector<glm::vec3> rayDirs(rayCount);
		for (uint32_t r = 0; r < rayCount; ++r)
		{
			const float y = 1.0f - (static_cast<float>(r) + 0.5f) * (2.0f / static_cast<float>(rayCount));
			const float rad = std::sqrt(std::max(0.0f, 1.0f - y * y));
			const float theta = kGoldenAngle * static_cast<float>(r);
			rayDirs[r] = glm::vec3(std::cos(theta) * rad, y, std::sin(theta) * rad);
		}

		std::vector<glm::vec3> probeWorldPositions;
		for (const GIProbeVolumeData& vol : volumes)
		{
			if (!vol.Enabled || vol.BounceIntensity <= 0.0f)
				continue;
			if (result.Volumes.size() >= MaxProbeVolumes)
				break;

			uint32_t gx = std::clamp<uint32_t>(vol.GridCountX, 1u, 12u);
			uint32_t gy = std::clamp<uint32_t>(vol.GridCountY, 1u, 8u);
			uint32_t gz = std::clamp<uint32_t>(vol.GridCountZ, 1u, 12u);
			const uint32_t needed = gx * gy * gz;
			const uint32_t baseIndex = static_cast<uint32_t>(probeWorldPositions.size());
			const bool hasGrid = (baseIndex + needed <= MaxTotalProbes) && !proxies.empty();

			const glm::mat3 invRot = glm::transpose(vol.Rotation);
			GpuGIProbeVolume gpuVol;
			gpuVol.CenterBlend = glm::vec4(vol.Center, std::max(0.05f, vol.BlendDistance));
			gpuVol.HalfExtentsInt = glm::vec4(glm::max(vol.WorldHalfExtents, glm::vec3(0.1f)), std::max(0.0f, vol.BounceIntensity));
			// Store rows of world-to-local matrix (invRot) for fast dot-product OBB transform in shader
			gpuVol.InvRotRow0 = glm::vec4(invRot[0][0], invRot[1][0], invRot[2][0], static_cast<float>(gx));
			gpuVol.InvRotRow1 = glm::vec4(invRot[0][1], invRot[1][1], invRot[2][1], static_cast<float>(gy));
			gpuVol.InvRotRow2 = glm::vec4(invRot[0][2], invRot[1][2], invRot[2][2], static_cast<float>(gz));
			gpuVol.SkyTintOffset = glm::vec4(vol.SkyBounceTint, static_cast<float>(baseIndex));
			gpuVol.GroundFlags = glm::vec4(vol.GroundBounceColor, hasGrid ? 1.0f : 0.0f);
			gpuVol.Meta = glm::vec4(0.0f);
			result.Volumes.push_back(gpuVol);

			if (hasGrid)
			{
				for (uint32_t iz = 0; iz < gz; ++iz)
				{
					const float fz = (gz > 1u) ? (static_cast<float>(iz) / static_cast<float>(gz - 1u) * 2.0f - 1.0f) : 0.0f;
					for (uint32_t iy = 0; iy < gy; ++iy)
					{
						const float fy = (gy > 1u) ? (static_cast<float>(iy) / static_cast<float>(gy - 1u) * 2.0f - 1.0f) : 0.0f;
						for (uint32_t ix = 0; ix < gx; ++ix)
						{
							const float fx = (gx > 1u) ? (static_cast<float>(ix) / static_cast<float>(gx - 1u) * 2.0f - 1.0f) : 0.0f;
							// Inset slightly (0.90) from outer walls so boundary probes stay inside rooms
							const glm::vec3 localPos = glm::vec3(fx, fy, fz) * (vol.WorldHalfExtents * 0.90f);
							probeWorldPositions.push_back(vol.Center + vol.Rotation * localPos);
						}
					}
				}
			}
		}

		if (!result.Volumes.empty())
			result.Volumes[0].Meta.x = static_cast<float>(result.Volumes.size());

		const size_t totalProbes = probeWorldPositions.size();
		result.Probes.resize(totalProbes);
		result.TotalProbeCount = static_cast<uint32_t>(totalProbes);
		if (totalProbes == 0)
			return result;

		const glm::vec3 faceAxes[6] = {
			{ 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f }, {  0.0f,-1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f }, {  0.0f, 0.0f,-1.0f }
		};

		const float passSpan = enableSecondBounce ? 0.5f : 1.0f;
		auto runBouncePass = [&](const GIBakeResult* prevBounce, float progressBase)
		{
			std::vector<GpuGIProbeIrradiance> nextProbes(totalProbes);
			double skyVisAccum = 0.0;

			for (size_t p = 0; p < totalProbes; ++p)
			{
				const glm::vec3 probePos = probeWorldPositions[p];
				glm::vec3 faceRad[6] = {};
				float faceSky[6] = {};
				float faceWeight[6] = {};

				for (uint32_t r = 0; r < rayCount; ++r)
				{
					const glm::vec3& dir = rayDirs[r];
					RayHit hit;
					glm::vec3 rayRadiance(0.0f);
					float raySkyVis = 0.0f;

					if (TraceSceneRay(proxies, probePos, dir, 45.0f, hit))
					{
						const GIProxySurface& surf = proxies[hit.ProxyIndex];
						// Flip hit normal if probe happens to lie inside a thin shell
						const glm::vec3 hitN = (glm::dot(hit.Normal, -dir) >= 0.0f) ? hit.Normal : -hit.Normal;
						rayRadiance = EvaluateDirectAtSurface(proxies, rig, hit.Position, hitN, surf.AlbedoLinear)
							+ surf.EmissiveLinear;

						// Add 2nd-bounce multi-bounce irradiance from previous pass!
						if (prevBounce)
						{
							const glm::vec3 prevIrr = SampleBakedIrradiance(*prevBounce, hit.Position + hitN * 0.05f, hitN);
							rayRadiance += surf.AlbedoLinear * prevIrr * 0.75f;
						}
						raySkyVis = 0.0f;
					}
					else
					{
						// Escaped to open sky: sample atmospheric sky SH
						rayRadiance = EvaluateSkySH(rig.Uniforms, dir);
						raySkyVis = 1.0f;
					}

					for (int f = 0; f < 6; ++f)
					{
						const float w = std::max(glm::dot(dir, faceAxes[f]), 0.0f);
						if (w > 0.0f)
						{
							faceRad[f] += rayRadiance * w;
							faceSky[f] += raySkyVis * w;
							faceWeight[f] += w;
						}
					}
				}

				float probeSkyAvg = 0.0f;
				for (int f = 0; f < 6; ++f)
				{
					const float invW = faceWeight[f] > 1e-5f ? (1.0f / faceWeight[f]) : 1.0f;
					const glm::vec3 irr = glm::max(faceRad[f] * invW * 1.65f, glm::vec3(0.0f));
					const float sv = glm::clamp(faceSky[f] * invW, 0.0f, 1.0f);
					nextProbes[p].Faces[f] = glm::vec4(irr, sv);
					probeSkyAvg += sv;
				}
				skyVisAccum += static_cast<double>(probeSkyAvg) / 6.0;
				if (outProgress)
				{
					const float frac = progressBase + passSpan * (static_cast<float>(p + 1) / static_cast<float>(totalProbes));
					outProgress->store(std::clamp(frac, 0.0f, 1.0f), std::memory_order_relaxed);
				}
			}

			result.Probes = std::move(nextProbes);
			result.AverageSkyVisibility = static_cast<float>(skyVisAccum / static_cast<double>(totalProbes));
		};

		// Bounce 1: Direct light + Real shadow rays + Real sky occlusion
		runBouncePass(nullptr, 0.0f);
		// Bounce 2: True multi-bounce color bleeding around corners!
		if (enableSecondBounce)
		{
			GIBakeResult bounce1Snapshot = result;
			runBouncePass(&bounce1Snapshot, 0.5f);
		}

		result.BakeDurationMs = static_cast<float>(
			std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bakeStart).count());
		if (outProgress)
			outProgress->store(1.0f, std::memory_order_relaxed);
		ReportBakeStats(result.TotalProbeCount, result.AverageSkyVisibility);
		return result;
	}

	glm::vec3 GIProbeSolver::SampleBakedIrradiance(
		const GIBakeResult& baked,
		const glm::vec3& worldPosition,
		const glm::vec3& worldNormal,
		float* outSkyVisibility)
	{
		const glm::vec3 N = glm::length(worldNormal) > 1e-5f ? glm::normalize(worldNormal) : glm::vec3(0.0f, 1.0f, 0.0f);
		glm::vec3 accumIrr(0.0f);
		float accumSkyVis = 0.0f;
		float totalWeight = 0.0f;

		for (const GpuGIProbeVolume& vol : baked.Volumes)
		{
			const glm::vec3 center(vol.CenterBlend);
			const float blendDist = std::max(vol.CenterBlend.w, 1e-4f);
			const glm::vec3 halfExt = glm::max(glm::vec3(vol.HalfExtentsInt), glm::vec3(1e-4f));
			const float intensity = vol.HalfExtentsInt.w;
			if (intensity <= 0.0f)
				continue;

			const glm::vec3 rel = worldPosition - center;
			const glm::vec3 localPos(
				glm::dot(glm::vec3(vol.InvRotRow0), rel),
				glm::dot(glm::vec3(vol.InvRotRow1), rel),
				glm::dot(glm::vec3(vol.InvRotRow2), rel));
			const glm::vec3 excess = glm::max(glm::abs(localPos) - halfExt, glm::vec3(0.0f));
			const float outsideDist = glm::length(excess);
			if (outsideDist >= blendDist)
				continue;

			const float t = glm::clamp(outsideDist / blendDist, 0.0f, 1.0f);
			const float w = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));

			glm::vec3 volIrr(0.0f);
			float volSky = 1.0f;
			if (vol.GroundFlags.w > 0.5f && !baked.Probes.empty())
			{
				const uint32_t gx = std::max(1u, static_cast<uint32_t>(std::round(vol.InvRotRow0.w)));
				const uint32_t gy = std::max(1u, static_cast<uint32_t>(std::round(vol.InvRotRow1.w)));
				const uint32_t gz = std::max(1u, static_cast<uint32_t>(std::round(vol.InvRotRow2.w)));
				const uint32_t base = static_cast<uint32_t>(std::round(vol.SkyTintOffset.w));

				const glm::vec3 uvw = glm::clamp((localPos / (halfExt * 0.90f)) * 0.5f + 0.5f, glm::vec3(0.0f), glm::vec3(1.0f));
				const float fx = uvw.x * static_cast<float>(gx - 1u);
				const float fy = uvw.y * static_cast<float>(gy - 1u);
				const float fz = uvw.z * static_cast<float>(gz - 1u);
				const uint32_t x0 = std::min(static_cast<uint32_t>(fx), gx - 1u);
				const uint32_t y0 = std::min(static_cast<uint32_t>(fy), gy - 1u);
				const uint32_t z0 = std::min(static_cast<uint32_t>(fz), gz - 1u);
				const uint32_t x1 = std::min(x0 + 1u, gx - 1u);
				const uint32_t y1 = std::min(y0 + 1u, gy - 1u);
				const uint32_t z1 = std::min(z0 + 1u, gz - 1u);
				const float tx = fx - static_cast<float>(x0);
				const float ty = fy - static_cast<float>(y0);
				const float tz = fz - static_cast<float>(z0);

				auto sampleIdx = [&](uint32_t ix, uint32_t iy, uint32_t iz, float& sv) -> glm::vec3
				{
					const uint32_t idx = base + (iz * gy + iy) * gx + ix;
					if (idx >= baked.Probes.size())
					{
						sv = 1.0f;
						return glm::vec3(0.0f);
					}
					return EvaluateAmbientCube(baked.Probes[idx], N, &sv);
				};

				float sv[8];
				glm::vec3 c[8];
				c[0] = sampleIdx(x0, y0, z0, sv[0]);
				c[1] = sampleIdx(x1, y0, z0, sv[1]);
				c[2] = sampleIdx(x0, y1, z0, sv[2]);
				c[3] = sampleIdx(x1, y1, z0, sv[3]);
				c[4] = sampleIdx(x0, y0, z1, sv[4]);
				c[5] = sampleIdx(x1, y0, z1, sv[5]);
				c[6] = sampleIdx(x0, y1, z1, sv[6]);
				c[7] = sampleIdx(x1, y1, z1, sv[7]);

				const glm::vec3 c00 = glm::mix(c[0], c[1], tx);
				const glm::vec3 c10 = glm::mix(c[2], c[3], tx);
				const glm::vec3 c01 = glm::mix(c[4], c[5], tx);
				const glm::vec3 c11 = glm::mix(c[6], c[7], tx);
				volIrr = glm::mix(glm::mix(c00, c10, ty), glm::mix(c01, c11, ty), tz) * intensity;

				const float s00 = glm::mix(sv[0], sv[1], tx);
				const float s10 = glm::mix(sv[2], sv[3], tx);
				const float s01 = glm::mix(sv[4], sv[5], tx);
				const float s11 = glm::mix(sv[6], sv[7], tx);
				volSky = glm::mix(glm::mix(s00, s10, ty), glm::mix(s01, s11, ty), tz);
			}
			else
			{
				const float up = glm::clamp(N.y * 0.5f + 0.5f, 0.0f, 1.0f);
				volIrr = glm::mix(glm::vec3(vol.GroundFlags), glm::vec3(vol.SkyTintOffset), up) * intensity;
			}

			accumIrr += volIrr * w;
			accumSkyVis += volSky * w;
			totalWeight += w;
		}

		if (totalWeight > 1e-5f)
		{
			if (outSkyVisibility)
				*outSkyVisibility = accumSkyVis / totalWeight;
			return accumIrr / totalWeight;
		}
		if (outSkyVisibility)
			*outSkyVisibility = 1.0f;
		return glm::vec3(0.0f);
	}

	void GIProbeSolver::RequestForceRebuild()
	{
		s_ForceRebuild.store(true, std::memory_order_relaxed);
	}

	bool GIProbeSolver::ConsumeForceRebuild()
	{
		return s_ForceRebuild.exchange(false, std::memory_order_relaxed);
	}

	uint32_t GIProbeSolver::GetLastBakedProbeCount()
	{
		return s_LastProbeCount.load(std::memory_order_relaxed);
	}

	float GIProbeSolver::GetLastAverageSkyVisibility()
	{
		return s_LastAvgSkyVis.load(std::memory_order_relaxed);
	}

	void GIProbeSolver::ReportBakeStats(uint32_t probeCount, float avgSkyVis)
	{
		s_LastProbeCount.store(probeCount, std::memory_order_relaxed);
		s_LastAvgSkyVis.store(avgSkyVis, std::memory_order_relaxed);
	}

	void GIProbeSolver::SetBakingState(bool isBaking, float progress, uint32_t raysPerProbe)
	{
		s_IsBaking.store(isBaking, std::memory_order_relaxed);
		s_BakeProgress.store(std::clamp(progress, 0.0f, 1.0f), std::memory_order_relaxed);
		if (raysPerProbe > 0u)
			s_LastRaysPerProbe.store(raysPerProbe, std::memory_order_relaxed);
	}

	void GIProbeSolver::ReportBakeCompleted(uint32_t probeCount, uint32_t raysPerProbe,
		float avgSkyVis, float durationMs, bool wasManual)
	{
		s_LastProbeCount.store(probeCount, std::memory_order_relaxed);
		s_LastRaysPerProbe.store(raysPerProbe, std::memory_order_relaxed);
		s_LastAvgSkyVis.store(avgSkyVis, std::memory_order_relaxed);
		s_LastDurationMs.store(durationMs, std::memory_order_relaxed);
		s_LastWasManual.store(wasManual, std::memory_order_relaxed);
		s_BakeGeneration.fetch_add(1u, std::memory_order_relaxed);
		s_BakeProgress.store(1.0f, std::memory_order_relaxed);
		s_IsBaking.store(false, std::memory_order_relaxed);
		if (wasManual)
			s_PendingManualToast.store(true, std::memory_order_release);
	}

	GIBakeStatus GIProbeSolver::GetBakeStatus()
	{
		GIBakeStatus s;
		s.IsBaking = s_IsBaking.load(std::memory_order_relaxed);
		s.Progress = s_BakeProgress.load(std::memory_order_relaxed);
		s.Generation = s_BakeGeneration.load(std::memory_order_relaxed);
		s.ProbeCount = s_LastProbeCount.load(std::memory_order_relaxed);
		s.RaysPerProbe = s_LastRaysPerProbe.load(std::memory_order_relaxed);
		s.AverageSkyVisibility = s_LastAvgSkyVis.load(std::memory_order_relaxed);
		s.LastDurationMs = s_LastDurationMs.load(std::memory_order_relaxed);
		s.LastWasManual = s_LastWasManual.load(std::memory_order_relaxed);
		return s;
	}

	bool GIProbeSolver::ConsumeCompletedManualNotification(GIBakeStatus& outStatus)
	{
		if (!s_PendingManualToast.exchange(false, std::memory_order_acq_rel))
			return false;
		outStatus = GetBakeStatus();
		return true;
	}

	void GIProbeSolver::PublishLiveBakeResult(const GIBakeResult& result)
	{
		std::lock_guard<std::mutex> lock(s_LiveBakeMutex);
		s_LiveBakeSnapshot = result;
	}

	bool GIProbeSolver::TrySampleLiveProbeColor(const glm::vec3& worldPosition, glm::vec3& outLinearColor)
	{
		std::lock_guard<std::mutex> lock(s_LiveBakeMutex);
		if (s_LiveBakeSnapshot.Volumes.empty() || s_LiveBakeSnapshot.Probes.empty())
			return false;
		// Average irradiance across all 6 principal directions to show authentic omnidirectional probe bounce color
		const glm::vec3 dirs[6] = {
			{ 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
			{ 0.0f, 1.0f, 0.0f }, {  0.0f,-1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f }, {  0.0f, 0.0f,-1.0f }
		};
		glm::vec3 sum(0.0f);
		for (int i = 0; i < 6; ++i)
			sum += SampleBakedIrradiance(s_LiveBakeSnapshot, worldPosition, dirs[i]);
		outLinearColor = sum * (1.0f / 6.0f);
		return true;
	}
}
