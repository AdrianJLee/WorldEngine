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

		constexpr size_t kParallelAnimationThreshold = 32;
	}

	void AnimationSystem::Update(Scene& scene, float deltaSeconds)
	{
		auto& palettes = Palettes();
		palettes.clear();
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
		if (jobs.size() >= kParallelAnimationThreshold && JobSystem::IsRunning() && JobSystem::ParallelAllowed())
		{
			JobSystem::ParallelFor(static_cast<uint32_t>(jobs.size()), 1, [&](uint32_t index)
			{
				const PaletteJob& job = jobs[index];
				results[index] = ComputePalette(*job.Model, job.SkinIndex,
					job.Animation != nullptr ? *job.Animation : kNoAnimationForJobs, job.Time);
			});
		}
		else
		{
			for (size_t index = 0; index < jobs.size(); ++index)
			{
				const PaletteJob& job = jobs[index];
				results[index] = ComputePalette(*job.Model, job.SkinIndex,
					job.Animation != nullptr ? *job.Animation : kNoAnimationForJobs, job.Time);
			}
		}

		for (size_t index = 0; index < jobs.size(); ++index)
		{
			if (!results[index].empty())
				palettes.emplace(jobs[index].Entity, std::move(results[index]));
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

	void AnimationSystem::ClearCache()
	{
		FailedModels().clear();
		WarnedKeys().clear();
		Palettes().clear();
	}
}
