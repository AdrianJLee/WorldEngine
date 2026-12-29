#include "wldpch.h"
#include "World/Level/PhysicsPainter.h"
#include "World/Scene/Scene.h"
#include "World/Scene/SceneOcclusion.h"
#include "World/Terrain/TerrainRenderer.h"
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <random>
#include <cmath>

namespace World
{
	namespace
	{
		struct PaintObject
		{
			glm::mat4 World { 1.0f }, Inverse { 1.0f };
			std::shared_ptr<const TerrainData> Terrain;
			std::shared_ptr<const OccluderMeshData> Mesh;
			glm::vec3 Min { -0.5f }, Max { 0.5f };
			bool Sphere = false;
		};

		// Local ray direction retains its length so t remains a distance in world metres.
		bool CastBox(const PaintObject& object, const glm::vec3& o, const glm::vec3& d,
			float& distance, glm::vec3& normal)
		{
			float nearT = 0.0f, farT = distance;
			for (int axis = 0; axis < 3; ++axis)
			{
				if (std::abs(d[axis]) < 1e-8f)
				{
					if (o[axis] < object.Min[axis] || o[axis] > object.Max[axis]) return false;
					continue;
				}
				float t0 = (object.Min[axis] - o[axis]) / d[axis];
				float t1 = (object.Max[axis] - o[axis]) / d[axis];
				if (t0 > t1) std::swap(t0, t1);
				if (t0 > nearT)
				{
					nearT = t0;
					normal = glm::vec3(0.0f);
					normal[axis] = d[axis] > 0.0f ? -1.0f : 1.0f;
				}
				farT = std::min(farT, t1);
				if (farT < nearT) return false;
			}
			if (nearT <= 0.0f || nearT >= distance) return false;
			distance = nearT;
			return true;
		}

		bool CastMesh(const OccluderMeshData& mesh, const glm::vec3& o, const glm::vec3& d,
			float& distance, glm::vec3& normal)
		{
			if (mesh.Nodes.empty()) return false;
			bool found = false;
			uint32_t stack[64] = { 0 };
			size_t size = 1;
			while (size)
			{
				const auto& node = mesh.Nodes[stack[--size]];
				if (!RayOverlapsSegmentAABB(o, d, distance + 0.03f, node.Min, node.Max)) continue;
				if (!node.Count)
				{
					stack[size++] = node.First;
					stack[size++] = node.First + 1;
					continue;
				}
				for (uint32_t i = node.First; i < node.First + node.Count; ++i)
				{
					const auto& tri = mesh.Tris[i];
					if (!RayHitsTriangle(o, d, distance + 0.03f, tri)) continue;
					auto n = glm::cross(tri.B - tri.A, tri.C - tri.A);
					const float denom = glm::dot(n, d);
					if (std::abs(denom) < 1e-8f) continue;
					const float t = glm::dot(n, tri.A - o) / denom;
					if (t <= 0.0f || t >= distance) continue;
					distance = t;
					normal = glm::normalize(denom > 0.0f ? -n : n);
					found = true;
				}
			}
			return found;
		}
	}

	struct PhysicsPaintSurface::Geometry
	{
		std::vector<PaintObject> Surfaces;

		bool Trace(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
			TerrainRaycastHit& hit, const glm::vec3* verticalHint) const
		{
			hit = {};
			hit.Distance = maxDistance;
			for (const auto& object : Surfaces)
			{
				const glm::vec3 o(object.Inverse * glm::vec4(origin, 1.0f));
				const glm::vec3 d(object.Inverse * glm::vec4(direction, 0.0f));
				glm::vec3 normal(0.0f);
				float distance = hit.Distance;
				if (object.Terrain)
				{
					TerrainRaycastHit terrainHit;
					if (verticalHint)
					{
						if (!object.Terrain->ProjectWorldPoint(object.World, *verticalHint, terrainHit)) continue;
						distance = origin.y - terrainHit.Point.y;
						if (distance < 0.0f || distance >= hit.Distance) continue;
						hit = terrainHit;
						hit.Distance = distance;
						continue;
					}
					const float scale = glm::length(d);
					if (scale < 1e-8f || !object.Terrain->Raycast(o, d, scale * distance, terrainHit)) continue;
					distance = terrainHit.Distance / scale;
					normal = terrainHit.Normal;
				}
				else if (object.Mesh)
				{
					if (!CastMesh(*object.Mesh, o, d, distance, normal)) continue;
				}
				else if (object.Sphere)
				{
					const float a = glm::dot(d, d), b = glm::dot(o, d);
					const float det = b * b - a * (glm::dot(o, o) - 0.25f);
					if (a <= 1e-12f || det < 0.0f) continue;
					distance = (-b - std::sqrt(det)) / a;
					if (distance <= 0.0f || distance >= hit.Distance) continue;
					normal = glm::normalize(o + distance * d);
				}
				else if (!CastBox(object, o, d, distance, normal)) continue;
				hit.Hit = true;
				hit.Distance = distance;
				hit.Point = origin + direction * distance;
				hit.Normal = glm::normalize(glm::transpose(glm::mat3(object.Inverse)) * normal);
			}
			return hit.Hit;
		}
	};

