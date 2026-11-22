#include "wldpch.h"
#include "World/Physics/PhysicsQuery.h"
#include "World/Physics/Physics3D.h"
#include "World/Scene/Scene.h"
#include "box2d/box2d.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Core/StringPool.h"
#include "World/Scene/Components.h"
#include "World/Renderer/Tilemap.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <vector>

namespace World::Physics
{
	namespace
	{
		uint32_t GetEntityLayer(const entt::registry& reg, entt::entity e)
		{
			if (const auto* rb3d = reg.try_get<RigidBody3DComponent>(e))
				return rb3d->Layer;
			if (const auto* rb2d = reg.try_get<RigidBody2DComponent>(e))
				return rb2d->Layer;
			if (const auto* kcc = reg.try_get<CharacterControllerComponent>(e))
				return kcc->CollisionLayer;
			return 1u;
		}

		void GetEntityTransform(const entt::registry& reg, entt::entity e, glm::vec3& outLoc, glm::quat& outRot, glm::vec3& outScale)
		{
			if (const auto* tr = reg.try_get<TransformComponent>(e))
			{
				outLoc = tr->Location;
				outRot = tr->Rotation;
				outScale = tr->Scale;
			}
			else
			{
				outLoc = glm::vec3(0.0f);
				outRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				outScale = glm::vec3(1.0f);
			}
		}

		float DistancePointToBox(const glm::vec3& p, const glm::vec3& extents, glm::vec3& outClosestPoint, glm::vec3& outNormal)
		{
			glm::vec3 q = glm::abs(p) - extents;
			glm::vec3 d = glm::max(q, glm::vec3(0.0f));
			float outsideDist = glm::length(d);
			if (q.x <= 0.0f && q.y <= 0.0f && q.z <= 0.0f)
			{
				float maxVal = q.x;
				int axis = 0;
				if (q.y > maxVal) { maxVal = q.y; axis = 1; }
				if (q.z > maxVal) { maxVal = q.z; axis = 2; }
				outNormal = glm::vec3(0.0f);
				outNormal[axis] = (p[axis] >= 0.0f) ? 1.0f : -1.0f;
				outClosestPoint = p;
				outClosestPoint[axis] = (p[axis] >= 0.0f) ? extents[axis] : -extents[axis];
				return maxVal;
			}
			outClosestPoint = glm::clamp(p, -extents, extents);
			glm::vec3 diff = p - outClosestPoint;
			float diffLen = glm::length(diff);
			outNormal = (diffLen > 1e-6f) ? (diff / diffLen) : glm::vec3(0.0f, 1.0f, 0.0f);
			return outsideDist;
		}

		bool IntersectRaySphere(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& center, float radius,
		                        float maxDist, float& outDist, glm::vec3& outNormal, glm::vec3& outPoint)
		{
			glm::vec3 m = ro - center;
			float b = glm::dot(m, rd);
			float c = glm::dot(m, m) - radius * radius;
			if (c > 0.0f && b > 0.0f) return false;
			float disc = b * b - c;
			if (disc < 0.0f) return false;
			float t = -b - std::sqrt(disc);
			if (t < 0.0f) t = 0.0f;
			if (t > maxDist) return false;
			outDist = t;
			outPoint = ro + rd * t;
			glm::vec3 n = outPoint - center;
			float nLen = glm::length(n);
			outNormal = (nLen > 1e-6f) ? (n / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);
			return true;
		}

		bool IntersectRayOBB(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& center, const glm::vec3& extents,
		                     const glm::quat& rot, float maxDist, float& outDist, glm::vec3& outNormal, glm::vec3& outPoint)
		{
			glm::quat invRot = glm::conjugate(rot);
			glm::vec3 lro = invRot * (ro - center);
			glm::vec3 lrd = invRot * rd;

			float tmin = 0.0f;
			float tmax = maxDist;
			glm::vec3 hitNormal(0.0f);

			for (int i = 0; i < 3; ++i)
			{
				if (std::abs(lrd[i]) < 1e-8f)
				{
					if (lro[i] < -extents[i] || lro[i] > extents[i]) return false;
				}
				else
				{
					float invD = 1.0f / lrd[i];
					float t1 = (-extents[i] - lro[i]) * invD;
					float t2 = ( extents[i] - lro[i]) * invD;
					glm::vec3 n(0.0f);
					n[i] = -1.0f;
					if (t1 > t2) { std::swap(t1, t2); n[i] = 1.0f; }
					if (t1 > tmin) { tmin = t1; hitNormal = n; }
					tmax = std::min(tmax, t2);
					if (tmin > tmax) return false;
				}
			}
			if (tmin < 0.0f) tmin = 0.0f;
			if (tmin > maxDist) return false;
			outDist = tmin;
			outPoint = ro + rd * tmin;
			outNormal = glm::normalize(rot * hitNormal);
			return true;
		}

		bool IntersectRayCapsule(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& center, float radius, float halfHeight,
		                         const glm::quat& rot, float maxDist, float& outDist, glm::vec3& outNormal, glm::vec3& outPoint)
		{
			glm::quat invRot = glm::conjugate(rot);
			glm::vec3 lro = invRot * (ro - center);
			glm::vec3 lrd = invRot * rd;

			float closestT = maxDist + 1.0f;
			glm::vec3 localNormal(0.0f, 1.0f, 0.0f);
			bool hit = false;

			float a = lrd.x * lrd.x + lrd.z * lrd.z;
			float b = lro.x * lrd.x + lro.z * lrd.z;
			float c = lro.x * lro.x + lro.z * lro.z - radius * radius;

			if (a > 1e-8f)
			{
				float disc = b * b - a * c;
				if (disc >= 0.0f)
				{
					float sq = std::sqrt(disc);
					float t1 = (-b - sq) / a;
					if (t1 >= 0.0f && t1 <= maxDist)
					{
						float y = lro.y + lrd.y * t1;
						if (y >= -halfHeight && y <= halfHeight)
						{
							closestT = t1;
							localNormal = glm::vec3(lro.x + lrd.x * t1, 0.0f, lro.z + lrd.z * t1) / radius;
							hit = true;
						}
					}
				}
			}

			float tBot; glm::vec3 nBot, pBot;
			if (IntersectRaySphere(lro, lrd, glm::vec3(0.0f, -halfHeight, 0.0f), radius, maxDist, tBot, nBot, pBot))
			{
				if (tBot < closestT && (lro.y + lrd.y * tBot) <= -halfHeight)
				{
					closestT = tBot;
					localNormal = nBot;
					hit = true;
				}
			}

			float tTop; glm::vec3 nTop, pTop;
			if (IntersectRaySphere(lro, lrd, glm::vec3(0.0f, halfHeight, 0.0f), radius, maxDist, tTop, nTop, pTop))
			{
				if (tTop < closestT && (lro.y + lrd.y * tTop) >= halfHeight)
				{
					closestT = tTop;
					localNormal = nTop;
					hit = true;
				}
			}

			if (hit && closestT <= maxDist)
			{
				outDist = closestT;
				outPoint = ro + rd * closestT;
				outNormal = glm::normalize(rot * localNormal);
				return true;
			}
			return false;
		}

