#include "wldpch.h"

#include "World/Animation/AnimGraphSystem.h"
#include "World/Animation/AnimGraph.h"
#include "World/Animation/AnimGraphSampling.h"
#include "World/Animation/IkSystem.h"
#include "World/Core/Application.h"
#include "World/Core/StringPool.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/FrustumCull.h"
#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Systems/CameraSystem.h"
#include "World/Scene/Systems/TransformSystem.h"
#include "World/Utils/Paths.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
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
			PathId MeshPath {};
			AnimPose PrevEvalPose;
			AnimPose CurrEvalPose;
			AnimPose LastOutputPose;
			std::vector<glm::mat4> LastNodeWorld;
			bool HasPrevEvalPose = false;
			bool HasCurrEvalPose = false;
			float UroAccumulatedDt = 0.0f;
			uint32_t UroSkipSteps = 0u;
			uint8_t UroEvalDivisor = 1u;
			std::chrono::steady_clock::time_point LastStatCheck {};
			bool HasStatCheck = false;
		};

		struct CameraContextState
		{
			bool Active = false;
			glm::vec3 WorldPos { 0.0f };
			bool HasViewProj = false;
			glm::mat4 ViewProj { 1.0f };
		};

		CameraContextState& CameraContext()
		{
			static CameraContextState state;
			return state;
		}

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

		bool hasCamera = false;
		glm::vec3 camWorldPos(0.0f);
		bool hasFrustum = false;
		FrustumPlanes frustum {};
		if (CameraContext().Active)
		{
			hasCamera = true;
			camWorldPos = CameraContext().WorldPos;
			if (CameraContext().HasViewProj)
			{
				hasFrustum = true;
				frustum = ExtractFrustumPlanes(CameraContext().ViewProj);
			}
		}
		else
		{
			entt::entity camEnt = entt::null;
			for (const entt::entity candidate : registry.view<CameraComponent, TransformComponent>())
			{
				if (!scene.IsPendingDestroy(candidate) && registry.get<CameraComponent>(candidate).Primary)
				{
					camEnt = candidate;
					break;
				}
			}
			if (camEnt != entt::null)
			{
				hasCamera = true;
				const glm::mat4 camWorld = EntityWorldMatrix(registry, camEnt);
				camWorldPos = glm::vec3(camWorld[3]);
				const auto& camComp = registry.get<CameraComponent>(camEnt);
				glm::mat4 proj(1.0f);
				if (const auto* camView = registry.try_get<CameraViewComponent>(camEnt); camView && camView->Valid)
				{
					proj = camView->View.GetProjectionMatrix();
				}
				else
				{
					float aspect = 0.0f;
					if (camComp.FixedAspectRatio)
						aspect = camComp.Camera.m_AspectRatio;
					else if (scene.GetViewportWidth() > 0 && scene.GetViewportHeight() > 0)
						aspect = static_cast<float>(scene.GetViewportWidth()) / static_cast<float>(scene.GetViewportHeight());
					if (!std::isfinite(aspect) || aspect <= 0.0f)
						aspect = (std::isfinite(camComp.Camera.m_AspectRatio) && camComp.Camera.m_AspectRatio > 0.0f)
							? camComp.Camera.m_AspectRatio : 1.0f;
					CameraSettings settings = camComp.Camera;
					CameraSystem::ClampSettings(settings, aspect);
					proj = CameraSystem::ComputeProjection(settings, aspect);
				}
				const float det = glm::determinant(camWorld);
				const glm::mat4 viewMat = (std::isfinite(det) && std::fabs(det) > 1e-8f)
					? glm::inverse(camWorld) : glm::mat4(1.0f);
				frustum = ExtractFrustumPlanes(proj * viewMat);
				hasFrustum = true;
			}
		}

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

			if (AnimationSystem::HasEditorPoseOverride(entity))
			{
				instance.Error.clear();
				continue;
			}

			const std::string logicalPath = component.AnimGraphAsset.HasPath()
				? StringPool::Get().PathOf(component.AnimGraphAsset.Path) : std::string();

			bool rebuild = instance.LogicalPath != logicalPath;
			if (!rebuild && !instance.Loaded && !instance.Warned && !logicalPath.empty())
				rebuild = true;
			std::string resolved;
			std::string resolveError;
			if (!logicalPath.empty())
			{
				const auto nowTp = std::chrono::steady_clock::now();
				const bool checkDisk = rebuild || instance.ResolvedPath.empty()
					|| !instance.HasStatCheck
					|| (nowTp - instance.LastStatCheck) >= std::chrono::milliseconds(250);
				if (checkDisk)
				{
					instance.LastStatCheck = nowTp;
					instance.HasStatCheck = true;
					if (ResolveGraphPath(logicalPath, resolved, &resolveError))
					{
						fs::file_time_type stamp {};
						if (SameFileStamp(resolved, stamp) && resolved == instance.ResolvedPath && stamp != instance.MTime)
							rebuild = true;
						if (resolved != instance.ResolvedPath)
							rebuild = true;
					}
					else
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
				}
				else
				{
					resolved = instance.ResolvedPath;
				}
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
				instance.MeshPath = PathId{};
				instance.PrevEvalPose = AnimPose{};
				instance.CurrEvalPose = AnimPose{};
				instance.LastOutputPose = AnimPose{};
				instance.LastNodeWorld.clear();
				instance.HasPrevEvalPose = false;
				instance.HasCurrEvalPose = false;
				instance.UroAccumulatedDt = 0.0f;
				instance.UroSkipSteps = 0u;
				instance.UroEvalDivisor = 1u;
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
				instance.LastNodeWorld.clear();
				instance.HasPrevEvalPose = false;
				instance.HasCurrEvalPose = false;
				continue;
			}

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
			}

			if (!skinned.Mesh.HasPath())
			{
				instance.Palette.clear();
				instance.LastNodeWorld.clear();
				instance.HasPrevEvalPose = false;
				instance.HasCurrEvalPose = false;
				instance.Error = "SkinnedMeshRendererComponent Mesh";
				continue;
			}
			if (instance.MeshPath != skinned.Mesh.Path)
			{
				instance.MeshPath = skinned.Mesh.Path;
				instance.Palette.clear();
				instance.LastNodeWorld.clear();
				instance.HasPrevEvalPose = false;
				instance.HasCurrEvalPose = false;
				instance.UroAccumulatedDt = 0.0f;
				instance.UroSkipSteps = 0u;
			}
			std::string meshError;
			Ref<Mesh> mesh = Mesh::LoadWModel(skinned.Mesh.Path, &meshError);
			const Asset::WModelData* modelPtr = mesh ? mesh->GetSkinSourceData() : nullptr;
			if (!modelPtr)
			{
				instance.Palette.clear();
				instance.LastNodeWorld.clear();
				instance.HasPrevEvalPose = false;
				instance.HasCurrEvalPose = false;
				instance.Error = "Model unavailable: " + meshError;
				continue;
			}
			const Asset::WModelData& model = *modelPtr;
			const uint32_t meshIndex = SelectMeshIndex(model, skinned.MeshIndex);
			const int32_t skinIndex = meshIndex < model.Meshes.size() ? model.Meshes[meshIndex].SkinIndex : -1;
			if (skinIndex < 0 || static_cast<size_t>(skinIndex) >= model.Skins.size())
			{
				instance.Palette.clear();
				instance.LastNodeWorld.clear();
				instance.HasPrevEvalPose = false;
				instance.HasCurrEvalPose = false;
				instance.Error = "Mesh is not a skinned mesh";
				continue;
			}

			const uint64_t frame = FrameCounter();
			AnimOptimizationComponent* uro = const_cast<AnimOptimizationComponent*>(
				registry.try_get<AnimOptimizationComponent>(entity));
			bool shouldEvaluate = true;
			bool secondaryActive = true;
			uint8_t activeDivisor = 1u;
			if (uro)
			{
				const glm::mat4 entityWorld = EntityWorldMatrix(registry, entity);
				const glm::vec3 entityPos = glm::vec3(entityWorld[3]);
				float dist = hasCamera ? glm::length(entityPos - camWorldPos) : 0.0f;
				if (!std::isfinite(dist))
					dist = 0.0f;
				uro->LastCameraDist = dist;

				if (uro->Enabled == 0)
				{
					uro->InFrustum = 1u;
					uro->CurrentRateDivisor = 1u;
					uro->SecondaryActive = 1u;
				}
				else
				{
					bool inFrustum = true;
					if (hasCamera && hasFrustum)
					{
						const MeshBounds bounds = mesh->GetBounds();
						glm::vec3 localMin = bounds.Min;
						glm::vec3 localMax = bounds.Max;
						if (glm::length(localMax - localMin) <= 1e-4f)
						{
							localMin = model.Bounds.Min;
							localMax = model.Bounds.Max;
						}
						if (glm::length(localMax - localMin) <= 1e-4f)
						{
							localMin = glm::vec3(-0.5f, 0.0f, -0.5f);
							localMax = glm::vec3(0.5f, 1.8f, 0.5f);
						}
						glm::vec3 worldMin(0.0f), worldMax(0.0f);
						TransformAabb(entityWorld, localMin, localMax, worldMin, worldMax);
						inFrustum = AabbInFrustum(frustum, worldMin, worldMax);
					}
					uro->InFrustum = inFrustum ? 1u : 0u;

					const float fullDist = std::max(0.0f, uro->FullRateDist);
					const float halfDist = std::max(fullDist, uro->HalfRateDist);
					const float quarterDist = std::max(halfDist, uro->QuarterRateDist);
					if (!inFrustum)
						activeDivisor = static_cast<uint8_t>(std::clamp<int>(uro->OffscreenRateDivisor, 1, 8));
					else if (dist < halfDist)
						activeDivisor = 1u;
					else if (dist < quarterDist)
						activeDivisor = 2u;
					else
						activeDivisor = 4u;
					uro->CurrentRateDivisor = activeDivisor;

					const float secDist = std::max(0.0f, uro->DisableSecondaryDist);
					secondaryActive = (inFrustum && dist <= secDist);
					uro->SecondaryActive = secondaryActive ? 1u : 0u;

					const uint32_t entitySlot = static_cast<uint32_t>(entt::to_integral(entity)) & 0xFFFFFu;
					const bool hasCached = instance.HasCurrEvalPose && !instance.Palette.empty();
					if (hasCached && activeDivisor > 1u
						&& ((frame + static_cast<uint64_t>(entitySlot)) % static_cast<uint64_t>(activeDivisor) != 0u))
					{
						shouldEvaluate = false;
					}
				}
			}

			if (!shouldEvaluate)
			{
				++uro->SkippedEvaluations;
				instance.UroAccumulatedDt += deltaSeconds;
				++instance.UroSkipSteps;
				for (auto& [overrideName, overrideData] : instance.Overrides)
				{
					(void)overrideName;
					++overrideData.ExpiryFrame;
				}

				if (uro->InterpolateSkippedFrames != 0 && instance.HasPrevEvalPose && instance.HasCurrEvalPose
					&& instance.PrevEvalPose.Joints.size() == instance.CurrEvalPose.Joints.size())
				{
					const float denom = static_cast<float>(std::max<uint8_t>(2u, instance.UroEvalDivisor));
					const float alpha = std::clamp(static_cast<float>(instance.UroSkipSteps + 1u) / denom, 0.0f, 1.0f);
					AnimPose interpPose = AnimPose::Blend(instance.PrevEvalPose, instance.CurrEvalPose, alpha);
					std::vector<glm::mat4> nodeWorld;
					if (instance.Graph.BuildPaletteAndNodeWorld(model, static_cast<uint32_t>(skinIndex),
						interpPose, instance.Palette, nodeWorld))
					{
						instance.LastOutputPose = std::move(interpPose);
						instance.LastNodeWorld = nodeWorld;
						AnimationSystem::SetBoneModelMatrices(entity, std::move(nodeWorld));
						AnimationSystem::SetPalette(entity, instance.Palette);
					}
				}
				else
				{
					if (!instance.LastNodeWorld.empty())
						AnimationSystem::SetBoneModelMatrices(entity, instance.LastNodeWorld);
					AnimationSystem::SetPalette(entity, instance.Palette);
				}
				instance.Error.clear();
				continue;
			}

			for (const auto& entry : instance.Graph.GetParameterDefaults())
				instance.Graph.SetFloat(entry.first, entry.second);
			if (controller)
			{
				instance.Graph.SetFloat("Speed", instance.Speed);
				instance.Graph.SetFloat("Direction", instance.Direction);
				instance.Graph.SetFloat("VerticalSpeed", instance.VerticalSpeed);
				instance.Graph.SetFloat("IsFalling", instance.Grounded ? 0.0f : 1.0f);
			}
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

			const float evalDt = instance.UroAccumulatedDt + deltaSeconds;
			instance.UroAccumulatedDt = 0.0f;

			instance.Graph.Update(evalDt * std::max(0.0f, component.PlaybackSpeed));
			AnimPose pose;
			if (!instance.Graph.EvaluatePose(model, pose))
			{
				instance.Palette.clear();
				instance.LastNodeWorld.clear();
				instance.HasPrevEvalPose = false;
				instance.HasCurrEvalPose = false;
				instance.Error = "Pose sampling failed";
				continue;
			}

			const TransformComponent* transformPtr = registry.try_get<TransformComponent>(entity);
			if (secondaryActive)
			{
				IkSystem::ApplyToPose(scene, entity, model, EntityWorldMatrix(registry, entity), pose,
					instance.Grounded && transformPtr != nullptr, evalDt);
			}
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

			if (instance.HasCurrEvalPose)
			{
				instance.PrevEvalPose = instance.HasPrevEvalPose ? instance.LastOutputPose : instance.CurrEvalPose;
				instance.HasPrevEvalPose = true;
			}
			instance.CurrEvalPose = pose;
			instance.HasCurrEvalPose = true;
			instance.UroSkipSteps = 0u;
			instance.UroEvalDivisor = activeDivisor;

			AnimPose outputPose = instance.CurrEvalPose;
			if (uro && uro->Enabled != 0 && uro->InterpolateSkippedFrames != 0 && activeDivisor > 1u
				&& instance.HasPrevEvalPose && instance.PrevEvalPose.Joints.size() == instance.CurrEvalPose.Joints.size())
			{
				const float alpha = 1.0f / static_cast<float>(activeDivisor);
				outputPose = AnimPose::Blend(instance.PrevEvalPose, instance.CurrEvalPose, alpha);
			}

			std::vector<glm::mat4> nodeWorld;
			if (!instance.Graph.BuildPaletteAndNodeWorld(model, static_cast<uint32_t>(skinIndex), outputPose, instance.Palette, nodeWorld))
			{
				instance.Palette.clear();
				instance.LastNodeWorld.clear();
				instance.HasPrevEvalPose = false;
				instance.HasCurrEvalPose = false;
				AnimationSystem::SetPalette(entity, {});
				instance.Error = "Palette build failed";
				continue;
			}

			instance.LastOutputPose = std::move(outputPose);
			instance.LastNodeWorld = nodeWorld;
			AnimationSystem::SetBoneModelMatrices(entity, std::move(nodeWorld));
			AnimationSystem::SetPalette(entity, instance.Palette);
			component.CurrentStateHash = Fnv1a32(instance.Graph.GetCurrentStateName());
			if (uro && uro->Enabled != 0)
				++uro->TotalEvaluations;
			instance.Error.clear();
		}

		IkSystem::EndFrame();
	}

	void AnimGraphSystem::SetCameraContext(const glm::vec3& cameraWorldPos, const glm::mat4* viewProj)
	{
		CameraContextState& ctx = CameraContext();
		ctx.Active = true;
		ctx.WorldPos = cameraWorldPos;
		if (viewProj)
		{
			ctx.HasViewProj = true;
			ctx.ViewProj = *viewProj;
		}
		else
		{
			ctx.HasViewProj = false;
			ctx.ViewProj = glm::mat4(1.0f);
		}
	}

	void AnimGraphSystem::ClearCameraContext()
	{
		CameraContext() = CameraContextState{};
	}

	const std::vector<glm::mat4>* AnimGraphSystem::GetPalette(entt::entity entity)
	{
		if (AnimationSystem::HasEditorPoseOverride(entity))
			return nullptr;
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
		AnimGraphSampling::Invalidate();
		found->second.Loaded = false;
		found->second.LogicalPath.clear();
		found->second.ResolvedPath.clear();
		found->second.Palette.clear();
		return true;
	}

	void AnimGraphSystem::ClearCache()
	{
		AnimGraphSampling::Invalidate();
		Instances().clear();
	}
}
