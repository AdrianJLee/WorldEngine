#include "wldpch.h"
#include "World/Animation/CharacterCloth.h"

#include "World/Core/StringPool.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <unordered_map>
#include <utility>

namespace World
{
	namespace
	{
		struct ClothEdgeConstraint
		{
			uint32_t A = 0;
			uint32_t B = 0;
			float RestLength = 0.0f;
			uint8_t Kind = 0; // 0 = warp, 1 = weft, 2 = shear, 3 = bend
		};

		struct ClothVertexSkin
		{
			glm::ivec4 Joints0 { 0 };
			glm::vec4 Weights0 { 0.0f };
			glm::ivec4 Joints1 { 0 };
			glm::vec4 Weights1 { 0.0f };
			bool HasSkin = false;
			bool HasSkin8 = false;
		};

		struct ClothRuntimeInstance
		{
			CharacterClothMeshState State;
			std::vector<glm::vec3> RestModelPositions;
			std::vector<ClothVertexSkin> VertexSkin;
			std::vector<glm::vec3> WorldPositions;
			std::vector<glm::vec3> PrevWorldPositions;
			std::vector<glm::vec3> WorldVelocities;
			std::vector<float> InvMass;
			std::vector<uint32_t> NearestPinIndex;
			std::vector<float> PinRestDist;
			std::vector<ClothEdgeConstraint> Constraints;
			std::vector<glm::vec3> ScratchPinnedTargets;
			std::vector<glm::vec3> ScratchRefModelPositions;
			int32_t AnchorBoneNode = -1;
			glm::mat4 AnchorBindInverse { 1.0f };
			PathId SourceMeshPath;
			int32_t ConfigSubmesh = -999;
			float ConfigPinRatio = -1.0f;
			bool Initialized = false;
			bool WasUroSleeping = false;
		};

		std::unordered_map<uint32_t, ClothRuntimeInstance>& ClothInstances()
		{
			static std::unordered_map<uint32_t, ClothRuntimeInstance> s_Instances;
			return s_Instances;
		}

		int32_t FindClothNode(const Asset::WModelData& model, std::initializer_list<const char*> candidates)
		{
			for (const char* name : candidates)
			{
				for (size_t i = 0; i < model.Nodes.size(); ++i)
				{
					if (model.Nodes[i].Name == name)
						return static_cast<int32_t>(i);
				}
			}
			return -1;
		}

		glm::mat4 ComputeBindNodeModelMatrix(const Asset::WModelData& model, int32_t nodeIdx)
		{
			if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= model.Nodes.size())
				return glm::mat4(1.0f);
			glm::mat4 acc(1.0f);
			int32_t cur = nodeIdx;
			int guard = 0;
			std::vector<int32_t> chain;
			while (cur >= 0 && static_cast<size_t>(cur) < model.Nodes.size() && guard++ < 128)
			{
				chain.push_back(cur);
				const int32_t p = model.Nodes[static_cast<size_t>(cur)].Parent;
				if (p == cur) break;
				cur = p;
			}
			for (auto it = chain.rbegin(); it != chain.rend(); ++it)
			{
				const auto& n = model.Nodes[static_cast<size_t>(*it)];
				acc = acc * glm::translate(glm::mat4(1.0f), n.Translation)
					* glm::mat4_cast(n.Rotation)
					* glm::scale(glm::mat4(1.0f), n.Scale);
			}
			return acc;
		}

		glm::vec3 SampleWindAt(const entt::registry& registry, const glm::vec3& worldPos)
		{
			glm::vec3 wind(0.0f);
			for (const entt::entity e : registry.view<LocalWindComponent, TransformComponent>())
			{
				const auto& lw = registry.get<LocalWindComponent>(e);
				if (lw.Strength <= 1e-4f)
					continue;
				const auto& xf = registry.get<TransformComponent>(e);
				const float dist = glm::distance(worldPos, xf.Location);
				const float rad = std::max(lw.Radius, 0.1f);
				if (dist > rad)
					continue;
				const float falloff = 1.0f - std::clamp(dist / rad, 0.0f, 1.0f);
				glm::vec3 dir = lw.Direction;
				if (lw.Type == LocalWindType::Radial)
					dir = (dist > 1e-4f) ? ((worldPos - xf.Location) / dist) : glm::vec3(0.0f, 1.0f, 0.0f);
				else
					dir = (glm::length(dir) > 1e-5f) ? glm::normalize(xf.Rotation * dir) : glm::vec3(1.0f, 0.0f, 0.0f);
				wind += dir * (lw.Strength * falloff);
			}
			return wind;
		}

		glm::mat4 ResolveEntityWorldMatrix(const entt::registry& reg, entt::entity entity)
		{
			if (const auto* wt = reg.try_get<WorldTransformComponent>(entity))
				return wt->Matrix;
			if (const auto* tf = reg.try_get<TransformComponent>(entity))
				return tf->GetLocalMatrix();
			return glm::mat4(1.0f);
		}

		float ExtractMeanScale(const glm::mat4& worldMat)
		{
			const float sx = glm::length(glm::vec3(worldMat[0]));
			const float sy = glm::length(glm::vec3(worldMat[1]));
			const float sz = glm::length(glm::vec3(worldMat[2]));
			return std::max(0.01f, (sx + sy + sz) / 3.0f);
		}