		bool IntersectRayRoundedBox(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& center, const glm::vec3& extents,
		                            const glm::quat& rot, float roundRadius, float maxDist, float& outDist, glm::vec3& outNormal, glm::vec3& outPoint)
		{
			glm::quat invRot = glm::conjugate(rot);
			glm::vec3 lro = invRot * (ro - center);
			glm::vec3 lrd = invRot * rd;

			glm::vec3 expExtents = extents + glm::vec3(roundRadius);
			float tEntry = 0.0f;
			glm::vec3 dummyN, dummyP;
			if (!IntersectRayOBB(lro, lrd, glm::vec3(0.0f), expExtents, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), maxDist, tEntry, dummyN, dummyP))
				return false;

			float t = tEntry;
			for (int iter = 0; iter < 16; ++iter)
			{
				if (t > maxDist) return false;
				glm::vec3 p = lro + lrd * t;
				glm::vec3 closestP, localN;
				float d = DistancePointToBox(p, extents, closestP, localN) - roundRadius;
				if (d <= 1e-4f)
				{
					outDist = std::max(0.0f, t);
					outPoint = ro + rd * outDist;
					outNormal = glm::normalize(rot * localN);
					return true;
				}
				t += std::max(d, 0.001f);
			}
			return false;
		}

		enum class ColliderType { Box, Sphere, Capsule };

		struct ColliderInfo
		{
			entt::entity Entity = entt::null;
			ColliderType Type = ColliderType::Box;
			uint32_t Layer = 1;
			bool IsSensor = false;
			glm::vec3 Center { 0.0f };
			glm::quat Orientation { 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 HalfExtents { 0.5f };
			float Radius = 0.5f;
			float HalfHeight = 0.5f;
		};

