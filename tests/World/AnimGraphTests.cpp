#include "World/Animation/AnimGraph.h"
#include "World/Animation/SkeletonRetargeter.h"
#include "World/Animation/MotionMatching.h"
#include "World/Animation/Sequencer.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Scene/Scene.h"
#include "World/Core/WorldContext.h" 
#include "World/Asset/WSkeletonIO.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Animation/AnimGraphCondition.h"
#include "World/Terrain/Terrain.h"
#include "World/Scene/Components.h"

#include <glm/gtc/quaternion.hpp>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <iterator>
#include <string>

using namespace World;

namespace
{
	Asset::WModelAnimationChannel MakeChannel(uint32_t node, Asset::WModelIO::WModelAnimationPath path,
		std::vector<Asset::WModelAnimationKey> keys)
	{
		Asset::WModelAnimationChannel channel;
		channel.TargetNode = node;
		channel.Path = path;
		channel.Keys = std::move(keys);
		return channel;
	}

	Asset::WModelData MakePoseModel()
	{
		Asset::WModelData model;
		model.Meta.Valid = true;
		Asset::WModelNode root;
		root.Name = "Root";
		root.Parent = -1;
		Asset::WModelNode spine;
		spine.Name = "Spine";
		spine.Parent = 0;
		spine.Translation = { 0.0f, 1.0f, 0.0f };
		Asset::WModelNode head;
		head.Name = "Head";
		head.Parent = 1;
		head.Translation = { 0.0f, 0.5f, 0.0f };
		model.Nodes = { root, spine, head };

		Asset::WModelAnimation a;
		a.Name = "A";
		a.Duration = 1.0f;
		a.Channels = { MakeChannel(0, Asset::WModelIO::WModelAnimationPath::Translation,
			{ { 0.0f, { 0.0f, 0.0f, 0.0f, 0.0f } }, { 1.0f, { 0.0f, 0.0f, 0.0f, 0.0f } } }) };
		Asset::WModelAnimation b;
		b.Name = "B";
		b.Duration = 1.0f;
		b.Channels = { MakeChannel(0, Asset::WModelIO::WModelAnimationPath::Translation,
			{ { 0.0f, { 2.0f, 0.0f, 0.0f, 0.0f } }, { 1.0f, { 2.0f, 0.0f, 0.0f, 0.0f } } }) };
		Asset::WModelAnimation aim;
		aim.Name = "Aim";
		aim.Duration = 1.0f;
		aim.Channels = {
			MakeChannel(0, Asset::WModelIO::WModelAnimationPath::Translation,
				{ { 0.0f, { 9.0f, 0.0f, 0.0f, 0.0f } }, { 1.0f, { 9.0f, 0.0f, 0.0f, 0.0f } } }),
			MakeChannel(1, Asset::WModelIO::WModelAnimationPath::Translation,
				{ { 0.0f, { 0.5f, 1.0f, 0.0f, 0.0f } }, { 1.0f, { 0.5f, 1.0f, 0.0f, 0.0f } } }),
		};
		model.Animations = { a, b, aim };
		return model;
	}
}

static void TestJointTransformAndBlend()
{
	JointTransform a;
	a.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
	a.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	a.Scale = glm::vec3(1.0f);

	JointTransform b;
	b.Translation = glm::vec3(10.0f, 20.0f, 30.0f);
	b.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	b.Scale = glm::vec3(2.0f);

	JointTransform mid = JointTransform::Lerp(a, b, 0.5f);
	assert(std::abs(mid.Translation.x - 5.0f) < 1e-4f);
	assert(std::abs(mid.Translation.y - 10.0f) < 1e-4f);
	assert(std::abs(mid.Translation.z - 15.0f) < 1e-4f);
	assert(std::abs(mid.Scale.x - 1.5f) < 1e-4f);

	glm::mat4 m = mid.ToMatrix();
	assert(m[3][0] == 5.0f && m[3][1] == 10.0f && m[3][2] == 15.0f);

	std::cout << "[PASS] TestJointTransformAndBlend\n";
}

static void TestTwoBoneIK()
{
	glm::vec3 root(0.0f, 10.0f, 0.0f);
	glm::vec3 mid(0.0f, 5.0f, 0.0f);
	glm::vec3 end(0.0f, 0.0f, 0.0f);
	glm::vec3 target(0.0f, 2.0f, 1.0f);
	glm::vec3 pole(0.0f, 5.0f, 5.0f);

	glm::quat rootRot, midRot;
	bool ok = TwoBoneIK::Solve(root, mid, end, target, pole, rootRot, midRot);
	assert(ok);
	assert(std::abs(glm::length(rootRot) - 1.0f) < 1e-3f);
	assert(std::abs(glm::length(midRot) - 1.0f) < 1e-3f);

	std::cout << "[PASS] TestTwoBoneIK\n";
}

static void TestFootIKTerrainPlacement()
{
	TerrainData terrain(32, 32, 1.0f, 1.0f);
	for (uint32_t z = 0; z < 32; ++z)
		for (uint32_t x = 0; x < 32; ++x)
			terrain.SetHeight(x, z, static_cast<float>(x) * 0.2f);

	glm::vec3 charPos(16.0f, 3.2f, 16.0f);
	glm::vec3 charForward(0.0f, 0.0f, 1.0f);
	float pelvisOffset = 0.0f;
	float leftOffset = 0.0f;
	float rightOffset = 0.0f;
	glm::vec3 leftNorm, rightNorm;

	FootIK::SolveTerrainPlacement(terrain, charPos, charForward, 0.6f,
		pelvisOffset, leftOffset, rightOffset, leftNorm, rightNorm);

	assert(leftOffset != rightOffset);
	assert(leftNorm.y > 0.5f);
	assert(rightNorm.y > 0.5f);

	std::cout << "[PASS] TestFootIKTerrainPlacement\n";
}

static void TestBlendSpace1D()
{
	BlendSpace1D bs;
	bs.AddSample(0.0f, "Idle");
	bs.AddSample(2.0f, "Walk");
	bs.AddSample(6.0f, "Run");

	assert(bs.GetSampleCount() == 3);

	size_t i0 = 0, i1 = 0;
	float factor = 0.0f;

	bs.Evaluate(1.0f, i0, i1, factor);
	assert(i0 == 0 && i1 == 1);
	assert(std::abs(factor - 0.5f) < 1e-4f);

	bs.Evaluate(4.0f, i0, i1, factor);
	assert(i0 == 1 && i1 == 2);
	assert(std::abs(factor - 0.5f) < 1e-4f);

	bs.Evaluate(-5.0f, i0, i1, factor);
	assert(i0 == 0 && i1 == 0 && factor == 0.0f);
	bs.Evaluate(99.0f, i0, i1, factor);
	assert(i0 == 2 && i1 == 2 && factor == 0.0f);

	BlendSpace1D single;
	single.AddSample(1.5f, "Only");
	single.Evaluate(100.0f, i0, i1, factor);
	assert(i0 == 0 && i1 == 0 && factor == 0.0f);

	std::cout << "[PASS] TestBlendSpace1D\n";
}

static void TestBlendSpace2D()
{
	BlendSpace2D bs;
	bs.AddSample(glm::vec2(0.0f, 0.0f), "Idle");
	bs.AddSample(glm::vec2(2.0f, 0.0f), "WalkForward");
	bs.AddSample(glm::vec2(2.0f, -90.0f), "StrafeLeft");
	bs.AddSample(glm::vec2(2.0f, 90.0f), "StrafeRight");

	std::vector<std::pair<size_t, float>> weights;

	const auto& triangles = bs.GetTriangles();
	assert(triangles.size() >= 2);

	bs.Evaluate(glm::vec2(1.5f, 0.0f), weights);
	assert(!weights.empty());
	assert(weights.size() <= 3);
	float sum = 0.0f;
	for (const auto& w : weights)
	{
		assert(std::isfinite(w.second));
		assert(w.second >= 0.0f);
		sum += w.second;
	}
	assert(std::abs(sum - 1.0f) < 1e-4f);

	bs.Evaluate(glm::vec2(2.0f, 90.0f), weights);
	assert(weights.size() == 1);
	assert(weights[0].first == 3);
	assert(std::abs(weights[0].second - 1.0f) < 1e-4f);

	bs.Evaluate(glm::vec2(10.0f, 200.0f), weights);
	assert(!weights.empty());
	sum = 0.0f;
	for (const auto& w : weights)
	{
		assert(std::isfinite(w.second));
		assert(w.second >= 0.0f);
		sum += w.second;
	}
	assert(std::abs(sum - 1.0f) < 1e-4f);

	BlendSpace2D two;
	two.AddSample(glm::vec2(0.0f, 0.0f), "A");
	two.AddSample(glm::vec2(1.0f, 0.0f), "B");
	two.Evaluate(glm::vec2(0.75f, 5.0f), weights);
	assert(!weights.empty());
	sum = 0.0f;
	for (const auto& w : weights)
		sum += w.second;
	assert(std::abs(sum - 1.0f) < 1e-4f);

	BlendSpace2D line;
	line.AddSample(glm::vec2(0.0f, 0.0f), "A");
	line.AddSample(glm::vec2(1.0f, 0.0f), "B");
	line.AddSample(glm::vec2(2.0f, 0.0f), "C");
	line.Evaluate(glm::vec2(5.0f, 0.0f), weights);
	sum = 0.0f;
	for (const auto& w : weights)
	{
		assert(std::isfinite(w.second));
		sum += w.second;
	}
	assert(std::abs(sum - 1.0f) < 1e-4f);

	std::cout << "[PASS] TestBlendSpace2D\n";
}

static void TestAnimGraphStateMachineTransitions()
{
	AnimGraph graph;

	AnimState idleState;
	idleState.Name = "Idle";
	idleState.Speed = 1.0f;

	AnimTransition toMove;
	toMove.TargetState = "Locomotion";
	toMove.Duration = 0.2f;
	toMove.Condition = [](const std::unordered_map<std::string, float>& params) {
		auto it = params.find("Speed");
		return (it != params.end() && it->second > 0.1f);
	};
	idleState.Transitions.push_back(toMove);

	AnimState moveState;
	moveState.Name = "Locomotion";
	moveState.Speed = 1.0f;

	graph.AddState(idleState);
	graph.AddState(moveState);
	graph.SetInitialState("Idle");

	assert(graph.GetCurrentStateName() == "Idle");
	assert(!graph.IsInTransition());

	graph.SetFloat("Speed", 0.0f);
	graph.Update(0.1f);
	assert(graph.GetCurrentStateName() == "Idle");
	assert(!graph.IsInTransition());

	graph.SetFloat("Speed", 2.5f);
	graph.Update(0.05f);
	assert(graph.IsInTransition());
	assert(graph.GetTransitionProgress() > 0.0f && graph.GetTransitionProgress() < 1.0f);

	graph.Update(0.2f);
	assert(!graph.IsInTransition());
	assert(graph.GetCurrentStateName() == "Locomotion");

	std::cout << "[PASS] TestAnimGraphStateMachineTransitions\n";
}

