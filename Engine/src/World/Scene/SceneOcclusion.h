#pragma once

#include <vector>
#include <unordered_set>
#include <unordered_map>
#include <string>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <memory>
#include <algorithm>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <entt.hpp>

#include "World/Scene/Components.h"
#include "World/Level/WhiteboxBuilder.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/Tilemap.h"
#include "World/Renderer/FrustumCull.h"

namespace World
{
	struct OccluderTri
	{
		glm::vec3 A { 0.0f };
		glm::vec3 B { 0.0f };
		glm::vec3 C { 0.0f };
	};

	struct OccluderBvhNode
	{
		glm::vec3 Min { 0.0f };
		glm::vec3 Max { 0.0f };
		uint32_t First = 0;
		uint32_t Count = 0; // 0 = internal node (left = First, right = First + 1)
	};

	struct OccluderMeshData
	{
		std::vector<OccluderTri> Tris;
		std::vector<OccluderBvhNode> Nodes;
		glm::vec3 LocalMin { 0.0f };
		glm::vec3 LocalMax { 0.0f };
	};

	struct SceneOccluder
	{
		glm::vec3 WorldMin { 0.0f };
		glm::vec3 WorldMax { 0.0f };
		glm::mat4 InvWorldMatrix { 1.0f };
		glm::vec3 LocalMin { 0.0f };
		glm::vec3 LocalMax { 0.0f };
		std::shared_ptr<const OccluderMeshData> MeshData;
		entt::entity Owner { entt::null };
		bool HasInvMatrix { false };
	};

	inline bool RayOverlapsSegmentAABB(const glm::vec3& orig, const glm::vec3& dir, float maxDist,
		const glm::vec3& bMin, const glm::vec3& bMax)
	{
		float tmin = 0.0f;
		float tmax = maxDist;
		auto stepAxis = [&](float o, float d, float mn, float mx) -> bool
		{
			if (std::abs(d) < 1e-6f)
				return o >= mn && o <= mx;
			const float ood = 1.0f / d;
			float t1 = (mn - o) * ood;
			float t2 = (mx - o) * ood;
			if (t1 > t2) std::swap(t1, t2);
			tmin = (t1 > tmin) ? t1 : tmin;
			tmax = (t2 < tmax) ? t2 : tmax;
			return tmin <= tmax;
		};
		if (!stepAxis(orig.x, dir.x, bMin.x, bMax.x)) return false;
		if (!stepAxis(orig.y, dir.y, bMin.y, bMax.y)) return false;
		if (!stepAxis(orig.z, dir.z, bMin.z, bMax.z)) return false;
		return tmax > 0.02f && tmin < maxDist - 0.02f;
	}

	inline bool RayHitsAABB(const glm::vec3& orig, const glm::vec3& dir, float maxDist, const glm::vec3& bMin, const glm::vec3& bMax)
	{
		float tmin = 0.0f;
		float tmax = maxDist;
		auto stepAxis = [&](float o, float d, float mn, float mx) -> bool
		{
			if (std::abs(d) < 1e-6f)
				return o >= mn && o <= mx;
			const float ood = 1.0f / d;
			float t1 = (mn - o) * ood;
			float t2 = (mx - o) * ood;
			if (t1 > t2) std::swap(t1, t2);
			tmin = (t1 > tmin) ? t1 : tmin;
			tmax = (t2 < tmax) ? t2 : tmax;
			return tmin <= tmax;
		};
		if (!stepAxis(orig.x, dir.x, bMin.x, bMax.x)) return false;
		if (!stepAxis(orig.y, dir.y, bMin.y, bMax.y)) return false;
		if (!stepAxis(orig.z, dir.z, bMin.z, bMax.z)) return false;
		return tmin > 0.02f && tmin < maxDist - 0.02f;
	}