		std::vector<ColliderInfo> CollectColliders(Scene& scene, uint32_t layerMask, bool skipJoltManagedBodies = false)
		{
			std::vector<ColliderInfo> colliders;
			const auto& reg = static_cast<const Scene&>(scene).GetRegistry();
			const Physics3DWorld* phys3d = scene.GetPhysics3DWorld();
			const bool skipAll3DViews = skipJoltManagedBodies && phys3d != nullptr && phys3d->HasAll3DCollidersInBVH();

			if (!skipAll3DViews)
			for (auto entity : reg.view<BoxCollider3DComponent>())
			{
				if (skipJoltManagedBodies && reg.all_of<RigidBody3DComponent>(entity)) continue;
				uint32_t layer = GetEntityLayer(reg, entity);
				if ((layer & layerMask) == 0) continue;
				const auto& box = reg.get<BoxCollider3DComponent>(entity);
				glm::vec3 loc, scale; glm::quat rot;
				GetEntityTransform(reg, entity, loc, rot, scale);

				ColliderInfo info;
				info.Entity = entity;
				info.Type = ColliderType::Box;
				info.Layer = layer;
				info.Center = loc + rot * box.Offset;
				info.Orientation = rot;
				info.HalfExtents = glm::abs(box.HalfExtents) * glm::abs(scale);
				colliders.push_back(info);
			}

			if (!skipAll3DViews)
			for (auto entity : reg.view<SphereCollider3DComponent>())
			{
				if (skipJoltManagedBodies && reg.all_of<RigidBody3DComponent>(entity)) continue;
				uint32_t layer = GetEntityLayer(reg, entity);
				if ((layer & layerMask) == 0) continue;
				const auto& sphere = reg.get<SphereCollider3DComponent>(entity);
				glm::vec3 loc, scale; glm::quat rot;
				GetEntityTransform(reg, entity, loc, rot, scale);

				ColliderInfo info;
				info.Entity = entity;
				info.Type = ColliderType::Sphere;
				info.Layer = layer;
				info.Center = loc + rot * sphere.Offset;
				info.Orientation = rot;
				info.Radius = sphere.Radius * std::max({ std::abs(scale.x), std::abs(scale.y), std::abs(scale.z) });
				colliders.push_back(info);
			}

			if (!skipAll3DViews)
			for (auto entity : reg.view<CapsuleCollider3DComponent>())
			{
				if (skipJoltManagedBodies && reg.all_of<RigidBody3DComponent>(entity)) continue;
				uint32_t layer = GetEntityLayer(reg, entity);
				if ((layer & layerMask) == 0) continue;
				const auto& cap = reg.get<CapsuleCollider3DComponent>(entity);
				glm::vec3 loc, scale; glm::quat rot;
				GetEntityTransform(reg, entity, loc, rot, scale);

				ColliderInfo info;
				info.Entity = entity;
				info.Type = ColliderType::Capsule;
				info.Layer = layer;
				info.Center = loc + rot * cap.Offset;
				info.Orientation = rot;
				info.Radius = cap.Radius * std::max(std::abs(scale.x), std::abs(scale.z));
				info.HalfHeight = cap.HalfHeight * std::abs(scale.y);
				colliders.push_back(info);
			}

			for (auto entity : reg.view<BoxCollider2DComponent>())
			{
				uint32_t layer = GetEntityLayer(reg, entity);
				if ((layer & layerMask) == 0) continue;
				const auto& box2d = reg.get<BoxCollider2DComponent>(entity);
				glm::vec3 loc, scale; glm::quat rot;
				GetEntityTransform(reg, entity, loc, rot, scale);

				ColliderInfo info;
				info.Entity = entity;
				info.Type = ColliderType::Box;
				info.Layer = layer;
				info.IsSensor = box2d.IsSensor;
				info.Center = glm::vec3(loc.x + box2d.Offset.x, loc.y + box2d.Offset.y, loc.z);
				info.Orientation = rot;
				info.HalfExtents = glm::vec3(box2d.Size.x * std::abs(scale.x), box2d.Size.y * std::abs(scale.y), 1.0f);
				colliders.push_back(info);
			}

			for (auto entity : reg.view<CircleCollider2DComponent>())
			{
				uint32_t layer = GetEntityLayer(reg, entity);
				if ((layer & layerMask) == 0) continue;
				const auto& circle2d = reg.get<CircleCollider2DComponent>(entity);
				glm::vec3 loc, scale; glm::quat rot;
				GetEntityTransform(reg, entity, loc, rot, scale);

				ColliderInfo info;
				info.Entity = entity;
				info.Type = ColliderType::Sphere;
				info.Layer = layer;
				info.IsSensor = circle2d.IsSensor;
				info.Center = glm::vec3(loc.x + circle2d.Offset.x, loc.y + circle2d.Offset.y, loc.z);
				info.Orientation = rot;
				info.Radius = circle2d.Radius * std::max(std::abs(scale.x), std::abs(scale.y));
				colliders.push_back(info);
			}

			for (auto entity : reg.view<CapsuleCollider2DComponent>())
			{
				uint32_t layer = GetEntityLayer(reg, entity);
				if ((layer & layerMask) == 0) continue;
				const auto& cap2d = reg.get<CapsuleCollider2DComponent>(entity);
				glm::vec3 loc, scale; glm::quat rot;
				GetEntityTransform(reg, entity, loc, rot, scale);

				ColliderInfo info;
				info.Entity = entity;
				info.Type = ColliderType::Capsule;
				info.Layer = layer;
				info.IsSensor = cap2d.IsSensor;
				info.Center = glm::vec3(loc.x + cap2d.Offset.x, loc.y + cap2d.Offset.y, loc.z);
				if (cap2d.Direction == 0)
				{
					info.Orientation = rot;
					info.HalfHeight = cap2d.Length * 0.5f * std::abs(scale.y);
					info.Radius = cap2d.Radius * std::abs(scale.x);
				}
				else
				{
					info.Orientation = rot * glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
					info.HalfHeight = cap2d.Length * 0.5f * std::abs(scale.x);
					info.Radius = cap2d.Radius * std::abs(scale.y);
				}
				colliders.push_back(info);
			}

			for (auto entity : reg.view<TilemapComponent>())
			{
				const auto& tmc = reg.get<TilemapComponent>(entity);
				if (!tmc.GenerateCollision || !tmc.Tilemap.HasPath()) continue;
				const std::string& tmPath = StringPool::Get().PathOf(tmc.Tilemap.Path);
				if (tmPath.empty()) continue;
				auto tm = Tilemap::GetOrLoad(tmPath);
				if (!tm) continue;

				uint32_t layer = GetEntityLayer(reg, entity);
				if ((layer & layerMask) == 0) continue;

				glm::vec3 loc, scale; glm::quat rot;
				GetEntityTransform(reg, entity, loc, rot, scale);

				const float cellW = (tmc.CellSize.x > 0.0f ? tmc.CellSize.x : tm->GetCellSize().x) * std::abs(scale.x);
				const float cellH = (tmc.CellSize.y > 0.0f ? tmc.CellSize.y : tm->GetCellSize().y) * std::abs(scale.y);
				const float mapW = static_cast<float>(tm->GetWidth()) * cellW;
				const float mapH = static_cast<float>(tm->GetHeight()) * cellH;

				const auto rects = tm->ComputeMergedColliderRects();
				for (const auto& r : rects)
				{
					const float cx = -mapW * 0.5f + (r.X + r.Width * 0.5f) * cellW;
					const float cy = +mapH * 0.5f - (r.Y + r.Height * 0.5f) * cellH;
					const float hx = (r.Width * cellW) * 0.5f;
					const float hy = (r.Height * cellH) * 0.5f;
					if (hx > 1e-5f && hy > 1e-5f)
					{
						ColliderInfo info;
						info.Entity = entity;
						info.Type = ColliderType::Box;
						info.Layer = layer;
						info.Center = loc + glm::vec3(cx, cy, 0.0f);
						info.Orientation = rot;
						info.HalfExtents = glm::vec3(hx, hy, 1.0f);
						colliders.push_back(info);
					}
				}
			}

			return colliders;
		}
	}

	uint32_t PhysicsQuerySystem::GetChannelMask(std::string_view channelName)
	{
		const int idx = PhysicsSettings::FindChannelIndex(channelName);
		if (idx >= 0)
		{
			return PhysicsSettings::GetMaskForChannel(static_cast<uint8_t>(idx));
		}
		return 0xFFFFFFFF;
	}