static void TestAnimGraphComponentLayout()
{
	AnimGraphComponent comp;
	assert(sizeof(comp) == 48);
	assert(comp.PlaybackSpeed == 1.0f);
	assert(comp.RootMotionWeight == 1.0f);
	assert(comp.RootMotionScale == 1.0f);
	assert(comp.EnableRootMotion == 1);
	assert(comp.RootMotion == RootMotionMode::Planar);

	std::cout << "[PASS] TestAnimGraphComponentLayout\n";
}

static void TestConditionExpressions()
{
	const AnimGraphCondition::ParameterMap params = {
		{ "Speed", 0.0f }, { "IsFalling", 0.0f }, { "VerticalSpeed", 2.0f }, { "AimWeight", 0.5f },
	};

	auto p1 = AnimGraphCondition::Parse("Speed > 0.10 && IsFalling < 0.50");
	assert(p1 && !p1(params));

	auto p2 = AnimGraphCondition::Parse("Speed > 0.10 || VerticalSpeed > 1.0");
	assert(p2 && p2(params));

	auto p3 = AnimGraphCondition::Parse("Speed > 0.1 && IsFalling > 0.5 || VerticalSpeed > 1.0");
	assert(p3 && p3(params));

	auto p4 = AnimGraphCondition::Parse("Speed>=0&&AimWeight==0.5");
	assert(p4 && p4(params));

	auto p5 = AnimGraphCondition::Parse("Unknown > 0.1");
	assert(p5 && !p5(params));

	auto bad = AnimGraphCondition::Parse("Speed && > 3");
	assert(!bad);

	std::cout << "[PASS] TestConditionExpressions\n";
}

static void TestCrossFadeMonotonic()
{
	const Asset::WModelData model = MakePoseModel();
	AnimGraph graph;

	AnimState a;
	a.Name = "A";
	a.ClipName = "A";
	AnimTransition toB;
	toB.TargetState = "B";
	toB.Duration = 0.4f;
	toB.Condition = [](const std::unordered_map<std::string, float>& params) {
		auto it = params.find("Go");
		return it != params.end() && it->second > 0.5f;
	};
	a.Transitions.push_back(toB);
	AnimState b;
	b.Name = "B";
	b.ClipName = "B";

	graph.AddState(a);
	graph.AddState(b);
	graph.SetInitialState("A");

	AnimPose pose;
	assert(graph.EvaluatePose(model, pose));
	assert(std::abs(pose.Joints[0].Translation.x) < 1e-4f);

	graph.SetFloat("Go", 1.0f);
	graph.Update(0.0001f);
	assert(graph.IsInTransition());

	float previous = pose.Joints[0].Translation.x;
	for (int step = 0; step < 60; ++step)
	{
		graph.Update(0.01f);
		AnimPose stepPose;
		assert(graph.EvaluatePose(model, stepPose));
		const float x = stepPose.Joints[0].Translation.x;
		assert(std::isfinite(x));
		assert(x >= previous - 1e-5f);
		assert(x <= 2.0f + 1e-4f);
		previous = x;
	}
	assert(!graph.IsInTransition());
	assert(graph.GetCurrentStateName() == "B");

	std::cout << "[PASS] TestCrossFadeMonotonic\n";
}

static void TestLayeredUpperBodyMask()
{
	const Asset::WModelData model = MakePoseModel();

	AnimPose base;
	base.Joints.resize(model.Nodes.size());
	base.Joints[0].Translation = { 0.0f, 0.0f, 0.0f };
	base.Joints[1].Translation = { 0.0f, 1.0f, 0.0f };
	base.Joints[2].Translation = { 0.0f, 1.5f, 0.0f };

	AnimPose layer;
	layer.Joints.resize(model.Nodes.size());
	layer.Joints[0].Translation = { 9.0f, 9.0f, 9.0f };
	layer.Joints[1].Translation = { 0.0f, 1.0f, 1.0f };
	layer.Joints[2].Translation = { 0.0f, 1.5f, 1.0f };

	std::vector<float> mask(model.Nodes.size(), 0.0f);
	mask[1] = 1.0f;
	mask[2] = 1.0f;

	const AnimPose blended = AnimPose::LayeredBlend(base, layer, mask, 1.0f);
	assert(std::abs(blended.Joints[0].Translation.x - 0.0f) < 1e-5f);
	assert(std::abs(blended.Joints[1].Translation.z - 1.0f) < 1e-5f);
	assert(std::abs(blended.Joints[2].Translation.z - 1.0f) < 1e-5f);

	AnimGraph graph;
	AnimState idle;
	idle.Name = "Idle";
	idle.ClipName = "A";
	AnimLayer upper;
	upper.Name = "UpperBody";
	upper.ClipName = "Aim";
	upper.WeightParameter = "AimWeight";
	upper.BoneMask = { { "Spine", 1.0f }, { "Head", 1.0f } };
	graph.AddState(idle);
	graph.AddLayer(upper);
	graph.SetInitialState("Idle");
	graph.SetFloat("AimWeight", 1.0f);

	AnimPose posed;
	assert(graph.EvaluatePose(model, posed));
	assert(std::abs(posed.Joints[0].Translation.x) < 1e-4f);
	assert(std::abs(posed.Joints[1].Translation.x - 0.5f) < 1e-3f);

	std::cout << "[PASS] TestLayeredUpperBodyMask\n";
}

static void TestAssetRoundTrip()
{
	const std::filesystem::path root = std::filesystem::temp_directory_path() / "we_animgraph_roundtrip";
	std::error_code ec;
	std::filesystem::create_directories(root, ec);
	const std::filesystem::path first = root / "roundtrip_a.wanimgraph";
	const std::filesystem::path second = root / "roundtrip_b.wanimgraph";

	AnimGraph graph;
	graph.SetGraphName("Round Trip");
	graph.SetModelHint("engine/models/characters/mannequin.wmodel");
	graph.SetParameterDefault("Speed", 0.0f);
	graph.SetParameterDefault("AimWeight", 0.5f);

	AnimState idle;
	idle.Name = "Idle";
	idle.ClipName = "Idle";
	idle.Loop = true;
	idle.Speed = 1.0f;
	AnimTransition toLoco;
	toLoco.TargetState = "Locomotion";
	toLoco.Duration = 0.2f;
	toLoco.ConditionExpression = "Speed > 0.10";
	idle.Transitions.push_back(toLoco);

	AnimState loco;
	loco.Name = "Locomotion";
	loco.Kind = AnimStateKind::BlendSpace2D;
	loco.ParameterX = "Speed";
	loco.ParameterY = "Direction";
	loco.Blend2D.AddSample(glm::vec2(0.0f, 0.0f), "Idle");
	loco.Blend2D.AddSample(glm::vec2(1.6f, 0.0f), "Walk");
	loco.Blend2D.AddSample(glm::vec2(1.6f, 90.0f), "StrafeRight");

	graph.AddState(idle);
	graph.AddState(loco);
	graph.SetInitialState("Idle");

	AnimLayer layer;
	layer.Name = "UpperBody";
	layer.ClipName = "Aim";
	layer.WeightParameter = "AimWeight";
	layer.BoneMask = { { "Chest", 1.0f }, { "Spine", 0.25f } };
	graph.AddLayer(layer);

	std::string error;
	assert(graph.SaveToFile(first.string(), &error));

	AnimGraph loaded;
	assert(loaded.LoadFromFile(first.string(), &error));
	assert(loaded.GetGraphName() == "Round Trip");
	assert(loaded.GetModelHint() == "engine/models/characters/mannequin.wmodel");
	assert(loaded.GetLayers().size() == 1);
	assert(loaded.GetLayers()[0].BoneMask.size() == 2);
	const AnimState* loadedLoco = loaded.FindState("Locomotion");
	assert(loadedLoco);
	assert(loadedLoco->Kind == AnimStateKind::BlendSpace2D);
	assert(loadedLoco->Blend2D.GetSampleCount() == 3);
	assert(loaded.FindState("Idle")->Transitions.size() == 1);
	assert(loaded.FindState("Idle")->Transitions[0].ConditionExpression == "Speed > 0.10");

	loaded.SetFloat("Speed", 0.5f);
	loaded.Update(0.001f);
	assert(loaded.IsInTransition());

	assert(loaded.SaveToFile(second.string(), &error));

	const auto readAll = [](const std::filesystem::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
	};
	const std::string bytesA = readAll(first);
	const std::string bytesB = readAll(second);
	assert(!bytesA.empty());
	assert(bytesA == bytesB);

	std::cout << "[PASS] TestAssetRoundTrip\n";
}