		void BuildTopologyConstraints(ClothRuntimeInstance& inst, float pinTopRatio)
		{
			inst.Constraints.clear();
			const size_t vCount = inst.RestModelPositions.size();
			if (vCount == 0)
				return;

			float minY = inst.RestModelPositions[0].y;
			float maxY = inst.RestModelPositions[0].y;
			for (const glm::vec3& p : inst.RestModelPositions)
			{
				minY = std::min(minY, p.y);
				maxY = std::max(maxY, p.y);
			}
			const float spanY = std::max(maxY - minY, 1e-4f);
			const float pinThresholdY = maxY - spanY * std::clamp(pinTopRatio, 0.02f, 0.90f);

			inst.InvMass.assign(vCount, 1.0f);
			std::vector<uint32_t> pinnedVerts;
			for (size_t i = 0; i < vCount; ++i)
			{
				if (inst.RestModelPositions[i].y >= pinThresholdY)
				{
					inst.InvMass[i] = 0.0f;
					pinnedVerts.push_back(static_cast<uint32_t>(i));
				}
			}
			if (pinnedVerts.empty())
			{
				inst.InvMass[0] = 0.0f;
				pinnedVerts.push_back(0u);
			}

			inst.NearestPinIndex.resize(vCount, pinnedVerts[0]);
			inst.PinRestDist.resize(vCount, 0.0f);
			for (size_t i = 0; i < vCount; ++i)
			{
				float bestD = 1e30f;
				uint32_t bestPin = pinnedVerts[0];
				for (uint32_t pIdx : pinnedVerts)
				{
					const float d = glm::distance(inst.RestModelPositions[i], inst.RestModelPositions[pIdx]);
					if (d < bestD)
					{
						bestD = d;
						bestPin = pIdx;
					}
				}
				inst.NearestPinIndex[i] = bestPin;
				inst.PinRestDist[i] = bestD;
			}

			struct EdgeTriInfo
			{
				uint32_t Opp0 = UINT32_MAX;
				uint32_t Opp1 = UINT32_MAX;
			};
			std::unordered_map<uint64_t, EdgeTriInfo> edgeMap;
			auto makeKey = [](uint32_t a, uint32_t b) -> uint64_t
			{
				if (a > b) std::swap(a, b);
				return (static_cast<uint64_t>(a) << 32u) | static_cast<uint64_t>(b);
			};

			const auto& idx = inst.State.Indices;
			for (size_t t = 0; t + 2 < idx.size(); t += 3)
			{
				const uint32_t i0 = idx[t + 0];
				const uint32_t i1 = idx[t + 1];
				const uint32_t i2 = idx[t + 2];
				if (i0 >= vCount || i1 >= vCount || i2 >= vCount)
					continue;
				const uint32_t tri[3] = { i0, i1, i2 };
				for (int e = 0; e < 3; ++e)
				{
					const uint32_t u = tri[e];
					const uint32_t v = tri[(e + 1) % 3];
					const uint32_t opp = tri[(e + 2) % 3];
					auto& info = edgeMap[makeKey(u, v)];
					if (info.Opp0 == UINT32_MAX) info.Opp0 = opp;
					else if (info.Opp1 == UINT32_MAX && info.Opp0 != opp) info.Opp1 = opp;
				}
			}

			inst.Constraints.reserve(edgeMap.size() * 2u);
			for (const auto& [key, info] : edgeMap)
			{
				const uint32_t a = static_cast<uint32_t>(key >> 32u);
				const uint32_t b = static_cast<uint32_t>(key & 0xFFFFFFFFu);
				const glm::vec3 d = inst.RestModelPositions[b] - inst.RestModelPositions[a];
				const float restLen = glm::length(d);
				if (restLen <= 1e-6f)
					continue;
				const glm::vec3 dir = glm::abs(d / restLen);
				uint8_t kind = 2u; // diagonal shear
				if (dir.y > 0.78f) kind = 0u;      // vertical warp
				else if (dir.x > 0.78f || dir.z > 0.78f) kind = 1u; // horizontal weft
				inst.Constraints.push_back({ a, b, restLen, kind });

				if (info.Opp0 != UINT32_MAX && info.Opp1 != UINT32_MAX && info.Opp0 != info.Opp1)
				{
					const float bendLen = glm::distance(
						inst.RestModelPositions[info.Opp0],
						inst.RestModelPositions[info.Opp1]);
					if (bendLen > 1e-5f)
						inst.Constraints.push_back({ info.Opp0, info.Opp1, bendLen, 3u });
				}
			}
		}

		void BuildProceduralCape(const Asset::WModelData* modelPtr, ClothRuntimeInstance& inst)
		{
			constexpr uint32_t cols = 13;
			constexpr uint32_t rows = 17;
			const float width = 0.56f;
			const float length = 0.96f;

			glm::vec3 shoulderCenter(0.0f, 1.44f, -0.13f);
			inst.AnchorBoneNode = -1;
			inst.AnchorBindInverse = glm::mat4(1.0f);
			if (modelPtr && !modelPtr->Nodes.empty())
			{
				const int32_t chestIdx = FindClothNode(*modelPtr, { "Chest", "Spine2", "UpperChest", "Spine_Mid", "Spine1" });
				if (chestIdx >= 0)
				{
					inst.AnchorBoneNode = chestIdx;
					const glm::mat4 chestBind = ComputeBindNodeModelMatrix(*modelPtr, chestIdx);
					inst.AnchorBindInverse = glm::inverse(chestBind);
					const glm::vec3 chestPos = glm::vec3(chestBind[3]);
					shoulderCenter = glm::vec3(chestPos.x, chestPos.y + 0.16f, chestPos.z - 0.13f);
				}
			}

			const uint32_t vCount = cols * rows;
			inst.RestModelPositions.resize(vCount);
			inst.State.TexCoords.resize(vCount);
			for (uint32_t r = 0; r < rows; ++r)
			{
				const float v = static_cast<float>(r) / static_cast<float>(rows - 1u);
				const float flare = 1.0f + 0.32f * v;
				for (uint32_t c = 0; c < cols; ++c)
				{
					const float u = static_cast<float>(c) / static_cast<float>(cols - 1u);
					const float x = (u - 0.5f) * width * flare;
					const float y = shoulderCenter.y - v * length;
					const float z = shoulderCenter.z - 0.04f * std::sin(u * 3.14159265f) - 0.05f * v;
					const uint32_t idx = r * cols + c;
					inst.RestModelPositions[idx] = glm::vec3(x, y, z);
					inst.State.TexCoords[idx] = glm::vec2(u, v);
				}
			}

			inst.State.Indices.clear();
			inst.State.Indices.reserve((cols - 1u) * (rows - 1u) * 6u);
			for (uint32_t r = 0; r + 1u < rows; ++r)
			{
				for (uint32_t c = 0; c + 1u < cols; ++c)
				{
					const uint32_t i00 = r * cols + c;
					const uint32_t i10 = i00 + 1u;
					const uint32_t i01 = (r + 1u) * cols + c;
					const uint32_t i11 = i01 + 1u;
					inst.State.Indices.push_back(i00);
					inst.State.Indices.push_back(i01);
					inst.State.Indices.push_back(i10);
					inst.State.Indices.push_back(i10);
					inst.State.Indices.push_back(i01);
					inst.State.Indices.push_back(i11);
				}
			}
			inst.State.SimulatedSubmesh = -1;
		}