	RaycastHit PhysicsQuerySystem::Raycast(Scene& scene, const glm::vec3& origin, const glm::vec3& direction,
	                                      float maxDistance, uint32_t layerMask)
	{
		float dirLen = glm::length(direction);
		if (dirLen < 1e-6f || maxDistance <= 0.0f)
			return RaycastHit {};

		glm::vec3 normDir = direction / dirLen;
		const Physics3DWorld* phys3d = scene.GetPhysics3DWorld();
		const bool useJoltBvh = (phys3d != nullptr && phys3d->IsStarted());

		RaycastHit bestHit;
		bestHit.Distance = maxDistance + 1.0f;

		if (useJoltBvh)
		{
			entt::entity bvhEntity = entt::null;
			glm::vec3 bvhPoint(0.0f);
			glm::vec3 bvhNormal(0.0f, 1.0f, 0.0f);
			float bvhDist = 0.0f;
			if (phys3d->RaycastBVH(origin, normDir, maxDistance, layerMask, &bvhEntity, &bvhPoint, &bvhNormal, &bvhDist))
			{
				bestHit.Hit = true;
				bestHit.Entity = bvhEntity;
				bestHit.Point = bvhPoint;
				bestHit.Normal = bvhNormal;
				bestHit.Distance = bvhDist;
			}
		}

		auto colliders = CollectColliders(scene, layerMask, useJoltBvh);

		const auto& reg = static_cast<const Scene&>(scene).GetRegistry();
		if (!useJoltBvh || phys3d->GetTerrainHeightFieldCount() == 0)
		for (auto entity : reg.view<TransformComponent, TerrainComponent>())
		{
			uint32_t layer = GetEntityLayer(reg, entity);
			if ((layer & layerMask) == 0) continue;
			const auto& [transform, comp] = reg.get<TransformComponent, TerrainComponent>(entity);
			if (comp.EnableCollision == 0) continue;
			auto data = TerrainRenderer::GetOrCreateTerrainData(comp.TerrainAsset, comp.CellSize, comp.HeightScale);
			if (!data || data->GetWidth() < 2 || data->GetHeight() < 2) continue;
			glm::mat4 invTransform = glm::inverse(transform.GetLocalMatrix());
			glm::vec3 localOrigin = glm::vec3(invTransform * glm::vec4(origin, 1.0f));
			glm::vec3 localDir = glm::normalize(glm::vec3(invTransform * glm::vec4(normDir, 0.0f)));
			TerrainRaycastHit terrainHit;
			if (data->Raycast(localOrigin, localDir, maxDistance, terrainHit))
			{
				glm::vec3 worldHit = glm::vec3(transform.GetLocalMatrix() * glm::vec4(terrainHit.Point, 1.0f));
				float dist = glm::distance(origin, worldHit);
				if (dist < bestHit.Distance)
				{
					bestHit.Hit = true;
					bestHit.Distance = dist;
					bestHit.Point = worldHit;
					bestHit.Normal = glm::normalize(glm::mat3(glm::transpose(invTransform)) * terrainHit.Normal);
					bestHit.Entity = entity;
				}
			}
		}

		for (const auto& col : colliders)
		{
			float dist = 0.0f;
			glm::vec3 normal(0.0f, 1.0f, 0.0f);
			glm::vec3 hitPoint(0.0f);
			bool hit = false;

			switch (col.Type)
			{
			case ColliderType::Box:
				hit = IntersectRayOBB(origin, normDir, col.Center, col.HalfExtents, col.Orientation, maxDistance, dist, normal, hitPoint);
				break;
			case ColliderType::Sphere:
				hit = IntersectRaySphere(origin, normDir, col.Center, col.Radius, maxDistance, dist, normal, hitPoint);
				break;
			case ColliderType::Capsule:
				hit = IntersectRayCapsule(origin, normDir, col.Center, col.Radius, col.HalfHeight, col.Orientation, maxDistance, dist, normal, hitPoint);
				break;
			}

			if (hit && dist < bestHit.Distance)
			{
				bestHit.Entity = col.Entity;
				bestHit.Point = hitPoint;
				bestHit.Normal = normal;
				bestHit.Distance = dist;
				bestHit.Hit = true;
			}
		}

		if (!bestHit.Hit)
		{
			bestHit.Distance = 0.0f;
			bestHit.Entity = entt::null;
		}
		return bestHit;
	}

	RaycastHit PhysicsQuerySystem::Raycast2D(Scene& scene, const glm::vec2& origin, const glm::vec2& direction,
	                                        float maxDistance, uint32_t layerMask)
	{
		glm::vec3 o3(origin.x, origin.y, 0.0f);
		glm::vec3 d3(direction.x, direction.y, 0.0f);
		return Raycast(scene, o3, d3, maxDistance, layerMask);
	}

	RaycastHit PhysicsQuerySystem::RaycastChannel(Scene& scene, const glm::vec3& origin, const glm::vec3& direction,
	                                             std::string_view channelName, float maxDistance)
	{
		const uint32_t mask = GetChannelMask(channelName);
		return Raycast(scene, origin, direction, maxDistance, mask);
	}