static void TestParameterDefinitionRoundTrip()
{
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "we_animgraph_parameter_definitions";
	std::error_code ec;
	fs::create_directories(root, ec);
	const fs::path first = root / "definitions_a.wanimgraph";
	const fs::path second = root / "definitions_b.wanimgraph";

	AnimGraph graph;
	AnimGraph::AnimParameterDefinition speed;
	speed.Name = " Speed ";
	speed.Type = AnimGraph::AnimParameterType::Float;
	speed.DefaultValue = 3.25f;
	speed.MinValue = -2.5f;
	speed.MaxValue = 12.75f;
	speed.Unit = " m/s ";
	graph.SetParameterDefinition(speed);

	const AnimGraph::AnimParameterDefinition* savedSpeed = graph.FindParameterDefinition("Speed");
	assert(savedSpeed);
	assert(savedSpeed->Name == "Speed");
	assert(savedSpeed->Unit == "m/s");
	assert(graph.GetParameterType("Speed", AnimGraph::AnimParameterType::Bool) == AnimGraph::AnimParameterType::Float);
	assert(std::abs(graph.GetFloat("Speed") - 3.25f) < 1e-6f);

	graph.SetParameterDefault("Speed", 99.0f);
	savedSpeed = graph.FindParameterDefinition("Speed");
	assert(savedSpeed);
	assert(savedSpeed->Type == AnimGraph::AnimParameterType::Float);
	assert(std::abs(savedSpeed->DefaultValue - 12.75f) < 1e-6f);
	assert(std::abs(savedSpeed->MinValue + 2.5f) < 1e-6f);
	assert(std::abs(savedSpeed->MaxValue - 12.75f) < 1e-6f);
	assert(savedSpeed->Unit == "m/s");
	graph.SetParameterDefault("Speed", 3.25f);

	AnimGraph::AnimParameterDefinition falling;
	falling.Name = "IsFalling";
	falling.Type = AnimGraph::AnimParameterType::Bool;
	falling.DefaultValue = 1.0f;
	falling.MinValue = -10.0f;
	falling.MaxValue = 10.0f;
	falling.Unit = "ignored";
	graph.SetParameterDefinition(falling);

	const AnimGraph::AnimParameterDefinition* savedFalling = graph.FindParameterDefinition("IsFalling");
	assert(savedFalling);
	assert(savedFalling->Type == AnimGraph::AnimParameterType::Bool);
	assert(std::abs(savedFalling->DefaultValue - 1.0f) < 1e-6f);
	assert(std::abs(savedFalling->MinValue) < 1e-6f);
	assert(std::abs(savedFalling->MaxValue - 1.0f) < 1e-6f);
	assert(savedFalling->Unit.empty());
	assert(graph.GetBool("IsFalling", false));

	AnimGraph normalized;
	AnimGraph::AnimParameterDefinition reversed;
	reversed.Name = " Reverse ";
	reversed.DefaultValue = 4.0f;
	reversed.MinValue = 10.0f;
	reversed.MaxValue = -10.0f;
	reversed.Unit = " cm ";
	normalized.SetParameterDefinition(reversed);
	const AnimGraph::AnimParameterDefinition* normalizedReversed = normalized.FindParameterDefinition("Reverse");
	assert(normalizedReversed);
	assert(std::abs(normalizedReversed->MinValue + 10.0f) < 1e-6f);
	assert(std::abs(normalizedReversed->MaxValue - 10.0f) < 1e-6f);
	assert(std::abs(normalizedReversed->DefaultValue - 4.0f) < 1e-6f);
	assert(normalizedReversed->Unit == "cm");

	AnimGraph::AnimParameterDefinition nonFinite;
	nonFinite.Name = "BadRange";
	nonFinite.DefaultValue = std::numeric_limits<float>::quiet_NaN();
	nonFinite.MinValue = std::numeric_limits<float>::infinity();
	nonFinite.MaxValue = -std::numeric_limits<float>::infinity();
	normalized.SetParameterDefinition(nonFinite);
	const AnimGraph::AnimParameterDefinition* normalizedBadRange = normalized.FindParameterDefinition("BadRange");
	assert(normalizedBadRange);
	assert(std::abs(normalizedBadRange->DefaultValue) < 1e-6f);
	assert(std::abs(normalizedBadRange->MinValue) < 1e-6f);
	assert(std::abs(normalizedBadRange->MaxValue - 1.0f) < 1e-6f);

	AnimGraph::AnimParameterDefinition emptyName;
	emptyName.Name = "   ";
	normalized.SetParameterDefinition(emptyName);
	assert(normalized.GetParameterDefinitions().size() == 2);

	AnimGraph defaultOnly;
	defaultOnly.SetParameterDefault("Gait", 2.0f);
	const AnimGraph::AnimParameterDefinition* gait = defaultOnly.FindParameterDefinition("Gait");
	assert(gait);
	assert(gait->Type == AnimGraph::AnimParameterType::Float);
	assert(std::abs(gait->DefaultValue - 1.0f) < 1e-6f);
	assert(std::abs(gait->MinValue) < 1e-6f);
	assert(std::abs(gait->MaxValue - 1.0f) < 1e-6f);

	std::string error;
	assert(graph.SaveToFile(first.string(), &error));

	AnimGraph loaded;
	assert(loaded.LoadFromFile(first.string(), &error));
	assert(error.empty());
	assert(loaded.GetParameterDefinitions().size() == 2);
	const AnimGraph::AnimParameterDefinition* loadedSpeed = loaded.FindParameterDefinition("Speed");
	assert(loadedSpeed);
	assert(loadedSpeed->Type == AnimGraph::AnimParameterType::Float);
	assert(std::abs(loadedSpeed->DefaultValue - 3.25f) < 1e-6f);
	assert(std::abs(loadedSpeed->MinValue + 2.5f) < 1e-6f);
	assert(std::abs(loadedSpeed->MaxValue - 12.75f) < 1e-6f);
	assert(loadedSpeed->Unit == "m/s");
	const AnimGraph::AnimParameterDefinition* loadedFalling = loaded.FindParameterDefinition("IsFalling");
	assert(loadedFalling);
	assert(loadedFalling->Type == AnimGraph::AnimParameterType::Bool);
	assert(std::abs(loadedFalling->DefaultValue - 1.0f) < 1e-6f);
	assert(loaded.GetBool("IsFalling", false));

	const auto readAll = [](const fs::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
	};
	const std::string bytes = readAll(first);
	assert(bytes.find("parameter: Speed float 3.25 -2.5 12.75 m/s\n") != std::string::npos);
	assert(bytes.find("parameter: IsFalling bool 1 0 1\n") != std::string::npos);

	assert(loaded.SaveToFile(second.string(), &error));
	assert(bytes == readAll(second));
	fs::remove(first, ec);
	fs::remove(second, ec);

	std::cout << "[PASS] TestParameterDefinitionRoundTrip\n";
}

static void TestLegacyParameterFormat()
{
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "we_animgraph_legacy_parameters";
	std::error_code ec;
	fs::create_directories(root, ec);
	const fs::path path = root / "legacy.wanimgraph";

	std::ofstream stream(path, std::ios::binary | std::ios::trunc);
	assert(stream.is_open());
	stream << "version: 1\n"
		<< "parameter: Speed 0\n"
		<< "parameter: AimWeight 0.5\n";
	stream.close();

	AnimGraph graph;
	std::string error;
	assert(graph.LoadFromFile(path.string(), &error));
	assert(error.empty());
	assert(graph.GetParameterDefinitions().size() == 2);

	const AnimGraph::AnimParameterDefinition* speed = graph.FindParameterDefinition("Speed");
	assert(speed);
	assert(speed->Type == AnimGraph::AnimParameterType::Float);
	assert(std::abs(speed->DefaultValue) < 1e-6f);
	assert(std::abs(speed->MinValue) < 1e-6f);
	assert(std::abs(speed->MaxValue - 1.0f) < 1e-6f);
	assert(speed->Unit.empty());
	assert(std::abs(graph.GetFloat("Speed", -1.0f)) < 1e-6f);
	assert(std::abs(graph.GetFloat("AimWeight", 0.0f) - 0.5f) < 1e-6f);

	fs::remove(path, ec);
	std::cout << "[PASS] TestLegacyParameterFormat\n";
}

static void TestInvalidParameterLinesDoNotFailLoad()
{
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "we_animgraph_invalid_parameters";
	std::error_code ec;
	fs::create_directories(root, ec);
	const fs::path path = root / "invalid.wanimgraph";

	std::ofstream stream(path, std::ios::binary | std::ios::trunc);
	assert(stream.is_open());
	stream << "version: 1\n"
		<< "parameter:\n"
		<< "parameter: Missing\n"
		<< "parameter: Broken nope\n"
		<< "parameter: Odd bogus 1 -2 3 units are kept\n"
		<< "parameter: Implicit float\n";
	stream.close();

	AnimGraph graph;
	std::string error;
	assert(graph.LoadFromFile(path.string(), &error));
	assert(error.empty());
	assert(!graph.FindParameterDefinition("Missing"));
	assert(!graph.FindParameterDefinition("Broken"));

	const AnimGraph::AnimParameterDefinition* odd = graph.FindParameterDefinition("Odd");
	assert(odd);
	assert(odd->Type == AnimGraph::AnimParameterType::Float);
	assert(std::abs(odd->DefaultValue - 1.0f) < 1e-6f);
	assert(std::abs(odd->MinValue + 2.0f) < 1e-6f);
	assert(std::abs(odd->MaxValue - 3.0f) < 1e-6f);
	assert(odd->Unit == "units are kept");

	const AnimGraph::AnimParameterDefinition* implicit = graph.FindParameterDefinition("Implicit");
	assert(implicit);
	assert(implicit->Type == AnimGraph::AnimParameterType::Float);
	assert(std::abs(implicit->DefaultValue) < 1e-6f);
	assert(std::abs(implicit->MinValue) < 1e-6f);
	assert(std::abs(implicit->MaxValue - 1.0f) < 1e-6f);

	fs::remove(path, ec);
	std::cout << "[PASS] TestInvalidParameterLinesDoNotFailLoad\n";
}

static void TestEmptyTransitionRoundTrip()
{
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "we_animgraph_empty_transition";
	std::error_code ec;
	fs::create_directories(root, ec);
	const fs::path first = root / "empty_a.wanimgraph";
	const fs::path second = root / "empty_b.wanimgraph";

	AnimGraph graph;
	AnimState idle;
	idle.Name = "Idle";
	AnimTransition toNext;
	toNext.TargetState = "Next";
	toNext.Duration = 0.1f;
	toNext.ConditionExpression = "   ";
	idle.Transitions.push_back(toNext);
	AnimState next;
	next.Name = "Next";
	graph.AddState(idle);
	graph.AddState(next);
	graph.SetInitialState("Idle");

	const AnimState* addedIdle = graph.FindState("Idle");
	assert(addedIdle);
	assert(addedIdle->Transitions.size() == 1);
	assert(static_cast<bool>(addedIdle->Transitions[0].Condition));

	std::string error;
	assert(graph.SaveToFile(first.string(), &error));
	const auto readAll = [](const fs::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
	};
	const std::string bytes = readAll(first);
	assert(bytes.find("  transition: Next 0.1\n") != std::string::npos);
	assert(bytes.find("  transition: Next 0.1 \n") == std::string::npos);

	AnimGraph loaded;
	assert(loaded.LoadFromFile(first.string(), &error));
	assert(error.empty());
	const AnimState* loadedIdle = loaded.FindState("Idle");
	assert(loadedIdle);
	assert(loadedIdle->Transitions.size() == 1);
	assert(loadedIdle->Transitions[0].ConditionExpression.empty());
	assert(static_cast<bool>(loadedIdle->Transitions[0].Condition));

	loaded.Update(0.016f);
	assert(loaded.IsInTransition());
	assert(loaded.GetTransitionTargetState() == "Next");
	loaded.Update(0.2f);
	assert(!loaded.IsInTransition());
	assert(loaded.GetCurrentStateName() == "Next");

	assert(loaded.SaveToFile(second.string(), &error));
	assert(bytes == readAll(second));
	fs::remove(first, ec);
	fs::remove(second, ec);

	std::cout << "[PASS] TestEmptyTransitionRoundTrip\n";
}