	inline bool RayHitsTriangle(const glm::vec3& orig, const glm::vec3& dir, float maxDist, const OccluderTri& tri)
	{
		const glm::vec3 edge1 = tri.B - tri.A;
		const glm::vec3 edge2 = tri.C - tri.A;
		const glm::vec3 pvec = glm::cross(dir, edge2);
		const float det = glm::dot(edge1, pvec);
		if (std::abs(det) < 1e-8f)
			return false;
		const float invDet = 1.0f / det;
		const glm::vec3 tvec = orig - tri.A;
		const float u = glm::dot(tvec, pvec) * invDet;
		constexpr float kTriEps = 1e-5f;
		if (u < -kTriEps || u > 1.0f + kTriEps)
			return false;
		const glm::vec3 qvec = glm::cross(tvec, edge1);
		const float v = glm::dot(dir, qvec) * invDet;
		if (v < -kTriEps || u + v > 1.0f + kTriEps)
			return false;
		const float t = glm::dot(edge2, qvec) * invDet;
		return t > 0.02f && t < maxDist - 0.02f;
	}

	inline void BuildOccluderBvhRange(OccluderTri* trisPtr, std::vector<OccluderBvhNode>& nodes,
		uint32_t nodeIdx, uint32_t begin, uint32_t end, int depth)
	{
		float minX = 1e30f, minY = 1e30f, minZ = 1e30f;
		float maxX = -1e30f, maxY = -1e30f, maxZ = -1e30f;
		float cMinX = 1e30f, cMinY = 1e30f, cMinZ = 1e30f;
		float cMaxX = -1e30f, cMaxY = -1e30f, cMaxZ = -1e30f;
		for (uint32_t i = begin; i < end; ++i)
		{
			const OccluderTri& t = trisPtr[i];
			const float ax = t.A.x, ay = t.A.y, az = t.A.z;
			const float bx = t.B.x, by = t.B.y, bz = t.B.z;
			const float cx = t.C.x, cy = t.C.y, cz = t.C.z;
			const float tMinX = (ax < bx) ? ((ax < cx) ? ax : cx) : ((bx < cx) ? bx : cx);
			const float tMinY = (ay < by) ? ((ay < cy) ? ay : cy) : ((by < cy) ? by : cy);
			const float tMinZ = (az < bz) ? ((az < cz) ? az : cz) : ((bz < cz) ? bz : cz);
			const float tMaxX = (ax > bx) ? ((ax > cx) ? ax : cx) : ((bx > cx) ? bx : cx);
			const float tMaxY = (ay > by) ? ((ay > cy) ? ay : cy) : ((by > cy) ? by : cy);
			const float tMaxZ = (az > bz) ? ((az > cz) ? az : cz) : ((bz > cz) ? bz : cz);
			if (tMinX < minX) minX = tMinX;
			if (tMinY < minY) minY = tMinY;
			if (tMinZ < minZ) minZ = tMinZ;
			if (tMaxX > maxX) maxX = tMaxX;
			if (tMaxY > maxY) maxY = tMaxY;
			if (tMaxZ > maxZ) maxZ = tMaxZ;
			const float sx = ax + bx + cx;
			const float sy = ay + by + cy;
			const float sz = az + bz + cz;
			if (sx < cMinX) cMinX = sx;
			if (sy < cMinY) cMinY = sy;
			if (sz < cMinZ) cMinZ = sz;
			if (sx > cMaxX) cMaxX = sx;
			if (sy > cMaxY) cMaxY = sy;
			if (sz > cMaxZ) cMaxZ = sz;
		}
		OccluderBvhNode& curNode = nodes[nodeIdx];
		curNode.Min = glm::vec3(minX, minY, minZ);
		curNode.Max = glm::vec3(maxX, maxY, maxZ);

		const uint32_t count = end - begin;
		if (count <= 8 || depth >= 16)
		{
			curNode.First = begin;
			curNode.Count = count;
			return;
		}

		const float extX = cMaxX - cMinX;
		const float extY = cMaxY - cMinY;
		const float extZ = cMaxZ - cMinZ;
		int axis = 0;
		if (extY > extX && extY >= extZ) axis = 1;
		else if (extZ > extX && extZ >= extY) axis = 2;

		const uint32_t mid = begin + count / 2;
		if (axis == 0)
		{
			std::nth_element(trisPtr + begin, trisPtr + mid, trisPtr + end,
				[](const OccluderTri& lhs, const OccluderTri& rhs)
				{
					return (lhs.A.x + lhs.B.x + lhs.C.x) < (rhs.A.x + rhs.B.x + rhs.C.x);
				});
		}
		else if (axis == 1)
		{
			std::nth_element(trisPtr + begin, trisPtr + mid, trisPtr + end,
				[](const OccluderTri& lhs, const OccluderTri& rhs)
				{
					return (lhs.A.y + lhs.B.y + lhs.C.y) < (rhs.A.y + rhs.B.y + rhs.C.y);
				});
		}
		else
		{
			std::nth_element(trisPtr + begin, trisPtr + mid, trisPtr + end,
				[](const OccluderTri& lhs, const OccluderTri& rhs)
				{
					return (lhs.A.z + lhs.B.z + lhs.C.z) < (rhs.A.z + rhs.B.z + rhs.C.z);
				});
		}

		const uint32_t leftIdx = static_cast<uint32_t>(nodes.size());
		nodes.emplace_back();
		nodes.emplace_back();
		nodes[nodeIdx].First = leftIdx;
		nodes[nodeIdx].Count = 0;

		BuildOccluderBvhRange(trisPtr, nodes, leftIdx, begin, mid, depth + 1);
		BuildOccluderBvhRange(trisPtr, nodes, leftIdx + 1, mid, end, depth + 1);
	}