		void RecomputeNormalsAndTangents(CharacterClothMeshState& state)
		{
			const size_t vCount = state.Positions.size();
			state.Normals.assign(vCount, glm::vec3(0.0f));
			static thread_local std::vector<glm::vec3> tan1;
			static thread_local std::vector<glm::vec3> tan2;
			tan1.assign(vCount, glm::vec3(0.0f));
			tan2.assign(vCount, glm::vec3(0.0f));

			const auto& idx = state.Indices;
			for (size_t t = 0; t + 2 < idx.size(); t += 3)
			{
				const uint32_t i0 = idx[t + 0];
				const uint32_t i1 = idx[t + 1];
				const uint32_t i2 = idx[t + 2];
				if (i0 >= vCount || i1 >= vCount || i2 >= vCount)
					continue;
				const glm::vec3& p0 = state.Positions[i0];
				const glm::vec3& p1 = state.Positions[i1];
				const glm::vec3& p2 = state.Positions[i2];
				const glm::vec3 e1 = p1 - p0;
				const glm::vec3 e2 = p2 - p0;
				const glm::vec3 fn = glm::cross(e1, e2);
				state.Normals[i0] += fn;
				state.Normals[i1] += fn;
				state.Normals[i2] += fn;

				const glm::vec2 uv0 = (i0 < state.TexCoords.size()) ? state.TexCoords[i0] : glm::vec2(0.0f);
				const glm::vec2 uv1 = (i1 < state.TexCoords.size()) ? state.TexCoords[i1] : glm::vec2(1.0f, 0.0f);
				const glm::vec2 uv2 = (i2 < state.TexCoords.size()) ? state.TexCoords[i2] : glm::vec2(0.0f, 1.0f);
				const glm::vec2 duv1 = uv1 - uv0;
				const glm::vec2 duv2 = uv2 - uv0;
				const float det = duv1.x * duv2.y - duv2.x * duv1.y;
				if (std::abs(det) > 1e-8f)
				{
					const float invDet = 1.0f / det;
					const glm::vec3 sdir = (e1 * duv2.y - e2 * duv1.y) * invDet;
					const glm::vec3 tdir = (e2 * duv1.x - e1 * duv2.x) * invDet;
					tan1[i0] += sdir; tan1[i1] += sdir; tan1[i2] += sdir;
					tan2[i0] += tdir; tan2[i1] += tdir; tan2[i2] += tdir;
				}
			}

			state.Tangents.resize(vCount, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
			for (size_t i = 0; i < vCount; ++i)
			{
				const float nLen = glm::length(state.Normals[i]);
				const glm::vec3 n = (nLen > 1e-8f) ? (state.Normals[i] / nLen) : glm::vec3(0.0f, 0.0f, -1.0f);
				state.Normals[i] = n;
				const glm::vec3& t = tan1[i];
				glm::vec3 orthoT = t - n * glm::dot(n, t);
				const float tLen = glm::length(orthoT);
				if (tLen > 1e-6f)
				{
					orthoT /= tLen;
					const float w = (glm::dot(glm::cross(n, t), tan2[i]) < 0.0f) ? -1.0f : 1.0f;
					state.Tangents[i] = glm::vec4(orthoT, w);
				}
				else
				{
					const glm::vec3 ref = (std::abs(n.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
					const glm::vec3 rawTangent = glm::cross(ref, n);
					const float rawLenSq = glm::dot(rawTangent, rawTangent);
					const glm::vec3 safeTangent = (std::isfinite(rawLenSq) && rawLenSq > 1e-12f)
						? (rawTangent / std::sqrt(rawLenSq))
						: glm::vec3(1.0f, 0.0f, 0.0f);
					state.Tangents[i] = glm::vec4(safeTangent, 1.0f);
				}
			}
		}

		glm::vec3 EvaluateClothVertexModelPos(
			const ClothRuntimeInstance& inst,
			size_t vertIdx,
			const std::vector<glm::mat4>* palette,
			const glm::mat4& anchorDeltaModel)
		{
			const glm::vec3& restPos = inst.RestModelPositions[vertIdx];
			if (vertIdx < inst.VertexSkin.size() && inst.VertexSkin[vertIdx].HasSkin && palette && !palette->empty())
			{
				const ClothVertexSkin& sk = inst.VertexSkin[vertIdx];
				glm::vec3 accum(0.0f);
				float totalW = 0.0f;
				const glm::vec4 restHomo(restPos, 1.0f);
				for (int k = 0; k < 4; ++k)
				{
					const float w = sk.Weights0[k];
					const int j = sk.Joints0[k];
					if (w > 0.0f && j >= 0 && static_cast<size_t>(j) < palette->size())
					{
						accum += glm::vec3((*palette)[static_cast<size_t>(j)] * restHomo) * w;
						totalW += w;
					}
				}
				if (sk.HasSkin8)
				{
					for (int k = 0; k < 4; ++k)
					{
						const float w = sk.Weights1[k];
						const int j = sk.Joints1[k];
						if (w > 0.0f && j >= 0 && static_cast<size_t>(j) < palette->size())
						{
							accum += glm::vec3((*palette)[static_cast<size_t>(j)] * restHomo) * w;
							totalW += w;
						}
					}
				}
				if (totalW > 1e-5f)
					return accum / totalW;
			}
			return glm::vec3(anchorDeltaModel * glm::vec4(restPos, 1.0f));
		}

		void ProjectOutOfCapsule(glm::vec3& pos, const glm::vec3& prevPos, const ClothBodyCapsule& cap, float margin)
		{
			const float effR = cap.Radius + margin;
			const float effRSq = effR * effR;
			const glm::vec3 ab = cap.PointB - cap.PointA;
			const float abLenSq = glm::dot(ab, ab);
			const float invAbLenSq = (abLenSq > 1e-8f) ? (1.0f / abLenSq) : 0.0f;

			// Continuous midpoint check along swept trajectory [prevPos, pos] to prevent fast-motion tunneling
			const glm::vec3 mid = 0.5f * (prevPos + pos);
			const glm::vec3 axisMid = (invAbLenSq > 0.0f)
				? (cap.PointA + ab * std::clamp(glm::dot(mid - cap.PointA, ab) * invAbLenSq, 0.0f, 1.0f))
				: cap.PointA;
			const glm::vec3 midDiff = mid - axisMid;
			const float midDistSq = glm::dot(midDiff, midDiff);
			if (midDistSq < effRSq)
			{
				const float midDist = std::sqrt(midDistSq);
				const glm::vec3 pushDir = (midDist > 1e-6f) ? (midDiff / midDist) : glm::vec3(0.0f, 0.0f, -1.0f);
				pos += pushDir * (effR - midDist);
			}

			const glm::vec3 axisPt = (invAbLenSq > 0.0f)
				? (cap.PointA + ab * std::clamp(glm::dot(pos - cap.PointA, ab) * invAbLenSq, 0.0f, 1.0f))
				: cap.PointA;
			const glm::vec3 diff = pos - axisPt;
			const float distSq = glm::dot(diff, diff);
			if (distSq < effRSq)
			{
				const float dist = std::sqrt(distSq);
				const glm::vec3 n = (dist > 1e-6f) ? (diff / dist) : glm::vec3(0.0f, 0.0f, -1.0f);
				pos = axisPt + n * effR;
			}
		}
	}

	float CharacterClothSystem::SignedDistanceToCapsule(const glm::vec3& point, const ClothBodyCapsule& capsule)
	{
		const glm::vec3 ab = capsule.PointB - capsule.PointA;
		const float abLenSq = glm::dot(ab, ab);
		glm::vec3 closest = capsule.PointA;
		if (abLenSq > 1e-8f)
		{
			const float t = std::clamp(glm::dot(point - capsule.PointA, ab) / abLenSq, 0.0f, 1.0f);
			closest = capsule.PointA + ab * t;
		}
		return glm::distance(point, closest) - capsule.Radius;
	}

	void CharacterClothSystem::GatherCollisionCapsules(const Scene& scene, entt::entity entity, std::vector<ClothBodyCapsule>& outWorldCapsules)
	{
		outWorldCapsules.clear();
		const auto& reg = scene.GetRegistry();
		if (!reg.valid(entity))
			return;

		const auto* cloth = reg.try_get<CharacterClothComponent>(entity);
		const float baseRadius = cloth ? std::clamp(cloth->CapsuleRadius, 0.01f, 0.5f) : 0.09f;
		const glm::mat4 worldMat = ResolveEntityWorldMatrix(reg, entity);
		const float worldScale = ExtractMeanScale(worldMat);

		const Asset::WModelData* modelPtr = nullptr;
		if (const auto* sk = reg.try_get<SkinnedMeshRendererComponent>(entity); sk && sk->Mesh.HasPath())
		{
			std::string err;
			if (Ref<Mesh> mesh = Mesh::LoadWModel(sk->Mesh.Path, &err))
				modelPtr = mesh->GetSkinSourceData();
		}

		const std::vector<glm::mat4>* boneMats = AnimationSystem::GetBoneModelMatrices(entity);
		if (modelPtr && !modelPtr->Nodes.empty())
		{
			struct CachedCapsuleBones
			{
				size_t NodeCount = 0;
				int32_t Hips = -1, Spine = -1, Chest = -1, Head = -1;
				int32_t ThighL = -1, ShinL = -1, FootL = -1;
				int32_t ThighR = -1, ShinR = -1, FootR = -1;
				int32_t UArmL = -1, FArmL = -1, UArmR = -1, FArmR = -1;
			};
			static std::unordered_map<const Asset::WModelData*, CachedCapsuleBones> s_CapBonesCache;
			auto& cb = s_CapBonesCache[modelPtr];
			if (cb.NodeCount != modelPtr->Nodes.size())
			{
				cb.NodeCount = modelPtr->Nodes.size();
				cb.Hips = FindClothNode(*modelPtr, { "Hips", "Pelvis", "hips" });
				cb.Spine = FindClothNode(*modelPtr, { "Spine", "Spine1", "Spine_Mid", "spine" });
				cb.Chest = FindClothNode(*modelPtr, { "Chest", "Spine2", "UpperChest" });
				cb.Head = FindClothNode(*modelPtr, { "Head", "Neck", "head" });
				cb.ThighL = FindClothNode(*modelPtr, { "Thigh.L", "Thigh_L", "LeftUpLeg" });
				cb.ShinL = FindClothNode(*modelPtr, { "Shin.L", "Shin_L", "LeftLeg" });
				cb.FootL = FindClothNode(*modelPtr, { "Foot.L", "Foot_L", "LeftFoot" });
				cb.ThighR = FindClothNode(*modelPtr, { "Thigh.R", "Thigh_R", "RightUpLeg" });
				cb.ShinR = FindClothNode(*modelPtr, { "Shin.R", "Shin_R", "RightLeg" });
				cb.FootR = FindClothNode(*modelPtr, { "Foot.R", "Foot_R", "RightFoot" });
				cb.UArmL = FindClothNode(*modelPtr, { "UpperArm.L", "UpperArm_L", "LeftArm" });
				cb.FArmL = FindClothNode(*modelPtr, { "ForeArm.L", "LowerArm.L", "LeftForeArm" });
				cb.UArmR = FindClothNode(*modelPtr, { "UpperArm.R", "UpperArm_R", "RightArm" });
				cb.FArmR = FindClothNode(*modelPtr, { "ForeArm.R", "LowerArm.R", "RightForeArm" });
			}
			auto nodeModelPos = [&](int32_t idx) -> glm::vec3
			{
				if (idx < 0 || static_cast<size_t>(idx) >= modelPtr->Nodes.size())
					return glm::vec3(0.0f);
				if (boneMats && static_cast<size_t>(idx) < boneMats->size())
					return glm::vec3((*boneMats)[static_cast<size_t>(idx)][3]);
				return glm::vec3(ComputeBindNodeModelMatrix(*modelPtr, idx)[3]);
			};
			auto addBoneCapsule = [&](int32_t idxA, int32_t idxB, float radiusMul)
			{
				if (idxA < 0 || idxB < 0)
					return;
				const glm::vec3 wA = glm::vec3(worldMat * glm::vec4(nodeModelPos(idxA), 1.0f));
				const glm::vec3 wB = glm::vec3(worldMat * glm::vec4(nodeModelPos(idxB), 1.0f));
				outWorldCapsules.push_back({ wA, wB, baseRadius * radiusMul * worldScale });
			};

			addBoneCapsule(cb.Hips, cb.Spine >= 0 ? cb.Spine : cb.Chest, 1.45f);
			addBoneCapsule(cb.Spine >= 0 ? cb.Spine : cb.Hips, cb.Chest, 1.50f);
			addBoneCapsule(cb.Chest, cb.Head, 1.15f);
			addBoneCapsule(cb.ThighL, cb.ShinL, 1.15f);
			addBoneCapsule(cb.ShinL, cb.FootL, 0.90f);
			addBoneCapsule(cb.ThighR, cb.ShinR, 1.15f);
			addBoneCapsule(cb.ShinR, cb.FootR, 0.90f);
			addBoneCapsule(cb.UArmL, cb.FArmL, 0.85f);
			addBoneCapsule(cb.UArmR, cb.FArmR, 0.85f);
		}

		if (outWorldCapsules.empty())
		{
			// Proportional humanoid fallback capsules following TransformComponent.Scale
			const glm::vec3 torsoA = glm::vec3(worldMat * glm::vec4(0.0f, 0.90f, 0.0f, 1.0f));
			const glm::vec3 torsoB = glm::vec3(worldMat * glm::vec4(0.0f, 1.45f, 0.0f, 1.0f));
			const glm::vec3 legLA = glm::vec3(worldMat * glm::vec4(-0.11f, 0.88f, 0.0f, 1.0f));
			const glm::vec3 legLB = glm::vec3(worldMat * glm::vec4(-0.11f, 0.15f, 0.0f, 1.0f));
			const glm::vec3 legRA = glm::vec3(worldMat * glm::vec4(0.11f, 0.88f, 0.0f, 1.0f));
			const glm::vec3 legRB = glm::vec3(worldMat * glm::vec4(0.11f, 0.15f, 0.0f, 1.0f));
			outWorldCapsules.push_back({ torsoA, torsoB, baseRadius * 1.45f * worldScale });
			outWorldCapsules.push_back({ legLA, legLB, baseRadius * 1.10f * worldScale });
			outWorldCapsules.push_back({ legRA, legRB, baseRadius * 1.10f * worldScale });
		}
	}

	void CharacterClothSystem::Update(Scene& scene, float deltaSeconds)
	{
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		const float dt = std::clamp(deltaSeconds, 1.0f / 240.0f, 0.05f);

		for (const entt::entity entity : registry.view<TransformComponent, CharacterClothComponent>())
		{
			const uint32_t eid = static_cast<uint32_t>(entity);
			auto& cloth = const_cast<CharacterClothComponent&>(registry.get<CharacterClothComponent>(entity));
			if (cloth.Enabled == 0)
				continue;

			if (const auto* uro = registry.try_get<AnimOptimizationComponent>(entity))
			{
				if (uro->Enabled != 0 && uro->SecondaryActive == 0)
				{
					if (auto wakeIt = ClothInstances().find(eid); wakeIt != ClothInstances().end())
						wakeIt->second.WasUroSleeping = true;
					continue;
				}
			}

			PathId meshPath;
			const Asset::WModelData* modelPtr = nullptr;
			Asset::WModelData staticModelStorage;
			const SkinnedMeshRendererComponent* sk = registry.try_get<SkinnedMeshRendererComponent>(entity);
			if (sk && sk->Mesh.HasPath())
			{
				meshPath = sk->Mesh.Path;
				std::string err;
				if (Ref<Mesh> m = Mesh::LoadWModel(meshPath, &err))
					modelPtr = m->GetSkinSourceData();
			}
			else if (const auto* mr = registry.try_get<MeshRendererComponent>(entity); mr && mr->Mesh.HasPath())
			{
				meshPath = mr->Mesh.Path;
				std::string err;
				if (Asset::WModelIO::ReadFile(StringPool::Get().PathOf(meshPath), staticModelStorage, &err))
					modelPtr = &staticModelStorage;
			}

			const glm::mat4 worldMat = ResolveEntityWorldMatrix(registry, entity);
			const float worldDet = glm::determinant(worldMat);
			if (!std::isfinite(worldDet) || std::abs(worldDet) <= 1e-10f)
				continue;
			const glm::mat4 invWorldMat = glm::inverse(worldMat);
			const float worldScale = ExtractMeanScale(worldMat);

			auto& inst = ClothInstances()[eid];
			const float pinRatio = std::clamp(cloth.PinTopRatio, 0.02f, 0.90f);

			if (!inst.Initialized || inst.SourceMeshPath != meshPath
				|| inst.ConfigSubmesh != cloth.TargetSubmesh
				|| std::abs(inst.ConfigPinRatio - pinRatio) > 1e-4f)
			{
				inst = ClothRuntimeInstance{};
				inst.SourceMeshPath = meshPath;
				inst.ConfigSubmesh = cloth.TargetSubmesh;
				inst.ConfigPinRatio = pinRatio;

				bool extractedSubmesh = false;
				int32_t activeSkinIdx = -1;
				if (modelPtr && !modelPtr->Meshes.empty())
				{
					const uint32_t mIdx = (sk && sk->MeshIndex > 0 && static_cast<size_t>(sk->MeshIndex) < modelPtr->Meshes.size())
						? static_cast<uint32_t>(sk->MeshIndex) : 0u;
					const int32_t candidateSkin = modelPtr->Meshes[mIdx].SkinIndex;
					if (candidateSkin >= 0 && static_cast<size_t>(candidateSkin) < modelPtr->Skins.size())
						activeSkinIdx = candidateSkin;
				}
				if (modelPtr && !modelPtr->Vertices.empty() && !modelPtr->Indices.empty())
				{
					int32_t chosenSubmesh = cloth.TargetSubmesh;
					if (chosenSubmesh < 0)
					{
						for (size_t s = 0; s < modelPtr->MaterialSlots.size() && s < modelPtr->Submeshes.size(); ++s)
						{
							const std::string& slotName = modelPtr->MaterialSlots[s];
							if (slotName.find("cloth") != std::string::npos || slotName.find("Cloth") != std::string::npos
								|| slotName.find("cape") != std::string::npos || slotName.find("Cape") != std::string::npos)
							{
								chosenSubmesh = static_cast<int32_t>(s);
								break;
							}
						}
					}

					if (chosenSubmesh >= 0 && static_cast<size_t>(chosenSubmesh) < modelPtr->Submeshes.size())
					{
						const auto& sm = modelPtr->Submeshes[static_cast<size_t>(chosenSubmesh)];
						const bool hasSkin0 = (activeSkinIdx >= 0)
							&& (modelPtr->SkinVertices.size() == modelPtr->Vertices.size());
						const bool hasSkin8 = hasSkin0 && modelPtr->HasSkin8
							&& (modelPtr->SkinVertices1.size() == modelPtr->Vertices.size());
						std::unordered_map<uint32_t, uint32_t> remap;
						for (uint32_t k = 0; k < sm.IndexCount && (sm.IndexOffset + k) < modelPtr->Indices.size(); ++k)
						{
							const uint32_t srcIdx = modelPtr->Indices[sm.IndexOffset + k];
							if (srcIdx >= modelPtr->Vertices.size()) continue;
							auto [it, inserted] = remap.emplace(srcIdx, static_cast<uint32_t>(inst.RestModelPositions.size()));
							if (inserted)
							{
								inst.RestModelPositions.push_back(modelPtr->Vertices[srcIdx].Position);
								inst.State.TexCoords.push_back(modelPtr->Vertices[srcIdx].TexCoord);
								ClothVertexSkin vSkin;
								if (hasSkin0)
								{
									const Asset::WModelSkinVertex& s0 = modelPtr->SkinVertices[srcIdx];
									float wSum = 0.0f;
									for (int b = 0; b < 4; ++b)
									{
										vSkin.Joints0[b] = static_cast<int>(std::llround(s0.Joints[b]));
										const float w = (std::isfinite(s0.Weights[b]) && s0.Weights[b] > 0.0f) ? s0.Weights[b] : 0.0f;
										vSkin.Weights0[b] = w;
										wSum += w;
									}
									if (hasSkin8)
									{
										const Asset::WModelSkinVertex& s1 = modelPtr->SkinVertices1[srcIdx];
										vSkin.HasSkin8 = true;
										for (int b = 0; b < 4; ++b)
										{
											vSkin.Joints1[b] = static_cast<int>(std::llround(s1.Joints[b]));
											const float w = (std::isfinite(s1.Weights[b]) && s1.Weights[b] > 0.0f) ? s1.Weights[b] : 0.0f;
											vSkin.Weights1[b] = w;
											wSum += w;
										}
									}
									if (wSum > 1e-6f)
									{
										vSkin.Weights0 /= wSum;
										if (vSkin.HasSkin8)
											vSkin.Weights1 /= wSum;
										vSkin.HasSkin = true;
									}
								}
								inst.VertexSkin.push_back(vSkin);
							}
							inst.State.Indices.push_back(it->second);
						}
						inst.State.SimulatedSubmesh = chosenSubmesh;
						extractedSubmesh = (inst.RestModelPositions.size() >= 4u && inst.State.Indices.size() >= 6u);
					}
					else if (sk == nullptr && cloth.TargetSubmesh < 0)
					{
						// Static MeshRendererComponent without submesh filter: simulate the mesh directly
						inst.RestModelPositions.reserve(modelPtr->Vertices.size());
						inst.State.TexCoords.reserve(modelPtr->Vertices.size());
						for (const auto& v : modelPtr->Vertices)
						{
							inst.RestModelPositions.push_back(v.Position);
							inst.State.TexCoords.push_back(v.TexCoord);
						}
						inst.State.Indices = modelPtr->Indices;
						inst.State.SimulatedSubmesh = 0;
						extractedSubmesh = (inst.RestModelPositions.size() >= 4u && inst.State.Indices.size() >= 6u);
					}
				}

				if (!extractedSubmesh)
				{
					inst.VertexSkin.clear();
					BuildProceduralCape(modelPtr, inst);
				}

				BuildTopologyConstraints(inst, pinRatio);

				if (extractedSubmesh && modelPtr && !modelPtr->Nodes.empty())
				{
					int32_t anchorNode = -1;
					if (activeSkinIdx >= 0 && !inst.VertexSkin.empty())
					{
						const Asset::WModelSkin& skin = modelPtr->Skins[static_cast<size_t>(activeSkinIdx)];
						std::vector<float> jointWeights(skin.JointNodes.size(), 0.0f);
						auto accumulateJointWeights = [&](bool pinnedOnly)
						{
							for (size_t vi = 0; vi < inst.VertexSkin.size(); ++vi)
							{
								if (pinnedOnly && vi < inst.InvMass.size() && inst.InvMass[vi] > 0.0f)
									continue;
								const ClothVertexSkin& vs = inst.VertexSkin[vi];
								if (!vs.HasSkin)
									continue;
								for (int b = 0; b < 4; ++b)
								{
									const int j = vs.Joints0[b];
									if (j >= 0 && static_cast<size_t>(j) < jointWeights.size())
										jointWeights[static_cast<size_t>(j)] += vs.Weights0[b];
								}
								if (vs.HasSkin8)
								{
									for (int b = 0; b < 4; ++b)
									{
										const int j = vs.Joints1[b];
										if (j >= 0 && static_cast<size_t>(j) < jointWeights.size())
											jointWeights[static_cast<size_t>(j)] += vs.Weights1[b];
									}
								}
							}
						};
						accumulateJointWeights(true);
						float bestWeight = 0.0f;
						int32_t bestJoint = -1;
						for (size_t j = 0; j < jointWeights.size(); ++j)
						{
							if (jointWeights[j] > bestWeight)
							{
								bestWeight = jointWeights[j];
								bestJoint = static_cast<int32_t>(j);
							}
						}
						if (bestJoint < 0)
						{
							accumulateJointWeights(false);
							for (size_t j = 0; j < jointWeights.size(); ++j)
							{
								if (jointWeights[j] > bestWeight)
								{
									bestWeight = jointWeights[j];
									bestJoint = static_cast<int32_t>(j);
								}
							}
						}
						if (bestJoint >= 0 && static_cast<size_t>(bestJoint) < skin.JointNodes.size())
							anchorNode = static_cast<int32_t>(skin.JointNodes[static_cast<size_t>(bestJoint)]);
					}
					if (anchorNode < 0)
						anchorNode = FindClothNode(*modelPtr, { "Chest", "Spine2", "UpperChest", "Spine_Mid", "Spine1", "Hips" });
					if (anchorNode >= 0 && static_cast<size_t>(anchorNode) < modelPtr->Nodes.size())
					{
						inst.AnchorBoneNode = anchorNode;
						const glm::mat4 bindMat = ComputeBindNodeModelMatrix(*modelPtr, anchorNode);
						const float bindDet = glm::determinant(bindMat);
						inst.AnchorBindInverse = (std::isfinite(bindDet) && std::abs(bindDet) > 1e-10f)
							? glm::inverse(bindMat) : glm::mat4(1.0f);
					}
				}

				glm::mat4 initAnchorDelta(1.0f);
				if (inst.AnchorBoneNode >= 0)
				{
					if (const auto* boneMats = AnimationSystem::GetBoneModelMatrices(entity);
						boneMats && static_cast<size_t>(inst.AnchorBoneNode) < boneMats->size())
					{
						initAnchorDelta = (*boneMats)[static_cast<size_t>(inst.AnchorBoneNode)] * inst.AnchorBindInverse;
					}
				}
				const std::vector<glm::mat4>* initPalette = AnimationSystem::GetPalette(entity);

				const size_t vCount = inst.RestModelPositions.size();
				inst.State.Positions.resize(vCount);
				inst.State.PrevPositions.resize(vCount);
				inst.State.Velocities.assign(vCount, glm::vec3(0.0f));
				inst.WorldPositions.resize(vCount);
				inst.PrevWorldPositions.resize(vCount);
				inst.WorldVelocities.assign(vCount, glm::vec3(0.0f));
				for (size_t i = 0; i < vCount; ++i)
				{
					const glm::vec3 refModel = EvaluateClothVertexModelPos(inst, i, initPalette, initAnchorDelta);
					const glm::vec3 wp = glm::vec3(worldMat * glm::vec4(refModel, 1.0f));
					inst.State.Positions[i] = refModel;
					inst.State.PrevPositions[i] = refModel;
					inst.WorldPositions[i] = wp;
					inst.PrevWorldPositions[i] = wp;
				}
				RecomputeNormalsAndTangents(inst.State);
				++inst.State.Revision;
				inst.Initialized = true;
				inst.WasUroSleeping = false;
			}

			const size_t vCount = inst.RestModelPositions.size();
			if (vCount == 0)
				continue;

			// Compute animated anchor model transform (follows Chest/Spine2 when available)
			glm::mat4 anchorDeltaModel(1.0f);
			if (inst.AnchorBoneNode >= 0)
			{
				if (const auto* boneMats = AnimationSystem::GetBoneModelMatrices(entity);
					boneMats && static_cast<size_t>(inst.AnchorBoneNode) < boneMats->size())
				{
					anchorDeltaModel = (*boneMats)[static_cast<size_t>(inst.AnchorBoneNode)] * inst.AnchorBindInverse;
				}
			}
			const std::vector<glm::mat4>* palette = AnimationSystem::GetPalette(entity);

			GatherCollisionCapsules(scene, entity, inst.State.WorldCapsules);
			const bool doCollide = (cloth.CollideWithSkeleton != 0) && !inst.State.WorldCapsules.empty();
			const float safetyMargin = 0.0025f * worldScale;

			const uint32_t substeps = std::clamp<uint32_t>(cloth.Substeps, 1u, 12u);
			const float subDt = dt / static_cast<float>(substeps);
			const glm::vec3 gravityAccel(0.0f, -9.81f * std::clamp(cloth.GravityScale, 0.0f, 3.0f), 0.0f);
			const glm::vec3 entityWorldOrigin = glm::vec3(worldMat[3]);
			const glm::vec3 windVec = SampleWindAt(registry, entityWorldOrigin + glm::vec3(0.0f, 1.1f * worldScale, 0.0f))
				* std::clamp(cloth.WindInfluence, 0.0f, 5.0f);
			const float dampFactor = std::clamp(1.0f - std::clamp(cloth.Damping, 0.0f, 0.95f), 0.05f, 1.0f);
			const float stretchStiff = std::clamp(cloth.StretchStiffness, 0.05f, 1.0f);
			const float bendStiff = std::clamp(cloth.BendStiffness, 0.0f, 1.0f);
			const float maxExtraTether = std::max(0.01f, cloth.MaxTetherDist) * worldScale;

			inst.ScratchPinnedTargets.resize(vCount);
			inst.ScratchRefModelPositions.resize(vCount);
			auto& pinnedWorldTarget = inst.ScratchPinnedTargets;
			auto& refModelPositions = inst.ScratchRefModelPositions;
			for (size_t i = 0; i < vCount; ++i)
			{
				refModelPositions[i] = EvaluateClothVertexModelPos(inst, i, palette, anchorDeltaModel);
				pinnedWorldTarget[i] = glm::vec3(worldMat * glm::vec4(refModelPositions[i], 1.0f));
			}

			if (inst.WasUroSleeping)
			{
				for (size_t i = 0; i < vCount; ++i)
				{
					inst.WorldPositions[i] = pinnedWorldTarget[i];
					inst.PrevWorldPositions[i] = pinnedWorldTarget[i];
					inst.WorldVelocities[i] = glm::vec3(0.0f);
					inst.State.Positions[i] = refModelPositions[i];
					inst.State.PrevPositions[i] = refModelPositions[i];
					inst.State.Velocities[i] = glm::vec3(0.0f);
				}
				inst.WasUroSleeping = false;
			}

			for (uint32_t step = 0; step < substeps; ++step)
			{
				glm::vec3* pWorldPos = inst.WorldPositions.data();
				glm::vec3* pPrevPos = inst.PrevWorldPositions.data();
				glm::vec3* pWorldVel = inst.WorldVelocities.data();
				const float* pInvMass = inst.InvMass.data();
				const glm::vec3* pPinnedTarget = pinnedWorldTarget.data();
				const glm::vec3* pStateNormals = inst.State.Normals.data();
				const glm::mat3 worldRot3(worldMat);
				for (size_t i = 0; i < vCount; ++i)
				{
					pPrevPos[i] = pWorldPos[i];
					if (pInvMass[i] <= 0.0f)
					{
						pWorldPos[i] = pPinnedTarget[i];
						pWorldVel[i] = glm::vec3(0.0f);
						continue;
					}
					const glm::vec3 rawWorldNormal = worldRot3 * pStateNormals[i];
					const float rawLenSq = rawWorldNormal.x * rawWorldNormal.x + rawWorldNormal.y * rawWorldNormal.y + rawWorldNormal.z * rawWorldNormal.z;
					const glm::vec3 worldNormal = (std::isfinite(rawLenSq) && rawLenSq > 1e-12f)
						? (rawWorldNormal / std::sqrt(rawLenSq))
						: glm::vec3(0.0f, 1.0f, 0.0f);
					const float aeroLift = std::abs(glm::dot(worldNormal, windVec));
					const glm::vec3 windAccel = windVec * (0.45f + 0.55f * aeroLift);
					pWorldVel[i] = (pWorldVel[i] + (gravityAccel + windAccel) * subDt) * dampFactor;
					pWorldPos[i] += pWorldVel[i] * subDt;
				}

				// Anisotropic XPBD edge & bending constraints
				const ClothEdgeConstraint* pCons = inst.Constraints.data();
				const size_t conCount = inst.Constraints.size();
				const float kStiffLUT[4] = { stretchStiff, stretchStiff * 0.86f, stretchStiff * 0.58f, bendStiff };
				for (size_t ci = 0; ci < conCount; ++ci)
				{
					const ClothEdgeConstraint& c = pCons[ci];
					const float stiff = kStiffLUT[c.Kind & 3u];
					if (stiff <= 1e-5f)
						continue;
					const float wA = pInvMass[c.A];
					const float wB = pInvMass[c.B];
					const float wSum = wA + wB;
					if (wSum <= 0.0f)
						continue;

					const glm::vec3 delta = pWorldPos[c.B] - pWorldPos[c.A];
					const float curLenSq = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
					if (curLenSq <= 1e-14f)
						continue;
					const float curLen = std::sqrt(curLenSq);
					const float targetLen = c.RestLength * worldScale;
					const float err = curLen - targetLen;
					const glm::vec3 corr = delta * ((err * stiff) / (curLen * wSum));
					pWorldPos[c.A] += corr * wA;
					pWorldPos[c.B] -= corr * wB;
				}

				// Max-distance tether constraint from nearest pinned shoulder anchor
				const uint32_t* pNearest = inst.NearestPinIndex.data();
				const float* pPinDist = inst.PinRestDist.data();
				for (size_t i = 0; i < vCount; ++i)
				{
					if (pInvMass[i] <= 0.0f)
						continue;
					const glm::vec3 anchorPos = pWorldPos[pNearest[i]];
					const float maxAllowed = pPinDist[i] * worldScale + maxExtraTether;
					const glm::vec3 d = pWorldPos[i] - anchorPos;
					const float lenSq = d.x * d.x + d.y * d.y + d.z * d.z;
					if (lenSq > maxAllowed * maxAllowed && lenSq > 1e-12f)
						pWorldPos[i] = anchorPos + d * (maxAllowed / std::sqrt(lenSq));
				}

				// Continuous swept-capsule anti-penetration
				if (doCollide)
				{
					for (const ClothBodyCapsule& cap : inst.State.WorldCapsules)
					{
						const float effR = cap.Radius + safetyMargin;
						const float effRSq = effR * effR;
						const glm::vec3 ab = cap.PointB - cap.PointA;
						const float abLenSq = ab.x * ab.x + ab.y * ab.y + ab.z * ab.z;
						const float invAbLenSq = (abLenSq > 1e-8f) ? (1.0f / abLenSq) : 0.0f;
						for (size_t i = 0; i < vCount; ++i)
						{
							if (pInvMass[i] <= 0.0f)
								continue;
							glm::vec3 pos = pWorldPos[i];
							const glm::vec3 mid = 0.5f * (pPrevPos[i] + pos);
							const glm::vec3 axisMid = (invAbLenSq > 0.0f)
								? (cap.PointA + ab * std::clamp(glm::dot(mid - cap.PointA, ab) * invAbLenSq, 0.0f, 1.0f))
								: cap.PointA;
							const glm::vec3 midDiff = mid - axisMid;
							const float midDistSq = midDiff.x * midDiff.x + midDiff.y * midDiff.y + midDiff.z * midDiff.z;
							if (midDistSq < effRSq)
							{
								const float midDist = std::sqrt(midDistSq);
								const glm::vec3 pushDir = (midDist > 1e-6f) ? (midDiff / midDist) : glm::vec3(0.0f, 0.0f, -1.0f);
								pos += pushDir * (effR - midDist);
							}
							const glm::vec3 axisPt = (invAbLenSq > 0.0f)
								? (cap.PointA + ab * std::clamp(glm::dot(pos - cap.PointA, ab) * invAbLenSq, 0.0f, 1.0f))
								: cap.PointA;
							const glm::vec3 diff = pos - axisPt;
							const float distSq = diff.x * diff.x + diff.y * diff.y + diff.z * diff.z;
							if (distSq < effRSq)
							{
								const float dist = std::sqrt(distSq);
								const glm::vec3 n = (dist > 1e-6f) ? (diff / dist) : glm::vec3(0.0f, 0.0f, -1.0f);
								pos = axisPt + n * effR;
							}
							pWorldPos[i] = pos;
						}
					}
				}

				const float invSubDt = 1.0f / std::max(subDt, 1e-6f);
				for (size_t i = 0; i < vCount; ++i)
				{
					if (pInvMass[i] > 0.0f)
						pWorldVel[i] = (pWorldPos[i] - pPrevPos[i]) * invSubDt;
				}
			}

			// Final strict capsule projection pass + telemetry measurement
			float worstPenetration = 0.0f;
			float speedSum = 0.0f;
			uint32_t freeCount = 0;
			for (size_t i = 0; i < vCount; ++i)
			{
				if (doCollide && inst.InvMass[i] > 0.0f)
				{
					for (const ClothBodyCapsule& cap : inst.State.WorldCapsules)
						ProjectOutOfCapsule(inst.WorldPositions[i], inst.PrevWorldPositions[i], cap, safetyMargin);
					for (const ClothBodyCapsule& cap : inst.State.WorldCapsules)
					{
						const float sd = SignedDistanceToCapsule(inst.WorldPositions[i], cap);
						if (sd < 0.0f)
							worstPenetration = std::max(worstPenetration, -sd);
					}
				}
				if (inst.InvMass[i] > 0.0f)
				{
					speedSum += glm::length(inst.WorldVelocities[i]);
					++freeCount;
				}
				inst.State.PrevPositions[i] = inst.State.Positions[i];
				inst.State.Positions[i] = glm::vec3(invWorldMat * glm::vec4(inst.WorldPositions[i], 1.0f));
				inst.State.Velocities[i] = glm::mat3(invWorldMat) * inst.WorldVelocities[i];
			}

			RecomputeNormalsAndTangents(inst.State);
			++inst.State.Revision;
			inst.State.LastMaxPenetration = worstPenetration;
			inst.State.LastAvgSpeed = (freeCount > 0) ? (speedSum / static_cast<float>(freeCount)) : 0.0f;

			cloth.SimulatedVertexCount = static_cast<uint32_t>(vCount);
			cloth.LastMaxPenetration = worstPenetration;
			cloth.LastAvgSpeed = inst.State.LastAvgSpeed;
		}
	}

	const CharacterClothMeshState* CharacterClothSystem::GetClothState(entt::entity entity)
	{
		const auto& map = ClothInstances();
		const auto it = map.find(static_cast<uint32_t>(entity));
		if (it == map.end() || !it->second.Initialized || it->second.State.Positions.empty())
			return nullptr;
		return &it->second.State;
	}

	void CharacterClothSystem::ClearCache()
	{
		ClothInstances().clear();
	}
}