static void TestShippedMannequinGraph()
{
	namespace fs = std::filesystem;
	fs::path root = fs::current_path();
	fs::path graphPath;
	for (int depth = 0; depth < 6 && graphPath.empty(); ++depth)
	{
		const fs::path candidate = root / "Engine" / "content" / "animation" / "mannequin_locomotion.wanimgraph";
		std::error_code ec;
		if (fs::exists(candidate, ec))
		{
			graphPath = candidate;
			break;
		}
		root = root.parent_path();
	}
	assert(!graphPath.empty() && "shipped mannequin_locomotion.wanimgraph not found");

	AnimGraph graph;
	std::string error;
	const bool loaded = graph.LoadFromFile(graphPath.string(), &error);
if (!loaded) std::cerr << "LoadFromFile ERROR: " << error << "\n";
assert(loaded);
	assert(error.empty());
	assert(graph.GetStates().size() == 4);
	assert(graph.FindState("Idle") != nullptr);
	assert(graph.FindState("Locomotion") != nullptr);
	assert(graph.FindState("Jump") != nullptr);
	assert(graph.FindState("Fall") != nullptr);
	assert(graph.GetCurrentStateName() == "Idle");
	assert(graph.GetLayers().size() == 1);
	assert(graph.GetLayers().front().ClipName == "Aim" || graph.GetLayers().front().ClipName.find("aim") != std::string::npos);

	const AnimState* locomotion = graph.FindState("Locomotion");
	assert(locomotion != nullptr);
	assert(locomotion->Kind == AnimStateKind::BlendSpace2D);
	assert(locomotion->Blend2D.GetSampleCount() == 9);
	assert(locomotion->Blend2D.GetTriangles().size() >= 8);

	std::vector<std::pair<size_t, float>> weights;
	locomotion->Blend2D.Evaluate(glm::vec2(2.4f, 12.0f), weights);
	assert(!weights.empty());
	float sum = 0.0f;
	for (const auto& entry : weights)
	{
		assert(entry.first < locomotion->Blend2D.GetSamples().size());
		assert(std::isfinite(entry.second) && entry.second >= 0.0f);
		sum += entry.second;
	}
	assert(std::abs(sum - 1.0f) < 1e-3f);

	fs::path modelPath;
	for (fs::path probe = fs::current_path(); !probe.empty(); probe = probe.parent_path())
	{
		const fs::path candidate = probe / "Engine" / "content" / "models" / "characters" / "mannequin.wmodel";
		std::error_code ec;
		if (fs::exists(candidate, ec))
		{
			modelPath = candidate;
			break;
		}
		if (probe == probe.root_path()) break;
	}
	assert(!modelPath.empty() && "shipped mannequin.wmodel not found");
	Asset::WModelData model;
	assert(Asset::WModelIO::ReadFile(modelPath.string(), model, &error));
	assert(!model.Animations.empty());

	graph.SetFloat("Speed", 0.0f);
	graph.SetFloat("Direction", 0.0f);
	graph.SetFloat("AimWeight", 0.0f);
	graph.Update(0.016f);
	AnimPose withoutAim;
	assert(graph.EvaluatePose(model, withoutAim));

	graph.SetFloat("AimWeight", 1.0f);
	graph.Update(0.016f);
	AnimPose withAim;
	assert(graph.EvaluatePose(model, withAim));
	assert(withoutAim.Joints.size() == withAim.Joints.size());

	size_t upperArm = model.Nodes.size();
	for (size_t i = 0; i < model.Nodes.size(); ++i)
		if (model.Nodes[i].Name == "UpperArm.L") { upperArm = i; break; }
	assert(upperArm < withAim.Joints.size());
	const float dot = std::min(1.0f, std::fabs(glm::dot(withoutAim.Joints[upperArm].Rotation, withAim.Joints[upperArm].Rotation)));
	const float angle = 2.0f * std::acos(dot);
	assert(angle > 0.35f);

	const fs::path roundTripPath = fs::temp_directory_path() / "we_shipped_animgraph_roundtrip.wanimgraph";
	assert(graph.SaveToFile(roundTripPath.string(), &error));

	std::ifstream first(roundTripPath, std::ios::binary);
	std::stringstream firstText;
	firstText << first.rdbuf();
	first.close();

	AnimGraph reloaded;
	assert(reloaded.LoadFromFile(roundTripPath.string(), &error));
	assert(reloaded.SaveToFile(roundTripPath.string(), &error));
	std::ifstream second(roundTripPath, std::ios::binary);
	std::stringstream secondText;
	secondText << second.rdbuf();
	second.close();
	assert(firstText.str() == secondText.str());
	fs::remove(roundTripPath);

	std::cout << "[PASS] TestShippedMannequinGraph\n";
}
static void TestSkeletonAndAnimationClipIO()
{
	Asset::WSkeletonData skeleton;
	skeleton.Identity = AssetId { 0x1234567890ABCDEF };
	skeleton.SourceModelPath = "models/test.gltf";

	Asset::SkeletonBone b0;
	b0.NameStr = "Root";
	b0.Name = StringPool::Get().InternName("Root");
	b0.ParentIndex = -1;
	b0.BindPoseLocal.Translation = glm::vec3(0.0f, 0.0f, 0.0f);

	Asset::SkeletonBone b1;
	b1.NameStr = "Spine";
	b1.Name = StringPool::Get().InternName("Spine");
	b1.ParentIndex = 0;
	b1.BindPoseLocal.Translation = glm::vec3(0.0f, 1.0f, 0.0f);

	Asset::SkeletonBone b2;
	b2.NameStr = "Head";
	b2.Name = StringPool::Get().InternName("Head");
	b2.ParentIndex = 1;
	b2.BindPoseLocal.Translation = glm::vec3(0.0f, 0.5f, 0.0f);

	skeleton.Bones = { b0, b1, b2 };
	skeleton.BuildSubtreeIndices();
	assert(skeleton.SubtreeIndices.size() == 3);
	assert(skeleton.SubtreeIndices[0].size() == 2); // Root has Spine and Head
	assert(skeleton.SubtreeIndices[1].size() == 1); // Spine has Head
	assert(skeleton.SubtreeIndices[2].empty());     // Head has none

	std::vector<uint8_t> skelBytes = Asset::WSkeletonIO::Serialize(skeleton);
	assert(!skelBytes.empty());

	Asset::WSkeletonData parsedSkeleton;
	std::string error;
	assert(Asset::WSkeletonIO::Parse(skelBytes.data(), skelBytes.size(), parsedSkeleton, &error));
	assert(parsedSkeleton.Identity.Value == 0x1234567890ABCDEF);
	assert(parsedSkeleton.Bones.size() == 3);
	assert(parsedSkeleton.Bones[1].NameStr == "Spine");
	assert(parsedSkeleton.SubtreeIndices[0].size() == 2);

	Asset::WAnimationClipData clip;
	clip.Identity = AssetId { 0xFEDCBA0987654321 };
	clip.Name = "Walk";
	clip.Duration = 1.0f;
	clip.HasRootMotion = true;
	clip.RootTranslation = {
		{ 0.0f, glm::vec3(0.0f, 0.0f, 0.0f) },
		{ 1.0f, glm::vec3(0.0f, 0.0f, 2.0f) },
	};

	Asset::AnimationChannel chRoot;
	chRoot.BoneNameStr = "Root";
	chRoot.BoneName = StringPool::Get().InternName("Root");
	chRoot.PositionKeys = {
		{ 0.0f, glm::vec3(0.0f, 0.0f, 0.0f) },
		{ 1.0f, glm::vec3(0.0f, 0.0f, 2.0f) },
	};

	Asset::AnimationChannel chSpine;
	chSpine.BoneNameStr = "Spine";
	chSpine.BoneName = StringPool::Get().InternName("Spine");
	chSpine.PositionKeys = {
		{ 0.0f, glm::vec3(0.0f, 1.0f, 0.0f) },
		{ 1.0f, glm::vec3(0.0f, 1.2f, 0.0f) },
	};

	clip.Channels = { chRoot, chSpine };

	std::vector<uint8_t> clipBytes = Asset::WAnimationClipIO::Serialize(clip);
	assert(!clipBytes.empty());

	Asset::WAnimationClipData parsedClip;
	assert(Asset::WAnimationClipIO::Parse(clipBytes.data(), clipBytes.size(), parsedClip, &error));
	assert(parsedClip.Channels.size() == 2);
	assert(parsedClip.RootTranslation.size() == 2);

	std::vector<JointTransform> sampledPose;
	glm::vec3 sampledRootPos(0.0f);
	assert(Asset::WAnimationClipIO::SampleAnimationClip(parsedClip, 0.5f, true, parsedSkeleton, sampledPose, &sampledRootPos));
	assert(sampledPose.size() == 3);
	assert(std::abs(sampledRootPos.z - 1.0f) < 1e-4f);
	assert(std::abs(sampledPose[1].Translation.y - 1.1f) < 1e-4f);

	std::cout << "[PASS] TestSkeletonAndAnimationClipIO\n";
}