	inline void FinalizeOccluderMeshData(OccluderMeshData& outData)
	{
		outData.Nodes.clear();
		if (outData.Tris.empty())
			return;
		outData.Nodes.reserve(std::max<size_t>(64u, outData.Tris.size() + 64u));
		outData.Nodes.emplace_back();
		BuildOccluderBvhRange(outData.Tris.data(), outData.Nodes, 0, 0,
			static_cast<uint32_t>(outData.Tris.size()), 0);
		outData.LocalMin = outData.Nodes[0].Min;
		outData.LocalMax = outData.Nodes[0].Max;
	}

	inline bool RayHitsMeshBvh(const OccluderMeshData& meshData,
		const glm::vec3& localOrig, const glm::vec3& localDir, float maxDist)
	{
		if (meshData.Nodes.empty())
			return false;
		const OccluderBvhNode* nodesPtr = meshData.Nodes.data();
		const OccluderTri* trisPtr = meshData.Tris.data();
		uint32_t stack[64];
		int sp = 0;
		stack[sp++] = 0;
		while (sp > 0)
		{
			const OccluderBvhNode& node = nodesPtr[stack[--sp]];
			if (!RayOverlapsSegmentAABB(localOrig, localDir, maxDist, node.Min, node.Max))
				continue;
			if (node.Count > 0)
			{
				const uint32_t end = node.First + node.Count;
				for (uint32_t i = node.First; i < end; ++i)
				{
					if (RayHitsTriangle(localOrig, localDir, maxDist, trisPtr[i]))
						return true;
				}
			}
			else if (sp + 2 <= 64)
			{
				stack[sp++] = node.First;
				stack[sp++] = node.First + 1;
			}
		}
		return false;
	}

