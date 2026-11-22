#include "wldpch.h"

#include "World/Animation/AnimGraphSystem.h"
#include "World/Animation/AnimGraph.h"
#include "World/Animation/IkSystem.h"
#include "World/Core/Application.h"
#include "World/Core/StringPool.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Systems/TransformSystem.h"
#include "World/Utils/Paths.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		uint32_t SelectMeshIndex(const Asset::WModelData& model, int32_t requested)
		{
			if (requested > 0 && static_cast<size_t>(requested) < model.Meshes.size())
				return static_cast<uint32_t>(requested);
			return 0;
		}

		uint32_t Fnv1a32(const std::string& text)
		{
			uint32_t hash = 2166136261u;
			for (const char c : text)
			{
				hash ^= static_cast<uint32_t>(static_cast<unsigned char>(c));
				hash *= 16777619u;
			}
			return hash;
		}

		glm::quat SafeNormalize(const glm::quat& value)
		{
			const float length = glm::length(value);
			if (!std::isfinite(length) || length <= 1e-8f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return value / length;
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

		bool ReadVfsBytes(const std::string& logicalPath, std::vector<uint8_t>& out)
		{
			if (!Application::HasInstance())
				return false;
			std::error_code error;
			return Application::Get().GetContext().Vfs().Read(logicalPath, out, error) && !out.empty();
		}

		bool ResolveGraphPath(const std::string& logicalPath, std::string& outPath, std::string* error)
		{
			outPath.clear();
			if (logicalPath.empty())
			{
				if (error)
					*error = "AnimGraphComponent AnimGraphAsset";
				return false;
			}

			std::string engineSubpath;
			const bool isEnginePath = TryStripEnginePrefix(logicalPath, engineSubpath);

			std::error_code ec;
			if (fs::is_regular_file(logicalPath, ec))
			{
				outPath = logicalPath;
				return true;
			}

			std::vector<uint8_t> vfsBytes;
			const bool vfsHit = ReadVfsBytes(logicalPath, vfsBytes);

			const fs::path candidates[] = {
				isEnginePath ? (Paths::EngineContentRoot() / engineSubpath) : (Paths::AssetRoot() / logicalPath),
			};
			for (const fs::path& candidate : candidates)
			{
				if (candidate.empty())
					continue;
				if (fs::is_regular_file(candidate, ec))
				{
					outPath = candidate.string();
					return true;
				}
			}

			if (vfsHit)
			{
				const fs::path tempDir = fs::temp_directory_path() / "we_animgraph";
				fs::create_directories(tempDir, ec);
				const fs::path tempPath = tempDir / ("vfs_" + std::to_string(Fnv1a32(logicalPath)) + ".wanimgraph");
				std::ofstream stream(tempPath, std::ios::binary | std::ios::trunc);
				if (stream.is_open())
				{
					stream.write(reinterpret_cast<const char*>(vfsBytes.data()),
						static_cast<std::streamsize>(vfsBytes.size()));
					stream.close();
					outPath = tempPath.string();
					return true;
				}
			}

			if (error)
				*error = "Animation graph asset not found '" + logicalPath + "'";
			return false;
		}


		struct ParameterOverride
		{
			float Value = 0.0f;
			uint64_t ExpiryFrame = 0;
		};

		struct Instance
		{
			const Scene* Owner = nullptr;
			std::string LogicalPath;
			std::string ResolvedPath;
			fs::file_time_type MTime {};
			bool Loaded = false;
			bool Warned = false;
			std::string Error;
			AnimGraph Graph;
			std::unordered_map<std::string, ParameterOverride> Overrides;
			std::vector<glm::mat4> Palette;
			float Speed = 0.0f;
			float Direction = 0.0f;
			float VerticalSpeed = 0.0f;
			bool Grounded = true;
		};

		std::unordered_map<entt::entity, Instance>& Instances()
		{
			static std::unordered_map<entt::entity, Instance> instances;
			return instances;
		}

		uint64_t& FrameCounter()
		{
			static uint64_t counter = 0;
			return counter;
		}

		glm::mat4 EntityWorldMatrix(const entt::registry& registry, entt::entity entity)
		{
			if (const WorldTransformComponent* world = registry.try_get<WorldTransformComponent>(entity))
				return world->Matrix;
			if (const TransformComponent* transform = registry.try_get<TransformComponent>(entity))
				return transform->GetLocalMatrix();
			return glm::mat4(1.0f);
		}

		bool SameFileStamp(const std::string& path, fs::file_time_type& out)
		{
			std::error_code ec;
			if (path.empty() || !fs::exists(path, ec))
				return false;
			out = fs::last_write_time(path, ec);
			return !ec;
		}

		float DirectionDegrees(const glm::vec3& localVelocity)
		{
			return glm::degrees(std::atan2(-localVelocity.x, localVelocity.z));
		}
	}

	void AnimGraphSystem::Update(Scene& scene, float deltaSeconds)
	{
		++FrameCounter();
		if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0f)
			deltaSeconds = 0.0f;

		IkSystem::BeginFrame(scene);

		auto& instances = Instances();
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		const bool gameplayActive = scene.IsRunning();

		const auto view = registry.view<AnimGraphComponent, SkinnedMeshRendererComponent>();

		for (auto it = instances.begin(); it != instances.end();)
		{
			if (it->second.Owner != &scene)
			{
				++it;
				continue;
			}
			const entt::entity cached = it->first;
			if (!registry.valid(cached) || !registry.all_of<AnimGraphComponent, SkinnedMeshRendererComponent>(cached))
				it = instances.erase(it);
			else
				++it;
		}

		for (const entt::entity entity : view)
		{
			const AnimGraphComponent* graphComponent = registry.try_get<AnimGraphComponent>(entity);
			const SkinnedMeshRendererComponent* renderer = registry.try_get<SkinnedMeshRendererComponent>(entity);
			if (!graphComponent || !renderer)
				continue;

			AnimGraphComponent& component = const_cast<AnimGraphComponent&>(*graphComponent);
			SkinnedMeshRendererComponent& skinned = const_cast<SkinnedMeshRendererComponent&>(*renderer);

			Instance& instance = instances[entity];
			if (instance.Owner != &scene)
			{
				instance = Instance{};
				instance.Owner = &scene;
			}

			const std::string logicalPath = component.AnimGraphAsset.HasPath()
				? StringPool::Get().PathOf(component.AnimGraphAsset.Path) : std::string();

			bool rebuild = instance.LogicalPath != logicalPath;
			if (!rebuild && !instance.Loaded && !instance.Warned && !logicalPath.empty())
				rebuild = true;
			std::string resolved;
			std::string resolveError;
			if (!logicalPath.empty() && ResolveGraphPath(logicalPath, resolved, &resolveError))
			{
				fs::file_time_type stamp {};
				if (SameFileStamp(resolved, stamp) && resolved == instance.ResolvedPath && stamp != instance.MTime)
					rebuild = true;
				if (resolved != instance.ResolvedPath)
					rebuild = true;
			}
			else if (!logicalPath.empty())
			{
				instance.Error = resolveError;
				instance.Loaded = false;
				instance.Palette.clear();
				if (!instance.Warned)
				{
					instance.Warned = true;
					WLD_CORE_WARN("AnimGraph asset unavailable '{0}': {1}", logicalPath, resolveError);
				}
				continue;
			}

			if (rebuild)
			{
				instance.LogicalPath = logicalPath;
				instance.ResolvedPath = resolved;
				instance.Graph.Clear();
				instance.Loaded = false;
				instance.Error.clear();
				instance.Palette.clear();
				instance.Overrides.clear();
				SameFileStamp(resolved, instance.MTime);

				if (!logicalPath.empty())
				{
					std::string loadError;
					if (instance.Graph.LoadFromFile(resolved, &loadError))
						instance.Loaded = true;
					else
					{
						instance.Error = loadError;
						if (!instance.Warned)
						{
							instance.Warned = true;
							WLD_CORE_WARN("AnimGraph load failed '{0}': {1}", logicalPath, loadError);
						}
					}
				}
			}

			if (!instance.Loaded)
			{
				instance.Palette.clear();
				continue;
			}

			for (const auto& entry : instance.Graph.GetParameterDefaults())
				instance.Graph.SetFloat(entry.first, entry.second);

			const CharacterControllerComponent* controller = registry.try_get<CharacterControllerComponent>(entity);
			instance.Speed = 0.0f;
			instance.Direction = 0.0f;
			instance.VerticalSpeed = 0.0f;
			instance.Grounded = true;
			if (controller)
			{
				const TransformComponent* transform = registry.try_get<TransformComponent>(entity);
				const glm::quat rotation = transform ? SafeNormalize(transform->Rotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				const glm::vec3 localVelocity = glm::inverse(rotation) * controller->Velocity;
				instance.Speed = glm::length(glm::vec2(localVelocity.x, localVelocity.z));
				instance.Direction = DirectionDegrees(localVelocity);
				instance.VerticalSpeed = localVelocity.y;
				instance.Grounded = controller->Grounded;
				instance.Graph.SetFloat("Speed", instance.Speed);
				instance.Graph.SetFloat("Direction", instance.Direction);
				instance.Graph.SetFloat("VerticalSpeed", instance.VerticalSpeed);
				instance.Graph.SetFloat("IsFalling", instance.Grounded ? 0.0f : 1.0f);
			}

			const uint64_t frame = FrameCounter();
			for (auto it = instance.Overrides.begin(); it != instance.Overrides.end();)
			{
				if (it->second.ExpiryFrame < frame)
					it = instance.Overrides.erase(it);
				else
					++it;
			}
			for (const auto& entry : instance.Overrides)
				instance.Graph.SetFloat(entry.first, entry.second.Value);

			instance.Graph.SetRootMotionMode(component.RootMotion);

			if (!skinned.Mesh.HasPath())
			{
				instance.Palette.clear();
				instance.Error = "SkinnedMeshRendererComponent Mesh";
				continue;
			}
			std::string meshError;
			Ref<Mesh> mesh = Mesh::LoadWModel(skinned.Mesh.Path, &meshError);
			const Asset::WModelData* modelPtr = mesh ? mesh->GetSkinSourceData() : nullptr;
			if (!modelPtr)
			{
				instance.Palette.clear();
				instance.Error = "Model unavailable: " + meshError;
				continue;
			}
			const Asset::WModelData& model = *modelPtr;
			const uint32_t meshIndex = SelectMeshIndex(model, skinned.MeshIndex);
			const int32_t skinIndex = meshIndex < model.Meshes.size() ? model.Meshes[meshIndex].SkinIndex : -1;
			if (skinIndex < 0 || static_cast<size_t>(skinIndex) >= model.Skins.size())
			{
				instance.Palette.clear();
				instance.Error = "Mesh is not a skinned mesh";
				continue;
			}

			instance.Graph.Update(deltaSeconds * std::max(0.0f, component.PlaybackSpeed));
			AnimPose pose;
			if (!instance.Graph.EvaluatePose(model, pose))
			{
				instance.Palette.clear();
				instance.Error = "Pose sampling failed";
				continue;
			}

			const TransformComponent* transformPtr = registry.try_get<TransformComponent>(entity);
			IkSystem::ApplyToPose(scene, entity, model, EntityWorldMatrix(registry, entity), pose,
				instance.Grounded && transformPtr != nullptr, deltaSeconds);
			if (transformPtr)
			{
				TransformComponent& transform = const_cast<TransformComponent&>(*transformPtr);

				if (gameplayActive && component.EnableRootMotion != 0 && component.RootMotionWeight > 0.0f)
				{
					const glm::vec3 worldDelta = transform.Rotation * (pose.RootMotionDelta * (component.RootMotionWeight * component.RootMotionScale));
					if (glm::length(worldDelta) > 1e-8f)
						TransformSystem::SetLocation(transform, transform.Location + worldDelta);

					const glm::quat rotationDelta = SafeNormalize(pose.RootRotationDelta);
					const float yaw = 2.0f * std::atan2(rotationDelta.y, rotationDelta.w);
					if (std::isfinite(yaw) && std::fabs(yaw) > 1e-6f)
					{
						const glm::quat yawRotation = glm::angleAxis(yaw * (component.RootMotionWeight * component.RootMotionScale), glm::vec3(0.0f, 1.0f, 0.0f));
						TransformSystem::SetRotation(transform, SafeNormalize(yawRotation * transform.Rotation));
					}
				}
			}

			std::vector<std::pair<std::string, uint32_t>> firedEvents;
			instance.Graph.ConsumeTriggeredEvents(firedEvents);
			for (const auto& [tag, frameIdx] : firedEvents)
				scene.PostAnimationEvent(entity, tag, frameIdx);

			std::vector<glm::mat4> nodeWorld;
			if (!instance.Graph.BuildPaletteAndNodeWorld(model, static_cast<uint32_t>(skinIndex), pose, instance.Palette, nodeWorld))
			{
				instance.Palette.clear();
				AnimationSystem::SetPalette(entity, {});
				instance.Error = "Palette build failed";
				continue;
			}

			AnimationSystem::SetBoneModelMatrices(entity, std::move(nodeWorld));
			AnimationSystem::SetPalette(entity, instance.Palette);
			component.CurrentStateHash = Fnv1a32(instance.Graph.GetCurrentStateName());
			instance.Error.clear();
		}

		IkSystem::EndFrame();
	}

	const std::vector<glm::mat4>* AnimGraphSystem::GetPalette(entt::entity entity)
	{
		const auto found = Instances().find(entity);
		if (found == Instances().end() || found->second.Palette.empty() || found->second.Owner == nullptr)
			return nullptr;
		return &found->second.Palette;
	}

	bool AnimGraphSystem::PlayMontage(Scene& scene, entt::entity entity, const AnimMontageRequest& request)
	{
		auto& table = Instances();
		auto it = table.find(entity);
		if (it == table.end() || it->second.Owner != &scene || !it->second.Loaded)
			return false;
		it->second.Graph.PlayMontage(request);
		return true;
	}

	void AnimGraphSystem::StopMontage(Scene& scene, entt::entity entity, float blendOut)
	{
		auto& table = Instances();
		auto it = table.find(entity);
		if (it == table.end() || it->second.Owner != &scene)
			return;
		it->second.Graph.StopMontage(blendOut);
	}

	bool AnimGraphSystem::IsMontagePlaying(entt::entity entity)
	{
		const auto& table = Instances();
		const auto it = table.find(entity);
		return (it != table.end() && it->second.Owner != nullptr) && it->second.Graph.IsMontagePlaying();
	}

	bool AnimGraphSystem::SetParameter(entt::entity entity, const std::string& name, float value)
	{
		Instance& instance = Instances()[entity];
		ParameterOverride override;
		override.Value = std::isfinite(value) ? value : 0.0f;
		override.ExpiryFrame = FrameCounter() + 2;
		instance.Overrides[name] = override;
		return true;
	}

	float AnimGraphSystem::GetParameter(entt::entity entity, const std::string& name, float fallback)
	{
		const auto found = Instances().find(entity);
		if (found == Instances().end())
			return fallback;
		const auto overrideIt = found->second.Overrides.find(name);
		if (overrideIt != found->second.Overrides.end())
			return overrideIt->second.Value;
		return found->second.Graph.GetFloat(name, fallback);
	}

	bool AnimGraphSystem::GetRuntimeInfo(entt::entity entity, AnimGraphRuntimeInfo& out)
	{
		const auto found = Instances().find(entity);
		if (found == Instances().end())
			return false;
		const Instance& instance = found->second;
		out.Loaded = instance.Loaded;
		out.AssetPath = instance.LogicalPath;
		out.CurrentState = instance.Graph.GetCurrentStateName();
		out.TargetState = instance.Graph.IsInTransition() ? instance.Graph.GetTransitionTargetState() : std::string();
		out.Error = instance.Error;
		out.StateTime = instance.Graph.GetStateTime();
		out.TransitionProgress = instance.Graph.GetTransitionProgress();
		out.InTransition = instance.Graph.IsInTransition();
		out.Speed = instance.Speed;
		out.Direction = instance.Direction;
		out.Grounded = instance.Grounded;
		out.Parameters.clear();
		for (const auto& entry : instance.Graph.GetParameters())
			out.Parameters.push_back(entry);
		return true;
	}

	bool AnimGraphSystem::ReloadAsset(entt::entity entity)
	{
		const auto found = Instances().find(entity);
		if (found == Instances().end())
			return false;
		found->second.Loaded = false;
		found->second.LogicalPath.clear();
		found->second.ResolvedPath.clear();
		found->second.Palette.clear();
		return true;
	}

	void AnimGraphSystem::ClearCache()
	{
		Instances().clear();
	}
}