	TraceHit PhysicsQuerySystem::RaycastTrace(Scene& scene, const glm::vec3& origin, const glm::vec3& direction,
	                                         std::string_view traceChannel, float maxDistance)
	{
		float dirLen = glm::length(direction);
		if (dirLen < 1e-6f || maxDistance <= 0.0f)
			return TraceHit {};

		const int idx = PhysicsSettings::FindChannelIndex(traceChannel);
		if (idx < 0)
			return TraceHit {};

		const uint8_t traceIdx = static_cast<uint8_t>(idx);
		glm::vec3 normDir = direction / dirLen;
		auto colliders = CollectColliders(scene, 0xFFFFFFFF);

		const auto& reg = static_cast<const Scene&>(scene).GetRegistry();

		TraceHit bestHit;
		bestHit.Distance = maxDistance + 1.0f;
		bestHit.Response = Asset::CollisionResponse::Ignore;

		for (const auto& col : colliders)
		{
			uint8_t entityObjChannel = 0;
			const Asset::CollisionProfile* profile = nullptr;

			if (const auto* tag = reg.try_get<TagComponent>(col.Entity))
			{
				std::string_view name = StringPool::Get().NameOf(tag->Tag);
				profile = PhysicsSettings::FindProfile(name);
				if (!profile)
				{
					int chIdx = PhysicsSettings::FindChannelIndex(name);
					if (chIdx >= 0)
					{
						entityObjChannel = static_cast<uint8_t>(chIdx);
					}
				}
			}

			if (profile)
			{
				entityObjChannel = profile->ObjectType;
			}
			else if (col.Layer != 0)
			{
				for (uint8_t i = 0; i < 32; ++i)
				{
					if (col.Layer & (1u << i))
					{
						entityObjChannel = i;
						break;
					}
				}
			}

			Asset::CollisionResponse response = Asset::CollisionResponse::Block;
			if (profile)
			{
				response = profile->Responses.GetResponse(traceIdx);
			}
			else
			{
				response = PhysicsSettings::EvaluateInteraction(traceIdx, entityObjChannel);
			}

			if (response != Asset::CollisionResponse::Block)
			{
				// Ray ignores the entity and passes through
				continue;
			}

			float dist = 0.0f;
			glm::vec3 normal(0.0f, 1.0f, 0.0f);
			glm::vec3 hitPoint(0.0f);
			bool hit = false;

			switch (col.Type)
			{
			case ColliderType::Box:
				hit = IntersectRayOBB(origin, normDir, col.Center, col.HalfExtents, col.Orientation, maxDistance, dist, normal, hitPoint);
				break;
			case ColliderType::Sphere:
				hit = IntersectRaySphere(origin, normDir, col.Center, col.Radius, maxDistance, dist, normal, hitPoint);
				break;
			case ColliderType::Capsule:
				hit = IntersectRayCapsule(origin, normDir, col.Center, col.Radius, col.HalfHeight, col.Orientation, maxDistance, dist, normal, hitPoint);
				break;
			}

			if (hit && dist < bestHit.Distance)
			{
				bestHit.Entity = col.Entity;
				bestHit.Point = hitPoint;
				bestHit.Normal = normal;
				bestHit.Distance = dist;
				bestHit.Hit = true;
				bestHit.Response = Asset::CollisionResponse::Block;
			}
		}

		if (!bestHit.Hit)
		{
			bestHit.Distance = 0.0f;
			bestHit.Entity = entt::null;
			bestHit.Response = Asset::CollisionResponse::Ignore;
		}

		return bestHit;
	}

	ShapeCastHit PhysicsQuerySystem::SphereCast(Scene& scene, const glm::vec3& origin, float radius,
	                                           const glm::vec3& direction, float maxDistance, uint32_t layerMask)
	{
		float dirLen = glm::length(direction);
		if (dirLen < 1e-6f || maxDistance <= 0.0f)
			return ShapeCastHit {};

		glm::vec3 normDir = direction / dirLen;
		const Physics3DWorld* phys3d = scene.GetPhysics3DWorld();
		const bool useJoltBvh = (phys3d != nullptr && phys3d->IsStarted());

		ShapeCastHit bestHit;
		bestHit.Distance = maxDistance + 1.0f;

		if (useJoltBvh)
		{
			entt::entity bvhEntity = entt::null;
			glm::vec3 bvhPoint(0.0f), bvhNormal(0.0f, 1.0f, 0.0f);
			float bvhDist = 0.0f, bvhPen = 0.0f;
			if (phys3d->SphereCastBVH(origin, radius, normDir, maxDistance, layerMask, &bvhEntity, &bvhPoint, &bvhNormal, &bvhDist, &bvhPen))
			{
				bestHit.Hit = true;
				bestHit.Entity = bvhEntity;
				bestHit.Point = bvhPoint;
				bestHit.Normal = bvhNormal;
				bestHit.Distance = bvhDist;
				bestHit.PenetrationDepth = bvhPen;
			}
		}

		auto colliders = CollectColliders(scene, layerMask, useJoltBvh);

		for (const auto& col : colliders)
		{
			float dist = 0.0f;
			glm::vec3 normal(0.0f, 1.0f, 0.0f);
			glm::vec3 hitPoint(0.0f);
			bool hit = false;
			float penetration = 0.0f;

			switch (col.Type)
			{
			case ColliderType::Box:
			{
				hit = IntersectRayRoundedBox(origin, normDir, col.Center, col.HalfExtents, col.Orientation, radius, maxDistance, dist, normal, hitPoint);
				if (!hit)
				{
					// Check initial overlap at origin
					glm::quat invRot = glm::conjugate(col.Orientation);
					glm::vec3 lp = invRot * (origin - col.Center);
					glm::vec3 cp, n;
					float d = DistancePointToBox(lp, col.HalfExtents, cp, n);
					if (d < radius)
					{
						hit = true;
						dist = 0.0f;
						penetration = radius - d;
						normal = glm::normalize(col.Orientation * n);
						hitPoint = origin - normal * d;
					}
				}
				break;
			}
			case ColliderType::Sphere:
			{
				float totalRadius = col.Radius + radius;
				hit = IntersectRaySphere(origin, normDir, col.Center, totalRadius, maxDistance, dist, normal, hitPoint);
				if (!hit)
				{
					float d = glm::length(origin - col.Center);
					if (d < totalRadius)
					{
						hit = true;
						dist = 0.0f;
						penetration = totalRadius - d;
						normal = (d > 1e-6f) ? ((origin - col.Center) / d) : glm::vec3(0.0f, 1.0f, 0.0f);
						hitPoint = col.Center + normal * col.Radius;
					}
				}
				break;
			}
			case ColliderType::Capsule:
			{
				float totalRadius = col.Radius + radius;
				hit = IntersectRayCapsule(origin, normDir, col.Center, totalRadius, col.HalfHeight, col.Orientation, maxDistance, dist, normal, hitPoint);
				break;
			}
			}

			if (hit && dist < bestHit.Distance)
			{
				bestHit.Entity = col.Entity;
				bestHit.Point = hitPoint;
				bestHit.Normal = normal;
				bestHit.Distance = dist;
				bestHit.PenetrationDepth = penetration;
				bestHit.Hit = true;
			}
		}

		if (!bestHit.Hit)
		{
			bestHit.Distance = 0.0f;
			bestHit.Entity = entt::null;
		}
		return bestHit;
	}