	inline std::shared_ptr<const OccluderMeshData> GetOrBuildMeshOccluderData(const Ref<Mesh>& mesh)
	{
		if (!mesh)
			return nullptr;

		static std::unordered_map<const Mesh*, std::pair<std::weak_ptr<const Mesh>, std::shared_ptr<const OccluderMeshData>>> s_Cache;
		const Mesh* key = mesh.get();
		if (auto it = s_Cache.find(key); it != s_Cache.end())
		{
			if (!it->second.first.expired())
				return it->second.second;
			s_Cache.erase(it);
		}
		if (s_Cache.size() > 256)
		{
			for (auto it = s_Cache.begin(); it != s_Cache.end();)
			{
				if (it->second.first.expired())
					it = s_Cache.erase(it);
				else
					++it;
			}
			if (s_Cache.size() > 256)
				s_Cache.clear();
		}

		const MeshDesc& desc = mesh->GetDesc();
		const uint32_t stride = desc.Layout.GetStride(0);
		if (stride < sizeof(float) * 3 || desc.VertexData.empty() || desc.Indices.size() < 3)
			return nullptr;

		uint32_t posOffset = 0;
		for (const auto& attr : desc.Layout.Attributes)
		{
			if (attr.Location == 0 && attr.Binding == 0)
			{
				posOffset = attr.Offset;
				break;
			}
		}
		if (posOffset + sizeof(float) * 3 > stride)
			return nullptr;

		const uint32_t vertCount = static_cast<uint32_t>(desc.VertexData.size() / stride);
		std::vector<glm::vec3> rawVerts(vertCount);
		{
			const uint8_t* vb = desc.VertexData.data() + posOffset;
			glm::vec3* dst = rawVerts.data();
			for (uint32_t v = 0; v < vertCount; ++v)
			{
				std::memcpy(dst + v, vb + static_cast<size_t>(v) * stride, sizeof(glm::vec3));
			}
		}
		const glm::vec3* vertsPtr = rawVerts.data();
		const uint32_t* idxPtr = desc.Indices.data();
		const uint32_t totalIndices = static_cast<uint32_t>(desc.Indices.size());

		auto data = std::make_shared<OccluderMeshData>();
		const std::vector<MeshNode>& nodes = mesh->GetNodes();
		const std::vector<MeshRange>& ranges = mesh->GetMeshes();
		const std::vector<MeshSubmesh>& submeshes = mesh->GetSubmeshes();

		if (!nodes.empty() && !ranges.empty() && !submeshes.empty())
		{
			std::vector<glm::mat4> nodeWorld(nodes.size(), glm::mat4(1.0f));
			for (size_t n = 0; n < nodes.size(); ++n)
			{
				const MeshNode& node = nodes[n];
				const glm::mat4 local = glm::translate(glm::mat4(1.0f), node.Translation)
					* glm::mat4_cast(node.Rotation)
					* glm::scale(glm::mat4(1.0f), node.Scale);
				nodeWorld[n] = (node.Parent >= 0 && static_cast<size_t>(node.Parent) < n)
					? nodeWorld[static_cast<size_t>(node.Parent)] * local
					: local;
				if (node.MeshIndex < 0 || static_cast<size_t>(node.MeshIndex) >= ranges.size())
					continue;
				const MeshRange& range = ranges[static_cast<size_t>(node.MeshIndex)];
				for (uint32_t s = 0; s < range.SubmeshCount; ++s)
				{
					const uint32_t subIdx = range.FirstSubmesh + s;
					if (subIdx >= submeshes.size())
						break;
					const MeshSubmesh& sub = submeshes[subIdx];
					const uint32_t endIdx = std::min<uint32_t>(sub.IndexOffset + sub.IndexCount, totalIndices);
					const glm::mat4& nw = nodeWorld[n];
					for (uint32_t i = sub.IndexOffset; i + 2 < endIdx; i += 3)
					{
						const uint32_t i0 = idxPtr[i];
						const uint32_t i1 = idxPtr[i + 1];
						const uint32_t i2 = idxPtr[i + 2];
						if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
							continue;
						const glm::vec3 p0 = glm::vec3(nw * glm::vec4(vertsPtr[i0], 1.0f));
						const glm::vec3 p1 = glm::vec3(nw * glm::vec4(vertsPtr[i1], 1.0f));
						const glm::vec3 p2 = glm::vec3(nw * glm::vec4(vertsPtr[i2], 1.0f));
						data->Tris.push_back({ p0, p1, p2 });
					}
				}
			}
		}

		if (data->Tris.empty())
		{
			data->Tris.reserve(desc.Indices.size() / 3);
			for (size_t i = 0; i + 2 < desc.Indices.size(); i += 3)
			{
				const uint32_t i0 = idxPtr[i];
				const uint32_t i1 = idxPtr[i + 1];
				const uint32_t i2 = idxPtr[i + 2];
				if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
					continue;
				data->Tris.push_back({ vertsPtr[i0], vertsPtr[i1], vertsPtr[i2] });
			}
		}

		if (data->Tris.empty())
			return nullptr;
		FinalizeOccluderMeshData(*data);
		s_Cache[key] = { std::weak_ptr<const Mesh>(mesh), data };
		return data;
	}