static void TestRecursiveMask()
{
	const Asset::WModelData model = MakePoseModel();
	AnimGraph graph;
	AnimState idle;
	idle.Name = "Idle";
	idle.ClipName = "A";

	AnimLayer recursiveLayer;
	recursiveLayer.Name = "UpperBody";
	recursiveLayer.ClipName = "Aim";
	recursiveLayer.WeightParameter = "AimWeight";
	recursiveLayer.RecursiveMask = true;
	recursiveLayer.BoneMask = { { "Spine", 1.0f } };

	graph.AddState(idle);
	graph.AddLayer(recursiveLayer);
	graph.SetInitialState("Idle");
	graph.SetFloat("AimWeight", 1.0f);

	AnimPose posed;
	assert(graph.EvaluatePose(model, posed));
	assert(std::abs(posed.Joints[0].Translation.x) < 1e-4f);
	assert(std::abs(posed.Joints[1].Translation.x - 0.5f) < 1e-3f);
	assert(std::abs(posed.Joints[2].Translation.x - 0.0f) < 1e-3f);

	std::cout << "[PASS] TestRecursiveMask\n";
}

#define CHECK_P3(cond) do { if (!(cond)) { std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; std::exit(1); } } while(0)

static void Test3DAnimationEventsAndNotifyStatesWrapAround()
{
	Asset::WAnimationClipData clip;
	clip.Identity = AssetId { 0xABCD1234567890EFULL };
	clip.Name = "SwordCombo";
	clip.Duration = 1.0f;
	clip.SampleRate = 30.0f;
	clip.Loop = true;
	clip.Events.push_back({ 0.25f, StringPool::Get().InternName("Footstep_L"), "Footstep_L", "stone" });
	clip.Events.push_back({ 0.90f, StringPool::Get().InternName("Footstep_R"), "Footstep_R", "stone" });
	clip.NotifyStates.push_back({ 0.30f, 0.65f, StringPool::Get().InternName("HitWindow"), "HitWindow", "sword_arc" });
	clip.SyncMarkers.push_back({ 0.25f, StringPool::Get().InternName("LeftFootDown"), "LeftFootDown" });

	// Round-trip persistence of NotifyStates & SyncMarkers
	const std::vector<uint8_t> bytes = Asset::WAnimationClipIO::Serialize(clip);
	Asset::WAnimationClipData reloaded;
	std::string err;
	CHECK_P3(Asset::WAnimationClipIO::Parse(bytes.data(), bytes.size(), reloaded, &err));
	CHECK_P3(reloaded.Events.size() == 2u);
	CHECK_P3(reloaded.NotifyStates.size() == 1u);
	CHECK_P3(reloaded.NotifyStates[0].NameStr == "HitWindow");
	CHECK_P3(std::fabs(reloaded.NotifyStates[0].StartTime - 0.30f) < 1e-5f);
	CHECK_P3(reloaded.SyncMarkers.size() == 1u);

	// Step across 0.20 -> 0.40: triggers Footstep_L and HitWindow Begin
	std::vector<const Asset::AnimationEvent*> evs;
	Asset::WAnimationClipIO::CollectTriggeredEvents(reloaded, 0.20f, 0.40f, true, evs);
	CHECK_P3(evs.size() == 1u && evs[0]->NameStr == "Footstep_L");

	std::vector<Asset::TriggeredNotifyState> nss;
	Asset::WAnimationClipIO::CollectActiveNotifyStates(reloaded, 0.20f, 0.40f, true, nss);
	CHECK_P3(nss.size() == 1u && nss[0].Phase == Asset::NotifyStatePhase::Begin);

	// Step inside window 0.40 -> 0.55: Tick
	Asset::WAnimationClipIO::CollectActiveNotifyStates(reloaded, 0.40f, 0.55f, true, nss);
	CHECK_P3(nss.size() == 1u && nss[0].Phase == Asset::NotifyStatePhase::Tick);

	// Step out of window 0.55 -> 0.75: End
	Asset::WAnimationClipIO::CollectActiveNotifyStates(reloaded, 0.55f, 0.75f, true, nss);
	CHECK_P3(nss.size() == 1u && nss[0].Phase == Asset::NotifyStatePhase::End);

	// Loop wrap 0.85 -> 0.30: triggers BOTH Footstep_R (0.90) AND Footstep_L (0.25) without dropping either!
	Asset::WAnimationClipIO::CollectTriggeredEvents(reloaded, 0.85f, 0.30f, true, evs);
	CHECK_P3(evs.size() == 2u);
	std::cout << "[PASS] Test3DAnimationEventsAndNotifyStatesWrapAround\n";
}

static void TestAdditiveInertializationSyncGroupAndMontageInvariants()
{
	// 1. Additive exact inverse invariant: ApplyAdditive(base, MakeAdditive(target, base), 1.0) == target
	AnimPose basePose;
	basePose.Joints.resize(2);
	basePose.Joints[0].Translation = { 0.0f, 1.0f, 0.0f };
	basePose.Joints[0].Rotation = glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	basePose.Joints[1].Translation = { 0.3f, 0.5f, 0.0f };
	basePose.Joints[1].Rotation = glm::angleAxis(glm::radians(-15.0f), glm::vec3(1.0f, 0.0f, 0.0f));

	AnimPose targetPose = basePose;
	targetPose.Joints[0].Translation = { 0.25f, 1.35f, -0.4f };
	targetPose.Joints[0].Rotation = glm::angleAxis(glm::radians(70.0f), glm::normalize(glm::vec3(0.2f, 0.9f, 0.3f)));
	targetPose.Joints[1].Translation = { 0.5f, 0.9f, 0.2f };
	targetPose.Joints[1].Rotation = glm::angleAxis(glm::radians(40.0f), glm::vec3(0.0f, 0.0f, 1.0f));

	const AnimPose additive = AnimPose::MakeAdditive(targetPose, basePose);
	const AnimPose reconstructed = AnimPose::ApplyAdditive(basePose, additive, 1.0f);
	for (size_t i = 0; i < 2; ++i)
	{
		CHECK_P3(glm::length(reconstructed.Joints[i].Translation - targetPose.Joints[i].Translation) < 1e-4f);
		const float dotQ = std::fabs(glm::dot(reconstructed.Joints[i].Rotation, targetPose.Joints[i].Rotation));
		CHECK_P3(dotQ > 0.9999f);
	}

	// 2. Quintic Inertialization C2 zero-overshoot mathematical invariant
	const float x0 = 1.25f;
	const float v0 = -0.8f;
	const float dur = 0.30f;
	CHECK_P3(std::fabs(PoseInertializer::EvaluateQuinticDecay(x0, v0, dur, 0.0f) - x0) < 1e-5f);
	CHECK_P3(std::fabs(PoseInertializer::EvaluateQuinticDecay(x0, v0, dur, dur)) < 1e-6f);
	float prevVal = x0;
	for (int s = 1; s <= 30; ++s)
	{
		const float t = dur * static_cast<float>(s) / 30.0f;
		const float val = PoseInertializer::EvaluateQuinticDecay(x0, v0, dur, t);
		CHECK_P3(val >= -1e-5f && val <= prevVal + 1e-5f); // strictly non-negative (zero overshoot) & monotonic decay
		prevVal = val;
	}

	// 3. Full PoseInertializer transition + Montage BlendIn/Out + .wanimgraph round-trip
	const Asset::WModelData model = MakePoseModel();
	AnimGraph graph;
	AnimState stA;
	stA.Name = "Walk";
	stA.ClipName = "A";
	stA.SyncGroup = "Locomotion";
	AnimTransition tr;
	tr.TargetState = "Run";
	tr.Duration = 0.25f;
	tr.UseInertialization = true;
	tr.ConditionExpression = "Speed > 3.0";
	stA.Transitions.push_back(tr);

	AnimState stB;
	stB.Name = "Run";
	stB.ClipName = "Aim";
	stB.SyncGroup = "Locomotion";

	AnimLayer addLayer;
	addLayer.Name = "Breathing";
	addLayer.ClipName = "Aim";
	addLayer.WeightParameter = "BreathWeight";
	addLayer.IsAdditive = true;
	addLayer.ReferenceClipName = "A";
	addLayer.BoneMask = { { "Spine", 1.0f } };

	graph.AddState(stA);
	graph.AddState(stB);
	graph.AddLayer(addLayer);
	graph.SetInitialState("Walk");

	AnimPose p0, p1;
	graph.Update(0.016f);
	CHECK_P3(graph.EvaluatePose(model, p0));
	graph.SetFloat("Speed", 5.0f);
	graph.Update(0.016f);
	CHECK_P3(graph.GetCurrentStateName() == "Run");
	CHECK_P3(graph.EvaluatePose(model, p1));
	CHECK_P3(graph.IsInertializing());
	for (int f = 0; f < 25; ++f)
	{
		graph.Update(0.016f);
		graph.EvaluatePose(model, p1);
	}
	CHECK_P3(!graph.IsInertializing());

	// Montage dynamic playback & auto-completion
	AnimMontageRequest mreq;
	mreq.ClipName = "Aim";
	mreq.BlendIn = 0.1f;
	mreq.BlendOut = 0.1f;
	mreq.Weight = 1.0f;
	graph.PlayMontage(mreq);
	CHECK_P3(graph.IsMontagePlaying());
	AnimPose pm;
	graph.Update(0.2f);
	CHECK_P3(graph.EvaluatePose(model, pm));
	graph.StopMontage(0.1f);
	graph.Update(0.15f);
	CHECK_P3(!graph.IsMontagePlaying());

	// .wanimgraph round-trip for sync_group, transition_inertial, additive, reference
	const std::string gPath = "tmp/p3_animgraph_roundtrip.wanimgraph";
	std::filesystem::create_directories("tmp");
	std::string err;
	CHECK_P3(graph.SaveToFile(gPath, &err));
	AnimGraph reloaded;
	CHECK_P3(reloaded.LoadFromFile(gPath, &err));
	const AnimState* rWalk = reloaded.FindState("Walk");
	CHECK_P3(rWalk != nullptr && rWalk->SyncGroup == "Locomotion");
	CHECK_P3(rWalk->Transitions.size() == 1u && rWalk->Transitions[0].UseInertialization);
	CHECK_P3(reloaded.GetLayers().size() == 1u && reloaded.GetLayers()[0].IsAdditive && reloaded.GetLayers()[0].ReferenceClipName == "A");
	std::error_code ec;
	std::filesystem::remove(gPath, ec);
	std::cout << "[PASS] TestAdditiveInertializationSyncGroupAndMontageInvariants\n";
}