	PhysicsPaintSurface::PhysicsPaintSurface(const Scene& scene) : m_Geometry(std::make_shared<Geometry>())
	{
		const auto& reg = scene.GetRegistry();
		for (auto [entity, transform] : reg.view<TransformComponent>().each())
		{
			const auto* source = reg.try_get<PhysicsPaintSourceComponent>(entity);
			if ((source && source->Batch != 0) || !scene.IsEntityInActiveDataLayers(entity)
				|| scene.IsPendingDestroy(entity)) continue;
			PaintObject object;
			const auto* wt = reg.try_get<WorldTransformComponent>(entity);
			object.World = wt ? wt->Matrix : transform.GetLocalMatrix();
			const auto determinant = glm::determinant(glm::mat3(object.World));
			if (!std::isfinite(determinant) || std::abs(determinant) < 1e-10f) continue;
			object.Inverse = glm::inverse(object.World);
			if (const auto* terrain = reg.try_get<TerrainComponent>(entity))
			{
				object.Terrain = TerrainRenderer::GetOrCreateTerrainData(terrain->TerrainAsset, terrain->CellSize, terrain->HeightScale);
				if (!object.Terrain) continue;
			}
			else if (const auto* wb = reg.try_get<WhiteboxComponent>(entity))
			{
				object.Mesh = GetOrBuildWhiteboxOccluderData(*wb);
				object.Max = glm::abs(wb->Dimensions) * 0.5f;
				object.Min = -object.Max;
				if (!object.Mesh && wb->GetShapeType() != WhiteboxComponent::ShapeType::Box) continue;
			}
			else if (const auto* renderer = reg.try_get<MeshRendererComponent>(entity))
			{
				if (renderer->Mesh.HasPath())
				{
					object.Mesh = GetOrBuildMeshOccluderData(Mesh::LoadWModel(renderer->Mesh.Path));
					if (!object.Mesh) continue;
				}
				else if (renderer->Primitive == MeshRendererComponent::PrimitiveShape::Plane)
					object.Min.y = object.Max.y = 0.0f;
				else if (renderer->Primitive == MeshRendererComponent::PrimitiveShape::Sphere)
					object.Sphere = true;
			}
			else if (const auto* box = reg.try_get<BoxCollider3DComponent>(entity))
			{
				object.Min = box->Offset - glm::abs(box->HalfExtents);
				object.Max = box->Offset + glm::abs(box->HalfExtents);
			}
			else continue;
			m_Geometry->Surfaces.push_back(std::move(object));
		}
	}

	bool PhysicsPaintSurface::Raycast(const glm::vec3& origin, const glm::vec3& direction, float distance,
		TerrainRaycastHit& hit) const
	{
		if (!(distance > 0.0f) || !(glm::length(direction) > 1e-8f)) return false;
		return m_Geometry->Trace(origin, glm::normalize(direction), distance, hit, nullptr);
	}

	bool PhysicsPaintSurface::Project(const glm::vec3& hint, float radius, TerrainRaycastHit& hit) const
	{
		// Cover the full vertical variation of the steepest permitted 60-degree slope.
		if (!(radius > 0.0f)) return false;
		const float rise = radius * std::tan(glm::radians(60.0f)) + 0.05f;
		return m_Geometry->Trace(hint + glm::vec3(0.0f, rise, 0.0f), { 0.0f, -1.0f, 0.0f }, rise * 2.0f, hit, &hint);
	}

	std::vector<glm::vec3> PhysicsPainter::ScatterPoints(
		const glm::vec3& center,
		float radius,
		uint32_t count,
		float minDistance,
		uint32_t seed)
	{
		std::vector<glm::vec3> points;
		if (count == 0 || radius <= 1e-4f)
			return points;

		points.reserve(count);
		std::mt19937 rng(seed);
		std::uniform_real_distribution<float> dist01(0.0f, 1.0f);
		constexpr float k2Pi = 6.28318530718f;

		const float minDistSq = minDistance * minDistance;
		const uint32_t maxAttempts = count * 50;
		uint32_t attempts = 0;

		while (points.size() < count && attempts < maxAttempts)
		{
			++attempts;
			const float r = radius * std::sqrt(dist01(rng));
			const float theta = dist01(rng) * k2Pi;
			const glm::vec3 candidate(
				center.x + r * std::cos(theta),
				center.y,
				center.z + r * std::sin(theta)
			);

			bool valid = true;
			if (minDistance > 1e-4f)
			{
				for (const auto& existing : points)
				{
					const float dx = candidate.x - existing.x;
					const float dz = candidate.z - existing.z;
					if (dx * dx + dz * dz < minDistSq)
					{
						valid = false;
						break;
					}
				}
			}

			if (valid)
				points.push_back(candidate);
		}

		return points;
	}

	void PhysicsPainter::SettleOnTerrain(
		const std::vector<glm::vec3>& dropPoints,
		const glm::vec3& halfExtents,
		const TerrainData& terrain,
		std::vector<glm::mat4>& outSettledXforms,
		bool alignToNormal,
		bool randomYaw,
		uint32_t seed)
	{
		outSettledXforms.clear();
		outSettledXforms.reserve(dropPoints.size());

		std::mt19937 rng(seed);
		std::uniform_real_distribution<float> yawDist(0.0f, 6.28318530718f);

		for (const auto& drop : dropPoints)
		{
			const float groundH = terrain.SampleHeight(drop.x, drop.z);
			const glm::vec3 normal = terrain.SampleNormal(drop.x, drop.z);

			const glm::vec3 settledPos(drop.x, groundH + halfExtents.y, drop.z);

			glm::mat4 xform = glm::translate(glm::mat4(1.0f), settledPos);

			if (randomYaw)
			{
				const float yaw = yawDist(rng);
				xform = glm::rotate(xform, yaw, glm::vec3(0.0f, 1.0f, 0.0f));
			}

			if (alignToNormal && std::abs(normal.y) < 0.999f)
			{
				glm::vec3 axis = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), normal));
				float angle = std::acos(std::clamp(normal.y, -1.0f, 1.0f));
				xform = glm::rotate(xform, angle, axis);
			}

			outSettledXforms.push_back(xform);
		}
	}
}