	inline std::shared_ptr<const OccluderMeshData> GetOrBuildWhiteboxOccluderData(const WhiteboxComponent& wb)
	{
		if (wb.GetShapeType() == WhiteboxComponent::ShapeType::Box && wb.BevelSize <= 0.0f)
			return nullptr;

		struct WbCacheKey
		{
			uint8_t Shape;
			uint8_t Subdivisions;
			uint8_t Steps;
			float Dx, Dy, Dz, Bevel;
			bool operator==(const WbCacheKey& o) const
			{
				return Shape == o.Shape && Subdivisions == o.Subdivisions && Steps == o.Steps
					&& Dx == o.Dx && Dy == o.Dy && Dz == o.Dz && Bevel == o.Bevel;
			}
		};
		struct WbKeyHash
		{
			size_t operator()(const WbCacheKey& k) const
			{
				size_t h = std::hash<uint8_t>{}(k.Shape);
				h ^= std::hash<uint8_t>{}(k.Subdivisions) + 0x9e3779b9u + (h << 6) + (h >> 2);
				h ^= std::hash<uint8_t>{}(k.Steps) + 0x9e3779b9u + (h << 6) + (h >> 2);
				h ^= std::hash<float>{}(k.Dx) + 0x9e3779b9u + (h << 6) + (h >> 2);
				h ^= std::hash<float>{}(k.Dy) + 0x9e3779b9u + (h << 6) + (h >> 2);
				h ^= std::hash<float>{}(k.Dz) + 0x9e3779b9u + (h << 6) + (h >> 2);
				h ^= std::hash<float>{}(k.Bevel) + 0x9e3779b9u + (h << 6) + (h >> 2);
				return h;
			}
		};

		static std::unordered_map<WbCacheKey, std::shared_ptr<const OccluderMeshData>, WbKeyHash> s_WbCache;
		const WbCacheKey key { wb.Shape, wb.Subdivisions, wb.Steps, wb.Dimensions.x, wb.Dimensions.y, wb.Dimensions.z, wb.BevelSize };
		if (auto it = s_WbCache.find(key); it != s_WbCache.end())
			return it->second;
		if (s_WbCache.size() > 256)
			s_WbCache.clear();

		WhiteboxMesh wbMesh;
		WhiteboxBuilder::BuildMesh(wb, wbMesh);
		if (wbMesh.Vertices.empty() || wbMesh.Indices.size() < 3)
			return nullptr;

		auto data = std::make_shared<OccluderMeshData>();
		data->Tris.reserve(wbMesh.Indices.size() / 3);
		const size_t vCount = wbMesh.Vertices.size();
		for (size_t i = 0; i + 2 < wbMesh.Indices.size(); i += 3)
		{
			const uint32_t i0 = wbMesh.Indices[i];
			const uint32_t i1 = wbMesh.Indices[i + 1];
			const uint32_t i2 = wbMesh.Indices[i + 2];
			if (i0 >= vCount || i1 >= vCount || i2 >= vCount)
				continue;
			data->Tris.push_back({ wbMesh.Vertices[i0], wbMesh.Vertices[i1], wbMesh.Vertices[i2] });
		}
		if (data->Tris.empty())
			return nullptr;
		FinalizeOccluderMeshData(*data);
		s_WbCache.emplace(key, data);
		return data;
	}