static void TestRealMannequinBoneSocketAttachmentAndRetargeter()
{
	// 1. Real mannequin.wmodel bone socket tracking invariant
	const std::string manPath = "Engine/content/models/characters/mannequin.wmodel";
	WorldContext ctx;
	Scene scene(ctx);
	AnimationSystem::ClearCache();

	const entt::entity hero = scene.GetRegistry().create();
	UUIDComponent heroId;
	heroId.ID = UUID(0x1122334455667788ULL);
	scene.GetRegistry().emplace<UUIDComponent>(hero, heroId);
	TransformComponent heroXf;
	heroXf.Location = { 3.0f, 0.5f, -2.0f };
	scene.GetRegistry().emplace<TransformComponent>(hero, heroXf);
	SkinnedMeshRendererComponent smr;
	smr.Mesh = AssetRef::FromPath(manPath);
	scene.GetRegistry().emplace<SkinnedMeshRendererComponent>(hero, smr);

	const entt::entity sword = scene.GetRegistry().create();
	TransformComponent swordXf;
	scene.GetRegistry().emplace<TransformComponent>(sword, swordXf);
	BoneSocketAttachmentComponent attach;
	attach.TargetEntityUuid = 0x1122334455667788ULL;
	attach.SocketOrBoneName = StringPool::Get().InternName("Hand.R");
	attach.LocalPositionOffset = { 0.0f, 0.15f, 0.0f };
	scene.GetRegistry().emplace<BoneSocketAttachmentComponent>(sword, attach);

	AnimationSystem::Update(scene, 0.016f);
	AnimationSystem::UpdateSocketAttachments(scene);

	const auto& resolvedAttach = scene.GetRegistry().get<BoneSocketAttachmentComponent>(sword);
	CHECK_P3(resolvedAttach.AttachedValid == 1u);
	glm::mat4 expectedHandWorld(1.0f);
	CHECK_P3(AnimationSystem::TryGetBoneOrSocketWorldMatrix(scene, hero, "Hand.R", expectedHandWorld));
	const glm::vec3 handWorldPos(expectedHandWorld[3]);
	const glm::vec3 swordWorldPos = scene.GetRegistry().get<TransformComponent>(sword).Location;
	// Sword must sit strictly 0.15m from Hand.R along its local Y axis, near hero world origin (3.0, 0.5, -2.0)
	CHECK_P3(std::fabs(glm::distance(swordWorldPos, handWorldPos) - 0.15f) < 1e-3f);
	CHECK_P3(glm::distance(handWorldPos, heroXf.Location) < 2.5f);

	// 2. Cross-skeleton humanoid retargeter invariant (Mixamo 1.8m -> Giant 2.25m, 1.25x pelvis scale)
	Asset::WSkeletonData srcSkel, dstSkel;
	auto addBone = [](Asset::WSkeletonData& sk, const char* name, int32_t parent, glm::vec3 t)
	{
		Asset::SkeletonBone b;
		b.NameStr = name;
		b.Name = StringPool::Get().InternName(name);
		b.ParentIndex = parent;
		b.BindPoseLocal.Translation = t;
		sk.Bones.push_back(b);
	};
	addBone(srcSkel, "mixamorig:Hips", -1, { 0.0f, 1.00f, 0.0f });
	addBone(srcSkel, "mixamorig:Spine", 0, { 0.0f, 0.15f, 0.0f });
	addBone(srcSkel, "mixamorig:LeftUpLeg", 0, { -0.10f, -0.05f, 0.0f });
	addBone(srcSkel, "mixamorig:LeftFoot", 2, { 0.0f, -0.95f, 0.0f });
	addBone(srcSkel, "mixamorig:RightHand", 1, { 0.50f, 0.30f, 0.0f });

	addBone(dstSkel, "Pelvis", -1, { 0.0f, 1.25f, 0.0f });
	addBone(dstSkel, "Spine01", 0, { 0.0f, 0.20f, 0.0f });
	addBone(dstSkel, "Thigh.L", 0, { -0.13f, -0.06f, 0.0f });
	addBone(dstSkel, "Foot.L", 2, { 0.0f, -1.19f, 0.0f });
	addBone(dstSkel, "Hand.R", 1, { 0.65f, 0.38f, 0.0f });

	const SkeletonRetargetMap rmap = SkeletonRetargeter::BuildAutoHumanoidMap(srcSkel, dstSkel);
	CHECK_P3(rmap.MappedBoneCount() == 5u);
	CHECK_P3(std::fabs(rmap.RootHeightScale - 1.25f) < 0.05f);

	std::vector<JointTransform> srcPose(5);
	for (size_t i = 0; i < 5; ++i) srcPose[i] = srcSkel.Bones[i].BindPoseLocal;
	srcPose[0].Translation.y += 0.20f; // jump +0.20m on source
	srcPose[4].Rotation = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));

	std::vector<JointTransform> dstPose;
	CHECK_P3(SkeletonRetargeter::RetargetPose(srcSkel, dstSkel, rmap, srcPose, dstPose));
	CHECK_P3(dstPose.size() == 5u);
	// Giant jump height scales proportionally (~0.20 * 1.25 = 0.25m above 1.25m bind -> ~1.50m)
	CHECK_P3(std::fabs((dstPose[0].Translation.y - 1.25f) - 0.20f * rmap.RootHeightScale) < 1e-4f);
	CHECK_P3(std::fabs(glm::dot(dstPose[4].Rotation, srcPose[4].Rotation)) > 0.9999f);
	std::cout << "[PASS] TestRealMannequinBoneSocketAttachmentAndRetargeter (scale=" << rmap.RootHeightScale << "x)\n";
}

static void TestMotionMatchingOnRealMannequinClips()
{
	Asset::WSkeletonData skel;
	std::string err;
	CHECK_P3(Asset::WSkeletonIO::ReadFile("Engine/content/models/characters/mannequin.wskeleton", skel, &err));

	const char* clipPaths[4] = {
		"Engine/content/animation/mannequin_idle.wclip",
		"Engine/content/animation/mannequin_walk.wclip",
		"Engine/content/animation/mannequin_run.wclip",
		"Engine/content/animation/mannequin_strafeleft.wclip",
	};
	MotionMatchingDatabase db;
	for (const char* cp : clipPaths)
	{
		Asset::WAnimationClipData clip;
		CHECK_P3(Asset::WAnimationClipIO::ReadFile(cp, clip, &err));
		db.AddClip(clip);
	}
	CHECK_P3(db.Build(skel, 30.0f));
	CHECK_P3(db.GetCandidateCount() >= 40u);

	// Query stationary trajectory -> must match Idle (index 0)
	MotionMatchingQuery idleQ;
	idleQ.RootVelXZ = { 0.0f, 0.0f };
	idleQ.FutureLocalPosXZ = { glm::vec2(0,0), glm::vec2(0,0), glm::vec2(0,0) };
	const MotionMatchingResult rIdle = db.Query(idleQ);
	CHECK_P3(rIdle.ClipIndex == 0);

	// Query fast forward sprint trajectory -> must match Run or Walk (non-idle forward locomotion)
	MotionMatchingQuery runQ;
	runQ.RootVelXZ = { 0.0f, 5.5f };
	runQ.FutureLocalPosXZ = { glm::vec2(0.0f, 1.1f), glm::vec2(0.0f, 2.2f), glm::vec2(0.0f, 3.3f) };
	const MotionMatchingResult rRun = db.Query(runQ);
	CHECK_P3(rRun.ClipIndex == 1 || rRun.ClipIndex == 2);

	// Controller updates smoothly across Idle -> Run transition with inertialization
	MotionMatchingController ctrl;
	ctrl.SetDatabase(&db, &skel);
	ctrl.SetSearchInterval(0.05f);
	AnimPose pose;
	CHECK_P3(ctrl.Update(0.033f, idleQ, MotionMatchingWeights{}, pose));
	CHECK_P3(pose.Joints.size() == skel.Bones.size());
	CHECK_P3(ctrl.GetCurrentClipIndex() == 0);
	for (int f = 0; f < 10; ++f)
		CHECK_P3(ctrl.Update(0.033f, runQ, MotionMatchingWeights{}, pose));
	CHECK_P3(ctrl.GetCurrentClipIndex() == 1 || ctrl.GetCurrentClipIndex() == 2);
	CHECK_P3(ctrl.GetSwitchCount() >= 1u);
	std::cout << "[PASS] TestMotionMatchingOnRealMannequinClips (candidates=" << db.GetCandidateCount()
	          << ", idleClip=" << rIdle.ClipIndex << ", runClip=" << rRun.ClipIndex << ")\n";
}

