#include "wldpch.h"

#include "World/Renderer/AnimationSystem.h"
#include "World/Core/StringPool.h"

#include "World/Renderer/Mesh.h"
#include "World/Renderer/Skinning.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Core/Thread/JobSystem.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace World
{
	namespace
	{
		std::unordered_map<entt::entity, std::vector<glm::mat4>>& Palettes()
		{
			static std::unordered_map<entt::entity, std::vector<glm::mat4>> palettes;
			return palettes;
		}

		std::unordered_map<entt::entity, std::vector<float>>& MorphWeightTable()
		{
			static std::unordered_map<entt::entity, std::vector<float>> weights;
			return weights;
		}

		std::unordered_map<entt::entity, std::vector<float>>& BaseMorphWeightTable()
		{
			static std::unordered_map<entt::entity, std::vector<float>> weights;
			return weights;
		}

		std::mutex& EditorPoseOverrideMutex()
		{
			static std::mutex mtx;
			return mtx;
		}

		std::unordered_set<entt::entity>& EditorPoseOverrides()
		{
			static std::unordered_set<entt::entity> overrides;
			return overrides;
		}

		std::unordered_map<entt::entity, std::vector<glm::mat4>>& BoneModelTable()
		{
			static std::unordered_map<entt::entity, std::vector<glm::mat4>> table;
			return table;
		}

		std::unordered_map<std::string, Asset::WSkeletonData>& SkeletonCache()
		{
			static std::unordered_map<std::string, Asset::WSkeletonData> cache;
			return cache;
		}

		const Asset::WSkeletonData* TryLoadAdjacentSkeleton(const std::string& modelPath)
		{
			if (modelPath.empty()) return nullptr;
			auto& cache = SkeletonCache();
			const auto it = cache.find(modelPath);
			if (it != cache.end())
				return it->second.Bones.empty() ? nullptr : &it->second;
			std::filesystem::path p(modelPath);
			p.replace_extension(".wskeleton");
			Asset::WSkeletonData skel;
			if (!Asset::WSkeletonIO::ReadFile(p.generic_string(), skel))
				skel.Bones.clear();
			auto [inserted, _] = cache.emplace(modelPath, std::move(skel));
			return inserted->second.Bones.empty() ? nullptr : &inserted->second;
		}


		std::unordered_set<PathId>& FailedModels()
		{
			static std::unordered_set<PathId> failed;
			return failed;
		}

		std::unordered_set<std::string>& WarnedKeys()
		{
			static std::unordered_set<std::string> warned;
			return warned;
		}

		void WarnOnce(const std::string& key, const std::string& message)
		{
			if (WarnedKeys().insert(key).second)
				WLD_CORE_WARN("{0}", message);
		}


		uint32_t SelectMeshIndex(const Asset::WModelData& model, int32_t requested)
		{
			if (requested > 0 && static_cast<size_t>(requested) < model.Meshes.size())
				return static_cast<uint32_t>(requested);
			return 0;
		}

		const Asset::WModelAnimation* SelectClip(const Asset::WModelData& model,
			const std::string& requested, const std::string& key)
		{
			if (model.Animations.empty())
				return nullptr;
			if (requested.empty())
				return &model.Animations.front();
			for (const Asset::WModelAnimation& animation : model.Animations)
				if (animation.Name == requested)
					return &animation;
			WarnOnce("anim-clip:" + key + ":" + requested,
				"clip '" + requested + "'(" + key + "): rendering with the bind pose");
			return nullptr;
		}

		glm::quat SafeNormalize(const glm::quat& value)
		{
			const float length = glm::length(value);
			if (!std::isfinite(length) || length <= 0.0f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return value / length;
		}

		constexpr size_t kParallelAnimationThreshold = 8;

		void EvaluateEntityMorphs(
			const entt::registry& registry,
			entt::entity entity,
			const Ref<Mesh>& mesh,
			const Asset::WModelAnimation* clip,
			float animTime,
			float deltaSeconds,
			std::unordered_map<entt::entity, std::vector<float>>& baseMorphTable,
			std::unordered_map<entt::entity, std::vector<float>>& morphTable)
		{
			if (!mesh || !mesh->HasMorphTargets())
				return;
			const uint32_t targetCount = std::min(mesh->GetMorphTargetCount(), Asset::WModelIO::kMaxMorphTargets);
			std::vector<float> targetWeights(targetCount, 0.0f);
			if (clip && !clip->MorphChannels.empty())
			{
				targetWeights = SampleMorphWeights(*clip, animTime, targetCount, &mesh->GetDefaultMorphWeights());
			}
			else
			{
				const auto& defs = mesh->GetDefaultMorphWeights();
				for (uint32_t i = 0; i < targetCount && i < defs.size(); ++i)
					targetWeights[i] = defs[i];
			}

			float blendSpeed = 0.0f;
			if (const MorphTargetComponent* mcProbe = registry.try_get<MorphTargetComponent>(entity))
			{
				MorphTargetComponent& mc = const_cast<MorphTargetComponent&>(*mcProbe);
				if (mc.Enabled == 0)
				{
					std::fill(targetWeights.begin(), targetWeights.end(), 0.0f);
					mc.ActiveChannelCount = 0;
					baseMorphTable[entity] = targetWeights;
					morphTable[entity] = std::move(targetWeights);
					return;
				}
				if (mc.OverrideAnimation != 0)
					std::fill(targetWeights.begin(), targetWeights.end(), 0.0f);
				for (uint32_t slot = 0; slot < 8u; ++slot)
				{
					const float w = mc.GetChannelWeight(slot);
					const uint8_t targetIdx = mc.GetChannelTargetIndex(slot);
					if (targetIdx < targetCount && (mc.OverrideAnimation != 0 || std::fabs(w) > 1e-5f))
					{
						targetWeights[targetIdx] = (mc.OverrideAnimation != 0) ? w : (targetWeights[targetIdx] + w);
					}
				}
				const float scale = std::isfinite(mc.GlobalWeightScale) ? std::clamp(mc.GlobalWeightScale, 0.0f, 4.0f) : 1.0f;
				uint8_t activeCount = 0;
				for (float& w : targetWeights)
				{
					w = std::clamp(w * scale, -2.0f, 2.0f);
					if (std::fabs(w) > 1e-4f) ++activeCount;
				}
				mc.ActiveChannelCount = activeCount;
				blendSpeed = std::isfinite(mc.BlendSpeed) ? std::max(0.0f, mc.BlendSpeed) : 0.0f;
			}

			auto& baseCurrent = baseMorphTable[entity];
			if (baseCurrent.size() != targetCount || blendSpeed <= 1e-4f || deltaSeconds <= 0.0f)
			{
				baseCurrent = std::move(targetWeights);
			}
			else
			{
				const float alpha = 1.0f - std::exp(-blendSpeed * deltaSeconds);
				for (uint32_t i = 0; i < targetCount; ++i)
					baseCurrent[i] += (targetWeights[i] - baseCurrent[i]) * alpha;
			}
			morphTable[entity] = baseCurrent;
		}
	}

	void AnimationSystem::Update(Scene& scene, float deltaSeconds)
	{
		auto& palettes = Palettes();
		for (auto it = palettes.begin(); it != palettes.end();)
		{
			if (HasEditorPoseOverride(it->first))
				++it;
			else
				it = palettes.erase(it);
		}
		if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0f)
			deltaSeconds = 0.0f;

		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		const auto view = registry.view<SkinnedMeshRendererComponent>();
		struct PaletteJob
		{
			Ref<Mesh> MeshAsset;
			entt::entity Entity = entt::null;
			const Asset::WModelData* Model = nullptr;
			uint32_t SkinIndex = 0;
			const Asset::WModelAnimation* Animation = nullptr;
			float Time = 0.0f;
		};
		std::vector<PaletteJob> jobs;
		if (const auto* storage = registry.storage<SkinnedMeshRendererComponent>())
			jobs.reserve(storage->size());
		for (const entt::entity entity : view)
		{
			if (HasEditorPoseOverride(entity))
				continue;
			const SkinnedMeshRendererComponent* probe = registry.try_get<SkinnedMeshRendererComponent>(entity);
			if (!probe)
				continue;
			SkinnedMeshRendererComponent& component = const_cast<SkinnedMeshRendererComponent&>(*probe);
			if (!component.Mesh.HasPath())
			{
				WarnOnce("anim-path:" + std::to_string(static_cast<uint32_t>(entity)),
					"SkinnedMeshRendererComponent Mesh(" + std::to_string(static_cast<uint32_t>(entity))
						+ "): skipping skeletal animation");
				continue;
			}

			const PathId key = component.Mesh.Path;
			if (FailedModels().count(key))
				continue;

			std::string loadError;
			Ref<Mesh> mesh = Mesh::LoadWModel(key, &loadError);
			const Asset::WModelData* modelPtr = mesh ? mesh->GetSkinSourceData() : nullptr;
			if (!modelPtr)
			{
				FailedModels().insert(key);
				WarnOnce(StringPool::Get().PathOf(key), "Skeletal animation model unavailable '" + StringPool::Get().PathOf(key)
					+ "': " + loadError + " (skipping skeletal animation for this entity)");
				continue;
			}
			const Asset::WModelData& model = *modelPtr;

			const uint32_t meshIndex = SelectMeshIndex(model, component.MeshIndex);
			const int32_t skinIndex = meshIndex < model.Meshes.size()
				? model.Meshes[meshIndex].SkinIndex : -1;
			if (skinIndex < 0 || static_cast<size_t>(skinIndex) >= model.Skins.size())
				continue;

			const AnimationPlayerComponent* playerProbe = registry.try_get<AnimationPlayerComponent>(entity);
			float playerTime = 0.0f;
			float playerSpeed = 1.0f;
			bool playerPlaying = true;
			bool playerLoop = true;
			std::string clipNameStr;
			if (playerProbe)
			{
				playerTime = playerProbe->CurrentTime;
				playerSpeed = playerProbe->PlaybackSpeed;
				playerPlaying = (playerProbe->Playing != 0);
				playerLoop = (playerProbe->Loop != 0);
				if (playerProbe->Clip.HasPath())
					clipNameStr = StringPool::Get().PathOf(playerProbe->Clip.Path);
			}

			const Asset::WModelAnimation* clip = SelectClip(model, clipNameStr, StringPool::Get().PathOf(key));
			static const Asset::WModelAnimation kNoAnimation;
			const Asset::WModelAnimation& animation = clip ? *clip : kNoAnimation;
			if (clip && playerProbe)
			{
				AnimationPlayerComponent& player = const_cast<AnimationPlayerComponent&>(*playerProbe);
				player.CurrentTime = AdvanceTime(playerTime, deltaSeconds, playerSpeed,
					playerPlaying, playerLoop, animation.Duration);
				playerTime = player.CurrentTime;
			}

			PaletteJob job;
			job.Entity = entity;
			job.MeshAsset = mesh;
			job.Model = &model;
			job.SkinIndex = static_cast<uint32_t>(skinIndex);
			job.Animation = clip;
			job.Time = playerTime;
			jobs.push_back(job);
		}

		static const Asset::WModelAnimation kNoAnimationForJobs;
		std::vector<std::vector<glm::mat4>> results(jobs.size());
		std::vector<std::vector<glm::mat4>> nodeWorlds(jobs.size());
		if (jobs.size() >= kParallelAnimationThreshold && JobSystem::IsRunning() && JobSystem::ParallelAllowed())
		{
			JobSystem::ParallelFor(static_cast<uint32_t>(jobs.size()), 1, [&](uint32_t index)
			{
				const PaletteJob& job = jobs[index];
				results[index] = ComputePaletteAndNodeWorld(*job.Model, job.SkinIndex,
					job.Animation != nullptr ? *job.Animation : kNoAnimationForJobs, job.Time, nodeWorlds[index]);
			});
		}
		else
		{
			for (size_t index = 0; index < jobs.size(); ++index)
			{
				const PaletteJob& job = jobs[index];
				results[index] = ComputePaletteAndNodeWorld(*job.Model, job.SkinIndex,
					job.Animation != nullptr ? *job.Animation : kNoAnimationForJobs, job.Time, nodeWorlds[index]);
			}
		}

		auto& boneModels = BoneModelTable();
		for (size_t index = 0; index < jobs.size(); ++index)
		{
			if (!results[index].empty())
				palettes.emplace(jobs[index].Entity, std::move(results[index]));
			if (!nodeWorlds[index].empty())
				boneModels[jobs[index].Entity] = std::move(nodeWorlds[index]);
		}

		auto& morphTable = MorphWeightTable();
		auto& baseMorphTable = BaseMorphWeightTable();
		std::unordered_set<entt::entity> visitedMorphEntities;

		for (const PaletteJob& job : jobs)
		{
			if (job.MeshAsset && job.MeshAsset->HasMorphTargets())
			{
				visitedMorphEntities.insert(job.Entity);
				EvaluateEntityMorphs(registry, job.Entity, job.MeshAsset, job.Animation, job.Time,
					deltaSeconds, baseMorphTable, morphTable);
			}
		}

		for (const entt::entity entity : registry.view<MorphTargetComponent>())
		{
			if (visitedMorphEntities.count(entity))
				continue;
			Ref<Mesh> mesh;
			if (const auto* smr = registry.try_get<SkinnedMeshRendererComponent>(entity); smr && smr->Mesh.HasPath())
				mesh = Mesh::LoadWModel(smr->Mesh.Path);
			else if (const auto* mr = registry.try_get<MeshRendererComponent>(entity); mr && mr->Mesh.HasPath())
				mesh = Mesh::LoadWModel(mr->Mesh.Path);
			if (!mesh || !mesh->HasMorphTargets())
				continue;
			const Asset::WModelAnimation* clip = nullptr;
			float animTime = 0.0f;
			if (const Asset::WModelData* modelPtr = mesh->GetSkinSourceData(); modelPtr && !modelPtr->Animations.empty())
			{
				if (const auto* player = registry.try_get<AnimationPlayerComponent>(entity))
				{
					const std::string clipName = player->Clip.HasPath() ? StringPool::Get().PathOf(player->Clip.Path) : std::string();
					clip = SelectClip(*modelPtr, clipName, mesh->GetDesc().DebugName);
					if (clip)
					{
						auto& mutPlayer = const_cast<AnimationPlayerComponent&>(*player);
						mutPlayer.CurrentTime = AdvanceTime(mutPlayer.CurrentTime, deltaSeconds,
							mutPlayer.PlaybackSpeed, mutPlayer.Playing != 0, mutPlayer.Loop != 0, clip->Duration);
						animTime = mutPlayer.CurrentTime;
					}
				}
			}
			visitedMorphEntities.insert(entity);
			EvaluateEntityMorphs(registry, entity, mesh, clip, animTime, deltaSeconds, baseMorphTable, morphTable);
		}
	}

	void AnimationSystem::UpdateMorphTargets(Scene& scene, float deltaSeconds)
	{
		if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0f)
			deltaSeconds = 0.0f;

		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		auto& morphTable = MorphWeightTable();
		auto& baseMorphTable = BaseMorphWeightTable();
		std::unordered_set<entt::entity> visitedMorphEntities;

		for (const entt::entity entity : registry.view<MorphTargetComponent>())
		{
			Ref<Mesh> mesh;
			const bool hasSkinned = registry.all_of<SkinnedMeshRendererComponent>(entity);
			if (const auto* smr = registry.try_get<SkinnedMeshRendererComponent>(entity); smr && smr->Mesh.HasPath())
				mesh = Mesh::LoadWModel(smr->Mesh.Path);
			else if (const auto* mr = registry.try_get<MeshRendererComponent>(entity); mr && mr->Mesh.HasPath())
				mesh = Mesh::LoadWModel(mr->Mesh.Path);
			if (!mesh || !mesh->HasMorphTargets())
			{
				auto& mc = const_cast<MorphTargetComponent&>(registry.get<MorphTargetComponent>(entity));
				mc.ActiveChannelCount = 0;
				baseMorphTable.erase(entity);
				continue;
			}

			const Asset::WModelAnimation* clip = nullptr;
			float animTime = 0.0f;
			if (const Asset::WModelData* modelPtr = mesh->GetSkinSourceData(); modelPtr && !modelPtr->Animations.empty())
			{
				if (const auto* player = registry.try_get<AnimationPlayerComponent>(entity))
				{
					const std::string clipName = player->Clip.HasPath() ? StringPool::Get().PathOf(player->Clip.Path) : std::string();
					clip = SelectClip(*modelPtr, clipName, mesh->GetDesc().DebugName);
					if (clip)
					{
						if (!hasSkinned)
						{
							auto& mutPlayer = const_cast<AnimationPlayerComponent&>(*player);
							mutPlayer.CurrentTime = AdvanceTime(mutPlayer.CurrentTime, deltaSeconds,
								mutPlayer.PlaybackSpeed, mutPlayer.Playing != 0, mutPlayer.Loop != 0, clip->Duration);
						}
						animTime = player->CurrentTime;
					}
				}
			}
			visitedMorphEntities.insert(entity);
			EvaluateEntityMorphs(registry, entity, mesh, clip, animTime, deltaSeconds, baseMorphTable, morphTable);
		}

		for (const entt::entity entity : registry.view<AnimationPlayerComponent>())
		{
			if (visitedMorphEntities.count(entity))
				continue;
			Ref<Mesh> mesh;
			const bool hasSkinned = registry.all_of<SkinnedMeshRendererComponent>(entity);
			if (const auto* smr = registry.try_get<SkinnedMeshRendererComponent>(entity); smr && smr->Mesh.HasPath())
				mesh = Mesh::LoadWModel(smr->Mesh.Path);
			else if (const auto* mr = registry.try_get<MeshRendererComponent>(entity); mr && mr->Mesh.HasPath())
				mesh = Mesh::LoadWModel(mr->Mesh.Path);
			if (!mesh || !mesh->HasMorphTargets())
				continue;
			const Asset::WModelData* modelPtr = mesh->GetSkinSourceData();
			if (!modelPtr || modelPtr->Animations.empty())
				continue;
			const auto& player = registry.get<AnimationPlayerComponent>(entity);
			const std::string clipName = player.Clip.HasPath() ? StringPool::Get().PathOf(player.Clip.Path) : std::string();
			const Asset::WModelAnimation* clip = SelectClip(*modelPtr, clipName, mesh->GetDesc().DebugName);
			if (!clip || clip->MorphChannels.empty())
				continue;
			if (!hasSkinned)
			{
				auto& mutPlayer = const_cast<AnimationPlayerComponent&>(player);
				mutPlayer.CurrentTime = AdvanceTime(mutPlayer.CurrentTime, deltaSeconds,
					mutPlayer.PlaybackSpeed, mutPlayer.Playing != 0, mutPlayer.Loop != 0, clip->Duration);
			}
			visitedMorphEntities.insert(entity);
			EvaluateEntityMorphs(registry, entity, mesh, clip, player.CurrentTime, deltaSeconds, baseMorphTable, morphTable);
		}

		for (auto it = baseMorphTable.begin(); it != baseMorphTable.end();)
		{
			if (visitedMorphEntities.count(it->first))
			{
				++it;
				continue;
			}
			if (!registry.valid(it->first) || !registry.all_of<PoseSpaceDeformerComponent>(it->first))
				morphTable.erase(it->first);
			it = baseMorphTable.erase(it);
		}
	}

	const std::vector<glm::mat4>* AnimationSystem::GetPalette(entt::entity entity)
	{
		const auto& palettes = Palettes();
		const auto found = palettes.find(entity);
		return found == palettes.end() ? nullptr : &found->second;
	}

	std::vector<glm::mat4> AnimationSystem::ComputePalette(const Asset::WModelData& model,
		uint32_t skinIndex, const Asset::WModelAnimation& animation, float time)
	{
		std::vector<glm::mat4> dummyNodeWorld;
		return ComputePaletteAndNodeWorld(model, skinIndex, animation, time, dummyNodeWorld);
	}

	std::vector<glm::mat4> AnimationSystem::ComputePaletteAndNodeWorld(const Asset::WModelData& model,
		uint32_t skinIndex, const Asset::WModelAnimation& animation, float time,
		std::vector<glm::mat4>& outNodeWorld)
	{
		outNodeWorld.clear();
		if (static_cast<size_t>(skinIndex) >= model.Skins.size())
			return {};
		const Asset::WModelSkin& skin = model.Skins[skinIndex];
		if (skin.JointNodes.empty() || skin.InverseBindMatrices.size() < skin.JointNodes.size())
			return {};

		const size_t nodeCount = model.Nodes.size();
		std::vector<glm::vec3> translations(nodeCount);
		std::vector<glm::quat> rotations(nodeCount);
		std::vector<glm::vec3> scales(nodeCount);
		for (size_t index = 0; index < nodeCount; ++index)
		{
			translations[index] = model.Nodes[index].Translation;
			rotations[index] = model.Nodes[index].Rotation;
			scales[index] = model.Nodes[index].Scale;
		}

		for (const AnimationSample& sample : SampleAnimation(animation, time))
		{
			if (static_cast<size_t>(sample.Node) >= nodeCount)
				continue;
			switch (sample.Path)
			{
			case Asset::WModelIO::WModelAnimationPath::Translation:
				translations[sample.Node] = glm::vec3(sample.Value);
				break;
			case Asset::WModelIO::WModelAnimationPath::Rotation:
				rotations[sample.Node] = SafeNormalize(
					glm::quat(sample.Value.w, sample.Value.x, sample.Value.y, sample.Value.z));
				break;
			case Asset::WModelIO::WModelAnimationPath::Scale:
				scales[sample.Node] = glm::vec3(sample.Value);
				break;
			}
		}

		std::vector<glm::mat4> nodeWorld(nodeCount, glm::mat4(1.0f));
		std::vector<uint8_t> state(nodeCount, 0);
		const auto localMatrix = [&](size_t index)
		{
			return glm::translate(glm::mat4(1.0f), translations[index])
				* glm::mat4_cast(rotations[index])
				* glm::scale(glm::mat4(1.0f), scales[index]);
		};
		std::function<glm::mat4(size_t)> resolve = [&](size_t index) -> glm::mat4
		{
			if (state[index] == 2)
				return nodeWorld[index];
			if (state[index] == 1)
				return glm::mat4(1.0f);
			state[index] = 1;
			glm::mat4 parentWorld(1.0f);
			const int32_t parent = model.Nodes[index].Parent;
			if (parent >= 0 && static_cast<size_t>(parent) < nodeCount && static_cast<size_t>(parent) != index)
				parentWorld = resolve(static_cast<size_t>(parent));
			nodeWorld[index] = parentWorld * localMatrix(index);
			state[index] = 2;
			return nodeWorld[index];
		};
		for (size_t index = 0; index < nodeCount; ++index)
			resolve(index);

		glm::mat4 meshWorld(1.0f);
		for (size_t index = 0; index < nodeCount; ++index)
		{
			const int32_t meshIndex = model.Nodes[index].MeshIndex;
			if (meshIndex < 0 || static_cast<size_t>(meshIndex) >= model.Meshes.size())
				continue;
			if (model.Meshes[static_cast<size_t>(meshIndex)].SkinIndex != static_cast<int32_t>(skinIndex))
				continue;
			meshWorld = nodeWorld[index];
			break;
		}

		outNodeWorld = nodeWorld;
		return BuildJointMatrices(skin, nodeWorld, meshWorld);
	}

	float AnimationSystem::AdvanceTime(float time, float deltaSeconds, float speed, bool playing,
		bool loop, float duration)
	{
		if (!std::isfinite(time) || time < 0.0f)
			time = 0.0f;
		if (!playing || !std::isfinite(deltaSeconds) || !std::isfinite(speed))
			return time;

		const float step = deltaSeconds * speed;
		if (step == 0.0f)
			return time;
		float next = time + step;
		if (!std::isfinite(next))
			return time;

		if (duration > 0.0f)
		{
			if (loop)
			{
				next = std::fmod(next, duration);
				if (next < 0.0f)
					next += duration;
			}
			else
			{
				next = std::min(next, duration);
				if (next < 0.0f)
					next = 0.0f;
			}
		}
		return next;
	}

	void AnimationSystem::SetPalette(entt::entity entity, std::vector<glm::mat4> palette)
	{
		Palettes()[entity] = std::move(palette);
	}

	const std::vector<float>* AnimationSystem::GetMorphWeights(entt::entity entity)
	{
		const auto& table = MorphWeightTable();
		const auto found = table.find(entity);
		return (found == table.end() || found->second.empty()) ? nullptr : &found->second;
	}

	float AnimationSystem::GetBaseMorphWeight(entt::entity entity, uint32_t targetIndex)
	{
		const auto& table = BaseMorphWeightTable();
		const auto found = table.find(entity);
		if (found == table.end() || targetIndex >= found->second.size())
			return 0.0f;
		return found->second[targetIndex];
	}

	void AnimationSystem::SetMorphWeights(entt::entity entity, std::vector<float> weights)
	{
		if (weights.empty())
			MorphWeightTable().erase(entity);
		else
			MorphWeightTable()[entity] = std::move(weights);
	}

	void AnimationSystem::SetMorphWeight(entt::entity entity, uint32_t targetIndex, float weight)
	{
		if (targetIndex >= Asset::WModelIO::kMaxMorphTargets)
			return;
		auto& weights = MorphWeightTable()[entity];
		if (weights.size() <= targetIndex)
			weights.resize(targetIndex + 1u, 0.0f);
		weights[targetIndex] = std::clamp(weight, -2.0f, 2.0f);
	}

	void AnimationSystem::SetEditorPoseOverride(entt::entity entity, bool active)
	{
		if (entity == entt::null)
			return;
		std::lock_guard<std::mutex> lock(EditorPoseOverrideMutex());
		auto& overrides = EditorPoseOverrides();
		if (active)
			overrides.insert(entity);
		else
			overrides.erase(entity);
	}

	bool AnimationSystem::HasEditorPoseOverride(entt::entity entity)
	{
		if (entity == entt::null)
			return false;
		std::lock_guard<std::mutex> lock(EditorPoseOverrideMutex());
		return EditorPoseOverrides().count(entity) > 0u;
	}

	void AnimationSystem::ClearEditorPoseOverrides()
	{
		std::lock_guard<std::mutex> lock(EditorPoseOverrideMutex());
		EditorPoseOverrides().clear();
	}

	void AnimationSystem::SetBoneModelMatrices(entt::entity entity, std::vector<glm::mat4> nodeModelMatrices)
	{
		if (nodeModelMatrices.empty())
			BoneModelTable().erase(entity);
		else
			BoneModelTable()[entity] = std::move(nodeModelMatrices);
	}

	const std::vector<glm::mat4>* AnimationSystem::GetBoneModelMatrices(entt::entity entity)
	{
		const auto& table = BoneModelTable();
		const auto it = table.find(entity);
		return (it == table.end() || it->second.empty()) ? nullptr : &it->second;
	}

	bool AnimationSystem::TryGetBoneOrSocketWorldMatrix(const Scene& scene, entt::entity targetEntity,
		const std::string& boneOrSocketName, glm::mat4& outWorldMatrix,
		const Asset::WSkeletonData* optionalSkeleton)
	{
		if (boneOrSocketName.empty()) return false;
		const entt::registry& registry = scene.GetRegistry();
		if (!registry.valid(targetEntity)) return false;

		const auto* smr = registry.try_get<SkinnedMeshRendererComponent>(targetEntity);
		if (!smr || !smr->Mesh.HasPath()) return false;
		const std::string modelPath = StringPool::Get().PathOf(smr->Mesh.Path);
		Ref<Mesh> mesh = Mesh::LoadWModel(smr->Mesh.Path);
		const Asset::WModelData* modelPtr = mesh ? mesh->GetSkinSourceData() : nullptr;
		if (!modelPtr || modelPtr->Nodes.empty()) return false;
		const Asset::WModelData& model = *modelPtr;

		glm::mat4 entityWorld(1.0f);
		if (const auto* wt = registry.try_get<WorldTransformComponent>(targetEntity))
			entityWorld = wt->Matrix;
		else if (const auto* xf = registry.try_get<TransformComponent>(targetEntity))
			entityWorld = xf->GetLocalMatrix();

		const Asset::WSkeletonData* skel = optionalSkeleton ? optionalSkeleton : TryLoadAdjacentSkeleton(modelPath);
		std::string lookupBoneName = boneOrSocketName;
		glm::mat4 socketRel(1.0f);
		if (skel)
		{
			const int32_t sIdx = skel->FindSocketIndex(boneOrSocketName);
			if (sIdx >= 0 && static_cast<size_t>(sIdx) < skel->Sockets.size())
			{
				const Asset::SkeletonSocket& sock = skel->Sockets[static_cast<size_t>(sIdx)];
				socketRel = sock.RelativeTransform.ToMatrix();
				if (sock.BoneIndex >= 0 && static_cast<size_t>(sock.BoneIndex) < skel->Bones.size())
					lookupBoneName = skel->Bones[static_cast<size_t>(sock.BoneIndex)].NameStr;
			}
		}

		int32_t nodeIdx = -1;
		for (size_t i = 0; i < model.Nodes.size(); ++i)
		{
			if (model.Nodes[i].Name == lookupBoneName) { nodeIdx = static_cast<int32_t>(i); break; }
		}
		if (nodeIdx < 0)
		{
			auto toLower = [](const std::string& s) {
				std::string r = s;
				for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				return r;
			};
			const std::string needle = toLower(lookupBoneName);
			for (size_t i = 0; i < model.Nodes.size(); ++i)
			{
				if (toLower(model.Nodes[i].Name) == needle) { nodeIdx = static_cast<int32_t>(i); break; }
			}
		}
		if (nodeIdx < 0) return false;

		glm::mat4 nodeModel(1.0f);
		if (const auto* cached = GetBoneModelMatrices(targetEntity);
			cached && static_cast<size_t>(nodeIdx) < cached->size())
		{
			nodeModel = (*cached)[static_cast<size_t>(nodeIdx)];
		}
		else
		{
			// Fallback to bind pose hierarchy
			std::vector<int32_t> chain;
			int32_t cur = nodeIdx;
			while (cur >= 0 && static_cast<size_t>(cur) < model.Nodes.size() && chain.size() <= model.Nodes.size())
			{
				chain.push_back(cur);
				cur = model.Nodes[static_cast<size_t>(cur)].Parent;
			}
			for (auto it = chain.rbegin(); it != chain.rend(); ++it)
			{
				const auto& n = model.Nodes[static_cast<size_t>(*it)];
				nodeModel = nodeModel * glm::translate(glm::mat4(1.0f), n.Translation)
					* glm::mat4_cast(SafeNormalize(n.Rotation))
					* glm::scale(glm::mat4(1.0f), n.Scale);
			}
		}

		outWorldMatrix = entityWorld * nodeModel * socketRel;
		return true;
	}

	void AnimationSystem::UpdateSocketAttachments(Scene& scene)
	{
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		const auto view = registry.view<BoneSocketAttachmentComponent, TransformComponent>();
		if (view.begin() == view.end())
			return;

		std::unordered_map<uint64_t, entt::entity> uuidLookup;
		for (const entt::entity e : registry.view<UUIDComponent>())
			uuidLookup[static_cast<uint64_t>(registry.get<UUIDComponent>(e).ID)] = e;

		for (const entt::entity entity : view)
		{
			auto& attach = const_cast<BoneSocketAttachmentComponent&>(registry.get<BoneSocketAttachmentComponent>(entity));
			attach.AttachedValid = 0;
			if (attach.Enabled == 0 || !attach.SocketOrBoneName.IsValid())
				continue;

			entt::entity target = entt::null;
			if (attach.TargetEntityUuid != 0)
			{
				const auto it = uuidLookup.find(attach.TargetEntityUuid);
				if (it != uuidLookup.end()) target = it->second;
			}
			else if (const auto* hc = registry.try_get<HierarchyComponent>(entity); hc && hc->Parent != entt::null)
			{
				target = hc->Parent;
			}
			if (target == entt::null || target == entity || !registry.valid(target))
				continue;

			const std::string& socketName = StringPool::Get().NameOf(attach.SocketOrBoneName);
			glm::mat4 socketWorld(1.0f);
			if (!TryGetBoneOrSocketWorldMatrix(scene, target, socketName, socketWorld))
				continue;

			// Decompose socketWorld to clean TRS
			const glm::vec3 sockPos(socketWorld[3]);
			glm::vec3 c0(socketWorld[0]), c1(socketWorld[1]), c2(socketWorld[2]);
			const glm::vec3 sockScale(
				std::max(glm::length(c0), 1e-6f),
				std::max(glm::length(c1), 1e-6f),
				std::max(glm::length(c2), 1e-6f));
			const glm::mat3 rotMat(c0 / sockScale.x, c1 / sockScale.y, c2 / sockScale.z);
			const glm::quat sockRot = SafeNormalize(glm::quat_cast(rotMat));

			const glm::quat localRot = SafeNormalize(glm::quat(glm::radians(attach.LocalRotationEulerDeg)));
			const glm::vec3 appliedScale = (attach.InheritScale != 0) ? (sockScale * attach.LocalScale) : attach.LocalScale;
			const glm::vec3 finalPos = sockPos + sockRot * (attach.LocalPositionOffset * (attach.InheritScale != 0 ? sockScale : glm::vec3(1.0f)));
			const glm::quat finalRot = SafeNormalize(sockRot * localRot);

			auto& xf = const_cast<TransformComponent&>(registry.get<TransformComponent>(entity));
			const float w = std::clamp(attach.BlendWeight, 0.0f, 1.0f);
			xf.Location = glm::mix(xf.Location, finalPos, w);
			xf.Rotation = SafeNormalize(glm::slerp(SafeNormalize(xf.Rotation), finalRot, w));
			xf.Scale = glm::mix(xf.Scale, appliedScale, w);
			if (const auto* wt = registry.try_get<WorldTransformComponent>(entity))
				const_cast<WorldTransformComponent*>(wt)->Matrix = xf.GetLocalMatrix();
			attach.AttachedValid = 1;
		}
	}

	void AnimationSystem::ClearCache()
	{
		FailedModels().clear();
		WarnedKeys().clear();
		Palettes().clear();
		MorphWeightTable().clear();
		BaseMorphWeightTable().clear();
		BoneModelTable().clear();
		SkeletonCache().clear();
		ClearEditorPoseOverrides();
	}
}
