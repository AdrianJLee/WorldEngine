#include "wldpch.h"
#include "World/Renderer/GIProbeSolver.h"

#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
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
			bool HitBackface = false;
		};

		// =========================================================================
		// True Triangle + Primitive Binned SAH-BVH Raytracer (DDGI World Geometry)
		// =========================================================================
		struct BvhPrimRef
		{
			glm::vec3 BoxMin { 0.0f };
			glm::vec3 BoxMax { 0.0f };
			glm::vec3 Centroid { 0.0f };
			uint32_t ProxyIndex = 0;
			uint32_t TriIndex = UINT32_MAX; // UINT32_MAX => analytical OBB/Sphere primitive
		};

		struct BvhNode
		{
			glm::vec3 BoxMin { 1e9f };
			glm::vec3 BoxMax { -1e9f };
			uint32_t LeftFirst = 0;  // If Count > 0: first prim index; else: left child node index
			uint32_t Count = 0;      // 0 = internal node, >0 = leaf prim count
		};

		struct GpuBvhScene
		{
			const std::vector<GIProxySurface>* Proxies = nullptr;
			std::vector<BvhPrimRef> Prims;
			std::vector<BvhNode> Nodes;
			uint32_t TotalTriangles = 0;

			void Build(const std::vector<GIProxySurface>& proxies)
			{
				Proxies = &proxies;
				Prims.clear();
				Nodes.clear();
				TotalTriangles = 0;

				for (uint32_t pi = 0; pi < static_cast<uint32_t>(proxies.size()); ++pi)
				{
					const GIProxySurface& s = proxies[pi];
					if (!s.Triangles.empty())
					{
						for (uint32_t ti = 0; ti < static_cast<uint32_t>(s.Triangles.size()); ++ti)
						{
							const GITriangle& tri = s.Triangles[ti];
							BvhPrimRef ref;
							ref.BoxMin = glm::min(glm::min(tri.V0, tri.V1), tri.V2) - glm::vec3(1e-4f);
							ref.BoxMax = glm::max(glm::max(tri.V0, tri.V1), tri.V2) + glm::vec3(1e-4f);
							ref.Centroid = (tri.V0 + tri.V1 + tri.V2) * (1.0f / 3.0f);
							ref.ProxyIndex = pi;
							ref.TriIndex = ti;
							Prims.push_back(ref);
							++TotalTriangles;
						}
					}
					else
					{
						glm::vec3 worldExt(0.0f);
						if (s.IsSphere)
						{
							const float r = std::max(s.HalfExtents.x, std::max(s.HalfExtents.y, s.HalfExtents.z));
							worldExt = glm::vec3(r);
						}
						else
						{
							for (int c = 0; c < 3; ++c)
								worldExt += glm::abs(s.Rotation[c]) * s.HalfExtents[c];
						}
						BvhPrimRef ref;
						ref.BoxMin = s.Center - worldExt - glm::vec3(1e-4f);
						ref.BoxMax = s.Center + worldExt + glm::vec3(1e-4f);
						ref.Centroid = s.Center;
						ref.ProxyIndex = pi;
						ref.TriIndex = UINT32_MAX;
						Prims.push_back(ref);
					}
				}

				if (Prims.empty())
					return;

				Nodes.reserve(Prims.size() * 2u);
				BvhNode root;
				root.LeftFirst = 0;
				root.Count = static_cast<uint32_t>(Prims.size());
				Nodes.push_back(root);
				UpdateBounds(0);
				Subdivide(0);
			}

			void UpdateBounds(uint32_t nodeIdx)
			{
				BvhNode& n = Nodes[nodeIdx];
				n.BoxMin = glm::vec3(1e9f);
				n.BoxMax = glm::vec3(-1e9f);
				for (uint32_t i = 0; i < n.Count; ++i)
				{
					const BvhPrimRef& p = Prims[n.LeftFirst + i];
					n.BoxMin = glm::min(n.BoxMin, p.BoxMin);
					n.BoxMax = glm::max(n.BoxMax, p.BoxMax);
				}
			}

			static float SurfaceArea(const glm::vec3& bMin, const glm::vec3& bMax)
			{
				const glm::vec3 e = glm::max(bMax - bMin, glm::vec3(0.0f));
				return 2.0f * (e.x * e.y + e.y * e.z + e.z * e.x);
			}

			void Subdivide(uint32_t nodeIdx)
			{
				const uint32_t count = Nodes[nodeIdx].Count;
				const uint32_t first = Nodes[nodeIdx].LeftFirst;
				if (count <= 4u)
					return;

				// Binned SAH split search (8 bins across all 3 axes)
				constexpr int kBins = 8;
				int bestAxis = -1;
				float bestPos = 0.0f;
				float bestCost = static_cast<float>(count) * SurfaceArea(Nodes[nodeIdx].BoxMin, Nodes[nodeIdx].BoxMax);

				for (int axis = 0; axis < 3; ++axis)
				{
					float cMin = 1e9f, cMax = -1e9f;
					for (uint32_t i = 0; i < count; ++i)
					{
						const float c = Prims[first + i].Centroid[axis];
						cMin = std::min(cMin, c);
						cMax = std::max(cMax, c);
					}
					if (cMax - cMin < 1e-5f)
						continue;

					struct Bin { glm::vec3 Min { 1e9f }; glm::vec3 Max { -1e9f }; uint32_t Count = 0; };
					Bin bins[kBins];
					const float scale = static_cast<float>(kBins) / (cMax - cMin);
					for (uint32_t i = 0; i < count; ++i)
					{
						const BvhPrimRef& p = Prims[first + i];
						const int b = std::clamp(static_cast<int>((p.Centroid[axis] - cMin) * scale), 0, kBins - 1);
						bins[b].Count++;
						bins[b].Min = glm::min(bins[b].Min, p.BoxMin);
						bins[b].Max = glm::max(bins[b].Max, p.BoxMax);
					}

					float leftArea[kBins - 1], rightArea[kBins - 1];
					uint32_t leftCount[kBins - 1], rightCount[kBins - 1];
					glm::vec3 lMin(1e9f), lMax(-1e9f), rMin(1e9f), rMax(-1e9f);
					uint32_t lSum = 0, rSum = 0;
					for (int i = 0; i < kBins - 1; ++i)
					{
						lSum += bins[i].Count;
						if (bins[i].Count > 0) { lMin = glm::min(lMin, bins[i].Min); lMax = glm::max(lMax, bins[i].Max); }
						leftCount[i] = lSum;
						leftArea[i] = (lSum > 0) ? SurfaceArea(lMin, lMax) : 0.0f;

						const int ri = kBins - 1 - i;
						rSum += bins[ri].Count;
						if (bins[ri].Count > 0) { rMin = glm::min(rMin, bins[ri].Min); rMax = glm::max(rMax, bins[ri].Max); }
						rightCount[kBins - 2 - i] = rSum;
						rightArea[kBins - 2 - i] = (rSum > 0) ? SurfaceArea(rMin, rMax) : 0.0f;
					}

					const float binWidth = (cMax - cMin) / static_cast<float>(kBins);
					for (int i = 0; i < kBins - 1; ++i)
					{
						if (leftCount[i] == 0 || rightCount[i] == 0)
							continue;
						const float cost = static_cast<float>(leftCount[i]) * leftArea[i]
							+ static_cast<float>(rightCount[i]) * rightArea[i];
						if (cost < bestCost)
						{
							bestCost = cost;
							bestAxis = axis;
							bestPos = cMin + static_cast<float>(i + 1) * binWidth;
						}
					}
				}

				if (bestAxis < 0)
					return;

				auto midIt = std::partition(Prims.begin() + first, Prims.begin() + first + count,
					[bestAxis, bestPos](const BvhPrimRef& p) { return p.Centroid[bestAxis] < bestPos; });
				const uint32_t leftCnt = static_cast<uint32_t>(std::distance(Prims.begin() + first, midIt));
				if (leftCnt == 0u || leftCnt == count)
					return;

				const uint32_t leftIdx = static_cast<uint32_t>(Nodes.size());
				Nodes.push_back(BvhNode{});
				Nodes.push_back(BvhNode{});
				Nodes[leftIdx].LeftFirst = first;
				Nodes[leftIdx].Count = leftCnt;
				Nodes[leftIdx + 1u].LeftFirst = first + leftCnt;
				Nodes[leftIdx + 1u].Count = count - leftCnt;
				Nodes[nodeIdx].LeftFirst = leftIdx;
				Nodes[nodeIdx].Count = 0u;

				UpdateBounds(leftIdx);
				UpdateBounds(leftIdx + 1u);
				Subdivide(leftIdx);
				Subdivide(leftIdx + 1u);
			}
		};

		bool IntersectRayAABB(const glm::vec3& origin, const glm::vec3& invDir,
			const glm::vec3& bMin, const glm::vec3& bMax, float maxDist, float& outNear)
		{
			const glm::vec3 t0 = (bMin - origin) * invDir;
			const glm::vec3 t1 = (bMax - origin) * invDir;
			const glm::vec3 tSmall = glm::min(t0, t1);
			const glm::vec3 tBig = glm::max(t0, t1);
			const float tNear = std::max(std::max(tSmall.x, tSmall.y), std::max(tSmall.z, 0.0f));
			const float tFar = std::min(std::min(tBig.x, tBig.y), std::min(tBig.z, maxDist));
			outNear = tNear;
			return tNear <= tFar;
		}

		bool IntersectRayTriangle(const glm::vec3& origin, const glm::vec3& dir,
			const GITriangle& tri, float maxDist, float& outT, glm::vec3& outNormal, bool& outBackface)
		{
			const glm::vec3 e1 = tri.V1 - tri.V0;
			const glm::vec3 e2 = tri.V2 - tri.V0;
			const glm::vec3 pvec = glm::cross(dir, e2);
			const float det = glm::dot(e1, pvec);
			if (std::abs(det) < 1e-7f)
				return false;
			const float invDet = 1.0f / det;
			const glm::vec3 tvec = origin - tri.V0;
			const float u = glm::dot(tvec, pvec) * invDet;
			if (u < 0.0f || u > 1.0f)
				return false;
			const glm::vec3 qvec = glm::cross(tvec, e1);
			const float v = glm::dot(dir, qvec) * invDet;
			if (v < 0.0f || (u + v) > 1.0f)
				return false;
			const float t = glm::dot(e2, qvec) * invDet;
			if (t <= 0.004f || t >= maxDist)
				return false;
			outT = t;
			outNormal = tri.Normal;
			outBackface = (glm::dot(tri.Normal, dir) > 0.0f);
			return true;
		}

		bool IntersectRayOBB(const glm::vec3& origin, const glm::vec3& dir,
			const GIProxySurface& surf, float maxDist, float& outT, glm::vec3& outNormal, bool& outBackface)
		{
			const glm::vec3 localO = surf.InvRotation * (origin - surf.Center);
			const glm::vec3 localD = surf.InvRotation * dir;
			outBackface = false;

			if (surf.IsSphere)
			{
				const float r = std::max(surf.HalfExtents.x, std::max(surf.HalfExtents.y, surf.HalfExtents.z));
				const float b = glm::dot(localO, localD);
				const float c = glm::dot(localO, localO) - r * r;
				const float disc = b * b - c;
				if (disc < 0.0f)
					return false;
				const float sd = std::sqrt(disc);
				float t = -b - sd;
				if (t < 0.004f)
				{
					t = -b + sd;
					outBackface = true;
				}
				if (t < 0.004f || t >= maxDist)
					return false;
				outT = t;
				const glm::vec3 hitLocal = localO + localD * t;
				outNormal = glm::normalize(surf.Rotation * hitLocal);
				return true;
			}

			float tMin = 0.004f;
			float tMax = maxDist;
			int hitAxis = -1;
			float hitSign = 1.0f;

			for (int axis = 0; axis < 3; ++axis)
			{
				const float ext = std::max(surf.HalfExtents[axis], 0.002f);
				const float o = localO[axis];
				const float d = localD[axis];
				if (std::abs(d) < 1e-7f)
				{
					if (o < -ext || o > ext)
						return false;
				}
				else
				{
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
			}

			if (hitAxis < 0)
			{
				// Origin lies inside this solid OBB -> flag backface for DDGI probe classification!
				outBackface = true;
				outT = tMax;
				const glm::vec3 hitLocal = localO + localD * tMax;
				const glm::vec3 normExt = glm::abs(hitLocal) / glm::max(surf.HalfExtents, glm::vec3(0.002f));
				glm::vec3 localN(0.0f);
				if (normExt.x >= normExt.y && normExt.x >= normExt.z) localN.x = hitLocal.x >= 0.0f ? 1.0f : -1.0f;
				else if (normExt.y >= normExt.x && normExt.y >= normExt.z) localN.y = hitLocal.y >= 0.0f ? 1.0f : -1.0f;
				else localN.z = hitLocal.z >= 0.0f ? 1.0f : -1.0f;
				outNormal = glm::normalize(surf.Rotation * localN);
				return (outT >= 0.004f && outT < maxDist);
			}

			outT = tMin;
			glm::vec3 localN(0.0f);
			localN[hitAxis] = hitSign;
			outNormal = glm::normalize(surf.Rotation * localN);
			return true;
		}

		bool TraceBvhRay(const GpuBvhScene& bvh, const glm::vec3& origin, const glm::vec3& dir, float maxDist, RayHit& outHit)
		{
			outHit.Distance = maxDist;
			outHit.ProxyIndex = -1;
			outHit.HitBackface = false;
			if (bvh.Nodes.empty() || !bvh.Proxies)
				return false;

			const glm::vec3 invDir(
				std::abs(dir.x) > 1e-7f ? (1.0f / dir.x) : 1e7f,
				std::abs(dir.y) > 1e-7f ? (1.0f / dir.y) : 1e7f,
				std::abs(dir.z) > 1e-7f ? (1.0f / dir.z) : 1e7f);

			uint32_t stack[64];
			int stackTop = 0;
			float rootNear = 0.0f;
			if (!IntersectRayAABB(origin, invDir, bvh.Nodes[0].BoxMin, bvh.Nodes[0].BoxMax, maxDist, rootNear))
				return false;
			stack[stackTop++] = 0u;

			while (stackTop > 0)
			{
				const BvhNode& node = bvh.Nodes[stack[--stackTop]];
				if (node.Count > 0u)
				{
					for (uint32_t i = 0; i < node.Count; ++i)
					{
						const BvhPrimRef& ref = bvh.Prims[node.LeftFirst + i];
						const GIProxySurface& surf = (*bvh.Proxies)[ref.ProxyIndex];
						float t = 0.0f;
						glm::vec3 n(0.0f, 1.0f, 0.0f);
						bool bf = false;
						bool hit = false;
						if (ref.TriIndex != UINT32_MAX)
							hit = IntersectRayTriangle(origin, dir, surf.Triangles[ref.TriIndex], outHit.Distance, t, n, bf);
						else
							hit = IntersectRayOBB(origin, dir, surf, outHit.Distance, t, n, bf);

						if (hit && t < outHit.Distance)
						{
							outHit.Distance = t;
							outHit.Position = origin + dir * t;
							outHit.Normal = n;
							outHit.ProxyIndex = static_cast<int>(ref.ProxyIndex);
							outHit.HitBackface = bf;
						}
					}
				}
				else
				{
					const uint32_t c0 = node.LeftFirst;
					const uint32_t c1 = c0 + 1u;
					float n0 = 0.0f, n1 = 0.0f;
					const bool h0 = IntersectRayAABB(origin, invDir, bvh.Nodes[c0].BoxMin, bvh.Nodes[c0].BoxMax, outHit.Distance, n0);
					const bool h1 = IntersectRayAABB(origin, invDir, bvh.Nodes[c1].BoxMin, bvh.Nodes[c1].BoxMax, outHit.Distance, n1);
					if (h0 && h1)
					{
						// Push farther child first so nearer child is popped first
						if (n0 < n1)
						{
							if (stackTop < 63) stack[stackTop++] = c1;
							if (stackTop < 63) stack[stackTop++] = c0;
						}
						else
						{
							if (stackTop < 63) stack[stackTop++] = c0;
							if (stackTop < 63) stack[stackTop++] = c1;
						}
					}
					else if (h0 && stackTop < 64)
						stack[stackTop++] = c0;
					else if (h1 && stackTop < 64)
						stack[stackTop++] = c1;
				}
			}
			return outHit.ProxyIndex >= 0;
		}

		bool TraceBvhShadow(const GpuBvhScene& bvh, const glm::vec3& origin, const glm::vec3& dir, float maxDist)
		{
			RayHit hit;
			return TraceBvhRay(bvh, origin, dir, maxDist, hit);
		}
		glm::vec3 EvaluateSkySH(const LightUniforms& uniforms, const glm::vec3& dir)
		{
			const float up = glm::clamp(dir.y * 0.5f + 0.5f, 0.0f, 1.0f);
			const float horizon = 1.0f - std::abs(dir.y);
			const glm::vec3 zenith(uniforms.SkyIrradianceSH[0]);
			const glm::vec3 hor(uniforms.SkyIrradianceSH[1]);
			const glm::vec3 ground(uniforms.SkyIrradianceSH[2]);
			return glm::max(glm::mix(ground, zenith, up) + hor * (horizon * 0.45f), glm::vec3(0.0f));
		}

		glm::vec3 EvaluateDirectAtSurface(
			const GpuBvhScene& bvh,
			const LightRig& rig,
			const glm::vec3& pos,
			const glm::vec3& normal,
			const glm::vec3& albedoLinear)
		{
			glm::vec3 total(0.0f);
			const glm::vec3 shadowOrigin = pos + normal * 0.04f;

			for (const GpuLightEx& l : rig.DynamicLights)
			{
				const float lType = l.PositionType.w;
				const glm::vec3 lCol = glm::vec3(l.ColorIntensity) * l.ColorIntensity.a;
				if (glm::dot(lCol, lCol) < 1e-8f)
					continue;

				if (lType > 0.5f && lType < 1.5f)
				{
					const glm::vec3 rawDir(l.DirectionRange);
					const glm::vec3 toLight = glm::length(rawDir) > 1e-5f ? -glm::normalize(rawDir) : glm::vec3(0.0f, 1.0f, 0.0f);
					const float nDotL = std::max(glm::dot(normal, toLight), 0.0f);
					if (nDotL <= 0.0f) continue;
					if (TraceBvhShadow(bvh, shadowOrigin, toLight, 80.0f)) continue;
					total += (albedoLinear / kPi) * lCol * nDotL;
				}
				else
				{
					const glm::vec3 toL = glm::vec3(l.PositionType) - pos;
					const float dist = glm::length(toL);
					const float range = std::max(l.DirectionRange.w, 0.05f);
					if (dist >= range || dist < 1e-4f) continue;
					const glm::vec3 toLight = toL / dist;
					const float nDotL = std::max(glm::dot(normal, toLight), 0.0f);
					if (nDotL <= 0.0f) continue;

					const float falloff = glm::clamp(1.0f - dist / range, 0.0f, 1.0f);
					float atten = falloff * falloff;
					if (lType > 1.5f && lType < 2.5f)
					{
						const glm::vec3 spotDir = glm::normalize(glm::vec3(l.DirectionRange));
						const float cosA = glm::dot(spotDir, -toLight);
						const float sf = glm::clamp((cosA - l.Extra0.y) / std::max(l.Extra0.x - l.Extra0.y, 1e-4f), 0.0f, 1.0f);
						atten *= sf * sf;
					}
					else if (lType > 2.5f)
					{
						const glm::vec3 areaFwd = glm::normalize(glm::vec3(l.DirectionRange));
						const float cosFace = glm::dot(areaFwd, -toLight);
						const float facing = (l.Extra0.z > 0.5f) ? std::abs(cosFace) : std::max(cosFace, 0.0f);
						atten *= facing / (1.0f + dist * dist * 0.12f);
					}
					if (atten <= 1e-5f) continue;
					if (TraceBvhShadow(bvh, shadowOrigin, toLight, dist - 0.06f)) continue;
					total += (albedoLinear / kPi) * lCol * (atten * nDotL);
				}
			}
			return total;
		}

		glm::vec3 EvaluateAmbientCube(const GpuGIProbeIrradiance& probe, const glm::vec3& normal, float* outSkyVis)
		{
			const glm::vec3 nSq = normal * normal;
			const int ix = normal.x >= 0.0f ? 0 : 1;
			const int iy = normal.y >= 0.0f ? 2 : 3;
			const int iz = normal.z >= 0.0f ? 4 : 5;
			const glm::vec4 sample = probe.Faces[ix] * nSq.x + probe.Faces[iy] * nSq.y + probe.Faces[iz] * nSq.z;
			if (outSkyVis)
				*outSkyVis = glm::clamp(sample.a, 0.0f, 1.0f);
			return glm::max(glm::vec3(sample), glm::vec3(0.0f));
		}

		float EvaluateChebyshevWeight(const GpuGIProbeIrradiance& probe, const glm::vec3& dirFromProbe, float distToProbe)
		{
			if (probe.DepthVar.w < 0.5f)
				return 1.0f;
			const glm::vec3 dSq = dirFromProbe * dirFromProbe;
			const float muX = (dirFromProbe.x >= 0.0f) ? probe.DepthPos.x : probe.DepthNeg.x;
			const float muY = (dirFromProbe.y >= 0.0f) ? probe.DepthPos.y : probe.DepthNeg.y;
			const float muZ = (dirFromProbe.z >= 0.0f) ? probe.DepthPos.z : probe.DepthNeg.z;
			const float meanDist = muX * dSq.x + muY * dSq.y + muZ * dSq.z;
			if (distToProbe <= meanDist)
				return 1.0f;
			const float variance = std::max(glm::dot(dSq, glm::vec3(probe.DepthVar)), 0.025f);
			const float delta = distToProbe - meanDist;
			const float cheb = variance / (variance + delta * delta);
			return std::max(cheb * cheb * cheb, 0.004f);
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

			// Extract real world-space triangles from loaded custom .wmodel meshes for true SAH-BVH tracing
			if (mr.Mesh.HasPath())
			{
				std::string loadErr;
				if (Ref<Mesh> meshAsset = Mesh::LoadWModel(mr.Mesh.Path, &loadErr))
				{
					const MeshDesc& desc = meshAsset->GetDesc();
					const uint32_t stride = meshAsset->GetLayout().GetStride(0);
					const uint32_t vertCount = meshAsset->GetVertexCount();
					if (stride >= sizeof(glm::vec3) && vertCount >= 3u && desc.Indices.size() >= 3u)
					{
						const uint32_t triCount = static_cast<uint32_t>(desc.Indices.size() / 3u);
						const uint32_t step = std::max(1u, triCount / 1024u);
						surf.Triangles.reserve(std::min<uint32_t>(triCount, 1024u));
						for (uint32_t ti = 0; ti < triCount; ti += step)
						{
							const uint32_t i0 = desc.Indices[ti * 3u + 0u];
							const uint32_t i1 = desc.Indices[ti * 3u + 1u];
							const uint32_t i2 = desc.Indices[ti * 3u + 2u];
							if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
								continue;
							glm::vec3 p0, p1, p2;
							std::memcpy(&p0, desc.VertexData.data() + static_cast<size_t>(i0) * stride, sizeof(glm::vec3));
							std::memcpy(&p1, desc.VertexData.data() + static_cast<size_t>(i1) * stride, sizeof(glm::vec3));
							std::memcpy(&p2, desc.VertexData.data() + static_cast<size_t>(i2) * stride, sizeof(glm::vec3));
							GITriangle tri;
							tri.V0 = glm::vec3(worldMat * glm::vec4(p0, 1.0f));
							tri.V1 = glm::vec3(worldMat * glm::vec4(p1, 1.0f));
							tri.V2 = glm::vec3(worldMat * glm::vec4(p2, 1.0f));
							const glm::vec3 crossN = glm::cross(tri.V1 - tri.V0, tri.V2 - tri.V0);
							const float lenN = glm::length(crossN);
							if (lenN > 1e-6f)
							{
								tri.Normal = crossN / lenN;
								surf.Triangles.push_back(tri);
							}
						}
					}
				}
			}

			proxies.push_back(std::move(surf));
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
			const uint32_t triCnt = static_cast<uint32_t>(p.Triangles.size());
			h = FnvMix(h, &triCnt, sizeof(triCnt));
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
			h = FnvMix(h, &l.PositionType, sizeof(glm::vec4) * 3);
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

		// Build Binned SAH-BVH over all real triangles + analytical primitives!
		GpuBvhScene bvh;
		bvh.Build(proxies);
		result.TriangleCount = bvh.TotalTriangles;

		std::vector<glm::vec3> rayDirs(rayCount);
		for (uint32_t i = 0; i < rayCount; ++i)
		{
			const float y = 1.0f - (static_cast<float>(i) + 0.5f) * (2.0f / static_cast<float>(rayCount));
			const float rad = std::sqrt(std::max(0.0f, 1.0f - y * y));
			const float theta = kGoldenAngle * static_cast<float>(i);
			rayDirs[i] = glm::normalize(glm::vec3(std::cos(theta) * rad, y, std::sin(theta) * rad));
		}

		std::vector<glm::vec3> probeWorldPositions;
		uint32_t cursor = 0;

		for (const GIProbeVolumeData& vol : volumes)
		{
			if (!vol.Enabled || vol.BounceIntensity <= 0.0f)
				continue;
			if (result.Volumes.size() >= MaxProbeVolumes)
				break;

			const uint32_t gx = std::clamp<uint32_t>(vol.GridCountX, 1u, 16u);
			const uint32_t gy = std::clamp<uint32_t>(vol.GridCountY, 1u, 16u);
			const uint32_t gz = std::clamp<uint32_t>(vol.GridCountZ, 1u, 16u);
			const uint32_t volProbeCount = gx * gy * gz;
			const bool hasGrid = (cursor + volProbeCount <= MaxTotalProbes);
			const uint32_t baseIndex = hasGrid ? cursor : 0u;

			const glm::mat3 invRot = glm::transpose(vol.Rotation);
			GpuGIProbeVolume gpuVol;
			gpuVol.CenterBlend = glm::vec4(vol.Center, std::max(0.05f, vol.BlendDistance));
			gpuVol.HalfExtentsInt = glm::vec4(glm::max(vol.WorldHalfExtents, glm::vec3(0.1f)), std::max(0.0f, vol.BounceIntensity));
			gpuVol.InvRotRow0 = glm::vec4(invRot[0][0], invRot[1][0], invRot[2][0], static_cast<float>(gx));
			gpuVol.InvRotRow1 = glm::vec4(invRot[0][1], invRot[1][1], invRot[2][1], static_cast<float>(gy));
			gpuVol.InvRotRow2 = glm::vec4(invRot[0][2], invRot[1][2], invRot[2][2], static_cast<float>(gz));
			gpuVol.SkyTintOffset = glm::vec4(vol.SkyBounceTint, static_cast<float>(baseIndex));
			gpuVol.GroundFlags = glm::vec4(vol.GroundBounceColor, hasGrid ? 1.0f : 0.0f);
			gpuVol.Meta = glm::vec4(0.0f);
			result.Volumes.push_back(gpuVol);

			if (hasGrid)
			{
				const glm::vec3 usableHalf = glm::max(vol.WorldHalfExtents, glm::vec3(0.1f)) * 0.90f;
				for (uint32_t iz = 0; iz < gz; ++iz)
				{
					const float fz = (gz > 1u) ? (static_cast<float>(iz) / static_cast<float>(gz - 1u) * 2.0f - 1.0f) : 0.0f;
					for (uint32_t iy = 0; iy < gy; ++iy)
					{
						const float fy = (gy > 1u) ? (static_cast<float>(iy) / static_cast<float>(gy - 1u) * 2.0f - 1.0f) : 0.0f;
						for (uint32_t ix = 0; ix < gx; ++ix)
						{
							const float fx = (gx > 1u) ? (static_cast<float>(ix) / static_cast<float>(gx - 1u) * 2.0f - 1.0f) : 0.0f;
							const glm::vec3 localPos(fx * usableHalf.x, fy * usableHalf.y, fz * usableHalf.z);
							probeWorldPositions.push_back(vol.Center + vol.Rotation * localPos);
						}
					}
				}
				cursor += volProbeCount;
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
		constexpr float kMaxRayDist = 45.0f;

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
				float faceDistSum[6] = {};
				float faceDistSqSum[6] = {};
				float faceDistWeight[6] = {};
				float minHitDist = kMaxRayDist;
				uint32_t backfaceHits = 0u;

				for (uint32_t r = 0; r < rayCount; ++r)
				{
					const glm::vec3& dir = rayDirs[r];
					RayHit hit;
					glm::vec3 rayRadiance(0.0f);
					float raySkyVis = 0.0f;
					float hitDist = kMaxRayDist;

					if (TraceBvhRay(bvh, probePos, dir, kMaxRayDist, hit))
					{
						hitDist = hit.Distance;
						minHitDist = std::min(minHitDist, hitDist);
						if (hit.HitBackface)
							++backfaceHits;

						const GIProxySurface& surf = proxies[hit.ProxyIndex];
						const glm::vec3 hitN = (glm::dot(hit.Normal, -dir) >= 0.0f) ? hit.Normal : -hit.Normal;
						rayRadiance = EvaluateDirectAtSurface(bvh, rig, hit.Position, hitN, surf.AlbedoLinear)
							+ surf.EmissiveLinear;

						if (prevBounce)
						{
							const glm::vec3 prevIrr = SampleBakedIrradiance(*prevBounce, hit.Position + hitN * 0.06f, hitN);
							rayRadiance += surf.AlbedoLinear * prevIrr * 0.75f;
						}
						raySkyVis = 0.0f;
					}
					else
					{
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
							// Sharp lobe weight (w^2) preserves accurate wall distances along each cardinal axis for Chebyshev visibility!
							const float dw = w * w;
							faceDistSum[f] += hitDist * dw;
							faceDistSqSum[f] += (hitDist * hitDist) * dw;
							faceDistWeight[f] += dw;
						}
					}
				}

				float probeSkyAvg = 0.0f;
				float meanD[6] = {};
				float varD[6] = {};
				for (int f = 0; f < 6; ++f)
				{
					const float invW = faceWeight[f] > 1e-5f ? (1.0f / faceWeight[f]) : 1.0f;
					const glm::vec3 irr = glm::max(faceRad[f] * invW * 1.65f, glm::vec3(0.0f));
					const float sv = glm::clamp(faceSky[f] * invW, 0.0f, 1.0f);
					nextProbes[p].Faces[f] = glm::vec4(irr, sv);
					probeSkyAvg += sv;

					const float invDW = faceDistWeight[f] > 1e-5f ? (1.0f / faceDistWeight[f]) : 1.0f;
					meanD[f] = faceDistSum[f] * invDW;
					const float meanSq = faceDistSqSum[f] * invDW;
					varD[f] = std::max(meanSq - meanD[f] * meanD[f], 0.025f);
				}

				const float bfRatio = static_cast<float>(backfaceHits) / static_cast<float>(rayCount);
				nextProbes[p].DepthPos = glm::vec4(meanD[0], meanD[2], meanD[4], bfRatio);
				nextProbes[p].DepthNeg = glm::vec4(meanD[1], meanD[3], meanD[5], minHitDist);
				nextProbes[p].DepthVar = glm::vec4(
					0.5f * (varD[0] + varD[1]),
					0.5f * (varD[2] + varD[3]),
					0.5f * (varD[4] + varD[5]),
					1.0f);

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

		runBouncePass(nullptr, 0.0f);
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
		const glm::vec3 biasedPos = worldPosition + N * 0.12f;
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

			const glm::vec3 r0(vol.InvRotRow0);
			const glm::vec3 r1(vol.InvRotRow1);
			const glm::vec3 r2(vol.InvRotRow2);
			const glm::vec3 rel = biasedPos - center;
			const glm::vec3 localPos(glm::dot(r0, rel), glm::dot(r1, rel), glm::dot(r2, rel));
			const glm::vec3 excess = glm::max(glm::abs(localPos) - halfExt, glm::vec3(0.0f));
			const float outsideDist = glm::length(excess);
			if (outsideDist >= blendDist)
				continue;

			const float t = glm::clamp(outsideDist / blendDist, 0.0f, 1.0f);
			const float wVol = (outsideDist <= 1e-5f) ? 1.0f : (1.0f - t * t * (3.0f - 2.0f * t));

			glm::vec3 volIrr(0.0f);
			float volSky = 1.0f;
			if (vol.GroundFlags.w > 0.5f && !baked.Probes.empty())
			{
				const uint32_t gx = std::max(1u, static_cast<uint32_t>(std::round(vol.InvRotRow0.w)));
				const uint32_t gy = std::max(1u, static_cast<uint32_t>(std::round(vol.InvRotRow1.w)));
				const uint32_t gz = std::max(1u, static_cast<uint32_t>(std::round(vol.InvRotRow2.w)));
				const uint32_t base = static_cast<uint32_t>(std::round(vol.SkyTintOffset.w));

				const glm::vec3 usableHalf = halfExt * 0.90f;
				const glm::vec3 uvw = glm::clamp((localPos / usableHalf) * 0.5f + 0.5f, glm::vec3(0.0f), glm::vec3(1.0f));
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

				// Rotation = transpose(InvRot) -> columns are (r0.x,r1.x,r2.x), etc.
				const glm::vec3 rotCol0(r0.x, r1.x, r2.x);
				const glm::vec3 rotCol1(r0.y, r1.y, r2.y);
				const glm::vec3 rotCol2(r0.z, r1.z, r2.z);

				glm::vec3 cellIrr(0.0f);
				float cellSky = 0.0f;
				float cellW = 0.0f;

				for (int dz = 0; dz <= 1; ++dz)
				{
					const uint32_t iz = dz ? z1 : z0;
					const float wz = dz ? tz : (1.0f - tz);
					const float pzLocal = (gz > 1u) ? ((static_cast<float>(iz) / static_cast<float>(gz - 1u) * 2.0f - 1.0f) * usableHalf.z) : 0.0f;
					for (int dy = 0; dy <= 1; ++dy)
					{
						const uint32_t iy = dy ? y1 : y0;
						const float wy = dy ? ty : (1.0f - ty);
						const float pyLocal = (gy > 1u) ? ((static_cast<float>(iy) / static_cast<float>(gy - 1u) * 2.0f - 1.0f) * usableHalf.y) : 0.0f;
						for (int dx = 0; dx <= 1; ++dx)
						{
							const uint32_t ix = dx ? x1 : x0;
							const float wx = dx ? tx : (1.0f - tx);
							const float pxLocal = (gx > 1u) ? ((static_cast<float>(ix) / static_cast<float>(gx - 1u) * 2.0f - 1.0f) * usableHalf.x) : 0.0f;

							const uint32_t idx = base + (iz * gy + iy) * gx + ix;
							if (idx >= baked.Probes.size())
								continue;

							const GpuGIProbeIrradiance& pr = baked.Probes[idx];
							const glm::vec3 probeWorld = center + rotCol0 * pxLocal + rotCol1 * pyLocal + rotCol2 * pzLocal;
							const glm::vec3 toProbe = probeWorld - biasedPos;
							const float dist = glm::length(toProbe);
							const glm::vec3 dirToProbe = (dist > 1e-4f) ? (toProbe / dist) : N;

							// 1. Trilinear spatial weight
							const float wTri = std::max(wx * wy * wz, 1e-4f);
							// 2. Smooth DDGI backface wrap weight (suppresses probes behind the wall)
							const float backDot = glm::clamp(glm::dot(dirToProbe, N) * 0.5f + 0.5f, 0.0f, 1.0f);
							const float wBack = backDot * backDot + 0.06f;
							// 3. DDGI Chebyshev depth-visibility anti-light-leak weight
							const float wCheb = EvaluateChebyshevWeight(pr, -dirToProbe, dist);
							// 4. Wall-embedded probe classification suppression
							const float wValid = (pr.DepthPos.w > 0.42f) ? 0.02f : 1.0f;

							const float pw = std::max(wTri * wBack * wCheb * wValid, 1e-6f);
							float sv = 1.0f;
							const glm::vec3 irr = EvaluateAmbientCube(pr, N, &sv);
							cellIrr += irr * pw;
							cellSky += sv * pw;
							cellW += pw;
						}
					}
				}

				if (cellW > 1e-6f)
				{
					volIrr = (cellIrr / cellW) * intensity;
					volSky = cellSky / cellW;
				}
			}
			else
			{
				const float up = glm::clamp(N.y * 0.5f + 0.5f, 0.0f, 1.0f);
				volIrr = glm::mix(glm::vec3(vol.GroundFlags), glm::vec3(vol.SkyTintOffset), up) * intensity;
			}

			accumIrr += volIrr * wVol;
			accumSkyVis += volSky * wVol;
			totalWeight += wVol;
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

	void GIProbeSolver::RequestForceRebuild() { s_ForceRebuild.store(true, std::memory_order_relaxed); }
	bool GIProbeSolver::ConsumeForceRebuild() { return s_ForceRebuild.exchange(false, std::memory_order_relaxed); }
	uint32_t GIProbeSolver::GetLastBakedProbeCount() { return s_LastProbeCount.load(std::memory_order_relaxed); }
	float GIProbeSolver::GetLastAverageSkyVisibility() { return s_LastAvgSkyVis.load(std::memory_order_relaxed); }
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