static void TestCinematicSequencerSixTracksRoundTrip()
{
	SequenceAssetData seq;
	seq.Identity = AssetId { 0x5E01020304050607ULL };
	seq.Name = "BossIntroCutscene";
	seq.Duration = 2.0f;
	seq.FrameRate = 30.0f;
	seq.Loop = false;

	seq.TransformTracks.push_back({ "Hero", {
		{ 0.0f, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } },
		{ 2.0f, { 4.0f, 0.0f, 2.0f }, { 0.0f, 90.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } }
	}});
	seq.MorphTracks.push_back({ "Hero", 0u, { { 0.0f, 0.0f }, { 2.0f, 1.0f } } });
	seq.CameraTracks.push_back({ "CineCam", { { 0.0f, 60.0f }, { 2.0f, 36.0f } } });
	seq.LightTracks.push_back({ "KeyLight", { { 0.0f, 1.0f, { 1.0f, 1.0f, 1.0f } }, { 2.0f, 5.0f, { 1.0f, 0.6f, 0.4f } } } });
	seq.Events.push_back({ 0.5f, "RoarCue", "boss_01" });

	// Disk write & independent reload round-trip
	const std::string seqPath = "tmp/p5_boss_intro.wseq";
	std::filesystem::create_directories("tmp");
	std::string err;
	CHECK_P3(SequenceIO::WriteFile(seqPath, seq, &err));
	SequenceAssetData reloaded;
	CHECK_P3(SequenceIO::ReadFile(seqPath, reloaded, &err));
	CHECK_P3(reloaded.Name == "BossIntroCutscene");
	CHECK_P3(reloaded.TotalTrackCount() == 5u);

	// Drive real Scene entities through SequencerSystem::Update
	WorldContext ctx;
	Scene scene(ctx);
	SequencerSystem::ClearCache();

	const entt::entity hero = scene.GetRegistry().create();
	scene.GetRegistry().emplace<TagComponent>(hero, TagComponent("Hero"));
	scene.GetRegistry().emplace<TransformComponent>(hero);
	scene.GetRegistry().emplace<MorphTargetComponent>(hero);

	const entt::entity cam = scene.GetRegistry().create();
	scene.GetRegistry().emplace<TagComponent>(cam, TagComponent("CineCam"));
	scene.GetRegistry().emplace<CameraComponent>(cam);

	const entt::entity light = scene.GetRegistry().create();
	scene.GetRegistry().emplace<TagComponent>(light, TagComponent("KeyLight"));
	scene.GetRegistry().emplace<PointLightComponent>(light);

	const entt::entity director = scene.GetRegistry().create();
	SequencerComponent sc;
	sc.SequenceAsset = AssetRef::FromPath(seqPath);
	sc.Playing = 1;
	scene.GetRegistry().emplace<SequencerComponent>(director, sc);

	scene.ClearAnimationEvents();
	SequencerSystem::Update(scene, 1.0f); // advance to midpoint t = 1.0s

	const auto& heroXf = scene.GetRegistry().get<TransformComponent>(hero);
	CHECK_P3(std::fabs(heroXf.Location.x - 2.0f) < 1e-3f && std::fabs(heroXf.Location.z - 1.0f) < 1e-3f);
	CHECK_P3(std::fabs(scene.GetRegistry().get<MorphTargetComponent>(hero).GetChannelWeight(0) - 0.5f) < 1e-3f);
	CHECK_P3(std::fabs(scene.GetRegistry().get<CameraComponent>(cam).Camera.m_PerspectiveFOV - 48.0f) < 1e-3f);
	CHECK_P3(std::fabs(scene.GetRegistry().get<PointLightComponent>(light).Intensity - 3.0f) < 1e-3f);
	CHECK_P3(scene.GetAnimationEvents().size() == 1u && scene.GetAnimationEvents()[0].EventTag == "seq:RoarCue");

	const auto& liveSc = scene.GetRegistry().get<SequencerComponent>(director);
	CHECK_P3(liveSc.Loaded == 1u && liveSc.ActiveTrackCount == 5u && std::fabs(liveSc.Duration - 2.0f) < 1e-4f);

	std::error_code ec;
	std::filesystem::remove(seqPath, ec);
	std::cout << "[PASS] TestCinematicSequencerSixTracksRoundTrip\n";
}

static void TestCinematicSequencerKeyframeRecordingAndTolerance()
{
	SequenceAssetData seq;
	seq.Identity = GenerateAssetId();
	seq.Name = "TestKeyRecord";
	seq.Duration = 5.0f;
	seq.FrameRate = 30.0f;

	auto recordKey = [&](const std::string& entName, float time, const glm::vec3& loc, const glm::vec3& rot, const glm::vec3& scl)
	{
		SeqTransformTrack* tr = nullptr;
		for (auto& track : seq.TransformTracks)
		{
			if (track.TargetEntityName == entName) { tr = &track; break; }
		}
		if (!tr)
		{
			seq.TransformTracks.push_back({ entName, {} });
			tr = &seq.TransformTracks.back();
		}
		bool updated = false;
		for (auto& k : tr->Keys)
		{
			if (std::abs(k.Time - time) < 0.02f)
			{
				k.Location = loc;
				k.RotationEulerDeg = rot;
				k.Scale = scl;
				updated = true;
				break;
			}
		}
		if (!updated)
		{
			tr->Keys.push_back({ time, loc, rot, scl });
			std::sort(tr->Keys.begin(), tr->Keys.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
		}
	};

	// 1. Initial key insertion
	recordKey("Hero", 1.0f, { 10.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f });
	CHECK_P3(seq.TransformTracks.size() == 1u);
	CHECK_P3(seq.TransformTracks[0].Keys.size() == 1u);
	CHECK_P3(seq.TransformTracks[0].Keys[0].Location.x == 10.0f);

	// 2. Tolerance-based in-place update (t = 1.01s within 0.02s of 1.0s)
	recordKey("Hero", 1.01f, { 12.5f, 0.0f, 0.0f }, { 0.0f, 45.0f, 0.0f }, { 1.0f, 1.0f, 1.0f });
	CHECK_P3(seq.TransformTracks.size() == 1u);
	CHECK_P3(seq.TransformTracks[0].Keys.size() == 1u); // Must not duplicate!
	CHECK_P3(seq.TransformTracks[0].Keys[0].Location.x == 12.5f);
	CHECK_P3(seq.TransformTracks[0].Keys[0].RotationEulerDeg.y == 45.0f);

	// 3. New key outside tolerance
	recordKey("Hero", 2.5f, { 25.0f, 0.0f, 5.0f }, { 0.0f, 90.0f, 0.0f }, { 1.0f, 1.0f, 1.0f });
	CHECK_P3(seq.TransformTracks[0].Keys.size() == 2u);
	CHECK_P3(seq.TransformTracks[0].Keys[0].Time < seq.TransformTracks[0].Keys[1].Time);

	// 4. Auto-create new track for second entity
	recordKey("PropBox", 0.5f, { 0.0f, 2.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 2.0f, 2.0f, 2.0f });
	CHECK_P3(seq.TransformTracks.size() == 2u);
	CHECK_P3(seq.TransformTracks[1].TargetEntityName == "PropBox");
	CHECK_P3(seq.TransformTracks[1].Keys.size() == 1u);

	std::cout << "[PASS] TestCinematicSequencerKeyframeRecordingAndTolerance\n";
}

static void TestSequencerCompactTimelineAndToolbarLayout()
{
	float viewStart = 0.0f;
	float viewEnd = 10.0f;
	SequencerTimeline::NormalizeViewRange(10.0f, viewStart, viewEnd);
	CHECK_P3(std::fabs(viewStart - 0.0f) < 1e-4f && std::fabs(viewEnd - 10.0f) < 1e-4f);

	SequencerTimeline::ZoomViewAtTime(10.0f, 4.0f, 0.5f, viewStart, viewEnd);
	CHECK_P3(std::fabs((viewEnd - viewStart) - 5.0f) < 1e-3f);
	CHECK_P3(viewStart >= 0.0f && viewEnd <= 10.0f);
	const float anchorLaneXBefore = SequencerTimeline::TimeToLaneX(4.0f, viewStart, viewEnd, 100.0f, 500.0f);
	CHECK_P3(std::fabs(anchorLaneXBefore - 300.0f) < 1e-2f);

	const float mappedTime = SequencerTimeline::LaneXToTime(anchorLaneXBefore, viewStart, viewEnd, 100.0f, 500.0f, 10.0f);
	CHECK_P3(std::fabs(mappedTime - 4.0f) < 1e-3f);

	SequencerTimeline::PanViewByDelta(10.0f, 8.0f, viewStart, viewEnd);
	CHECK_P3(std::fabs(viewEnd - 10.0f) < 1e-3f && std::fabs(viewStart - 5.0f) < 1e-3f);

	SeqAnimClipSpan clipSpan;
	clipSpan.StartTime = 1.0f;
	clipSpan.EndTime = 2.5f;
	SequencerTimeline::MoveClipSpan(clipSpan, 4.0f, 5.0f);
	CHECK_P3(std::fabs(clipSpan.StartTime - 3.5f) < 1e-4f && std::fabs(clipSpan.EndTime - 5.0f) < 1e-4f);

	SequencerTimeline::ResizeClipSpanStart(clipSpan, 4.99f, 5.0f);
	CHECK_P3(clipSpan.EndTime - clipSpan.StartTime >= 0.05f - 1e-4f);

	SequencerTimeline::ResizeClipSpanEnd(clipSpan, 1.0f, 5.0f);
	CHECK_P3(clipSpan.EndTime - clipSpan.StartTime >= 0.05f - 1e-4f);

	const float snapped = SequencerTimeline::SnapTimeToFrame(1.012f, 30.0f, 5.0f);
	CHECK_P3(std::fabs(snapped - 1.0f) < 1e-3f);

	const float widths[] = { 360.0f, 480.0f, 640.0f, 720.0f, 960.0f, 1280.0f };
	for (float panelWidth : widths)
	{
		const SequencerTimeline::ToolbarLayoutPlan plan = SequencerTimeline::ComputeToolbarLayout(
			10.0f, panelWidth, 4.0f, 4.0f, 160.0f, 76.0f, 120.0f, 112.0f, 68.0f, 176.0f, 112.0f, 184.0f, 64.0f);
		CHECK_P3(plan.LeftMaxX <= plan.RightClusterX - 4.0f + 1e-3f);
		if (panelWidth >= 480.0f)
		{
			CHECK_P3(plan.ShowSequencePicker);
			CHECK_P3(plan.SequencePickerX + plan.SequencePickerW + 4.0f <= plan.TransportX + 1e-3f);
		}
		if (panelWidth >= 960.0f)
		{
			CHECK_P3(plan.ShowTrackActions);
			CHECK_P3(plan.ShowFullReadout);
			CHECK_P3(plan.ShowScrubber && plan.ScrubberW >= 64.0f);
		}
		if (panelWidth >= 640.0f)
		{
			CHECK_P3(plan.ShowTrackActions);
		}
	}

	const SequencerTimeline::ToolbarLayoutPlan planAtZero = SequencerTimeline::ComputeToolbarLayout(
		10.0f, 960.0f, 4.0f, 4.0f, 160.0f, 76.0f, 120.0f, 112.0f, 68.0f, 176.0f, 112.0f, 184.0f, 64.0f);
	const SequencerTimeline::ToolbarLayoutPlan planAtMid = SequencerTimeline::ComputeToolbarLayout(
		10.0f, 960.0f, 4.0f, 4.0f, 160.0f, 76.0f, 120.0f, 112.0f, 68.0f, 176.0f, 112.0f, 184.0f, 64.0f);
	CHECK_P3(std::fabs(planAtZero.TrackActionsX - planAtMid.TrackActionsX) < 1e-4f);
	CHECK_P3(std::fabs(planAtZero.ScrubberX - planAtMid.ScrubberX) < 1e-4f);
	CHECK_P3(std::fabs(planAtZero.ScrubberW - planAtMid.ScrubberW) < 1e-4f);

	std::cout << "[PASS] TestSequencerCompactTimelineAndToolbarLayout\n";
}

static void TestSequencerEditorTakeoverAndPausedEvaluation()
{
	SequenceAssetData seq;
	seq.Identity = GenerateAssetId();
	seq.Name = "TakeoverCheck";
	seq.Duration = 2.0f;
	seq.FrameRate = 30.0f;
	seq.Loop = false;

	SeqTransformTrack tr;
	tr.TargetEntityName = "TakeoverHero";
	tr.Keys.push_back({ 0.0f, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } });
	tr.Keys.push_back({ 2.0f, { 10.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } });
	seq.TransformTracks.push_back(std::move(tr));

	std::filesystem::create_directories("tmp");
	const std::string seqPath = "tmp/p5_takeover_test.wseq";
	std::string err;
	CHECK_P3(SequenceIO::WriteFile(seqPath, seq, &err));

	SequencerSystem::ClearCache();
	WorldContext ctx;
	Scene editScene(ctx);
	const entt::entity hero = editScene.GetRegistry().create();
	editScene.GetRegistry().emplace<TagComponent>(hero, TagComponent("TakeoverHero"));
	editScene.GetRegistry().emplace<TransformComponent>(hero);

	const entt::entity director = editScene.GetRegistry().create();
	SequencerComponent comp;
	comp.SequenceAsset = AssetRef::FromPath(seqPath);
	comp.Playing = 1;
	comp.CurrentTime = 0.0f;
	editScene.GetRegistry().emplace<SequencerComponent>(director, comp);

	SequencerSystem::SetEditorControlScene(&editScene, true);
	CHECK_P3(SequencerSystem::IsEditorControlActive(&editScene));
	SequencerSystem::Update(editScene, 1.0f);

	const auto& compAfterTakeover = editScene.GetRegistry().get<SequencerComponent>(director);
	CHECK_P3(compAfterTakeover.Playing == 1u);
	CHECK_P3(std::fabs(compAfterTakeover.CurrentTime) < 1e-4f);
	CHECK_P3(std::fabs(editScene.GetRegistry().get<TransformComponent>(hero).Location.x) < 1e-4f);

	editScene.GetRegistry().get<TransformComponent>(hero).Location.x = 42.0f;
	SequencerSystem::Update(editScene, 0.5f);
	CHECK_P3(std::fabs(editScene.GetRegistry().get<TransformComponent>(hero).Location.x - 42.0f) < 1e-4f);

	SequencerSystem::SetEditorControlScene(&editScene, false);
	CHECK_P3(!SequencerSystem::IsEditorControlActive(&editScene));
	SequencerSystem::Update(editScene, 1.0f);
	CHECK_P3(std::fabs(editScene.GetRegistry().get<SequencerComponent>(director).CurrentTime - 1.0f) < 1e-4f);
	CHECK_P3(std::fabs(editScene.GetRegistry().get<TransformComponent>(hero).Location.x - 5.0f) < 1e-3f);

	editScene.GetRegistry().get<SequencerComponent>(director).Playing = 0;
	SequencerSystem::Update(editScene, 0.016f);
	editScene.GetRegistry().get<TransformComponent>(hero).Location.x = 77.0f;
	SequencerSystem::Update(editScene, 0.016f);
	CHECK_P3(std::fabs(editScene.GetRegistry().get<TransformComponent>(hero).Location.x - 77.0f) < 1e-4f);

	editScene.GetRegistry().get<SequencerComponent>(director).CurrentTime = 2.0f;
	SequencerSystem::Update(editScene, 0.016f);
	CHECK_P3(std::fabs(editScene.GetRegistry().get<TransformComponent>(hero).Location.x - 10.0f) < 1e-3f);

	std::error_code ec;
	std::filesystem::remove(seqPath, ec);
	std::cout << "[PASS] TestSequencerEditorTakeoverAndPausedEvaluation\n";
}



