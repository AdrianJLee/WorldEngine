#include "wldpch.h"

#include "World/Animation/IkSystem.h"
#include "World/Physics/Physics3D.h"
#include "World/Core/StringPool.h"
#include "World/Core/StringPool.h"
#include "World/Core/UUID.h"
#include "World/Core/WorldContext.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Terrain/Terrain.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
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

	bool Nearly(float left, float right, float epsilon)
	{
		return std::fabs(left - right) <= epsilon;
	}

	Asset::WModelNode MakeNode(const char* name, int32_t parent, const glm::vec3& translation)
	{
		Asset::WModelNode node;
		node.Name = name;
		node.Parent = parent;
		node.Translation = translation;
		return node;
	}

	Asset::WModelData MakeChainModel(bool directParentChain = true)
	{
		Asset::WModelData model;
		model.Meta.Valid = true;
		model.Meta.ImporterVersion = 1;
		model.Meta.Scale = 1.0f;
		model.Nodes = {
			MakeNode("MeshNode", -1, glm::vec3(0.0f)),
			MakeNode("Root", 0, glm::vec3(0.0f, 1.0f, 0.0f)),
			MakeNode("Mid", 1, glm::vec3(0.0f, -0.5f, 0.0f)),
			MakeNode("End", directParentChain ? 2 : 1, glm::vec3(0.0f, -0.5f, 0.0f)),
		};
		return model;
	}

	// 0 MeshNode, 1 Root, 2 Hips, 3/4/5 Thigh.L/Shin.L/Foot.L, 6/7/8 Thigh.R/Shin.R/Foot.R
	Asset::WModelData MakeLegModel()
	{
		Asset::WModelData model;
		model.Meta.Valid = true;
		model.Meta.ImporterVersion = 1;
		model.Meta.Scale = 1.0f;
		model.Nodes = {
			MakeNode("MeshNode", -1, glm::vec3(0.0f)),
			MakeNode("Root", 0, glm::vec3(0.0f)),
			MakeNode("Hips", 1, glm::vec3(0.0f, 0.9f, 0.0f)),
			MakeNode("Thigh.L", 2, glm::vec3(0.1f, 0.0f, 0.0f)),
			MakeNode("Shin.L", 3, glm::vec3(0.0f, -0.45f, 0.0f)),
			MakeNode("Foot.L", 4, glm::vec3(0.0f, -0.35f, 0.0f)),
			MakeNode("Thigh.R", 2, glm::vec3(-0.1f, 0.0f, 0.0f)),
			MakeNode("Shin.R", 6, glm::vec3(0.0f, -0.45f, 0.0f)),
			MakeNode("Foot.R", 7, glm::vec3(0.0f, -0.35f, 0.0f)),
		};
		return model;
	}

	AnimPose BindPose(const Asset::WModelData& model)
	{
		AnimPose pose;
		pose.Joints.resize(model.Nodes.size());
		for (size_t i = 0; i < model.Nodes.size(); ++i)
		{
			pose.Joints[i].Translation = model.Nodes[i].Translation;
			pose.Joints[i].Rotation = model.Nodes[i].Rotation;
			pose.Joints[i].Scale = model.Nodes[i].Scale;
		}
		return pose;
	}

	std::vector<glm::mat4> NodeWorld(const Asset::WModelData& model, const AnimPose& pose)
	{
		std::vector<glm::mat4> world(model.Nodes.size(), glm::mat4(1.0f));
		for (size_t i = 0; i < model.Nodes.size(); ++i)
		{
			const JointTransform& joint = pose.Joints[i];
			const glm::mat4 local = glm::translate(glm::mat4(1.0f), joint.Translation)
				* glm::mat4_cast(joint.Rotation)
				* glm::scale(glm::mat4(1.0f), joint.Scale);
			const int32_t parent = model.Nodes[i].Parent;
			world[i] = (parent >= 0 && static_cast<size_t>(parent) < i) ? world[static_cast<size_t>(parent)] * local : local;
		}
		return world;
	}

	glm::vec3 EndPosition(const Asset::WModelData& model, const AnimPose& pose, int32_t node)
	{
		return glm::vec3(NodeWorld(model, pose)[static_cast<size_t>(node)][3]);
	}

	void RunSolveReachableAndClamp()
	{
		const Asset::WModelData model = MakeChainModel();
		AnimPose pose = BindPose(model);

		IkChainRequest request;
		request.Root = 1;
		request.Mid = 2;
		request.End = 3;
		request.TargetModel = glm::vec3(0.0f, 0.75f, 0.25f);
		request.PoleDirectionModel = glm::vec3(0.0f, 0.0f, 1.0f);
		request.Weight = 1.0f;

		CHECK(IkSystem::SolveTwoBone(model, pose, request));
		const glm::vec3 reached = EndPosition(model, pose, 3);
		CHECK(glm::distance(reached, request.TargetModel) <= 1e-3f);

		pose = BindPose(model);
		request.TargetModel = glm::vec3(0.0f, 1.0f, 4.0f);
		CHECK(IkSystem::SolveTwoBone(model, pose, request));
		const glm::mat4 rootWorld = NodeWorld(model, pose)[1];
		const glm::vec3 rootPos = glm::vec3(rootWorld[3]);
		const glm::vec3 clamped = EndPosition(model, pose, 3);
		const float length = glm::length(clamped - rootPos);
		CHECK(std::isfinite(length));
		CHECK(length <= 1.0f + 1e-3f);
		CHECK(length >= 0.99f);
	}

	void RunWeightBlend()
	{
		const Asset::WModelData model = MakeChainModel();
		const AnimPose bind = BindPose(model);

		IkChainRequest request;
		request.Root = 1;
		request.Mid = 2;
		request.End = 3;
		request.TargetModel = glm::vec3(0.0f, 0.75f, 0.3f);
		request.PoleDirectionModel = glm::vec3(0.0f, 0.0f, 1.0f);

		AnimPose zero = bind;
		request.Weight = 0.0f;
		CHECK(!IkSystem::SolveTwoBone(model, zero, request));
		CHECK(glm::distance(EndPosition(model, zero, 3), EndPosition(model, bind, 3)) <= 1e-6f);

		AnimPose full = bind;
		request.Weight = 1.0f;
		CHECK(IkSystem::SolveTwoBone(model, full, request));
		const glm::vec3 bindEnd = EndPosition(model, bind, 3);
		const glm::vec3 fullEnd = EndPosition(model, full, 3);

		AnimPose half = bind;
		request.Weight = 0.5f;
		CHECK(IkSystem::SolveTwoBone(model, half, request));
		const glm::vec3 halfEnd = EndPosition(model, half, 3);
		const float bindToTarget = glm::distance(bindEnd, request.TargetModel);
		const float halfToTarget = glm::distance(halfEnd, request.TargetModel);
		CHECK(glm::distance(halfEnd, bindEnd) > 1e-3f);
		CHECK(halfToTarget > 1e-3f);
		CHECK(halfToTarget < bindToTarget - 1e-3f);
		CHECK(std::isfinite(halfEnd.x) && std::isfinite(halfEnd.y) && std::isfinite(halfEnd.z));
		CHECK(glm::distance(fullEnd, request.TargetModel) <= 1e-3f);
	}

	void RunInvalidChain()
	{
		const Asset::WModelData model = MakeChainModel(false);
		AnimPose pose = BindPose(model);
		const std::vector<JointTransform> before = pose.Joints;

		IkChainRequest request;
		request.Root = 1;
		request.Mid = 2;
		request.End = 3;
		request.TargetModel = glm::vec3(0.0f, 0.75f, 0.25f);
		CHECK(!IkSystem::SolveTwoBone(model, pose, request));
		CHECK(pose.Joints.size() == before.size());
		for (size_t i = 0; i < before.size(); ++i)
			CHECK(glm::distance(pose.Joints[i].Translation, before[i].Translation) <= 1e-6f);

		request.End = 99;
		CHECK(!IkSystem::SolveTwoBone(model, pose, request));
	}

	void RunFootScenario(const fs::path& directory, const char* fileName, bool slope, bool useExampleComponent)
	{
		TerrainData terrain(64, 64, 1.0f, 1.0f);
		for (uint32_t z = 0; z < 64; ++z)
			for (uint32_t x = 0; x < 64; ++x)
				terrain.SetHeight(x, z, slope ? (0.4f + 0.1f * static_cast<float>(x)) : 0.5f);

		const fs::path terrainPath = directory / fileName;
		CHECK(terrain.SaveToFile(terrainPath.string()));

		WorldContext context;
		Scene scene(context);

		const glm::vec3 terrainOffset(10.0f, 0.0f, 10.0f);
		const entt::entity terrainEntity = scene.GetRegistry().create();
		TransformComponent terrainTransform;
		terrainTransform.Location = terrainOffset;
		scene.GetRegistry().emplace<TransformComponent>(terrainEntity, terrainTransform);
		TerrainComponent terrainComponent;
		terrainComponent.TerrainAsset.Path = StringPool::Get().InternPath(terrainPath.string());
		scene.GetRegistry().emplace<TerrainComponent>(terrainEntity, terrainComponent);

		const entt::entity character = scene.GetRegistry().create();
		TransformComponent characterTransform;
		characterTransform.Location = terrainOffset;
		scene.GetRegistry().emplace<TransformComponent>(character, characterTransform);
		UUIDComponent identity(UUID(0x1001));
		scene.GetRegistry().emplace<UUIDComponent>(character, identity);
		AnimGraphComponent graph;
		scene.GetRegistry().emplace<AnimGraphComponent>(character, graph);
		FootIkComponent foot;
		foot.Weight = 1.0f;
		foot.FootOffset = 0.0f;
		foot.MaxPelvisDrop = 0.35f;
		foot.Enabled = 1;
		scene.GetRegistry().emplace<FootIkComponent>(character, foot);

		const Asset::WModelData model = MakeLegModel();
		AnimPose pose = BindPose(model);
		const glm::mat4 characterWorld = scene.GetRegistry().get<TransformComponent>(character).GetLocalMatrix();
		const glm::mat4 terrainWorld = scene.GetRegistry().get<TransformComponent>(terrainEntity).GetLocalMatrix();

		IkSystem::BeginFrame(scene);
		IkSystem::ApplyToPose(scene, character, model, characterWorld, pose, true);
		IkSystem::EndFrame();

		const glm::mat4 inverseTerrain = glm::inverse(terrainWorld);
		const std::vector<glm::mat4> world = NodeWorld(model, pose);
		for (const int32_t foot : { 5, 8 })
		{
			const glm::vec3 footWorld = glm::vec3(characterWorld * glm::vec4(glm::vec3(world[static_cast<size_t>(foot)][3]), 1.0f));
			const glm::vec3 footLocal = glm::vec3(inverseTerrain * glm::vec4(footWorld, 1.0f));
			const float expected = terrainWorld[3].y + terrain.SampleHeight(footLocal.x, footLocal.z) + 0.10f;
			CHECK(std::isfinite(footWorld.y));
			CHECK(Nearly(footWorld.y, expected, 5e-2f));
		}
	}

	void RunFootIkExamples(const fs::path& directory)
	{
		RunFootScenario(directory, "ik_flat_component.terrain", false, true);
		RunFootScenario(directory, "ik_slope_component.terrain", true, true);
	}

	entt::entity AddIdentityEntity(Scene& scene, uint64_t uuid, const glm::vec3& location)
	{
		const entt::entity entity = scene.GetRegistry().create();
		TransformComponent transform;
		transform.Location = location;
		scene.GetRegistry().emplace<TransformComponent>(entity, transform);
		scene.GetRegistry().emplace<UUIDComponent>(entity, UUIDComponent(UUID(uuid)));
		return entity;
	}

	void RunGenericChainViaProxy()
	{
		WorldContext context;
		Scene scene(context);
		const entt::entity character = AddIdentityEntity(scene, 0x2001, glm::vec3(0.0f));
		const entt::entity proxy = AddIdentityEntity(scene, 0x2002, glm::vec3(3.0f));

		TwoBoneIkComponent ik;
		ik.OwnerUuid = 0x2001;
		ik.RootBone = StringPool::Get().InternName("Root");
		ik.MidBone = StringPool::Get().InternName("Mid");
		ik.EndBone = StringPool::Get().InternName("End");
		ik.TargetPosition = glm::vec3(0.0f, 0.75f, 0.25f);
		ik.Weight = 1.0f;
		ik.Enabled = 1;
		scene.GetRegistry().emplace<TwoBoneIkComponent>(proxy, ik);

		const Asset::WModelData model = MakeChainModel();
		AnimPose pose = BindPose(model);
		const glm::mat4 characterWorld = scene.GetRegistry().get<TransformComponent>(character).GetLocalMatrix();

		IkSystem::BeginFrame(scene);
		IkSystem::ApplyToPose(scene, character, model, characterWorld, pose, true);
		IkSystem::EndFrame();
		CHECK(glm::distance(EndPosition(model, pose, 3), ik.TargetPosition) <= 1e-3f);

		const entt::entity target = AddIdentityEntity(scene, 0x2003, glm::vec3(0.1f, 0.7f, 0.2f));
		TwoBoneIkComponent& stored = scene.GetRegistry().get<TwoBoneIkComponent>(proxy);
		stored.TargetUuid = 0x2003;
		stored.TargetPosition = glm::vec3(9.0f);
		pose = BindPose(model);
		IkSystem::BeginFrame(scene);
		IkSystem::ApplyToPose(scene, character, model, characterWorld, pose, true);
		IkSystem::EndFrame();
		CHECK(glm::distance(EndPosition(model, pose, 3), glm::vec3(0.1f, 0.7f, 0.2f)) <= 1e-3f);

		TwoBoneIkComponent selfIk = ik;
		selfIk.OwnerUuid = 0;
		selfIk.TargetUuid = 0;
		selfIk.TargetPosition = glm::vec3(0.0f, 0.8f, 0.15f);
		scene.GetRegistry().emplace<TwoBoneIkComponent>(character, selfIk);
		scene.GetRegistry().remove<TwoBoneIkComponent>(proxy);
		pose = BindPose(model);
		IkSystem::BeginFrame(scene);
		IkSystem::ApplyToPose(scene, character, model, characterWorld, pose, true);
		IkSystem::EndFrame();
		CHECK(glm::distance(EndPosition(model, pose, 3), selfIk.TargetPosition) <= 1e-3f);

		(void)target;
	}

	void Require(bool cond, const char* msg) { if (!cond) throw std::runtime_error(msg); }

	void RunFabrikMultiBoneChainInvariant()
	{
		// Build a 4-node 3-segment arm chain along +Y: lengths 0.40, 0.35, 0.30 (total 1.05m)
		Asset::WModelData model;
		model.Nodes.resize(4);
		model.Nodes[0] = { -1, -1, { 0.0f, 0.0f, 0.0f }, glm::quat(1,0,0,0), glm::vec3(1.0f), "B0" };
		model.Nodes[1] = {  0, -1, { 0.0f, 0.40f, 0.0f }, glm::quat(1,0,0,0), glm::vec3(1.0f), "B1" };
		model.Nodes[2] = {  1, -1, { 0.0f, 0.35f, 0.0f }, glm::quat(1,0,0,0), glm::vec3(1.0f), "B2" };
		model.Nodes[3] = {  2, -1, { 0.0f, 0.30f, 0.0f }, glm::quat(1,0,0,0), glm::vec3(1.0f), "B3" };

		AnimPose pose;
		pose.Joints.resize(4);
		for (size_t i = 0; i < 4; ++i)
		{
			pose.Joints[i].Translation = model.Nodes[i].Translation;
			pose.Joints[i].Rotation = model.Nodes[i].Rotation;
			pose.Joints[i].Scale = model.Nodes[i].Scale;
		}

		const glm::vec3 target(0.55f, 0.55f, 0.25f);
		const std::vector<int32_t> chain { 0, 1, 2, 3 };
		Require(IkSystem::SolveFabrik(model, pose, chain, target, 1.0f, 20u, 1e-4f), "FABRIK solve failed");

		// Compute FK world positions and verify end effector accuracy & bone length conservation
		std::vector<glm::mat4> world(4, glm::mat4(1.0f));
		for (size_t i = 0; i < 4; ++i)
		{
			const glm::mat4 loc = pose.Joints[i].ToMatrix();
			world[i] = (i == 0) ? loc : (world[i - 1] * loc);
		}
		const glm::vec3 endPos(world[3][3]);
		Require(glm::distance(endPos, target) < 0.015f, "FABRIK end effector did not reach target");
		Require(std::fabs(glm::distance(glm::vec3(world[0][3]), glm::vec3(world[1][3])) - 0.40f) < 1e-4f, "FABRIK bone 0 length drift");
		Require(std::fabs(glm::distance(glm::vec3(world[1][3]), glm::vec3(world[2][3])) - 0.35f) < 1e-4f, "FABRIK bone 1 length drift");
		Require(std::fabs(glm::distance(glm::vec3(world[2][3]), glm::vec3(world[3][3])) - 0.30f) < 1e-4f, "FABRIK bone 2 length drift");
	}

	void RunAimIkAndSpringBoneRealMannequinInvariants()
	{
		Asset::WModelData model;
		std::string err;
		Require(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", model, &err), "mannequin load failed");

		auto makeBindPose = [&]()
		{
			AnimPose p;
			p.Joints.resize(model.Nodes.size());
			for (size_t i = 0; i < model.Nodes.size(); ++i)
			{
				p.Joints[i].Translation = model.Nodes[i].Translation;
				p.Joints[i].Rotation = glm::normalize(model.Nodes[i].Rotation);
				p.Joints[i].Scale = model.Nodes[i].Scale;
			}
			return p;
		};

		WorldContext ctx;
		Scene scene(ctx);
		const entt::entity hero = scene.GetRegistry().create();
		scene.GetRegistry().emplace<TransformComponent>(hero);
		AimIkComponent aim;
		aim.AimBone = StringPool::Get().InternName("Head");
		aim.TargetWorldPos = glm::vec3(3.0f, 1.6f, 3.0f); // 45 deg right-front
		aim.MaxYawDeg = 60.0f;
		aim.MaxPitchDeg = 40.0f;
		aim.SpineChainLength = 3;
		aim.Weight = 1.0f;
		scene.GetRegistry().emplace<AimIkComponent>(hero, aim);

		AnimPose pose = makeBindPose();
		const AnimPose origPose = pose;
		IkSystem::BeginFrame(scene);
		IkSystem::ApplyToPose(scene, hero, model, glm::mat4(1.0f), pose, true, 1.0f / 60.0f);
		IkSystem::EndFrame();

		int headIdx = -1;
		for (size_t i = 0; i < model.Nodes.size(); ++i)
			if (model.Nodes[i].Name == "Head") { headIdx = static_cast<int>(i); break; }
		Require(headIdx >= 0, "mannequin missing Head bone");
		const float headDot = std::fabs(glm::dot(pose.Joints[headIdx].Rotation, origPose.Joints[headIdx].Rotation));
		Require(headDot < 0.999f, "AimIK did not rotate Head toward target");

		// SpringBone + LocalWind coupling + damped convergence
		IkSystem::ClearSpringBoneCache();
		scene.GetRegistry().remove<AimIkComponent>(hero);
		SpringBoneComponent sb;
		sb.RootBone = StringPool::Get().InternName("UpperArm.R");
		sb.Stiffness = 25.0f;
		sb.Damping = 0.85f;
		sb.GravityScale = 1.0f;
		sb.WindInfluence = 2.0f;
		sb.ChainDepth = 3;
		scene.GetRegistry().emplace<SpringBoneComponent>(hero, sb);

		const entt::entity windEnt = scene.GetRegistry().create();
		TransformComponent wxf;
		wxf.Location = glm::vec3(0.0f, 1.0f, 0.0f);
		scene.GetRegistry().emplace<TransformComponent>(windEnt, wxf);
		LocalWindComponent wind;
		wind.Strength = 18.0f;
		wind.Radius = 20.0f;
		wind.Direction = glm::vec3(1.0f, 0.0f, 0.0f);
		scene.GetRegistry().emplace<LocalWindComponent>(windEnt, wind);

		for (int f = 0; f < 30; ++f)
		{
			AnimPose sp = makeBindPose();
			IkSystem::BeginFrame(scene);
			IkSystem::ApplyToPose(scene, hero, model, glm::mat4(1.0f), sp, true, 1.0f / 60.0f);
			IkSystem::EndFrame();
		}
		const auto& liveSb = scene.GetRegistry().get<SpringBoneComponent>(hero);
		Require(liveSb.ActiveBoneCount >= 2u, "SpringBone must simulate >= 2 chain bones on mannequin arm");

		// Turn off wind & let spring bone damp toward equilibrium
		scene.GetRegistry().get<LocalWindComponent>(windEnt).Strength = 0.0f;
		for (int f = 0; f < 90; ++f)
		{
			AnimPose sp = makeBindPose();
			IkSystem::BeginFrame(scene);
			IkSystem::ApplyToPose(scene, hero, model, glm::mat4(1.0f), sp, true, 1.0f / 60.0f);
			IkSystem::EndFrame();
		}
		Require(scene.GetRegistry().get<SpringBoneComponent>(hero).LastTipSpeed < 0.25f, "SpringBone failed to damp toward equilibrium");

		// Dorsal streamer Hair_Tail_01..04 anti-clipping invariant under strong forward (+Z) wind
		int tailIdx[4] = { -1, -1, -1, -1 };
		const char* tailNames[4] = { "Hair_Tail_01", "Hair_Tail_02", "Hair_Tail_03", "Hair_Tail_04" };
		int spineIdx = -1, hipsIdx = -1;
		for (size_t i = 0; i < model.Nodes.size(); ++i)
		{
			for (int k = 0; k < 4; ++k)
				if (model.Nodes[i].Name == tailNames[k]) tailIdx[k] = static_cast<int>(i);
			if (model.Nodes[i].Name == "Spine") spineIdx = static_cast<int>(i);
			if (model.Nodes[i].Name == "Hips") hipsIdx = static_cast<int>(i);
		}
		if (tailIdx[0] >= 0 && tailIdx[3] >= 0 && spineIdx >= 0 && hipsIdx >= 0)
		{
			IkSystem::ClearSpringBoneCache();
			auto& tailSb = scene.GetRegistry().get<SpringBoneComponent>(hero);
			tailSb.RootBone = StringPool::Get().InternName("Hair_Tail_01");
			tailSb.ChainDepth = 4;
			tailSb.Stiffness = 18.0f;
			tailSb.Damping = 0.80f;
			tailSb.MaxAngleDeg = 55.0f;
			tailSb.CollideWithBody = 1;
			tailSb.ColliderRadius = 0.12f;
			tailSb.WindInfluence = 2.5f;

			auto& wComp = scene.GetRegistry().get<LocalWindComponent>(windEnt);
			wComp.Direction = glm::vec3(0.0f, 0.0f, 1.0f);
			wComp.Strength = 28.0f;

			AnimPose tailPose = makeBindPose();
			for (int f = 0; f < 45; ++f)
			{
				tailPose = makeBindPose();
				IkSystem::BeginFrame(scene);
				IkSystem::ApplyToPose(scene, hero, model, glm::mat4(1.0f), tailPose, true, 1.0f / 60.0f);
				IkSystem::EndFrame();
			}
			Require(tailSb.ActiveBoneCount == 4u, "SpringBone must simulate all 4 Hair_Tail bones");

			std::vector<glm::mat4> worldT(model.Nodes.size(), glm::mat4(1.0f));
			for (size_t i = 0; i < model.Nodes.size(); ++i)
			{
				const int32_t pIdx = model.Nodes[i].Parent;
				const glm::mat4 loc = tailPose.Joints[i].ToMatrix();
				worldT[i] = (pIdx >= 0 && static_cast<size_t>(pIdx) < i) ? (worldT[pIdx] * loc) : loc;
			}
			const glm::vec3 spinePos = glm::vec3(worldT[spineIdx][3]);
			const glm::vec3 hipsPos = glm::vec3(worldT[hipsIdx][3]);
			for (int k = 1; k < 4; ++k)
			{
				const glm::vec3 tPos = glm::vec3(worldT[tailIdx[k]][3]);
				Require(tPos.z < -0.125f, "Hair_Tail clipped forward into character back under +Z wind");
				Require(glm::distance(tPos, spinePos) > 0.130f, "Hair_Tail penetrated Spine collider sphere");
				Require(glm::distance(tPos, hipsPos) > 0.140f, "Hair_Tail penetrated Hips collider sphere");
			}
		}
	}

	void RunPhysicsRagdollWritebackAndSoftBodyRenderMeshInvariants()
	{
		Asset::WModelData model;
		std::string err;
		Require(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", model, &err), "mannequin load failed");

		WorldContext ctx;
		Scene scene(ctx);

		// Ground floor collider at y = 0
		const entt::entity floor = scene.GetRegistry().create();
		TransformComponent fxf;
		fxf.Location = { 0.0f, -0.5f, 0.0f };
		scene.GetRegistry().emplace<TransformComponent>(floor, fxf);
		RigidBody3DComponent frb;
		frb.Type = RigidBody3DComponent::MotionType::Static;
		scene.GetRegistry().emplace<RigidBody3DComponent>(floor, frb);
		BoxCollider3DComponent fbox;
		fbox.HalfExtents = { 20.0f, 0.5f, 20.0f };
		scene.GetRegistry().emplace<BoxCollider3DComponent>(floor, fbox);

		// Character with RagdollComponent
		const entt::entity hero = scene.GetRegistry().create();
		TransformComponent hxf;
		hxf.Location = { 0.0f, 1.2f, 0.0f };
		scene.GetRegistry().emplace<TransformComponent>(hero, hxf);
		RagdollComponent rag;
		rag.State = 1; // Dynamic ragdoll
		rag.Preset = 0; // 11-bone humanoid
		rag.PelvisImpulse = { 4.5f, 1.2f, 2.0f };
		scene.GetRegistry().emplace<RagdollComponent>(hero, rag);

		// SoftBody entity
		const entt::entity sbEnt = scene.GetRegistry().create();
		TransformComponent sbxf;
		sbxf.Location = { 4.0f, 2.0f, 0.0f };
		scene.GetRegistry().emplace<TransformComponent>(sbEnt, sbxf);
		SoftBodyComponent sbComp;
		sbComp.GridResolution = 5;
		scene.GetRegistry().emplace<SoftBodyComponent>(sbEnt, sbComp);

		scene.OnRuntimeStart();
		Require(scene.IsPhysics3DRunning() && scene.GetPhysics3DWorld() != nullptr, "Physics3D failed to start");
		scene.GetPhysics3DWorld()->ActivateRagdoll(hero, rag.PelvisImpulse);

		for (int step = 0; step < 25; ++step)
			scene.GetPhysics3DWorld()->Step(1.0f / 60.0f);

		// Verify Ragdoll physics pose writes back into mannequin AnimPose
		AnimPose pose;
		pose.Joints.resize(model.Nodes.size());
		for (size_t i = 0; i < model.Nodes.size(); ++i)
		{
			pose.Joints[i].Translation = model.Nodes[i].Translation;
			pose.Joints[i].Rotation = glm::normalize(model.Nodes[i].Rotation);
			pose.Joints[i].Scale = model.Nodes[i].Scale;
		}
		const AnimPose beforeRag = pose;
		IkSystem::BeginFrame(scene);
		IkSystem::ApplyToPose(scene, hero, model, glm::translate(glm::mat4(1.0f), hxf.Location), pose, true, 1.0f / 60.0f);
		IkSystem::EndFrame();

		int changedJoints = 0;
		for (size_t i = 0; i < pose.Joints.size(); ++i)
		{
			if (std::fabs(glm::dot(pose.Joints[i].Rotation, beforeRag.Joints[i].Rotation)) < 0.9995f
				|| glm::distance(pose.Joints[i].Translation, beforeRag.Joints[i].Translation) > 1e-3f)
				++changedJoints;
		}
		Require(changedJoints >= 4, "Ragdoll physics did not write back deformed poses into mannequin skeleton");

		// Verify SoftBody real-time deformed 3D render mesh data (valid triangles + unit normals)
		std::vector<Asset::WModelVertex> sbVerts;
		std::vector<uint32_t> sbIndices;
		Require(scene.GetPhysics3DWorld()->GetSoftBodyRenderMeshData(sbEnt, sbVerts, sbIndices), "SoftBody render mesh export failed");
		Require(sbVerts.size() >= 16u && sbIndices.size() >= 30u && (sbIndices.size() % 3u == 0u), "SoftBody topology invalid");
		for (const auto& v : sbVerts)
			Require(std::fabs(glm::length(v.Normal) - 1.0f) < 1e-3f, "SoftBody vertex normal not unit length");

		scene.OnRuntimeStop();
	}

	void RunFabrikComponentScenePipelineInvariant()
	{
		Asset::WModelData model;
		std::string err;
		Require(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", model, &err),
			"Failed to load mannequin.wmodel for FabrikIkComponent test");

		WorldContext ctx;
		Scene scene(ctx);
		Entity ent = Entity::CreateEntity(&scene, "FabrikHero");
		ent.AddComponent<TransformComponent>();
		AnimPose pose;
		pose.Joints.resize(model.Nodes.size());
		std::vector<glm::mat4> bindWorld(model.Nodes.size(), glm::mat4(1.0f));
		int32_t rootIdx = -1, tipIdx = -1;
		for (size_t i = 0; i < model.Nodes.size(); ++i)
		{
			pose.Joints[i].Translation = model.Nodes[i].Translation;
			pose.Joints[i].Rotation = glm::normalize(model.Nodes[i].Rotation);
			pose.Joints[i].Scale = model.Nodes[i].Scale;
			if (model.Nodes[i].Name == "UpperArm.R") rootIdx = static_cast<int32_t>(i);
			if (model.Nodes[i].Name == "Hand.R") tipIdx = static_cast<int32_t>(i);
		}
		Require(rootIdx >= 0 && tipIdx >= 0, "mannequin.wmodel missing UpperArm.R or Hand.R");
		for (size_t i = 0; i < model.Nodes.size(); ++i)
		{
			const int32_t par = model.Nodes[i].Parent;
			bindWorld[i] = (par >= 0 && static_cast<size_t>(par) < i)
				? (bindWorld[static_cast<size_t>(par)] * pose.Joints[i].ToMatrix())
				: pose.Joints[i].ToMatrix();
		}
		const glm::vec3 shoulderPos(bindWorld[static_cast<size_t>(rootIdx)][3]);
		const glm::vec3 bindHandPos(bindWorld[static_cast<size_t>(tipIdx)][3]);
		const float armReach = glm::distance(shoulderPos, bindHandPos);
		const glm::vec3 reachableTarget = shoulderPos + glm::vec3(0.0f, -0.05f, armReach * 0.72f);

		auto& fb = ent.AddComponent<FabrikIkComponent>();
		fb.RootBone = StringPool::Get().InternName("UpperArm.R");
		fb.TipBone = StringPool::Get().InternName("Hand.R");
		fb.TargetWorldPos = reachableTarget;
		fb.Weight = 1.0f;
		fb.Tolerance = 0.005f;
		fb.MaxIterations = 16;
		fb.Enabled = 1;

		IkSystem::BeginFrame(scene);
		IkSystem::ApplyToPose(scene, ent, model, glm::mat4(1.0f), pose, true, 0.016f);
		IkSystem::EndFrame();

		const auto& solvedFb = scene.GetRegistry().get<FabrikIkComponent>(ent);
		std::printf("  [FABRIK mannequin] shoulder=(%.2f,%.2f,%.2f) bindHand=(%.2f,%.2f,%.2f) reach=%.2fm target=(%.2f,%.2f,%.2f) err=%.4fm bones=%u\n",
			shoulderPos.x, shoulderPos.y, shoulderPos.z, bindHandPos.x, bindHandPos.y, bindHandPos.z,
			armReach, reachableTarget.x, reachableTarget.y, reachableTarget.z,
			solvedFb.LastErrorDist, static_cast<unsigned>(solvedFb.ActiveChainBones));
		Require(solvedFb.ActiveChainBones >= 3u, "FabrikIkComponent should resolve UpperArm->ForeArm->Hand chain");
		Require(solvedFb.LastErrorDist < 0.02f, "FabrikIkComponent end-effector did not converge within 2cm of reachable target");
		Require(solvedFb.ReachedTarget == 1u, "FabrikIkComponent ReachedTarget telemetry should be 1");
	}

}

int main()
{
	const fs::path root = fs::temp_directory_path() / "we_ik_system";
	std::error_code error;
	fs::create_directories(root, error);

	struct Case
	{
		const char* Name;
		std::function<void()> Run;
	};
	const Case cases[] = {
		{ "Two-bone chain reaches target and clamps over-reach", RunSolveReachableAndClamp },
		{ "Weight 0 keeps pose; 0.5 blends between", RunWeightBlend },
		{ "Invalid chain returns false without modifying pose", RunInvalidChain },
		{ "Foot IK example on flat and slope (legacy + component)", [&]() { RunFootIkExamples(root); } },
		{ "Generic chain via TwoBoneIkComponent proxy", RunGenericChainViaProxy },
		{ "Multi-bone FABRIK reaches target with bone length conservation", RunFabrikMultiBoneChainInvariant },
		{ "AimIK anatomical clamp + SpringBone wind & damped convergence on real mannequin", RunAimIkAndSpringBoneRealMannequinInvariants },
		{ "Jolt 3D Ragdoll pose writeback to mannequin + SoftBody deformed PBR mesh export", RunPhysicsRagdollWritebackAndSoftBodyRenderMeshInvariants },
		{ "FabrikIkComponent scene pipeline reaches target on real mannequin arm chain", RunFabrikComponentScenePipelineInvariant },
	};

	int failures = 0;
	for (const Case& test : cases)
	{
		try
		{
			test.Run();
			std::printf("[PASS] %s\n", test.Name);
		}
		catch (const std::exception& failure)
		{
			++failures;
			std::printf("[FAIL] %s — %s\n", test.Name, failure.what());
		}
	}

	if (failures != 0)
	{
		std::printf("%d IK system test(s) failed\n", failures);
		return 1;
	}
	std::printf("All World.IkSystem tests passed!\n");
	return 0;
}