	ShapeCastHit PhysicsQuerySystem::CapsuleCast(Scene& scene, const glm::vec3& origin, float radius, float halfHeight,
	                                            const glm::vec3& direction, float maxDistance, uint32_t layerMask)
	{
		ShapeCastHit bestHit;
		bestHit.Distance = maxDistance + 1.0f;

		const float dirLen = glm::length(direction);
		if (dirLen < 1e-6f || maxDistance <= 0.0f)
			return ShapeCastHit {};

		const Physics3DWorld* phys3d = scene.GetPhysics3DWorld();
		const bool useJoltBvh = (phys3d != nullptr && phys3d->IsStarted());
		if (useJoltBvh)
		{
			entt::entity bvhEntity = entt::null;
			glm::vec3 bvhPoint(0.0f), bvhNormal(0.0f, 1.0f, 0.0f);
			float bvhDist = 0.0f, bvhPen = 0.0f;
			if (phys3d->CapsuleCastBVH(origin, radius, halfHeight, direction / dirLen, maxDistance, layerMask, &bvhEntity, &bvhPoint, &bvhNormal, &bvhDist, &bvhPen))
			{
				bestHit.Hit = true;
				bestHit.Entity = bvhEntity;
				bestHit.Point = bvhPoint;
				bestHit.Normal = bvhNormal;
				bestHit.Distance = bvhDist;
				bestHit.PenetrationDepth = bvhPen;
			}
			auto nonJolt = CollectColliders(scene, layerMask, true);
			if (!nonJolt.empty())
			{
				const glm::vec3 normDir = direction / dirLen;
				const glm::vec3 origins[3] = {
					origin,
					origin - glm::vec3(0.0f, halfHeight, 0.0f),
					origin + glm::vec3(0.0f, halfHeight, 0.0f)
				};
				for (const glm::vec3& sampleOrigin : origins)
				{
					for (const auto& col : nonJolt)
					{
						float dist = 0.0f;
						glm::vec3 normal(0.0f, 1.0f, 0.0f);
						glm::vec3 hitPoint(0.0f);
						bool hit = false;
						float penetration = 0.0f;
						if (col.Type == ColliderType::Box)
							hit = IntersectRayRoundedBox(sampleOrigin, normDir, col.Center, col.HalfExtents, col.Orientation, radius, maxDistance, dist, normal, hitPoint);
						else if (col.Type == ColliderType::Sphere)
							hit = IntersectRaySphere(sampleOrigin, normDir, col.Center, col.Radius + radius, maxDistance, dist, normal, hitPoint);
						else if (col.Type == ColliderType::Capsule)
							hit = IntersectRayCapsule(sampleOrigin, normDir, col.Center, col.Radius + radius, col.HalfHeight, col.Orientation, maxDistance, dist, normal, hitPoint);
						if (hit && dist < bestHit.Distance)
						{
							bestHit.Entity = col.Entity;
							bestHit.Point = hitPoint;
							bestHit.Normal = normal;
							bestHit.Distance = dist;
							bestHit.PenetrationDepth = penetration;
							bestHit.Hit = true;
						}
					}
				}
			}
			if (!bestHit.Hit) { bestHit.Distance = 0.0f; bestHit.Entity = entt::null; }
			return bestHit;
		}

		// Edit-mode fallback: swept spheres along the capsule spine
		ShapeCastHit hitCenter = SphereCast(scene, origin, radius, direction, maxDistance, layerMask);
		ShapeCastHit hitBottom = SphereCast(scene, origin - glm::vec3(0.0f, halfHeight, 0.0f), radius, direction, maxDistance, layerMask);
		ShapeCastHit hitTop    = SphereCast(scene, origin + glm::vec3(0.0f, halfHeight, 0.0f), radius, direction, maxDistance, layerMask);

		const ShapeCastHit* candidates[] = { &hitCenter, &hitBottom, &hitTop };
		for (const auto* c : candidates)
		{
			if (c->Hit && c->Distance < bestHit.Distance)
			{
				bestHit = *c;
			}
		}

		if (!bestHit.Hit)
		{
			bestHit.Distance = 0.0f;
			bestHit.Entity = entt::null;
		}
		return bestHit;
	}

	ShapeCastHit PhysicsQuerySystem::BoxCast(Scene& scene, const glm::vec3& origin, const glm::vec3& halfExtents,
	                                        const glm::vec3& direction, float maxDistance, uint32_t layerMask)
	{
		float dirLen = glm::length(direction);
		if (dirLen < 1e-6f || maxDistance <= 0.0f)
			return ShapeCastHit {};

		glm::vec3 normDir = direction / dirLen;
		const Physics3DWorld* phys3d = scene.GetPhysics3DWorld();
		const bool useJoltBvh = (phys3d != nullptr && phys3d->IsStarted());

		ShapeCastHit bestHit;
		bestHit.Distance = maxDistance + 1.0f;

		if (useJoltBvh)
		{
			entt::entity bvhEntity = entt::null;
			glm::vec3 bvhPoint(0.0f), bvhNormal(0.0f, 1.0f, 0.0f);
			float bvhDist = 0.0f, bvhPen = 0.0f;
			if (phys3d->BoxCastBVH(origin, halfExtents, normDir, maxDistance, layerMask, &bvhEntity, &bvhPoint, &bvhNormal, &bvhDist, &bvhPen))
			{
				bestHit.Hit = true;
				bestHit.Entity = bvhEntity;
				bestHit.Point = bvhPoint;
				bestHit.Normal = bvhNormal;
				bestHit.Distance = bvhDist;
				bestHit.PenetrationDepth = bvhPen;
			}
		}

		auto colliders = CollectColliders(scene, layerMask, useJoltBvh);

		for (const auto& col : colliders)
		{
			float dist = 0.0f;
			glm::vec3 normal(0.0f, 1.0f, 0.0f);
			glm::vec3 hitPoint(0.0f);
			bool hit = false;
			float penetration = 0.0f;

			switch (col.Type)
			{
			case ColliderType::Box:
			{
				glm::vec3 combinedExtents = col.HalfExtents + halfExtents;
				hit = IntersectRayOBB(origin, normDir, col.Center, combinedExtents, col.Orientation, maxDistance, dist, normal, hitPoint);
				break;
			}
			case ColliderType::Sphere:
			{
				hit = IntersectRayRoundedBox(col.Center, -normDir, origin, halfExtents, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), col.Radius, maxDistance, dist, normal, hitPoint);
				if (hit) normal = -normal;
				break;
			}
			case ColliderType::Capsule:
			{
				float r = col.Radius;
				glm::vec3 top = col.Center + glm::vec3(0.0f, col.HalfHeight, 0.0f);
				glm::vec3 bot = col.Center - glm::vec3(0.0f, col.HalfHeight, 0.0f);
				float d1, d2, d3; glm::vec3 n1, n2, n3, p1, p2, p3;
				bool h1 = IntersectRayRoundedBox(col.Center, -normDir, origin, halfExtents, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), r, maxDistance, d1, n1, p1);
				bool h2 = IntersectRayRoundedBox(top, -normDir, origin, halfExtents, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), r, maxDistance, d2, n2, p2);
				bool h3 = IntersectRayRoundedBox(bot, -normDir, origin, halfExtents, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), r, maxDistance, d3, n3, p3);