	inline bool RayHitsSceneOccluders(const std::vector<SceneOccluder>& occluders,
		const glm::vec3& orig, const glm::vec3& normDir, float maxDist,
		const glm::vec3& targetPt, entt::entity ignoreEntity = entt::null)
	{
		if (occluders.empty() || maxDist < 0.08f)
			return false;

		for (const auto& occ : occluders)
		{
			if (ignoreEntity != entt::null && occ.Owner == ignoreEntity)
				continue;

			if (!RayOverlapsSegmentAABB(orig, normDir, maxDist, occ.WorldMin, occ.WorldMax))
			{
				const bool targetInsideWorld = (targetPt.x >= occ.WorldMin.x && targetPt.x <= occ.WorldMax.x &&
					targetPt.y >= occ.WorldMin.y && targetPt.y <= occ.WorldMax.y &&
					targetPt.z >= occ.WorldMin.z && targetPt.z <= occ.WorldMax.z);
				if (!targetInsideWorld)
					continue;
			}

			if (occ.MeshData && !occ.MeshData->Nodes.empty())
			{
				const glm::vec3 localOrig = occ.HasInvMatrix
					? glm::vec3(occ.InvWorldMatrix * glm::vec4(orig, 1.0f))
					: orig;
				const glm::vec3 localDir = occ.HasInvMatrix
					? glm::vec3(occ.InvWorldMatrix * glm::vec4(normDir, 0.0f))
					: normDir;
				if (RayHitsMeshBvh(*occ.MeshData, localOrig, localDir, maxDist))
					return true;
				continue;
			}

			if (occ.HasInvMatrix)
			{
				const glm::vec3 localOrig   = glm::vec3(occ.InvWorldMatrix * glm::vec4(orig, 1.0f));
				const glm::vec3 localDir    = glm::vec3(occ.InvWorldMatrix * glm::vec4(normDir, 0.0f));
				const glm::vec3 localTarget = glm::vec3(occ.InvWorldMatrix * glm::vec4(targetPt, 1.0f));

				const glm::vec3 margin = glm::min(glm::vec3(0.02f), glm::max(glm::vec3(0.0f), (occ.LocalMax - occ.LocalMin) * 0.1f));
				const bool targetInside = (localTarget.x > occ.LocalMin.x + margin.x && localTarget.x < occ.LocalMax.x - margin.x &&
					localTarget.y > occ.LocalMin.y + margin.y && localTarget.y < occ.LocalMax.y - margin.y &&
					localTarget.z > occ.LocalMin.z + margin.z && localTarget.z < occ.LocalMax.z - margin.z);
				if (targetInside)
				{
					const bool camInside = (localOrig.x >= occ.LocalMin.x && localOrig.x <= occ.LocalMax.x &&
						localOrig.y >= occ.LocalMin.y && localOrig.y <= occ.LocalMax.y &&
						localOrig.z >= occ.LocalMin.z && localOrig.z <= occ.LocalMax.z);
					if (!camInside)
						return true;
				}
				if (RayHitsAABB(localOrig, localDir, maxDist, occ.LocalMin, occ.LocalMax))
					return true;
			}
			else
			{
				const glm::vec3 margin = glm::min(glm::vec3(0.02f), glm::max(glm::vec3(0.0f), (occ.WorldMax - occ.WorldMin) * 0.1f));
				const bool targetInside = (targetPt.x > occ.WorldMin.x + margin.x && targetPt.x < occ.WorldMax.x - margin.x &&
					targetPt.y > occ.WorldMin.y + margin.y && targetPt.y < occ.WorldMax.y - margin.y &&
					targetPt.z > occ.WorldMin.z + margin.z && targetPt.z < occ.WorldMax.z - margin.z);
				if (targetInside)
				{
					const bool camInside = (orig.x >= occ.WorldMin.x && orig.x <= occ.WorldMax.x &&
						orig.y >= occ.WorldMin.y && orig.y <= occ.WorldMax.y &&
						orig.z >= occ.WorldMin.z && orig.z <= occ.WorldMax.z);
					if (!camInside)
						return true;
				}
				if (RayHitsAABB(orig, normDir, maxDist, occ.WorldMin, occ.WorldMax))
					return true;
			}
		}
		return false;
	}

