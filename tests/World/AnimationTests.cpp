//
#include "wldpch.h"
#include "World/Core/StringPool.h"

#include "World/Renderer/AnimationSystem.h"

#include "World/Asset/WModelIO.h"
#include "World/Core/WorldContext.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
	using namespace World;
	namespace fs = std::filesystem;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	bool Nearly(float left, float right, float epsilon = 1e-5f)
	{
		return std::fabs(left - right) <= epsilon;
	}

	bool NearlyVec3(const glm::vec3& left, const glm::vec3& right, float epsilon = 1e-5f)
	{
		return Nearly(left.x, right.x, epsilon) && Nearly(left.y, right.y, epsilon)
			&& Nearly(left.z, right.z, epsilon);
	}

	bool NearlyMat4(const glm::mat4& left, const glm::mat4& right, float epsilon = 1e-5f)
	{
		for (int column = 0; column < 4; ++column)
			for (int row = 0; row < 4; ++row)
				if (!Nearly(left[column][row], right[column][row], epsilon))
					return false;
		return true;
	}

	Asset::WModelAnimationChannel MakeChannel(uint32_t node,
		Asset::WModelIO::WModelAnimationPath path,
		std::vector<Asset::WModelAnimationKey> keys)
	{
		Asset::WModelAnimationChannel channel;
		channel.TargetNode = node;
		channel.Path = path;
		channel.Keys = std::move(keys);
		return channel;
	}

	Asset::WModelData MakeSkinnedModel()
	{
		Asset::WModelData model;
		model.Meta.Valid = true;
		model.Meta.ImporterVersion = 1;
		model.Meta.Scale = 1.0f;
		model.VertexLayoutId = Asset::WModelIO::kVertexLayoutSkinned;
		model.Vertices = {
			{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
			{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
			{ { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 1.0f } },
		};
		model.SkinVertices = {
			{ { 0.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f } },
			{ { 1.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f } },
			{ { 0.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f } },
		};
		model.Indices = { 0, 1, 2 };
		model.Bounds = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } };
		Asset::WModelSubmesh submesh;
		submesh.IndexOffset = 0;
		submesh.IndexCount = 3;
		submesh.MaterialSlot = -1;
		submesh.Bounds = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f } };
		model.Submeshes = { submesh };
		Asset::WModelMeshRange range;
		range.FirstSubmesh = 0;
		range.SubmeshCount = 1;
		range.SkinIndex = 0;
		model.Meshes = { range };

		Asset::WModelNode meshNode;
		meshNode.Parent = -1;
		meshNode.MeshIndex = 0;
		meshNode.Translation = { 0.0f, 3.0f, 0.0f };
		meshNode.Name = "SkinnedMeshNode";
		Asset::WModelNode jointA;
		jointA.Parent = 0;
		jointA.Name = "JointA";
		Asset::WModelNode jointB;
		jointB.Parent = 0;
		jointB.Name = "JointB";
		model.Nodes = { meshNode, jointA, jointB };

		Asset::WModelSkin skin;
		skin.Name = "TwoJointSkin";
		skin.JointNames = { "JointB", "JointA" };
		skin.JointNodes = { 2u, 1u };
		skin.JointParents = { -1, -1 };
		skin.InverseBindMatrices = { glm::mat4(1.0f), glm::mat4(1.0f) };
		skin.BindTranslations = { glm::vec3(0.0f), glm::vec3(0.0f) };
		skin.BindRotations = { glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) };
		skin.BindScales = { glm::vec3(1.0f), glm::vec3(1.0f) };
		model.Skins = { skin };

		Asset::WModelAnimation move;
		move.Name = "Move";
		move.Duration = 1.0f;
		move.Channels = {
			MakeChannel(2u, Asset::WModelIO::WModelAnimationPath::Translation, {
				{ 0.0f, { 0.0f, 0.0f, 0.0f, 0.0f } },
				{ 1.0f, { 0.0f, 1.0f, 0.0f, 0.0f } },
			}),
		};
		model.Animations = { move };
		return model;
	}

	void ComputePaletteFollowsNodeTreeAndJointIndirection()
	{
		const Asset::WModelData model = MakeSkinnedModel();
		const Asset::WModelAnimation& move = model.Animations.front();

		const std::vector<glm::mat4> atStart = AnimationSystem::ComputePalette(model, 0u, move, 0.0f);
		CHECK(atStart.size() == 2u);
		CHECK(NearlyMat4(atStart[0], glm::mat4(1.0f)));
		CHECK(NearlyMat4(atStart[1], glm::mat4(1.0f)));

		const std::vector<glm::mat4> atHalf = AnimationSystem::ComputePalette(model, 0u, move, 0.5f);
		CHECK(atHalf.size() == 2u);
		CHECK(NearlyVec3(glm::vec3(atHalf[0][3]), glm::vec3(0.0f, 0.5f, 0.0f)));
		CHECK(NearlyMat4(atHalf[1], glm::mat4(1.0f)));

		const std::vector<glm::mat4> atEnd = AnimationSystem::ComputePalette(model, 0u, move, 1.0f);
		CHECK(atEnd.size() == 2u);
		CHECK(NearlyVec3(glm::vec3(atEnd[0][3]), glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(NearlyMat4(atEnd[1], glm::mat4(1.0f)));
	}

	void AdvanceTimeHonorsSpeedLoopAndPlaying()
	{
		CHECK(Nearly(AnimationSystem::AdvanceTime(0.0f, 1.0f, 2.0f, true, true, 4.0f), 2.0f));
		CHECK(Nearly(AnimationSystem::AdvanceTime(0.0f, 0.5f, 2.0f, true, true, 1.0f), 0.0f));
		CHECK(Nearly(AnimationSystem::AdvanceTime(0.0f, 0.6f, 2.0f, true, true, 1.0f), 0.2f));
		CHECK(Nearly(AnimationSystem::AdvanceTime(0.9f, 0.5f, 1.0f, true, false, 1.0f), 1.0f));
		CHECK(Nearly(AnimationSystem::AdvanceTime(0.35f, 1.0f, 1.0f, false, true, 1.0f), 0.35f));
		CHECK(Nearly(AnimationSystem::AdvanceTime(0.0f, 2.5f, 1.0f, true, true, 0.0f), 2.5f));
		CHECK(Nearly(AnimationSystem::AdvanceTime(0.25f, std::nanf(""), 1.0f, true, true, 1.0f), 0.25f));
		CHECK(Nearly(AnimationSystem::AdvanceTime(std::nanf(""), 1.0f, 1.0f, true, true, 1.0f), 0.0f));
	}

	void ComputePaletteHandlesMissingSkinAndEmptyClips()
	{
		const Asset::WModelData model = MakeSkinnedModel();
		const Asset::WModelAnimation& move = model.Animations.front();

		CHECK(AnimationSystem::ComputePalette(model, 1u, move, 0.5f).empty());
		Asset::WModelData staticModel = model;
		staticModel.Skins.clear();
		CHECK(AnimationSystem::ComputePalette(staticModel, 0u, move, 0.5f).empty());
		Asset::WModelData noJoints = model;
		noJoints.Skins[0].JointNodes.clear();
		noJoints.Skins[0].InverseBindMatrices.clear();
		CHECK(AnimationSystem::ComputePalette(noJoints, 0u, move, 0.5f).empty());
		const Asset::WModelAnimation emptyClip;
		const std::vector<glm::mat4> bindPose = AnimationSystem::ComputePalette(model, 0u, emptyClip, 0.0f);
		CHECK(bindPose.size() == 2u);
		CHECK(NearlyMat4(bindPose[0], glm::mat4(1.0f)));
		CHECK(NearlyMat4(bindPose[1], glm::mat4(1.0f)));
	}

	void UpdateAdvancesTimeAndCachesPalette()
	{
		const fs::path root = fs::temp_directory_path() / "we-animation-tests";
		fs::remove_all(root);
		fs::create_directories(root);
		const fs::path modelFile = root / "skinned.wmodel";
		std::string error;
		CHECK(Asset::WModelIO::WriteFile(modelFile.string(), MakeSkinnedModel(), &error));

		WorldContext context;
		Scene scene(context);
		AnimationSystem::ClearCache();

		const entt::entity entity = scene.GetRegistry().create();
		SkinnedMeshRendererComponent component;
		component.Mesh.Path = StringPool::Get().InternPath(modelFile.string());
		scene.GetRegistry().emplace<SkinnedMeshRendererComponent>(entity, component);

		AnimationPlayerComponent player;
		player.PlaybackSpeed = 2.0f;
		player.Clip = AssetRef::FromPath("Move");
		scene.GetRegistry().emplace<AnimationPlayerComponent>(entity, player);

		AnimationSystem::Update(scene, 0.25f);
		CHECK(Nearly(scene.GetRegistry().get<AnimationPlayerComponent>(entity).CurrentTime, 0.5f));
		const std::vector<glm::mat4>* palette = AnimationSystem::GetPalette(entity);
		CHECK(palette != nullptr);
		if (palette)
		{
			CHECK(palette->size() == 2u);
			CHECK(NearlyVec3(glm::vec3((*palette)[0][3]), glm::vec3(0.0f, 0.5f, 0.0f)));
		}

		AnimationSystem::Update(scene, 0.25f);
		CHECK(Nearly(scene.GetRegistry().get<AnimationPlayerComponent>(entity).CurrentTime, 0.0f));
		CHECK(AnimationSystem::GetPalette(entity) != nullptr);

		scene.GetRegistry().get<AnimationPlayerComponent>(entity).Playing = 0;
		AnimationSystem::Update(scene, 1.0f);
		CHECK(Nearly(scene.GetRegistry().get<AnimationPlayerComponent>(entity).CurrentTime, 0.0f));
		const entt::entity plain = scene.GetRegistry().create();
		AnimationSystem::Update(scene, 0.1f);
		CHECK(AnimationSystem::GetPalette(plain) == nullptr);

		scene.GetRegistry().get<AnimationPlayerComponent>(entity).Playing = 1;
		scene.GetRegistry().get<AnimationPlayerComponent>(entity).Clip = AssetRef::FromPath("NoSuchClip");
		AnimationSystem::Update(scene, 0.5f);
		CHECK(Nearly(scene.GetRegistry().get<AnimationPlayerComponent>(entity).CurrentTime, 0.0f));
		CHECK(AnimationSystem::GetPalette(entity) != nullptr);

		const entt::entity broken = scene.GetRegistry().create();
		SkinnedMeshRendererComponent brokenComponent;
		brokenComponent.Mesh.Path = StringPool::Get().InternPath((root / "missing.wmodel").string());
		scene.GetRegistry().emplace<SkinnedMeshRendererComponent>(broken, brokenComponent);
		AnimationPlayerComponent brokenPlayer;
		brokenPlayer.CurrentTime = 0.25f;
		scene.GetRegistry().emplace<AnimationPlayerComponent>(broken, brokenPlayer);
		AnimationSystem::Update(scene, 0.5f);
		CHECK(AnimationSystem::GetPalette(broken) == nullptr);
		CHECK(Nearly(scene.GetRegistry().get<AnimationPlayerComponent>(broken).CurrentTime, 0.25f));

		AnimationSystem::ClearCache();
		fs::remove_all(root);
	}
}

int main()
{
	try
	{
		const std::pair<const char*, void(*)()> tests[] = {
			{ "ComputePalette follows the node tree + JointNodes indirection",
				ComputePaletteFollowsNodeTreeAndJointIndirection },
			{ "AdvanceTime honors speed / loop / playing", AdvanceTimeHonorsSpeedLoopAndPlaying },
			{ "ComputePalette handles missing skins + empty clips",
				ComputePaletteHandlesMissingSkinAndEmptyClips },
			{ "Update advances Time and caches palettes per entity", UpdateAdvancesTimeAndCachesPalette },
		};
		int failures = 0;
		for (const auto& [name, test] : tests)
		{
			try { test(); std::printf("[PASS] %s\n", name); }
			catch (const std::exception& error)
			{
				++failures;
				std::fprintf(stderr, "[FAIL] %s: %s\n", name, error.what());
			}
			catch (...)
			{
				++failures;
				std::fprintf(stderr, "[FAIL] %s: unknown exception\n", name);
			}
		}
		if (failures == 0)
			std::printf("World.Animation: all checks passed\n");
		else
			std::fprintf(stderr, "World.Animation: %d group(s) failed\n", failures);
		return failures == 0 ? 0 : 1;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Animation: fatal: %s\n", error.what());
		return 1;
	}
}