				float minD = maxDistance + 1.0f;
				if (h1 && d1 < minD) { minD = d1; normal = -n1; hitPoint = p1; hit = true; }
				if (h2 && d2 < minD) { minD = d2; normal = -n2; hitPoint = p2; hit = true; }
				if (h3 && d3 < minD) { minD = d3; normal = -n3; hitPoint = p3; hit = true; }
				if (hit) dist = minD;
				break;
			}
			}

			if (hit && dist < bestHit.Distance)
			{
				bestHit.Entity = col.Entity;
				bestHit.Point = hitPoint;
				bestHit.Normal = normal;
				bestHit.Distance = dist;
				bestHit.PenetrationDepth = penetration;
				bestHit.Hit = true;
			}
		}

		if (!bestHit.Hit)
		{
			bestHit.Distance = 0.0f;
			bestHit.Entity = entt::null;
		}
		return bestHit;
	}

	std::vector<entt::entity> PhysicsQuerySystem::OverlapSphere(Scene& scene, const glm::vec3& center, float radius,
	                                                           uint32_t layerMask)
	{
		std::vector<entt::entity> results;
		const Physics3DWorld* phys3d = scene.GetPhysics3DWorld();
		const bool useJoltBvh = (phys3d != nullptr && phys3d->IsStarted());
		if (useJoltBvh)
			phys3d->OverlapSphereBVH(center, radius, layerMask, results);
		auto colliders = CollectColliders(scene, layerMask, useJoltBvh);

		for (const auto& col : colliders)
		{
			bool overlaps = false;
			switch (col.Type)
			{
			case ColliderType::Sphere:
			{
				float dist = glm::length(center - col.Center);
				overlaps = (dist <= radius + col.Radius);
				break;
			}
			case ColliderType::Box:
			{
				glm::quat invRot = glm::conjugate(col.Orientation);
				glm::vec3 lp = invRot * (center - col.Center);
				glm::vec3 cp, n;
				float d = DistancePointToBox(lp, col.HalfExtents, cp, n);
				overlaps = (d <= radius);
				break;
			}
			case ColliderType::Capsule:
			{
				glm::quat invRot = glm::conjugate(col.Orientation);
				glm::vec3 lp = invRot * (center - col.Center);
				float clampedY = glm::clamp(lp.y, -col.HalfHeight, col.HalfHeight);
				glm::vec3 segPt(0.0f, clampedY, 0.0f);
				float d = glm::length(lp - segPt);
				overlaps = (d <= radius + col.Radius);
				break;
			}
			}

			if (overlaps)
			{
				results.push_back(col.Entity);
			}
		}
		return results;
	}

	std::vector<entt::entity> PhysicsQuerySystem::OverlapBox(Scene& scene, const glm::vec3& center, const glm::vec3& halfExtents,
	                                                        uint32_t layerMask)
	{
		std::vector<entt::entity> results;
		const Physics3DWorld* phys3d = scene.GetPhysics3DWorld();
		const bool useJoltBvh = (phys3d != nullptr && phys3d->IsStarted());
		if (useJoltBvh)
			phys3d->OverlapBoxBVH(center, halfExtents, layerMask, results);
		auto colliders = CollectColliders(scene, layerMask, useJoltBvh);

		for (const auto& col : colliders)
		{
			bool overlaps = false;
			switch (col.Type)
			{
			case ColliderType::Sphere:
			{
				glm::vec3 cp, n;
				float d = DistancePointToBox(col.Center - center, halfExtents, cp, n);
				overlaps = (d <= col.Radius);
				break;
			}
			case ColliderType::Box:
			{
				glm::vec3 diff = glm::abs(center - col.Center);
				glm::vec3 combinedExtents = halfExtents + col.HalfExtents;
				overlaps = (diff.x <= combinedExtents.x && diff.y <= combinedExtents.y && diff.z <= combinedExtents.z);
				break;
			}
			case ColliderType::Capsule:
			{
				glm::vec3 cp, n;
				float d1 = DistancePointToBox(col.Center - center, halfExtents, cp, n);
				float d2 = DistancePointToBox(col.Center + glm::vec3(0.0f, col.HalfHeight, 0.0f) - center, halfExtents, cp, n);
				float d3 = DistancePointToBox(col.Center - glm::vec3(0.0f, col.HalfHeight, 0.0f) - center, halfExtents, cp, n);
				overlaps = (std::min({ d1, d2, d3 }) <= col.Radius);
				break;
			}
			}

			if (overlaps)
			{
				results.push_back(col.Entity);
			}
		}
		return results;
	}

	PhysicsQuerySystem::MoveAndSlide2DResult PhysicsQuerySystem::MoveAndSlide2D(Scene& scene, entt::entity entity, const glm::vec2& velocity, float dt)
	{
		MoveAndSlide2DResult res;
		auto& reg = const_cast<entt::registry&>(static_cast<const Scene&>(scene).GetRegistry());
		if (!reg.valid(entity))
			return res;

		auto* tc = reg.try_get<TransformComponent>(entity);
		if (!tc)
			return res;

		glm::vec2 curPos(tc->Location.x, tc->Location.y);
		glm::vec2 curVel = velocity;
		res.FinalPosition = curPos;
		res.FinalVelocity = curVel;

		if (dt <= 0.0f)
			return res;

		float halfX = 0.4f, halfY = 0.4f;
		glm::vec2 entityOffset(0.0f);
		if (const auto* bc = reg.try_get<BoxCollider2DComponent>(entity))
		{
			halfX = std::max(0.05f, bc->Size.x * std::abs(tc->Scale.x));
			halfY = std::max(0.05f, bc->Size.y * std::abs(tc->Scale.y));
			entityOffset = bc->Offset;
		}
		else if (const auto* cc = reg.try_get<CircleCollider2DComponent>(entity))
		{
			float r = std::max(0.05f, cc->Radius * std::max(std::abs(tc->Scale.x), std::abs(tc->Scale.y)));
			halfX = r;
			halfY = r;
			entityOffset = cc->Offset;
		}
		else
		{
			halfX = std::max(0.05f, 0.5f * std::abs(tc->Scale.x));
			halfY = std::max(0.05f, 0.5f * std::abs(tc->Scale.y));
		}

		auto colliders = CollectColliders(scene, 0xFFFFFFFF);

		for (const auto& col : colliders)
		{
			if (col.Entity == entity || col.IsSensor) continue;
			if (col.Type == ColliderType::Box || col.Type == ColliderType::Sphere)
			{
				const glm::vec2 colHalf = (col.Type == ColliderType::Box)
					? glm::vec2(col.HalfExtents.x, col.HalfExtents.y)
					: glm::vec2(col.Radius);
				const float dx = (curPos.x + entityOffset.x) - col.Center.x;
				const float px = (halfX + colHalf.x) - std::abs(dx);
				if (px <= 0.0f) continue;

				const float dy = (curPos.y + entityOffset.y) - col.Center.y;
				const float py = (halfY + colHalf.y) - std::abs(dy);
				if (py <= 0.0f) continue;

				if (px < py)
				{
					curPos.x += (dx < 0.0f ? -px : px);
				}
				else
				{
					curPos.y += (dy < 0.0f ? -py : py);
				}
				res.Collided = true;
			}
		}

		glm::vec2 remainingDisp = curVel * dt;
		const int maxIterations = 4;

		for (int iter = 0; iter < maxIterations; ++iter)
		{
			const float dispLen = glm::length(remainingDisp);
			if (dispLen < 1e-5f)
				break;

			const glm::vec2 dir = remainingDisp / dispLen;
			float earliestT = dispLen;
			glm::vec2 hitNormal(0.0f);
			bool hitOccurred = false;
			const glm::vec2 startCenter = curPos + entityOffset;

			for (const auto& col : colliders)
			{
				if (col.Entity == entity || col.IsSensor) continue;
				if (col.Type == ColliderType::Box || col.Type == ColliderType::Sphere)
				{
					const glm::vec2 colHalf = (col.Type == ColliderType::Box)
						? glm::vec2(col.HalfExtents.x, col.HalfExtents.y)
						: glm::vec2(col.Radius);
					const glm::vec2 boxMin(col.Center.x - colHalf.x - halfX, col.Center.y - colHalf.y - halfY);
					const glm::vec2 boxMax(col.Center.x + colHalf.x + halfX, col.Center.y + colHalf.y + halfY);

					float nearX, farX;
					if (std::abs(dir.x) < 1e-6f)
					{
						if (startCenter.x < boxMin.x || startCenter.x > boxMax.x)
							continue;
						nearX = -1e9f;
						farX  = 1e9f;
					}
					else
					{
						nearX = (boxMin.x - startCenter.x) / dir.x;
						farX  = (boxMax.x - startCenter.x) / dir.x;
						if (nearX > farX) std::swap(nearX, farX);
					}

					float nearY, farY;
					if (std::abs(dir.y) < 1e-6f)
					{
						if (startCenter.y < boxMin.y || startCenter.y > boxMax.y)
							continue;
						nearY = -1e9f;
						farY  = 1e9f;
					}
					else
					{
						nearY = (boxMin.y - startCenter.y) / dir.y;
						farY  = (boxMax.y - startCenter.y) / dir.y;
						if (nearY > farY) std::swap(nearY, farY);
					}

					const float tEnter = std::max(nearX, nearY);
					const float tExit  = std::min(farX, farY);

					if (tExit >= 0.0f && tEnter <= tExit && tEnter < earliestT && tEnter >= -0.01f)
					{
						earliestT = std::max(0.0f, tEnter);
						hitOccurred = true;
						if (nearX > nearY)
						{
							hitNormal = glm::vec2(dir.x > 0.0f ? -1.0f : 1.0f, 0.0f);
						}
						else
						{
							hitNormal = glm::vec2(0.0f, dir.y > 0.0f ? -1.0f : 1.0f);
						}
					}
				}
			}

			if (hitOccurred)
			{
				res.Collided = true;
				const float moveDist = std::max(0.0f, earliestT - 0.001f);
				curPos += dir * moveDist;
				remainingDisp -= dir * moveDist;

				const float dotDisp = glm::dot(remainingDisp, hitNormal);
				if (dotDisp < 0.0f)
					remainingDisp -= dotDisp * hitNormal;

				const float dotVel = glm::dot(curVel, hitNormal);
				if (dotVel < 0.0f)
					curVel -= dotVel * hitNormal;
			}
			else
			{
				curPos += remainingDisp;
				remainingDisp = glm::vec2(0.0f);
				break;
			}
		}

		tc->Location.x = curPos.x;
		tc->Location.y = curPos.y;
		tc->SetDirty();
		tc->RecalculateTransform();

		const b2BodyId bodyId = scene.GetPhysicsBody2D(entity);
		if (b2Body_IsValid(bodyId))
		{
			b2Body_SetTransform(bodyId, { curPos.x, curPos.y }, b2MakeRot(tc->GetEulerAngles().z));
			b2Body_SetLinearVelocity(bodyId, { curVel.x, curVel.y });
			b2Body_SetAwake(bodyId, true);
		}

		res.FinalPosition = curPos;
		res.FinalVelocity = curVel;
		return res;
	}
}