	inline std::vector<SceneOccluder> CollectSceneOccluders(const entt::registry& registry, entt::entity selectedHandle = entt::null)
	{
		(void)selectedHandle;
		std::vector<SceneOccluder> occluders;
		std::unordered_set<entt::entity> visited;

		auto getWorldMatrix = [&](entt::entity h, const TransformComponent& xf) -> glm::mat4 {
			if (const auto* wt = registry.try_get<WorldTransformComponent>(h))
				return wt->Matrix;
			return xf.GetLocalMatrix();
		};

		for (auto [h, xf, mr] : registry.view<TransformComponent, MeshRendererComponent>().each())
		{
			if (registry.any_of<WhiteboxComponent, SplineComponent>(h))
				continue;
			const glm::mat4 world = getWorldMatrix(h, xf);
			glm::vec3 localMin { -0.5f, -0.5f, -0.5f };
			glm::vec3 localMax {  0.5f,  0.5f,  0.5f };
			if (mr.Primitive == MeshRendererComponent::PrimitiveShape::Plane && !mr.Mesh.HasPath() && !mr.Mesh.Identity.IsValid())
			{
				localMin = { -0.5f, -0.02f, -0.5f };
				localMax = {  0.5f,  0.02f,  0.5f };
			}
			std::shared_ptr<const OccluderMeshData> meshData;
			if (mr.Mesh.HasPath() || mr.Mesh.Identity.IsValid())
			{
				std::string err;
				if (auto mesh = Mesh::LoadWModel(mr.Mesh.Path, &err))
				{
					meshData = GetOrBuildMeshOccluderData(mesh);
					if (meshData)
					{
						localMin = meshData->LocalMin;
						localMax = meshData->LocalMax;
					}
					else
					{
						localMin = mesh->GetBounds().Min;
						localMax = mesh->GetBounds().Max;
					}
				}
			}

			if (localMin.x > localMax.x || localMin.y > localMax.y || localMin.z > localMax.z)
			{
				localMin = glm::vec3(-0.5f);
				localMax = glm::vec3(0.5f);
			}
			localMax = glm::max(localMax, localMin + glm::vec3(0.05f));

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);
			const glm::vec3 ext = (worldMax - worldMin) * 0.5f;
			if (worldMax.y <= 0.25f && ext.y <= 0.25f && ext.x >= 4.0f && ext.z >= 4.0f)
				continue;
			if (ext.x < 0.10f && ext.y < 0.10f && ext.z < 0.10f)
				continue;

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			occ.MeshData = std::move(meshData);
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		for (auto [h, xf, smr] : registry.view<TransformComponent, SkinnedMeshRendererComponent>().each())
		{
			if (visited.count(h))
				continue;

			const glm::mat4 world = getWorldMatrix(h, xf);
			glm::vec3 localMin { -0.5f, -0.5f, -0.5f };
			glm::vec3 localMax {  0.5f,  0.5f,  0.5f };
			std::shared_ptr<const OccluderMeshData> meshData;
			if (smr.Mesh.HasPath() || smr.Mesh.Identity.IsValid())
			{
				std::string err;
				if (auto mesh = Mesh::LoadWModel(smr.Mesh.Path, &err))
				{
					meshData = GetOrBuildMeshOccluderData(mesh);
					if (meshData)
					{
						localMin = meshData->LocalMin;
						localMax = meshData->LocalMax;
					}
					else
					{
						localMin = mesh->GetBounds().Min;
						localMax = mesh->GetBounds().Max;
					}
				}
			}

			if (localMin.x > localMax.x || localMin.y > localMax.y || localMin.z > localMax.z)
			{
				localMin = glm::vec3(-0.5f);
				localMax = glm::vec3(0.5f);
			}
			localMax = glm::max(localMax, localMin + glm::vec3(0.05f));

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);
			const glm::vec3 ext = (worldMax - worldMin) * 0.5f;
			if (worldMax.y <= 0.25f && ext.y <= 0.25f && ext.x >= 4.0f && ext.z >= 4.0f)
				continue;
			if (ext.x < 0.10f && ext.y < 0.10f && ext.z < 0.10f)
				continue;

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			occ.MeshData = std::move(meshData);
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		for (auto [h, xf, spr] : registry.view<TransformComponent, SpriteComponent>().each())
		{
			if (visited.count(h))
				continue;

			glm::mat4 world = getWorldMatrix(h, xf);
			if (spr.Pivot.x != 0.5f || spr.Pivot.y != 0.5f)
			{
				world = glm::translate(world, glm::vec3(0.5f - spr.Pivot.x, 0.5f - spr.Pivot.y, 0.0f));
			}

			const glm::vec3 localMin { -0.5f, -0.5f, -0.15f };
			const glm::vec3 localMax {  0.5f,  0.5f,  0.15f };

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);
			const glm::vec3 ext = (worldMax - worldMin) * 0.5f;
			if (ext.x < 0.10f && ext.y < 0.10f && ext.z < 0.10f)
				continue;

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		for (auto [h, xf, tmComp] : registry.view<TransformComponent, TilemapComponent>().each())
		{
			if (visited.count(h))
				continue;

			const glm::mat4 world = getWorldMatrix(h, xf);
			float mapW = 16.0f, mapH = 16.0f;
			if (tmComp.Tilemap.HasPath())
			{
				const std::string tmP = StringPool::Get().PathOf(tmComp.Tilemap.Path);
				if (auto tm = Tilemap::GetOrLoad(tmP))
				{
					mapW = static_cast<float>(tm->GetWidth()) * (tmComp.CellSize.x > 0.0f ? tmComp.CellSize.x : tm->GetCellSize().x);
					mapH = static_cast<float>(tm->GetHeight()) * (tmComp.CellSize.y > 0.0f ? tmComp.CellSize.y : tm->GetCellSize().y);
				}
			}

			const glm::vec3 localMin { 0.0f, 0.0f, -0.15f };
			const glm::vec3 localMax { mapW, mapH,  0.15f };

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		for (auto [h, xf, wb] : registry.view<TransformComponent, WhiteboxComponent>().each())
		{
			if (visited.count(h))
				continue;

			const glm::mat4 world = getWorldMatrix(h, xf);
			std::shared_ptr<const OccluderMeshData> meshData = GetOrBuildWhiteboxOccluderData(wb);
			glm::vec3 localMin = -wb.Dimensions * 0.5f;
			glm::vec3 localMax =  wb.Dimensions * 0.5f;
			if (meshData)
			{
				localMin = meshData->LocalMin;
				localMax = meshData->LocalMax;
			}

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);
			const glm::vec3 ext = (worldMax - worldMin) * 0.5f;
			if (worldMax.y <= 0.25f && ext.y <= 0.25f && ext.x >= 4.0f && ext.z >= 4.0f)
				continue;
			if (ext.x < 0.10f && ext.y < 0.10f && ext.z < 0.10f)
				continue;

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			occ.MeshData = std::move(meshData);
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		for (auto [h, xf, box] : registry.view<TransformComponent, BoxCollider3DComponent>().each())
		{
			if (visited.count(h))
				continue;

			const glm::mat4 world = getWorldMatrix(h, xf);
			const glm::vec3 localMin = box.Offset - box.HalfExtents;
			const glm::vec3 localMax = box.Offset + box.HalfExtents;

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);
			const glm::vec3 ext = (worldMax - worldMin) * 0.5f;
			if (worldMax.y <= 0.25f && ext.y <= 0.25f && ext.x >= 4.0f && ext.z >= 4.0f)
				continue;
			if (ext.x < 0.10f && ext.y < 0.10f && ext.z < 0.10f)
				continue;

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		for (auto [h, xf, sphere] : registry.view<TransformComponent, SphereCollider3DComponent>().each())
		{
			if (visited.count(h))
				continue;

			const glm::mat4 world = getWorldMatrix(h, xf);
			const glm::vec3 localMin = sphere.Offset - glm::vec3(sphere.Radius);
			const glm::vec3 localMax = sphere.Offset + glm::vec3(sphere.Radius);

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		for (auto [h, xf, cap] : registry.view<TransformComponent, CapsuleCollider3DComponent>().each())
		{
			if (visited.count(h))
				continue;

			const glm::mat4 world = getWorldMatrix(h, xf);
			const glm::vec3 localMin = cap.Offset + glm::vec3 { -cap.Radius, -(cap.HalfHeight + cap.Radius), -cap.Radius };
			const glm::vec3 localMax = cap.Offset + glm::vec3 {  cap.Radius,  (cap.HalfHeight + cap.Radius),  cap.Radius };

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		for (auto [h, xf, obs] : registry.view<TransformComponent, NavMeshObstacleComponent>().each())
		{
			if (visited.count(h))
				continue;

			const glm::mat4 world = getWorldMatrix(h, xf);
			const glm::vec3 localMin = -obs.Extents;
			const glm::vec3 localMax =  obs.Extents;

			glm::vec3 worldMin, worldMax;
			TransformAabb(world, localMin, localMax, worldMin, worldMax);
			const glm::vec3 ext = (worldMax - worldMin) * 0.5f;
			if (worldMax.y <= 0.25f && ext.y <= 0.25f && ext.x >= 4.0f && ext.z >= 4.0f)
				continue;
			if (ext.x < 0.10f && ext.y < 0.10f && ext.z < 0.10f)
				continue;

			SceneOccluder occ;
			occ.WorldMin = worldMin;
			occ.WorldMax = worldMax;
			occ.LocalMin = localMin;
			occ.LocalMax = localMax;
			const float det = glm::determinant(world);
			if (std::abs(det) > 1e-6f)
			{
				occ.InvWorldMatrix = glm::inverse(world);
				occ.HasInvMatrix = true;
			}
			occ.Owner = h;
			occluders.push_back(occ);
			visited.insert(h);
		}

		return occluders;
	}
}
