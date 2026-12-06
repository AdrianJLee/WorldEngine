#include "wldpch.h"

#include "World/Animation/IkSystem.h"
#include "World/Animation/SkeletonRetargeter.h"
#include "World/Physics/Physics3D.h"
#include "World/Physics/PhysicsQuery.h" 

#include "World/Core/StringPool.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Terrain/Terrain.h"
#include "World/Terrain/TerrainRenderer.h"
#include "World/Utils/Paths.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool IsFinite(const glm::quat& value)
		{
			return std::isfinite(value.w) && std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool IsFinite(const glm::mat4& value)
		{
			for (int column = 0; column < 4; ++column)
				for (int row = 0; row < 4; ++row)
					if (!std::isfinite(value[column][row]))
						return false;
			return true;
		}

		glm::quat SafeNormalize(const glm::quat& value)
		{
			const float length = glm::length(value);
			if (!std::isfinite(length) || length <= 1e-8f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return value / length;
		}

		glm::quat RotationBetween(const glm::vec3& from, const glm::vec3& to)
		{
			const float fromLength = glm::length(from);
			const float toLength = glm::length(to);
			if (fromLength <= 1e-8f || toLength <= 1e-8f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			const glm::vec3 a = from / fromLength;
			const glm::vec3 b = to / toLength;
			const float dot = glm::clamp(glm::dot(a, b), -1.0f, 1.0f);
			if (dot >= 1.0f - 1e-6f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			if (dot <= -1.0f + 1e-6f)
			{
				glm::vec3 axis = glm::cross(a, glm::vec3(1.0f, 0.0f, 0.0f));
				if (glm::length(axis) < 1e-4f)
					axis = glm::cross(a, glm::vec3(0.0f, 0.0f, 1.0f));
				return glm::angleAxis(glm::pi<float>(), glm::normalize(axis));
			}
			const glm::vec3 axis = glm::cross(a, b);
			return glm::normalize(glm::quat(1.0f + dot, axis.x, axis.y, axis.z));
		}

		glm::quat MatrixRotation(const glm::mat4& matrix)
		{
			glm::mat3 rotation(matrix);
			for (int column = 0; column < 3; ++column)
			{
				const float length = glm::length(rotation[column]);
				if (length > 1e-8f)
					rotation[column] /= length;
			}
			return SafeNormalize(glm::quat_cast(rotation));
		}

		std::vector<glm::mat4> ComputeNodeWorld(const Asset::WModelData& model, const AnimPose& pose)
		{
			const size_t nodeCount = model.Nodes.size();
			std::vector<glm::mat4> world(nodeCount, glm::mat4(1.0f));
			if (nodeCount == 0)
				return world;
			const auto* pNodes = model.Nodes.data();
			const JointTransform* pJoints = pose.Joints.data();
			const size_t jointCount = pose.Joints.size();
			glm::mat4* pWorld = world.data();
			bool topoSorted = true;
			for (size_t i = 0; i < nodeCount; ++i)
			{
				const int32_t parent = pNodes[i].Parent;
				if (parent >= static_cast<int32_t>(i))
				{
					topoSorted = false;
					break;
				}
				const JointTransform& jt = (i < jointCount) ? pJoints[i] : JointTransform{};
				const glm::mat4 local = glm::translate(glm::mat4(1.0f), jt.Translation)
					* glm::mat4_cast(jt.Rotation)
					* glm::scale(glm::mat4(1.0f), jt.Scale);
				pWorld[i] = (parent >= 0) ? (pWorld[static_cast<size_t>(parent)] * local) : local;
			}
			if (!topoSorted)
			{
				static thread_local std::vector<uint8_t> state;
				static thread_local std::vector<size_t> stack;
				state.assign(nodeCount, 0u);
				for (size_t i = 0; i < nodeCount; ++i)
				{
					if (state[i] == 2u)
						continue;
					stack.clear();
					size_t cur = i;
					while (cur < nodeCount && state[cur] == 0u)
					{
						state[cur] = 1u;
						stack.push_back(cur);
						const int32_t parent = pNodes[cur].Parent;
						if (parent >= 0 && static_cast<size_t>(parent) < nodeCount && static_cast<size_t>(parent) != cur)
							cur = static_cast<size_t>(parent);
						else
							break;
					}
					for (size_t k = stack.size(); k > 0; --k)
					{
						const size_t idx = stack[k - 1];
						const int32_t parent = pNodes[idx].Parent;
						const JointTransform& jt = (idx < jointCount) ? pJoints[idx] : JointTransform{};
						const glm::mat4 local = glm::translate(glm::mat4(1.0f), jt.Translation)
							* glm::mat4_cast(jt.Rotation)
							* glm::scale(glm::mat4(1.0f), jt.Scale);
						const bool validParent = (parent >= 0 && static_cast<size_t>(parent) < nodeCount
							&& static_cast<size_t>(parent) != idx && state[static_cast<size_t>(parent)] == 2u);
						pWorld[idx] = validParent ? (pWorld[static_cast<size_t>(parent)] * local) : local;
						state[idx] = 2u;
					}
				}
			}
			return world;
		}

		int32_t FindNode(const Asset::WModelData& model, std::initializer_list<const char*> names)
		{
			for (const char* name : names)
			{
				for (size_t i = 0; i < model.Nodes.size(); ++i)
					if (model.Nodes[i].Name == name)
						return static_cast<int32_t>(i);
			}
			return -1;
		}

		int32_t FindBoneNode(const Asset::WModelData& model, NameId id)
		{
			if (!id.IsValid())
				return -1;
			const std::string& name = StringPool::Get().NameOf(id);
			if (name.empty())
				return -1;
			for (size_t i = 0; i < model.Nodes.size(); ++i)
				if (model.Nodes[i].Name == name)
					return static_cast<int32_t>(i);
			return -1;
		}

		void WarnOnce(const std::string& key, const std::string& message)
		{
			static std::unordered_set<std::string> warned;
			if (warned.insert(key).second)
				WLD_CORE_WARN("{0}", message);
		}

		bool SolveTwoBoneImpl(const Asset::WModelData& model, AnimPose& pose,
			const IkChainRequest& request, const glm::vec3* endNormalModel)
		{
			const int32_t root = request.Root;
			const int32_t mid = request.Mid;
			const int32_t end = request.End;
			if (root < 0 || mid < 0 || end < 0)
				return false;
			if (static_cast<size_t>(root) >= pose.Joints.size()
				|| static_cast<size_t>(mid) >= pose.Joints.size()
				|| static_cast<size_t>(end) >= pose.Joints.size()
				|| static_cast<size_t>(root) >= model.Nodes.size()
				|| static_cast<size_t>(mid) >= model.Nodes.size()
				|| static_cast<size_t>(end) >= model.Nodes.size())
				return false;

			if (model.Nodes[static_cast<size_t>(mid)].Parent != root
				|| model.Nodes[static_cast<size_t>(end)].Parent != mid)
			{
				WarnOnce("ik-chain:" + model.Nodes[static_cast<size_t>(root)].Name
						+ "/" + model.Nodes[static_cast<size_t>(mid)].Name
						+ "/" + model.Nodes[static_cast<size_t>(end)].Name,
					"IK Root->Mid->End parent hierarchy invalid");
				return false;
			}

			const float weight = std::isfinite(request.Weight) ? std::clamp(request.Weight, 0.0f, 1.0f) : 0.0f;
			if (weight <= 0.0f)
				return false;

			const std::vector<glm::mat4> world = ComputeNodeWorld(model, pose);
			const glm::vec3 rootPos = glm::vec3(world[static_cast<size_t>(root)][3]);
			const glm::vec3 midPos = glm::vec3(world[static_cast<size_t>(mid)][3]);
			const glm::vec3 endPos = glm::vec3(world[static_cast<size_t>(end)][3]);

			const float length1 = glm::distance(rootPos, midPos);
			const float length2 = glm::distance(midPos, endPos);
			if (!std::isfinite(length1) || !std::isfinite(length2) || length1 <= 1e-4f || length2 <= 1e-4f)
				return false;

			const glm::vec3 toTarget = request.TargetModel - rootPos;
			const float targetDistance = glm::length(toTarget);
			if (!std::isfinite(targetDistance) || targetDistance <= 1e-5f)
				return false;

			const float maxReach = length1 + length2 - 1e-4f;
			const float reach = std::clamp(targetDistance, 1e-3f, std::max(1e-3f, maxReach));
			const glm::vec3 direction = toTarget / targetDistance;

			glm::vec3 pole = IsFinite(request.PoleDirectionModel) ? request.PoleDirectionModel : glm::vec3(0.0f);
			pole -= direction * glm::dot(pole, direction);
			if (glm::length(pole) < 1e-4f)
			{
				pole = glm::vec3(0.0f, 0.0f, 1.0f) - direction * direction.z;
				if (glm::length(pole) < 1e-4f)
					pole = glm::vec3(1.0f, 0.0f, 0.0f);
			}
			if (glm::length(pole) < 1e-6f)
				return false;
			const glm::vec3 kneeDir = glm::normalize(pole);

			const float cosAlpha = std::clamp(
				(length1 * length1 + reach * reach - length2 * length2) / (2.0f * length1 * reach), -1.0f, 1.0f);
			const float sinAlpha = std::sqrt(std::max(0.0f, 1.0f - cosAlpha * cosAlpha));
			const glm::vec3 kneePos = rootPos + direction * (length1 * cosAlpha) + kneeDir * (length1 * sinAlpha);

			const glm::quat parentFix = RotationBetween(midPos - rootPos, kneePos - rootPos);
			const glm::quat rootWorldOld = MatrixRotation(world[static_cast<size_t>(root)]);
			const glm::quat midWorldOld = MatrixRotation(world[static_cast<size_t>(mid)]);
			const glm::quat endWorldOld = MatrixRotation(world[static_cast<size_t>(end)]);

			const glm::quat rootWorldNew = SafeNormalize(parentFix * rootWorldOld);
			const glm::vec3 endAfterParent = kneePos + parentFix * (endPos - midPos);
			glm::quat midWorldFixed = SafeNormalize(parentFix * midWorldOld);
			const glm::vec3 toTargetFromMid = request.TargetModel - kneePos;
			glm::quat midWorldNew = midWorldFixed;
			if (glm::length(toTargetFromMid) > 1e-5f && glm::length(endAfterParent - kneePos) > 1e-5f)
			{
				const glm::quat midFix = RotationBetween(endAfterParent - kneePos, toTargetFromMid);
				midWorldNew = SafeNormalize(midFix * midWorldFixed);
			}

			glm::quat endAlign(1.0f, 0.0f, 0.0f, 0.0f);
			if (endNormalModel && IsFinite(*endNormalModel) && glm::length(*endNormalModel) > 1e-5f)
				endAlign = RotationBetween(glm::vec3(0.0f, 1.0f, 0.0f), glm::normalize(*endNormalModel));
			const glm::quat endWorldNew = SafeNormalize(endAlign * midWorldNew * glm::inverse(midWorldFixed) * endWorldOld);

			const int32_t rootParent = model.Nodes[static_cast<size_t>(root)].Parent;
			const glm::quat rootParentWorld = (rootParent >= 0 && static_cast<size_t>(rootParent) < world.size())
				? MatrixRotation(world[static_cast<size_t>(rootParent)])
				: glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

			const glm::quat rootLocalNew = SafeNormalize(glm::inverse(rootParentWorld) * rootWorldNew);
			const glm::quat midLocalNew = SafeNormalize(glm::inverse(rootWorldNew) * midWorldNew);
			const glm::quat endLocalNew = SafeNormalize(glm::inverse(midWorldNew) * endWorldNew);

			if (!IsFinite(rootLocalNew) || !IsFinite(midLocalNew) || !IsFinite(endLocalNew))
				return false;

			pose.Joints[static_cast<size_t>(root)].Rotation =
				SafeNormalize(glm::slerp(pose.Joints[static_cast<size_t>(root)].Rotation, rootLocalNew, weight));
			pose.Joints[static_cast<size_t>(mid)].Rotation =
				SafeNormalize(glm::slerp(pose.Joints[static_cast<size_t>(mid)].Rotation, midLocalNew, weight));
			pose.Joints[static_cast<size_t>(end)].Rotation =
				SafeNormalize(glm::slerp(pose.Joints[static_cast<size_t>(end)].Rotation, endLocalNew, weight));
			return true;
		}

		bool TryStripEnginePrefix(const std::string& path, std::string& outSubpath)
		{
			const std::string normalized = StringPool::NormalizePath(path);
			if (normalized.rfind("engine/content/", 0) == 0)
			{
				outSubpath = normalized.substr(15);
				return !outSubpath.empty();
			}
			if (normalized.rfind("engine/", 0) == 0)
			{
				outSubpath = normalized.substr(7);
				return !outSubpath.empty();
			}
			return false;
		}

		bool ResolveTerrainFile(const AssetRef& asset, fs::path& outPath)
		{
			if (!asset.HasPath())
				return false;
			const std::string& logical = StringPool::Get().PathOf(asset.Path);
			if (logical.empty())
				return false;

			std::error_code error;
			if (fs::is_regular_file(logical, error))
			{
				outPath = logical;
				return true;
			}
			std::string engineSubpath;
			const fs::path candidates[] = {
				TryStripEnginePrefix(logical, engineSubpath)
					? (Paths::EngineContentRoot() / engineSubpath)
					: (Paths::AssetRoot() / logical),
			};
			for (const fs::path& candidate : candidates)
			{
				if (candidate.empty())
					continue;
				if (fs::is_regular_file(candidate, error))
				{
					outPath = candidate;
					return true;
				}
			}
			return false;
		}

		glm::mat4 EntityWorldMatrix(const entt::registry& registry, entt::entity entity)
		{
			if (const WorldTransformComponent* world = registry.try_get<WorldTransformComponent>(entity))
				return world->Matrix;
			if (const TransformComponent* transform = registry.try_get<TransformComponent>(entity))
				return transform->GetLocalMatrix();
			return glm::mat4(1.0f);
		}

		uint64_t EntityUuid(const entt::registry& registry, entt::entity entity)
		{
			if (const UUIDComponent* identity = registry.try_get<UUIDComponent>(entity))
				return static_cast<uint64_t>(identity->ID);
			return 0;
		}

		entt::entity FindEntityByUuid(const entt::registry& registry, uint64_t uuid)
		{
			if (uuid == 0)
				return entt::null;
			for (const entt::entity entity : registry.view<UUIDComponent>())
			{
				const UUIDComponent* identity = registry.try_get<UUIDComponent>(entity);
				if (identity && static_cast<uint64_t>(identity->ID) == uuid)
					return entity;
			}
			return entt::null;
		}

		struct TerrainBinding
		{
			const TerrainData* Data = nullptr;
			entt::entity Entity = entt::null;
			glm::mat4 WorldMatrix { 1.0f };
		};

		TerrainBinding FindSceneTerrain(const entt::registry& registry)
		{
			TerrainBinding binding;
			for (const entt::entity entity : registry.view<TerrainComponent>())
			{
				const TerrainComponent* component = registry.try_get<TerrainComponent>(entity);
				if (!component)
					continue;
				fs::path resolved;
				if (!ResolveTerrainFile(component->TerrainAsset, resolved))
					continue;
				const std::shared_ptr<TerrainData> data =
					TerrainRenderer::GetOrCreateTerrainData(component->TerrainAsset,
						component->CellSize, component->HeightScale);
				if (!data || data->GetWidth() <= 1 || data->GetHeight() <= 1)
					continue;
				binding.Data = data.get();
				binding.Entity = entity;
				binding.WorldMatrix = EntityWorldMatrix(registry, entity);
				return binding;
			}
			return binding;
		}

		struct CachedChain
		{
			entt::entity Self = entt::null;
			uint64_t OwnerUuid = 0;
			TwoBoneIkComponent Component;
		};

		struct FrameState
		{
			const Scene* Owner = nullptr;
			std::vector<CachedChain> Chains;
			TerrainBinding Terrain;
		};

		FrameState& State()
		{
			static FrameState state;
			return state;
		}

		void ApplyGenericChains(const entt::registry& registry, entt::entity owner, uint64_t ownerUuid,
			const Asset::WModelData& model, const glm::mat4& inverseCharacter, AnimPose& pose)
		{
			for (const CachedChain& cached : State().Chains)
			{
				const TwoBoneIkComponent& component = cached.Component;
				const bool matchesOwner = component.OwnerUuid != 0
					? (ownerUuid != 0 && component.OwnerUuid == ownerUuid)
					: cached.Self == owner;
				if (!matchesOwner)
					continue;
				if (component.Enabled == 0 || !(component.Weight > 0.0f))
					continue;

				const int32_t root = FindBoneNode(model, component.RootBone);
				const int32_t mid = FindBoneNode(model, component.MidBone);
				const int32_t end = FindBoneNode(model, component.EndBone);
				if (root < 0 || mid < 0 || end < 0)
				{
					WarnOnce("ik-bones:" + std::to_string(component.OwnerUuid),
						"TwoBoneIkComponent Root/Mid/End bone node not found");
					continue;
				}

				glm::vec3 worldTarget = component.TargetPosition;
				if (component.TargetUuid != 0)
				{
					const entt::entity target = FindEntityByUuid(registry, component.TargetUuid);
					if (target != entt::null)
						worldTarget = glm::vec3(EntityWorldMatrix(registry, target)[3]);
					else
						WarnOnce("ik-target:" + std::to_string(component.TargetUuid),
							"TwoBoneIkComponent TargetUuid not found, falling back to TargetPosition");
				}
				if (!IsFinite(worldTarget))
					continue;

				const glm::vec3 targetModel = glm::vec3(inverseCharacter * glm::vec4(worldTarget, 1.0f));
				const std::vector<glm::mat4> world = ComputeNodeWorld(model, pose);
				const glm::vec3 rootPos = glm::vec3(world[static_cast<size_t>(root)][3]);
				const glm::vec3 midPos = glm::vec3(world[static_cast<size_t>(mid)][3]);
				const glm::vec3 chainAxis = targetModel - rootPos;
				glm::vec3 pole = midPos - rootPos;
				if (std::isfinite(component.PoleAngleDeg) && std::fabs(component.PoleAngleDeg) > 1e-6f
					&& glm::length(chainAxis) > 1e-5f)
				{
					pole = glm::angleAxis(glm::radians(component.PoleAngleDeg), glm::normalize(chainAxis)) * pole;
				}

				IkChainRequest request;
				request.Root = root;
				request.Mid = mid;
				request.End = end;
				request.TargetModel = targetModel;
				request.PoleDirectionModel = pole;
				request.Weight = std::clamp(component.Weight, 0.0f, 1.0f);
				SolveTwoBoneImpl(model, pose, request, nullptr);
			}
		}

		void ApplyFootExample(Scene& scene, const entt::registry& registry, entt::entity owner,
			const Asset::WModelData& model, const glm::mat4& characterWorld, AnimPose& pose, bool grounded)
		{
			const TerrainBinding& terrainBinding = State().Terrain;
			const bool hasPhysics = scene.IsPhysics3DRunning() && scene.GetPhysics3DWorld() != nullptr;
			if ((!terrainBinding.Data && !hasPhysics) || !grounded)
				return;

			const FootIkComponent* footComponent = registry.try_get<FootIkComponent>(owner);
			if (!footComponent)
				return;
			if (footComponent->Enabled == 0 || !(footComponent->Weight > 0.0f))
				return;
			const float weight = std::clamp(footComponent->Weight, 0.0f, 1.0f);
			const float footOffset = std::isfinite(footComponent->FootOffset) ? footComponent->FootOffset : 0.0f;
			const float maxPelvisDrop = (std::isfinite(footComponent->MaxPelvisDrop) && footComponent->MaxPelvisDrop >= 0.0f)
				? footComponent->MaxPelvisDrop
				: std::numeric_limits<float>::max();
			if (weight <= 0.0f)
				return;

			struct CachedFootBones
			{
				size_t NodeCount = 0;
				int32_t Hips = -1;
				int32_t ThighLeft = -1, ThighRight = -1;
				int32_t ShinLeft = -1, ShinRight = -1;
				int32_t FootLeft = -1, FootRight = -1;
				float LeftRestHeight = 0.0f;
				float RightRestHeight = 0.0f;
				bool Valid = false;
			};
			static std::unordered_map<const Asset::WModelData*, CachedFootBones> s_FootCache;
			CachedFootBones& fc = s_FootCache[&model];
			if (fc.NodeCount != model.Nodes.size())
			{
				fc.NodeCount = model.Nodes.size();
				fc.Hips = FindNode(model, { "Hips", "Root" });
				fc.ThighLeft = FindNode(model, { "Thigh.L", "Thigh_L", "LeftUpLeg" });
				fc.ThighRight = FindNode(model, { "Thigh.R", "Thigh_R", "RightUpLeg" });
				fc.ShinLeft = FindNode(model, { "Shin.L", "Shin_L", "LeftLeg" });
				fc.ShinRight = FindNode(model, { "Shin.R", "Shin_R", "RightLeg" });
				fc.FootLeft = FindNode(model, { "Foot.L", "Foot_L", "LeftFoot" });
				fc.FootRight = FindNode(model, { "Foot.R", "Foot_R", "RightFoot" });
				fc.Valid = !(fc.ThighLeft < 0 || fc.ThighRight < 0 || fc.ShinLeft < 0
					|| fc.ShinRight < 0 || fc.FootLeft < 0 || fc.FootRight < 0);
				if (fc.Valid)
				{
					AnimPose bindPose;
					bindPose.Joints.resize(model.Nodes.size());
					for (size_t i = 0; i < model.Nodes.size(); ++i)
					{
						bindPose.Joints[i].Translation = model.Nodes[i].Translation;
						bindPose.Joints[i].Rotation = SafeNormalize(model.Nodes[i].Rotation);
						bindPose.Joints[i].Scale = model.Nodes[i].Scale;
					}
					const std::vector<glm::mat4> bindWorld = ComputeNodeWorld(model, bindPose);
					fc.LeftRestHeight = glm::vec3(bindWorld[static_cast<size_t>(fc.FootLeft)][3]).y;
					fc.RightRestHeight = glm::vec3(bindWorld[static_cast<size_t>(fc.FootRight)][3]).y;
				}
			}
			if (!fc.Valid)
				return;
			const int32_t hipsIndex = fc.Hips;
			const int32_t thighLeft = fc.ThighLeft;
			const int32_t thighRight = fc.ThighRight;
			const int32_t shinLeft = fc.ShinLeft;
			const int32_t shinRight = fc.ShinRight;
			const int32_t footLeft = fc.FootLeft;
			const int32_t footRight = fc.FootRight;
			const float leftRestHeight = fc.LeftRestHeight;
			const float rightRestHeight = fc.RightRestHeight;
			if (thighLeft < 0 || thighRight < 0 || shinLeft < 0 || shinRight < 0 || footLeft < 0 || footRight < 0)
				return;

			const glm::mat4 inverseCharacter = glm::inverse(characterWorld);
			const glm::mat4 inverseTerrain = terrainBinding.Data ? glm::inverse(terrainBinding.WorldMatrix) : glm::mat4(1.0f);
			if (!IsFinite(inverseCharacter) || (terrainBinding.Data && !IsFinite(inverseTerrain)))
				return;

			std::vector<glm::mat4> world = ComputeNodeWorld(model, pose);
			struct FootTarget
			{
				glm::vec3 ModelTarget { 0.0f };
				glm::vec3 ModelNormal { 0.0f, 1.0f, 0.0f };
				float CurrentY = 0.0f;
			};
			const glm::mat3 terrainNormalMatrix = glm::mat3(glm::transpose(inverseTerrain));
			const glm::mat3 characterNormalMatrix = glm::mat3(glm::transpose(inverseCharacter));
			const float characterScaleY = glm::length(glm::vec3(characterWorld[1]));

			const auto makeTarget = [&](int32_t footIndex, float restHeight) -> FootTarget
			{
				FootTarget target;
				const glm::vec3 footModel = glm::vec3(world[static_cast<size_t>(footIndex)][3]);
				const glm::vec3 footWorld = glm::vec3(characterWorld * glm::vec4(footModel, 1.0f));
				target.ModelTarget = footModel;
				target.CurrentY = footModel.y;

				bool sampledGround = false;
				glm::vec3 groundWorld = footWorld;
				glm::vec3 normalWorld(0.0f, 1.0f, 0.0f);

				// 1. Prefer Jolt 3D BVH raycast so feet plant accurately on stairs, crates, rocks, slopes, and terrain
				if (hasPhysics)
				{
					const glm::vec3 rayOrigin(footWorld.x, footWorld.y + 0.75f, footWorld.z);
					const Physics::RaycastHit hit = Physics::PhysicsQuerySystem::Raycast(
						scene, rayOrigin, glm::vec3(0.0f, -1.0f, 0.0f), 1.65f);
					if (hit.Hit && hit.Entity != owner && hit.Normal.y > 0.35f)
					{
						groundWorld = hit.Point;
						normalWorld = glm::normalize(hit.Normal);
						sampledGround = true;
					}
				}
				// 2. Fallback to TerrainData heightfield when outside physics or in edit preview
				if (!sampledGround && terrainBinding.Data)
				{
					const glm::vec3 footTerrainLocal = glm::vec3(inverseTerrain * glm::vec4(footWorld, 1.0f));
					const float groundLocalY = terrainBinding.Data->SampleHeight(footTerrainLocal.x, footTerrainLocal.z);
					groundWorld = glm::vec3(terrainBinding.WorldMatrix
						* glm::vec4(footTerrainLocal.x, groundLocalY, footTerrainLocal.z, 1.0f));
					const glm::vec3 normalTerrainLocal = terrainBinding.Data->SampleNormal(footTerrainLocal.x, footTerrainLocal.z);
					normalWorld = terrainNormalMatrix * normalTerrainLocal;
					normalWorld = (glm::length(normalWorld) > 1e-5f)
						? glm::normalize(normalWorld) : glm::vec3(0.0f, 1.0f, 0.0f);
					sampledGround = true;
				}
				if (!sampledGround)
					return target;

				const glm::vec3 targetWorld(groundWorld.x,
					groundWorld.y + restHeight * characterScaleY + footOffset, groundWorld.z);
				target.ModelTarget = glm::vec3(inverseCharacter * glm::vec4(targetWorld, 1.0f));
				const glm::vec3 normalModel = characterNormalMatrix * normalWorld;
				target.ModelNormal = (glm::length(normalModel) > 1e-5f)
					? glm::normalize(normalModel) : glm::vec3(0.0f, 1.0f, 0.0f);
				return target;
			};

			FootTarget leftTarget = makeTarget(footLeft, leftRestHeight);
			FootTarget rightTarget = makeTarget(footRight, rightRestHeight);

			float pelvisDrop = std::min(0.0f, std::min(leftTarget.ModelTarget.y - leftTarget.CurrentY,
				rightTarget.ModelTarget.y - rightTarget.CurrentY) * weight);
			if (std::isfinite(maxPelvisDrop) && pelvisDrop < -maxPelvisDrop)
				pelvisDrop = -maxPelvisDrop;
			if (hipsIndex >= 0 && static_cast<size_t>(hipsIndex) < pose.Joints.size()
				&& std::isfinite(pelvisDrop) && std::fabs(pelvisDrop) > 1e-8f)
			{
				pose.Joints[static_cast<size_t>(hipsIndex)].Translation.y += pelvisDrop;
				world = ComputeNodeWorld(model, pose);
				leftTarget = makeTarget(footLeft, leftRestHeight);
				rightTarget = makeTarget(footRight, rightRestHeight);
			}

			const auto solveLeg = [&](int32_t thigh, int32_t shin, int32_t foot, const FootTarget& target)
			{
				const glm::vec3 rootPos = glm::vec3(world[static_cast<size_t>(thigh)][3]);
				const glm::vec3 midPos = glm::vec3(world[static_cast<size_t>(shin)][3]);
				IkChainRequest request;
				request.Root = thigh;
				request.Mid = shin;
				request.End = foot;
				request.TargetModel = target.ModelTarget;
				request.PoleDirectionModel = midPos - rootPos;
				request.Weight = weight;
				SolveTwoBoneImpl(model, pose, request, &target.ModelNormal);
			};
			solveLeg(thighLeft, shinLeft, footLeft, leftTarget);
			solveLeg(thighRight, shinRight, footRight, rightTarget);
		}
		struct SpringBoneVerletState
		{
			glm::vec3 CurrTipWorld { 0.0f };
			glm::vec3 PrevTipWorld { 0.0f };
			const Scene* OwnerScene = nullptr;
			bool Initialized = false;
			bool WasUroSleeping = false;
		};

		std::unordered_map<uint64_t, SpringBoneVerletState>& SpringStates()
		{
			static std::unordered_map<uint64_t, SpringBoneVerletState> states;
			return states;
		}

		uint64_t SpringKey(entt::entity owner, int32_t nodeIdx)
		{
			return (static_cast<uint64_t>(static_cast<uint32_t>(owner)) << 32u) | static_cast<uint32_t>(nodeIdx);
		}

		glm::vec3 SampleSceneWindAt(const entt::registry& registry, const glm::vec3& worldPos)
		{
			glm::vec3 wind(0.0f);
			for (const entt::entity e : registry.view<LocalWindComponent, TransformComponent>())
			{
				const auto& lw = registry.get<LocalWindComponent>(e);
				if (lw.Strength <= 1e-4f) continue;
				const auto& xf = registry.get<TransformComponent>(e);
				const float dist = glm::distance(worldPos, xf.Location);
				const float rad = std::max(lw.Radius, 0.1f);
				if (dist > rad) continue;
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

		void ApplyFabrikIk(const entt::registry& registry, entt::entity owner,
			const Asset::WModelData& model, const glm::mat4& characterWorld,
			const glm::mat4& inverseCharacter, AnimPose& pose)
		{
			const FabrikIkComponent* fabrikProbe = registry.try_get<FabrikIkComponent>(owner);
			if (!fabrikProbe || fabrikProbe->Enabled == 0 || fabrikProbe->Weight <= 1e-4f)
				return;
			auto& fabrik = const_cast<FabrikIkComponent&>(*fabrikProbe);

			int32_t tipNode = FindBoneNode(model, fabrik.TipBone);
			if (tipNode < 0)
				tipNode = FindNode(model, { "Hand.R", "RightHand", "Hand_R", "hand_r", "Head" });
			if (tipNode < 0 || static_cast<size_t>(tipNode) >= model.Nodes.size())
			{
				fabrik.ActiveChainBones = 0;
				fabrik.ReachedTarget = 0;
				return;
			}
			int32_t rootNode = FindBoneNode(model, fabrik.RootBone);

			std::vector<int32_t> chain;
			int32_t cur = tipNode;
			constexpr size_t kMaxChain = 8u;
			while (cur >= 0 && chain.size() < kMaxChain && static_cast<size_t>(cur) < model.Nodes.size())
			{
				chain.push_back(cur);
				if (rootNode >= 0 && cur == rootNode)
					break;
				cur = model.Nodes[static_cast<size_t>(cur)].Parent;
			}
			if (chain.size() < 2u)
			{
				fabrik.ActiveChainBones = static_cast<uint8_t>(chain.size());
				fabrik.ReachedTarget = 0;
				return;
			}
			std::reverse(chain.begin(), chain.end());

			glm::vec3 targetWorld = fabrik.TargetWorldPos;
			if (fabrik.TargetEntityUuid != 0)
			{
				const entt::entity tEnt = FindEntityByUuid(registry, fabrik.TargetEntityUuid);
				if (tEnt != entt::null)
					targetWorld = glm::vec3(EntityWorldMatrix(registry, tEnt)[3]);
			}

			const glm::vec3 targetModel = glm::vec3(inverseCharacter * glm::vec4(targetWorld, 1.0f));
			const uint32_t maxIter = std::clamp<uint32_t>(fabrik.MaxIterations, 1u, 32u);
			const float tol = std::clamp(fabrik.Tolerance, 0.0005f, 0.25f);
			const float weight = std::clamp(fabrik.Weight, 0.0f, 1.0f);

			const bool solved = IkSystem::SolveFabrik(model, pose, chain, targetModel, weight, maxIter, tol);
			fabrik.ActiveChainBones = static_cast<uint8_t>(chain.size());
			if (solved)
			{
				const std::vector<glm::mat4> postWorld = ComputeNodeWorld(model, pose);
				const glm::vec3 tipPosModel = glm::vec3(postWorld[static_cast<size_t>(tipNode)][3]);
				const glm::vec3 tipPosWorld = glm::vec3(characterWorld * glm::vec4(tipPosModel, 1.0f));
				const float err = glm::length(tipPosWorld - targetWorld);
				fabrik.LastErrorDist = std::isfinite(err) ? err : 0.0f;
				fabrik.ReachedTarget = (fabrik.LastErrorDist <= std::max(tol * 2.0f, 0.02f)) ? 1 : 0;
			}
			else
			{
				fabrik.ReachedTarget = 0;
			}
		}

		void ApplyAimIk(const entt::registry& registry, entt::entity owner,
			const Asset::WModelData& model, const glm::mat4& characterWorld,
			const glm::mat4& inverseCharacter, AnimPose& pose)
		{
			const AimIkComponent* aim = registry.try_get<AimIkComponent>(owner);
			if (!aim || aim->Enabled == 0 || aim->Weight <= 1e-4f)
				return;

			int32_t aimNode = FindBoneNode(model, aim->AimBone);
			if (aimNode < 0)
				aimNode = FindNode(model, { "Head", "head", "Neck", "Spine2" });
			if (aimNode < 0 || static_cast<size_t>(aimNode) >= pose.Joints.size())
				return;

			glm::vec3 targetWorld = aim->TargetWorldPos;
			if (aim->TargetEntityUuid != 0)
			{
				const entt::entity tEnt = FindEntityByUuid(registry, aim->TargetEntityUuid);
				if (tEnt != entt::null)
					targetWorld = glm::vec3(EntityWorldMatrix(registry, tEnt)[3]);
			}

			const uint32_t chainLen = std::clamp<uint32_t>(aim->SpineChainLength, 1u, 5u);
			std::vector<int32_t> chain;
			int32_t cur = aimNode;
			while (cur >= 0 && chain.size() < chainLen && static_cast<size_t>(cur) < model.Nodes.size())
			{
				chain.push_back(cur);
				cur = model.Nodes[static_cast<size_t>(cur)].Parent;
			}
			std::reverse(chain.begin(), chain.end()); // root-most spine -> head

			const glm::vec3 targetModel = glm::vec3(inverseCharacter * glm::vec4(targetWorld, 1.0f));
			const float maxYawRad = glm::radians(std::clamp(aim->MaxYawDeg, 0.0f, 150.0f));
			const float maxPitchRad = glm::radians(std::clamp(aim->MaxPitchDeg, 0.0f, 89.0f));
			const float totalWeight = std::clamp(aim->Weight, 0.0f, 1.0f);

			// Compute model-space clamped target direction from head bone relative to character forward (+Z)
			std::vector<glm::mat4> world = ComputeNodeWorld(model, pose);
			const glm::vec3 headPos = glm::vec3(world[static_cast<size_t>(aimNode)][3]);
			const glm::vec3 toTarget = targetModel - headPos;
			const float dist = glm::length(toTarget);
			if (!std::isfinite(dist) || dist <= 1e-4f)
				return;
			const glm::vec3 dir = toTarget / dist;
			const float rawYaw = std::atan2(dir.x, dir.z);
			const float rawPitch = std::asin(std::clamp(dir.y, -1.0f, 1.0f));
			const float clampedYaw = std::clamp(rawYaw, -maxYawRad, maxYawRad);
			const float clampedPitch = std::clamp(rawPitch, -maxPitchRad, maxPitchRad);
			const glm::quat desiredAimDelta = glm::angleAxis(clampedYaw, glm::vec3(0.0f, 1.0f, 0.0f))
				* glm::angleAxis(-clampedPitch, glm::vec3(1.0f, 0.0f, 0.0f));

			// Distribute rotation monotonically along spine -> neck -> head
			float weightSum = 0.0f;
			std::vector<float> share(chain.size(), 1.0f);
			for (size_t i = 0; i < chain.size(); ++i)
			{
				share[i] = static_cast<float>(i + 1u);
				weightSum += share[i];
			}
			const glm::quat kId(1.0f, 0.0f, 0.0f, 0.0f);
			const size_t nodeCount = model.Nodes.size();
			std::vector<uint8_t> inAimChain(nodeCount, 0u);
			for (int32_t cn : chain)
			{
				if (cn >= 0 && static_cast<size_t>(cn) < nodeCount)
					inAimChain[static_cast<size_t>(cn)] = 1u;
			}
			for (size_t i = 0; i < chain.size(); ++i)
			{
				const int32_t nodeIdx = chain[i];
				const float frac = totalWeight * (share[i] / std::max(weightSum, 1e-5f));
				const glm::quat stepRot = SafeNormalize(glm::slerp(kId, desiredAimDelta, frac));
				const glm::quat curWorldRot = MatrixRotation(world[static_cast<size_t>(nodeIdx)]);
				const int32_t pIdx = model.Nodes[static_cast<size_t>(nodeIdx)].Parent;
				const glm::quat parentWorldRot = (pIdx >= 0 && static_cast<size_t>(pIdx) < world.size())
					? MatrixRotation(world[static_cast<size_t>(pIdx)]) : kId;
				const glm::quat newWorldRot = SafeNormalize(stepRot * curWorldRot);
				pose.Joints[static_cast<size_t>(nodeIdx)].Rotation = SafeNormalize(glm::inverse(parentWorldRot) * newWorldRot);
				if (i + 1u < chain.size())
				{
					for (size_t n = static_cast<size_t>(nodeIdx); n < nodeCount; ++n)
					{
						if (n != static_cast<size_t>(nodeIdx) && !inAimChain[n])
							continue;
						const JointTransform& j = (n < pose.Joints.size()) ? pose.Joints[n] : JointTransform{};
						const int32_t np = model.Nodes[n].Parent;
						const glm::mat4 pWorld = (np >= 0 && static_cast<size_t>(np) < nodeCount && static_cast<size_t>(np) != n)
							? world[static_cast<size_t>(np)] : glm::mat4(1.0f);
						world[n] = pWorld
							* glm::translate(glm::mat4(1.0f), j.Translation)
							* glm::mat4_cast(j.Rotation)
							* glm::scale(glm::mat4(1.0f), j.Scale);
					}
				}
			}
			(void)characterWorld;
		}

		void ApplySpringBones(const entt::registry& registry, entt::entity owner,
			const Asset::WModelData& model, const glm::mat4& characterWorld,
			AnimPose& pose, float deltaSeconds)
		{
			const SpringBoneComponent* sbProbe = registry.try_get<SpringBoneComponent>(owner);
			if (!sbProbe || sbProbe->Enabled == 0)
				return;
			auto& sb = const_cast<SpringBoneComponent&>(*sbProbe);
			const float dt = std::clamp(deltaSeconds, 1e-4f, 0.05f);

			int32_t rootNode = FindBoneNode(model, sb.RootBone);
			if (rootNode < 0)
				rootNode = FindNode(model, { "Head", "head", "Spine2", "UpperArm.R" });
			if (rootNode < 0 || static_cast<size_t>(rootNode) >= model.Nodes.size())
			{
				sb.ActiveBoneCount = 0;
				return;
			}

			// Collect chain up to ChainDepth via BFS
			const uint32_t maxDepth = std::clamp<uint32_t>(sb.ChainDepth, 1u, 16u);
			std::vector<std::pair<int32_t, uint32_t>> chain;
			chain.push_back({ rootNode, 0u });
			for (size_t q = 0; q < chain.size(); ++q)
			{
				const int32_t cur = chain[q].first;
				const uint32_t depth = chain[q].second;
				if (depth + 1u >= maxDepth) continue;
				for (size_t c = 0; c < model.Nodes.size(); ++c)
				{
					if (model.Nodes[c].Parent == cur && static_cast<int32_t>(c) != cur)
						chain.push_back({ static_cast<int32_t>(c), depth + 1u });
				}
			}

			const glm::quat charRot = MatrixRotation(characterWorld);
			const float charScale = std::max(0.01f,
				(glm::length(glm::vec3(characterWorld[0]))
				+ glm::length(glm::vec3(characterWorld[1]))
				+ glm::length(glm::vec3(characterWorld[2]))) / 3.0f);
			const glm::vec3 torsoWorld = glm::vec3(characterWorld * glm::vec4(0.0f, 1.0f, 0.0f, 1.0f));
			const glm::vec3 windAccel = SampleSceneWindAt(registry, torsoWorld) * sb.WindInfluence;
			const float maxAngleRad = glm::radians(std::clamp(sb.MaxAngleDeg, 1.0f, 120.0f));
			const float damping = std::clamp(sb.Damping, 0.0f, 0.99f);
			const float stiffness = std::clamp(sb.Stiffness, 0.0f, 200.0f);

			std::vector<glm::mat4> world = ComputeNodeWorld(model, pose);
			struct BodySphere
			{
				glm::vec3 Center;
				float Radius;
			};
			std::vector<BodySphere> bodySpheres;
			if (sb.CollideWithBody != 0 && sb.ColliderRadius > 1e-4f)
			{
				const float baseR = sb.ColliderRadius * charScale;
				auto inChain = [&](int32_t idx) -> bool
				{
					for (const auto& [cn, _] : chain)
						if (cn == idx) return true;
					return false;
				};
				auto addBoneSphere = [&](int32_t idx, const glm::vec3& localOffsetModel, float radius)
				{
					if (idx < 0 || static_cast<size_t>(idx) >= world.size() || inChain(idx))
						return;
					const glm::vec3 boneModel = glm::vec3(world[static_cast<size_t>(idx)][3]);
					const glm::quat boneRot = MatrixRotation(world[static_cast<size_t>(idx)]);
					const glm::vec3 centerModel = boneModel + boneRot * localOffsetModel;
					bodySpheres.push_back({ glm::vec3(characterWorld * glm::vec4(centerModel, 1.0f)), radius });
				};

				struct CachedSpringBodyBones
				{
					size_t NodeCount = 0;
					int32_t Head = -1, Neck = -1, Chest = -1, SpineMid = -1, Spine = -1, Hips = -1;
					int32_t ThighL = -1, ThighR = -1, ShinL = -1, ShinR = -1;
				};
				static std::unordered_map<const Asset::WModelData*, CachedSpringBodyBones> s_SpringBodyCache;
				CachedSpringBodyBones& sbb = s_SpringBodyCache[&model];
				if (sbb.NodeCount != model.Nodes.size())
				{
					sbb.NodeCount = model.Nodes.size();
					sbb.Head = FindNode(model, { "Head", "head" });
					sbb.Neck = FindNode(model, { "Neck", "neck" });
					sbb.Chest = FindNode(model, { "Chest", "Spine2", "UpperChest" });
					sbb.SpineMid = FindNode(model, { "Spine_Mid", "Spine1" });
					sbb.Spine = FindNode(model, { "Spine", "spine" });
					sbb.Hips = FindNode(model, { "Hips", "Pelvis", "hips" });
					sbb.ThighL = FindNode(model, { "Thigh.L", "Thigh_L", "LeftUpLeg" });
					sbb.ThighR = FindNode(model, { "Thigh.R", "Thigh_R", "RightUpLeg" });
					sbb.ShinL = FindNode(model, { "Shin.L", "Shin_L", "LeftLeg" });
					sbb.ShinR = FindNode(model, { "Shin.R", "Shin_R", "RightLeg" });
				}
				const int32_t headIdx = sbb.Head;
				const int32_t neckIdx = sbb.Neck;
				const int32_t chestIdx = sbb.Chest;
				const int32_t spineMidIdx = sbb.SpineMid;
				const int32_t spineIdx = sbb.Spine;
				const int32_t hipsIdx = sbb.Hips;
				const int32_t thighL = sbb.ThighL;
				const int32_t thighR = sbb.ThighR;
				const int32_t shinL = sbb.ShinL;
				const int32_t shinR = sbb.ShinR;

				addBoneSphere(headIdx, glm::vec3(0.0f, 0.08f, 0.0f), std::max(baseR * 0.95f, 0.105f * charScale));
				addBoneSphere(neckIdx, glm::vec3(0.0f, 0.03f, 0.0f), std::max(baseR * 0.65f, 0.075f * charScale));
				addBoneSphere(chestIdx, glm::vec3(0.0f, 0.08f, -0.02f), std::max(baseR * 1.25f, 0.150f * charScale));
				addBoneSphere(chestIdx, glm::vec3(0.0f, 0.08f, -0.075f), std::max(baseR * 0.95f, 0.112f * charScale));
				addBoneSphere(spineMidIdx, glm::vec3(0.0f, 0.01f, -0.005f), std::max(baseR * 1.15f, 0.140f * charScale));
				addBoneSphere(spineIdx, glm::vec3(0.0f, 0.0f, -0.005f), std::max(baseR * 1.15f, 0.140f * charScale));
				addBoneSphere(hipsIdx, glm::vec3(0.0f, -0.01f, -0.015f), std::max(baseR * 1.25f, 0.152f * charScale));

				auto addLimbMidSphere = [&](int32_t upperIdx, int32_t lowerIdx, float frac, float radius)
				{
					if (upperIdx < 0 || lowerIdx < 0
						|| static_cast<size_t>(upperIdx) >= world.size()
						|| static_cast<size_t>(lowerIdx) >= world.size()
						|| inChain(upperIdx) || inChain(lowerIdx))
						return;
					const glm::vec3 pA = glm::vec3(world[static_cast<size_t>(upperIdx)][3]);
					const glm::vec3 pB = glm::vec3(world[static_cast<size_t>(lowerIdx)][3]);
					const glm::vec3 midModel = glm::mix(pA, pB, frac);
					bodySpheres.push_back({ glm::vec3(characterWorld * glm::vec4(midModel, 1.0f)), radius });
				};
				addLimbMidSphere(thighL, shinL, 0.32f, std::max(baseR * 0.80f, 0.095f * charScale));
				addLimbMidSphere(thighR, shinR, 0.32f, std::max(baseR * 0.80f, 0.095f * charScale));

				if (bodySpheres.empty())
					bodySpheres.push_back({ torsoWorld, baseR });
			}

			auto& states = SpringStates();
			if (const auto* uro = registry.try_get<AnimOptimizationComponent>(owner);
				uro && uro->Enabled != 0 && uro->SecondaryActive == 0)
			{
				for (const auto& [nodeIdx, depth] : chain)
				{
					(void)depth;
					auto& st = states[SpringKey(owner, nodeIdx)];
					st.OwnerScene = State().Owner;
					st.WasUroSleeping = true;
					st.Initialized = false;
				}
				sb.ActiveBoneCount = 0;
				sb.LastTipSpeed = 0.0f;
				return;
			}

			uint8_t activeCount = 0;
			float maxTipSpeed = 0.0f;

			for (const auto& [nodeIdx, depth] : chain)
			{
				(void)depth;
				// Find a representative child to define bone axis, or use local +Y virtual tip (0.2m)
				int32_t childIdx = -1;
				for (size_t c = 0; c < model.Nodes.size(); ++c)
					if (model.Nodes[c].Parent == nodeIdx) { childIdx = static_cast<int32_t>(c); break; }

				const glm::vec3 bonePosModel = glm::vec3(world[static_cast<size_t>(nodeIdx)][3]);
				const glm::quat boneRotModel = MatrixRotation(world[static_cast<size_t>(nodeIdx)]);
				const glm::vec3 bonePosWorld = glm::vec3(characterWorld * glm::vec4(bonePosModel, 1.0f));
				glm::vec3 restTipWorld = bonePosWorld + (charRot * boneRotModel) * glm::vec3(0.0f, 0.20f, 0.0f);
				if (childIdx >= 0)
					restTipWorld = glm::vec3(characterWorld * glm::vec4(glm::vec3(world[static_cast<size_t>(childIdx)][3]), 1.0f));

				const glm::vec3 restVec = restTipWorld - bonePosWorld;
				const float boneLen = glm::length(restVec);
				if (!std::isfinite(boneLen) || boneLen < 1e-4f) continue;
				const glm::vec3 restDir = restVec / boneLen;

				auto& st = states[SpringKey(owner, nodeIdx)];
				if (st.OwnerScene != State().Owner || !st.Initialized || st.WasUroSleeping)
				{
					st.CurrTipWorld = restTipWorld;
					st.PrevTipWorld = restTipWorld;
					st.OwnerScene = State().Owner;
					st.Initialized = true;
					st.WasUroSleeping = false;
				}

				const glm::vec3 vel = (st.CurrTipWorld - st.PrevTipWorld) * (1.0f - damping * 0.25f);
				const glm::vec3 accel = sb.GravityDir * sb.GravityScale + windAccel + (restTipWorld - st.CurrTipWorld) * stiffness;
				glm::vec3 nextTip = st.CurrTipWorld + vel + accel * (dt * dt);

				// Length constraint
				glm::vec3 dir = nextTip - bonePosWorld;
				const float dLen = glm::length(dir);
				dir = (std::isfinite(dLen) && dLen > 1e-5f) ? (dir / dLen) : restDir;

				// Cone angle constraint relative to animated rest direction
				const float cosA = std::clamp(glm::dot(restDir, dir), -1.0f, 1.0f);
				const float angle = std::acos(cosA);
				if (angle > maxAngleRad && angle > 1e-5f)
				{
					const glm::quat clampQ = SafeNormalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
						RotationBetween(restDir, dir), maxAngleRad / angle));
					dir = glm::normalize(clampQ * restDir);
				}
				nextTip = bonePosWorld + dir * boneLen;

				// Multi-sphere anatomical body collision avoidance (segment midpoint + tip)
				if (!bodySpheres.empty())
				{
					const glm::vec3 backFallback = glm::normalize(charRot * glm::vec3(0.0f, 0.0f, -1.0f));
					for (int pass = 0; pass < 2; ++pass)
					{
						for (const BodySphere& sphere : bodySpheres)
						{
							const glm::vec3 seg = nextTip - bonePosWorld;
							const float segLenSq = glm::dot(seg, seg);
							const float tSeg = (segLenSq > 1e-8f)
								? std::clamp(glm::dot(sphere.Center - bonePosWorld, seg) / segLenSq, 0.35f, 1.0f)
								: 1.0f;
							const glm::vec3 samplePt = bonePosWorld + seg * tSeg;
							const glm::vec3 fromCenter = samplePt - sphere.Center;
							const float dist = glm::length(fromCenter);
							if (dist < sphere.Radius)
							{
								const glm::vec3 pushNormal = (dist > 1e-5f) ? (fromCenter / dist) : backFallback;
								const float pushAmt = (sphere.Radius - dist) / std::max(tSeg, 0.35f);
								const glm::vec3 pushedTip = nextTip + pushNormal * pushAmt;
								const glm::vec3 pDir = pushedTip - bonePosWorld;
								if (glm::length(pDir) > 1e-5f)
								{
									dir = glm::normalize(pDir);
									nextTip = bonePosWorld + dir * boneLen;
								}
							}
						}
					}
				}

				const float speed = glm::distance(nextTip, st.CurrTipWorld) / dt;
				maxTipSpeed = std::max(maxTipSpeed, speed);
				st.PrevTipWorld = st.CurrTipWorld;
				st.CurrTipWorld = nextTip;

				// Convert world rotation delta back to parent bone local rotation
				const glm::quat worldDelta = RotationBetween(restDir, dir);
				const glm::quat modelDelta = SafeNormalize(glm::conjugate(charRot) * worldDelta * charRot);
				const glm::quat newModelRot = SafeNormalize(modelDelta * boneRotModel);
				const int32_t pIdx = model.Nodes[static_cast<size_t>(nodeIdx)].Parent;
				const glm::quat parentModelRot = (pIdx >= 0 && static_cast<size_t>(pIdx) < world.size())
					? MatrixRotation(world[static_cast<size_t>(pIdx)]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				pose.Joints[static_cast<size_t>(nodeIdx)].Rotation = SafeNormalize(glm::inverse(parentModelRot) * newModelRot);
				world = ComputeNodeWorld(model, pose);
				++activeCount;
			}
			sb.ActiveBoneCount = activeCount;
			sb.LastTipSpeed = maxTipSpeed;
		}

		void ApplyRagdollToPose(Scene& scene, const entt::registry& registry, entt::entity owner,
			const Asset::WModelData& model, const glm::mat4& characterWorld,
			const glm::mat4& inverseCharacter, AnimPose& pose)
		{
			const RagdollComponent* rag = registry.try_get<RagdollComponent>(owner);
			if (!rag || rag->State == 0 || !scene.IsPhysics3DRunning() || !scene.GetPhysics3DWorld())
				return;

			std::vector<glm::vec3> ragPos, ragHe;
			std::vector<glm::quat> ragRot;
			if (!scene.GetPhysics3DWorld()->GetRagdollBoneTransforms(owner, ragPos, ragRot, ragHe) || ragPos.empty())
				return;

			// 11-bone humanoid preset canonical mapping matching Physics3D.cpp CreateRagdollForEntity
			static constexpr const char* kHumanoidCanon[11] = {
				"hips", "chest", "head",
				"upperarm_l", "lowerarm_l", "upperarm_r", "lowerarm_r",
				"thigh_l", "shin_l", "thigh_r", "shin_r"
			};
			const float blendWeight = (rag->State == 1)
				? 1.0f
				: std::clamp(1.0f - (rag->PoseStiffness / 600.0f), 0.25f, 0.85f);

			std::unordered_map<std::string, size_t> canonToRagIdx;
			for (size_t i = 0; i < ragRot.size() && i < 11u; ++i)
				canonToRagIdx[kHumanoidCanon[i]] = i;

			// Sort matched nodes parent-before-child by hierarchy depth
			struct Match { int32_t NodeIdx; size_t RagIdx; int Depth; bool IsRoot; };
			std::vector<Match> matches;
			for (size_t n = 0; n < model.Nodes.size() && n < pose.Joints.size(); ++n)
			{
				const std::string canon = SkeletonRetargeter::CanonicalizeHumanoidBoneName(model.Nodes[n].Name);
				const auto it = canonToRagIdx.find(canon);
				if (it == canonToRagIdx.end()) continue;
				int depth = 0;
				int32_t cur = model.Nodes[n].Parent;
				while (cur >= 0 && static_cast<size_t>(cur) < model.Nodes.size() && depth < 64)
				{
					++depth;
					cur = model.Nodes[static_cast<size_t>(cur)].Parent;
				}
				matches.push_back({ static_cast<int32_t>(n), it->second, depth, canon == "hips" });
			}
			std::sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) { return a.Depth < b.Depth; });

			const glm::quat charRot = MatrixRotation(characterWorld);
			const glm::quat invCharRot = glm::conjugate(charRot);
			std::vector<glm::mat4> world = ComputeNodeWorld(model, pose);
			for (const Match& m : matches)
			{
				const glm::quat ragModelRot = SafeNormalize(invCharRot * SafeNormalize(ragRot[m.RagIdx]));
				const int32_t pIdx = model.Nodes[static_cast<size_t>(m.NodeIdx)].Parent;
				const glm::quat parentModelRot = (pIdx >= 0 && static_cast<size_t>(pIdx) < world.size())
					? MatrixRotation(world[static_cast<size_t>(pIdx)]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				const glm::quat targetLocalRot = SafeNormalize(glm::inverse(parentModelRot) * ragModelRot);
				pose.Joints[static_cast<size_t>(m.NodeIdx)].Rotation = SafeNormalize(
					glm::slerp(SafeNormalize(pose.Joints[static_cast<size_t>(m.NodeIdx)].Rotation), targetLocalRot, blendWeight));
				if (m.IsRoot)
				{
					const glm::vec3 ragModelPos = glm::vec3(inverseCharacter * glm::vec4(ragPos[m.RagIdx], 1.0f));
					pose.Joints[static_cast<size_t>(m.NodeIdx)].Translation = glm::mix(
						pose.Joints[static_cast<size_t>(m.NodeIdx)].Translation, ragModelPos, blendWeight);
				}
				world = ComputeNodeWorld(model, pose);
			}
		}
	}

	bool IkSystem::SolveFabrik(const Asset::WModelData& model, AnimPose& pose,
		const std::vector<int32_t>& chainNodes, const glm::vec3& targetModel,
		float weight, uint32_t maxIterations, float tolerance)
	{
		const size_t n = chainNodes.size();
		if (n < 2u || !IsFinite(targetModel)) return false;
		const float w = std::clamp(weight, 0.0f, 1.0f);
		if (w <= 1e-5f) return false;
		for (int32_t idx : chainNodes)
			if (idx < 0 || static_cast<size_t>(idx) >= pose.Joints.size() || static_cast<size_t>(idx) >= model.Nodes.size())
				return false;

		std::vector<glm::mat4> world = ComputeNodeWorld(model, pose);
		std::vector<glm::vec3> positions(n);
		std::vector<float> lengths(n - 1u, 0.0f);
		float totalLength = 0.0f;
		for (size_t i = 0; i < n; ++i)
			positions[i] = glm::vec3(world[static_cast<size_t>(chainNodes[i])][3]);
		for (size_t i = 0; i + 1u < n; ++i)
		{
			lengths[i] = glm::distance(positions[i], positions[i + 1u]);
			if (lengths[i] <= 1e-5f) return false;
			totalLength += lengths[i];
		}

		const glm::vec3 origin = positions[0];
		const float distToTarget = glm::distance(origin, targetModel);
		if (distToTarget >= totalLength - 1e-4f)
		{
			const glm::vec3 dir = glm::normalize(targetModel - origin);
			for (size_t i = 0; i + 1u < n; ++i)
				positions[i + 1u] = positions[i] + dir * lengths[i];
		}
		else
		{
			const uint32_t iters = std::max(1u, maxIterations);
			for (uint32_t iter = 0; iter < iters; ++iter)
			{
				if (glm::distance(positions.back(), targetModel) <= tolerance)
					break;
				// Forward reaching: place end effector at target
				positions.back() = targetModel;
				for (size_t i = n - 1u; i > 0u; --i)
				{
					const glm::vec3 d = positions[i - 1u] - positions[i];
					const float dl = glm::length(d);
					positions[i - 1u] = positions[i] + ((dl > 1e-6f) ? (d / dl) : glm::vec3(0.0f, 1.0f, 0.0f)) * lengths[i - 1u];
				}
				// Backward reaching: anchor root at origin
				positions[0] = origin;
				for (size_t i = 0; i + 1u < n; ++i)
				{
					const glm::vec3 d = positions[i + 1u] - positions[i];
					const float dl = glm::length(d);
					positions[i + 1u] = positions[i] + ((dl > 1e-6f) ? (d / dl) : glm::vec3(0.0f, 1.0f, 0.0f)) * lengths[i];
				}
			}
		}

		// Reconstruct local bone rotations along the chain
		for (size_t i = 0; i + 1u < n; ++i)
		{
			const int32_t curNode = chainNodes[i];
			const int32_t nextNode = chainNodes[i + 1u];
			const glm::vec3 curPos = glm::vec3(world[static_cast<size_t>(curNode)][3]);
			const glm::vec3 oldNextPos = glm::vec3(world[static_cast<size_t>(nextNode)][3]);
			const glm::vec3 oldDir = oldNextPos - curPos;
			const glm::vec3 newDir = positions[i + 1u] - positions[i];
			if (glm::length(oldDir) <= 1e-6f || glm::length(newDir) <= 1e-6f) continue;

			const glm::quat deltaWorld = RotationBetween(oldDir, newDir);
			const glm::quat oldWorldRot = MatrixRotation(world[static_cast<size_t>(curNode)]);
			const glm::quat newWorldRot = SafeNormalize(deltaWorld * oldWorldRot);
			const int32_t pIdx = model.Nodes[static_cast<size_t>(curNode)].Parent;
			const glm::quat parentWorldRot = (pIdx >= 0 && static_cast<size_t>(pIdx) < world.size())
				? MatrixRotation(world[static_cast<size_t>(pIdx)]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			const glm::quat targetLocal = SafeNormalize(glm::inverse(parentWorldRot) * newWorldRot);
			pose.Joints[static_cast<size_t>(curNode)].Rotation = SafeNormalize(
				glm::slerp(SafeNormalize(pose.Joints[static_cast<size_t>(curNode)].Rotation), targetLocal, w));
			world = ComputeNodeWorld(model, pose);
		}
		return true;
	}

	void IkSystem::ClearSpringBoneCache()
	{
		SpringStates().clear();
	}

	void IkSystem::BeginFrame(Scene& scene)
	{
		FrameState& state = State();
		state = FrameState{};
		state.Owner = &scene;

		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		for (const entt::entity entity : registry.view<TwoBoneIkComponent>())
		{
			const TwoBoneIkComponent* component = registry.try_get<TwoBoneIkComponent>(entity);
			if (!component)
				continue;
			CachedChain cached;
			cached.Self = entity;
			cached.OwnerUuid = component->OwnerUuid != 0 ? component->OwnerUuid : EntityUuid(registry, entity);
			cached.Component = *component;
			state.Chains.push_back(cached);
		}

		bool needsTerrain = false;
		for (const entt::entity entity : registry.view<FootIkComponent>())
		{
			const FootIkComponent* foot = registry.try_get<FootIkComponent>(entity);
			if (foot && foot->Enabled != 0 && foot->Weight > 0.0f)
			{
				needsTerrain = true;
				break;
			}
		}
		if (needsTerrain)
			state.Terrain = FindSceneTerrain(registry);
	}

	bool IkSystem::SolveTwoBone(const Asset::WModelData& model, AnimPose& pose, const IkChainRequest& request)
	{
		return SolveTwoBoneImpl(model, pose, request, nullptr);
	}

	void IkSystem::ApplyToPose(Scene& scene, entt::entity owner, const Asset::WModelData& model,
		const glm::mat4& characterWorld, AnimPose& pose, bool grounded, float deltaSeconds)
	{
		FrameState& state = State();
		if (state.Owner != &scene)
			return;

		const glm::mat4 inverseCharacter = glm::inverse(characterWorld);
		if (!IsFinite(inverseCharacter))
			return;

		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		const uint64_t ownerUuid = EntityUuid(registry, owner);
		ApplyGenericChains(registry, owner, ownerUuid, model, inverseCharacter, pose);
		ApplyFootExample(scene, registry, owner, model, characterWorld, pose, grounded);
		ApplyAimIk(registry, owner, model, characterWorld, inverseCharacter, pose);
		ApplyFabrikIk(registry, owner, model, characterWorld, inverseCharacter, pose);
		ApplySpringBones(registry, owner, model, characterWorld, pose, deltaSeconds);
		ApplyRagdollToPose(scene, registry, owner, model, characterWorld, inverseCharacter, pose);
	}

	void IkSystem::EndFrame()
	{
		if (State().Owner != nullptr)
		{
			const Scene* ownerScene = State().Owner;
			const entt::registry& registry = ownerScene->GetRegistry();
			for (auto& [key, st] : SpringStates())
			{
				if (st.OwnerScene != ownerScene)
					continue;
				const entt::entity owner = static_cast<entt::entity>(static_cast<uint32_t>(key >> 32u));
				if (!registry.valid(owner))
					continue;
				if (const auto* uro = registry.try_get<AnimOptimizationComponent>(owner);
					uro && uro->Enabled != 0 && uro->SecondaryActive == 0)
				{
					st.WasUroSleeping = true;
					st.Initialized = false;
				}
			}
		}
		State() = FrameState{};
	}
}