static void TestMotionMatchingWmmRoundTripAndSceneSystem()
{
	const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "we_motionmatch_roundtrip";
	std::error_code ec;
	std::filesystem::create_directories(tmpDir, ec);
	const std::filesystem::path wmmFile = tmpDir / "test_locomotion.wmm";

	MotionMatchingAssetData src;
	src.Identity = GenerateAssetId();
	src.Name = "TestLocomotionMM";
	src.SkeletonPath = "Engine/content/models/characters/mannequin.wskeleton";
	src.SampleRate = 30.0f;
	src.ClipPaths = {
		"Engine/content/animation/mannequin_idle.wclip",
		"Engine/content/animation/mannequin_walk.wclip",
		"Engine/content/animation/mannequin_run.wclip",
	};
	std::string err;
	CHECK_P3(MotionMatchingIO::WriteFile(wmmFile.string(), src, &err));

	MotionMatchingAssetData reloaded;
	CHECK_P3(MotionMatchingIO::ReadFile(wmmFile.string(), reloaded, &err));
	CHECK_P3(reloaded.Name == src.Name);
	CHECK_P3(reloaded.Identity == src.Identity);
	CHECK_P3(reloaded.ClipPaths.size() == 3u);
	CHECK_P3(reloaded.SkeletonPath == src.SkeletonPath);

	// Step real Scene with MotionMatchingComponent on real mannequin model
	MotionMatchingSystem::ClearCache();
	WorldContext ctx;
	Scene scene(ctx);
	Entity ent = Entity::CreateEntity(&scene, "MMHero");
	ent.AddComponent<TransformComponent>();
	auto& smr = ent.AddComponent<SkinnedMeshRendererComponent>();
	smr.Mesh = AssetRef::FromPath("Engine/content/models/characters/mannequin.wmodel");
	auto& mm = ent.AddComponent<MotionMatchingComponent>();
	mm.DatabaseAsset = AssetRef::FromPath(wmmFile.string());
	mm.DesiredVelocity = glm::vec3(0.0f, 0.0f, 4.5f);
	mm.Enabled = 1;

	for (int f = 0; f < 10; ++f)
		MotionMatchingSystem::Update(scene, 0.033f);

	const auto& liveMm = scene.GetRegistry().get<MotionMatchingComponent>(ent);
	CHECK_P3(liveMm.DatabaseLoaded == 1u);
	CHECK_P3(liveMm.TotalPoseCount >= 20u);
	CHECK_P3(liveMm.ActiveClipIndex >= 0 && liveMm.ActiveClipIndex < 3);
	CHECK_P3(MotionMatchingSystem::GetPalette(ent) != nullptr && !MotionMatchingSystem::GetPalette(ent)->empty());

	// Also verify .wclip NotifyStates & SyncMarkers save + independent reload + RetargetClip save + reload
	Asset::WAnimationClipData origClip;
	CHECK_P3(Asset::WAnimationClipIO::ReadFile("Engine/content/animation/mannequin_walk.wclip", origClip, &err));
	Asset::AnimationNotifyState ns;
	ns.StartTime = 0.10f; ns.EndTime = 0.35f;
	ns.NameStr = "FootstepWindow"; ns.Name = StringPool::Get().InternName(ns.NameStr); ns.Payload = "dirt";
	origClip.NotifyStates.push_back(ns);
	Asset::AnimationSyncMarker mk;
	mk.Time = 0.20f; mk.NameStr = "FootL"; mk.Name = StringPool::Get().InternName(mk.NameStr);
	origClip.SyncMarkers.push_back(mk);
	const std::filesystem::path editedClipPath = tmpDir / "walk_with_notifies.wclip";
	CHECK_P3(Asset::WAnimationClipIO::WriteFile(editedClipPath.string(), origClip, &err));
	Asset::WAnimationClipData reloadedClip;
	CHECK_P3(Asset::WAnimationClipIO::ReadFile(editedClipPath.string(), reloadedClip, &err));
	CHECK_P3(reloadedClip.NotifyStates.size() >= 1u && reloadedClip.NotifyStates.back().NameStr == "FootstepWindow");
	CHECK_P3(reloadedClip.SyncMarkers.size() >= 1u && reloadedClip.SyncMarkers.back().NameStr == "FootL");

	Asset::WSkeletonData skel;
	CHECK_P3(Asset::WSkeletonIO::ReadFile("Engine/content/models/characters/mannequin.wskeleton", skel, &err));
	const SkeletonRetargetMap rmap = SkeletonRetargeter::BuildAutoHumanoidMap(skel, skel);
	CHECK_P3(rmap.Mappings.size() >= 10u);
	Asset::WAnimationClipData retargeted;
	CHECK_P3(SkeletonRetargeter::RetargetClip(reloadedClip, skel, skel, rmap, retargeted));
	const std::filesystem::path retargetPath = tmpDir / "walk_retargeted.wclip";
	CHECK_P3(Asset::WAnimationClipIO::WriteFile(retargetPath.string(), retargeted, &err));
	Asset::WAnimationClipData reloadedRetarget;
	CHECK_P3(Asset::WAnimationClipIO::ReadFile(retargetPath.string(), reloadedRetarget, &err));
	CHECK_P3(reloadedRetarget.Channels.size() >= 10u);
	CHECK_P3(reloadedRetarget.NotifyStates.size() == reloadedClip.NotifyStates.size());

	std::filesystem::remove_all(tmpDir, ec);
	std::cout << "[PASS] TestMotionMatchingWmmRoundTripAndSceneSystem\n";
}

int main()
{
	std::cout << "Starting World.AnimGraph tests...\n";
	TestJointTransformAndBlend();
	TestTwoBoneIK();
	TestFootIKTerrainPlacement();
	TestBlendSpace1D();
	TestBlendSpace2D();
	TestAnimGraphStateMachineTransitions();
	TestAnimGraphComponentLayout();
	TestShippedMannequinGraph();
	TestConditionExpressions();
	TestCrossFadeMonotonic();
	TestLayeredUpperBodyMask();
	TestAssetRoundTrip();
	TestParameterDefinitionRoundTrip();
	TestLegacyParameterFormat();
	TestInvalidParameterLinesDoNotFailLoad();
	TestEmptyTransitionRoundTrip();
	TestSkeletonAndAnimationClipIO();
	TestRecursiveMask();
	Test3DAnimationEventsAndNotifyStatesWrapAround();
	TestAdditiveInertializationSyncGroupAndMontageInvariants();
	TestRealMannequinBoneSocketAttachmentAndRetargeter();
	TestMotionMatchingOnRealMannequinClips();
	TestCinematicSequencerSixTracksRoundTrip();
	TestCinematicSequencerKeyframeRecordingAndTolerance();
	TestSequencerCompactTimelineAndToolbarLayout();
	TestSequencerEditorTakeoverAndPausedEvaluation();
	TestMotionMatchingWmmRoundTripAndSceneSystem();
	std::cout << "All World.AnimGraph tests passed successfully!\n";
	return 0;
}


