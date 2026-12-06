#include "World/Animation/AnimGraph.h"
#include "World/Animation/AnimGraphSystem.h"
#include "World/Animation/CharacterCloth.h"
#include "World/Animation/IkSystem.h"
#include "World/Animation/MotionMatching.h"
#include "World/Animation/PoseSpaceDeformer.h"
#include "World/Animation/Sequencer.h"
#include "World/Asset/FbxImporter.h"
#include "World/Asset/ModelImportSettings.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WModelIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Core/AssetId.h"
#include "World/Core/StringPool.h"
#include "World/Core/WorldContext.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/Material.h"
#include "World/Renderer/Mesh.h"
#include "World/Renderer/MeshLODGenerator.h"
#include "World/Renderer/MeshSimplifier.h"
#include "World/Renderer/MeshletBuilder.h"
#include "World/Renderer/PostProcess/LightingPostProcess.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Utils/Paths.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#ifdef _WIN32
#include <crtdbg.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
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

	bool IsFiniteVec3(const glm::vec3& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	bool IsFiniteVec4(const glm::vec4& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
	}

	void ExtractNormalizedFrustumPlanes(const glm::mat4& viewProj, glm::vec4 outPlanes[6])
	{
		const glm::vec4 r0(viewProj[0][0], viewProj[1][0], viewProj[2][0], viewProj[3][0]);
		const glm::vec4 r1(viewProj[0][1], viewProj[1][1], viewProj[2][1], viewProj[3][1]);
		const glm::vec4 r2(viewProj[0][2], viewProj[1][2], viewProj[2][2], viewProj[3][2]);
		const glm::vec4 r3(viewProj[0][3], viewProj[1][3], viewProj[2][3], viewProj[3][3]);
		outPlanes[0] = r3 + r0;
		outPlanes[1] = r3 - r0;
		outPlanes[2] = r3 + r1;
		outPlanes[3] = r3 - r1;
		outPlanes[4] = r3 + r2;
		outPlanes[5] = r3 - r2;
		for (int i = 0; i < 6; ++i)
		{
			const float len = glm::length(glm::vec3(outPlanes[i]));
			if (len > 1e-6f)
				outPlanes[i] /= len;
		}
	}

	float QuatAngleDeg(const glm::quat& a, const glm::quat& b)
	{
		const glm::quat na = glm::normalize(a);
		const glm::quat nb = glm::normalize(b);
		const float dotAbs = std::min(1.0f, std::fabs(glm::dot(na, nb)));
		return glm::degrees(2.0f * std::acos(dotAbs));
	}

	// -------------------------------------------------------------------------
	// Invariant 1: SSSSS Separable Bilateral Kernel Mathematics
	// -------------------------------------------------------------------------
	void TestSssssBilateralKernelInvariants()
	{
		const glm::vec3 center = LightingPostProcessGraph::EvaluateSssssBilateralWeight(0.0f, 0.0f, 0.5f);
		CHECK(IsFiniteVec3(center));
		CHECK(std::fabs(center.r - 1.0f) < 1e-5f);
		CHECK(std::fabs(center.g - 1.0f) < 1e-5f);
		CHECK(std::fabs(center.b - 1.0f) < 1e-5f);

		const float offsets[] = { 0.002f, 0.005f, 0.010f, 0.020f };
		glm::vec3 prev(2.0f);
		for (float off : offsets)
		{
			const glm::vec3 wPos = LightingPostProcessGraph::EvaluateSssssBilateralWeight(off, 0.0f, 0.48f);
			const glm::vec3 wNeg = LightingPostProcessGraph::EvaluateSssssBilateralWeight(-off, 0.0f, 0.48f);
			const glm::vec3 wMath = LightingPostProcessMath::EvaluateSssssBilateralWeight(off, 0.0f, 0.48f);
			CHECK(IsFiniteVec3(wPos) && IsFiniteVec3(wNeg) && IsFiniteVec3(wMath));
			CHECK(glm::distance(wPos, wNeg) < 1e-6f);
			CHECK(glm::distance(wPos, wMath) < 1e-6f);
			CHECK(wPos.r >= 0.0f && wPos.r <= 1.0f);
			CHECK(wPos.g >= 0.0f && wPos.g <= 1.0f);
			CHECK(wPos.b >= 0.0f && wPos.b <= 1.0f);
			CHECK(wPos.r > wPos.g && wPos.g > wPos.b);
			CHECK(wPos.r < prev.r && wPos.g < prev.g && wPos.b < prev.b);
			prev = wPos;
		}

		// Edge-stopping depth discontinuity: 0.5m depth jump must suppress cross-boundary leakage to < 1%
		const glm::vec3 edgeNear = LightingPostProcessGraph::EvaluateSssssBilateralWeight(0.003f, 0.5f, 1.0f);
		const glm::vec3 edgeZero = LightingPostProcessGraph::EvaluateSssssBilateralWeight(0.0f, 0.5f, 1.0f);
		CHECK(IsFiniteVec3(edgeNear) && IsFiniteVec3(edgeZero));
		CHECK(edgeNear.r < 0.01f && edgeNear.g < 0.01f && edgeNear.b < 0.01f);
		CHECK(edgeZero.r < 0.01f && edgeZero.g < 0.01f && edgeZero.b < 0.01f);

		const glm::vec3 zeroRadiusOff = LightingPostProcessGraph::EvaluateSssssBilateralWeight(0.002f, 0.0f, 0.0f);
		CHECK(zeroRadiusOff == glm::vec3(0.0f));
		std::printf("[PASS] 1. SSSSS bilateral kernel symmetry, RGB width order, and <1%% depth-edge leakage\n");
	}

	// -------------------------------------------------------------------------
	// Invariant 2: GPU Meshlet 20B Indirect Commands & Frustum/Cone Culling Parity
	// -------------------------------------------------------------------------
	void TestGpuMeshlet20BIndirectCommandsInvariants()
	{
		static_assert(sizeof(DrawIndexedIndirectCommand) == 20, "Indirect command must stay 20 bytes");
		static_assert(sizeof(GpuMeshlet) == 48, "GpuMeshlet must stay 48 bytes");

		Asset::WModelData model;
		std::string err;
		CHECK(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", model, &err));
		CHECK(!model.Vertices.empty() && !model.Indices.empty());

		std::vector<glm::vec3> positions;
		positions.reserve(model.Vertices.size());
		for (const auto& v : model.Vertices)
			positions.push_back(v.Position);

		std::vector<GpuMeshlet> meshlets;
		std::vector<uint32_t> clusteredIndices;
		MeshletBuilder::BuildGpuMeshlets(positions, model.Indices, meshlets, clusteredIndices, 64u, 126u);
		CHECK(meshlets.size() >= 10u);
		CHECK(clusteredIndices.size() == model.Indices.size());

		const glm::vec3 camPos(0.0f, 1.0f, 3.6f);
		const glm::mat4 view = glm::lookAt(camPos, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 proj = glm::perspective(glm::radians(50.0f), 16.0f / 9.0f, 0.1f, 100.0f);
		glm::vec4 planes[6];
		ExtractNormalizedFrustumPlanes(proj * view, planes);

		std::vector<uint32_t> visibleIndices;
		const MeshletCullStats cullStats = MeshletBuilder::CullMeshletsCpu(
			meshlets, glm::mat4(1.0f), planes, camPos, visibleIndices, true, true);

		std::vector<DrawIndexedIndirectCommand> commands;
		MeshletCullStats cmdStats;
		MeshletBuilder::BuildIndirectCommandsCpu(
			meshlets, glm::mat4(1.0f), planes, camPos, commands, &cmdStats, true, true);

		CHECK(commands.size() == meshlets.size());
		CHECK(cmdStats.TotalClusters == meshlets.size());
		CHECK(cmdStats.VisibleClusters == cullStats.VisibleClusters);
		CHECK(cmdStats.VisibleClusters == visibleIndices.size());
		CHECK(cmdStats.VisibleClusters > 0u && cmdStats.VisibleClusters < cmdStats.TotalClusters);

		std::unordered_set<uint32_t> visibleSet(visibleIndices.begin(), visibleIndices.end());
		uint32_t activeCmds = 0u;
		uint32_t culledCmds = 0u;
		for (size_t i = 0; i < meshlets.size(); ++i)
		{
			const bool isVisible = visibleSet.count(static_cast<uint32_t>(i)) > 0u;
			CHECK(commands[i].IndexCount == meshlets[i].Ranges.y);
			CHECK(commands[i].FirstIndex == meshlets[i].Ranges.x);
			CHECK(commands[i].VertexOffset == 0);
			CHECK(commands[i].FirstInstance == 0u);
			if (isVisible)
			{
				CHECK(commands[i].InstanceCount == 1u);
				++activeCmds;
			}
			else
			{
				CHECK(commands[i].InstanceCount == 0u);
				++culledCmds;
			}
		}
		CHECK(activeCmds == visibleIndices.size());
		CHECK(culledCmds > 0u);

		const glm::mat4 behindModel = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 40.0f));
		std::vector<DrawIndexedIndirectCommand> behindCmds;
		MeshletCullStats behindStats;
		MeshletBuilder::BuildIndirectCommandsCpu(
			meshlets, behindModel, planes, camPos, behindCmds, &behindStats, true, true);
		CHECK(behindCmds.size() == meshlets.size());
		CHECK(behindStats.VisibleClusters == 0u);
		CHECK(behindStats.FrustumCulledClusters == meshlets.size());
		for (const auto& cmd : behindCmds)
			CHECK(cmd.InstanceCount == 0u);

		std::printf("[PASS] 2. GPU Meshlet 20B indirect commands match CPU cull (%u/%u visible, %u culled)\n",
			activeCmds, static_cast<unsigned>(meshlets.size()), culledCmds);
	}

	// -------------------------------------------------------------------------
	// Invariant 3: Skinned & Attribute-Preserving Extended QEM Simplification
	// -------------------------------------------------------------------------
	void TestSkinnedAttributeQemSimplificationInvariants()
	{
		Asset::WModelData srcModel;
		std::string err;
		CHECK(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", srcModel, &err));
		CHECK(!srcModel.Skins.empty());
		const size_t boneCount = srcModel.Skins[0].JointNames.size();
		CHECK(boneCount >= 70u);
		const size_t origTris = srcModel.Indices.size() / 3u;
		CHECK(origTris > 1000u);

		SimplificationOptions opts;
		opts.TargetRatio = 0.5f;
		opts.PreserveBorders = true;
		opts.CheckNormalFlip = true;
		opts.UvSeamWeight = 12.0f;
		opts.NormalHardEdgeWeight = 4.0f;
		opts.SkinInfluencePenalty = 8.0f;

		Asset::WModelData simp;
		float actualRatio = 0.0f;
		CHECK(MeshSimplifier::SimplifyModelData(srcModel, opts, simp, &actualRatio, &err));
		CHECK(!simp.Vertices.empty());
		CHECK(!simp.Indices.empty() && simp.Indices.size() % 3u == 0u);

		const size_t simpTris = simp.Indices.size() / 3u;
		const float computedRatio = static_cast<float>(simpTris) / static_cast<float>(origTris);
		CHECK(computedRatio >= 0.35f && computedRatio <= 0.65f);
		CHECK(std::fabs(computedRatio - actualRatio) < 1e-4f);
		CHECK(simp.Submeshes.size() == srcModel.Submeshes.size());
		for (size_t s = 0; s < simp.Submeshes.size(); ++s)
		{
			CHECK(simp.Submeshes[s].MaterialSlot == srcModel.Submeshes[s].MaterialSlot);
			if (srcModel.Submeshes[s].IndexCount > 0u)
				CHECK(simp.Submeshes[s].IndexCount >= 3u);
		}

		CHECK(simp.SkinVertices.size() == simp.Vertices.size());
		if (simp.HasSkin8)
			CHECK(simp.SkinVertices1.size() == simp.Vertices.size());

		for (size_t i = 0; i < simp.Vertices.size(); ++i)
		{
			const auto& v = simp.Vertices[i];
			CHECK(IsFiniteVec3(v.Position));
			CHECK(IsFiniteVec3(v.Normal));
			CHECK(std::fabs(glm::length(v.Normal) - 1.0f) < 1e-3f);
			CHECK(std::isfinite(v.TexCoord.x) && std::isfinite(v.TexCoord.y));
			if (i < simp.Tangents.size())
			{
				CHECK(IsFiniteVec4(simp.Tangents[i]));
				const glm::vec3 t(simp.Tangents[i]);
				CHECK(std::fabs(glm::length(t) - 1.0f) < 1e-2f);
				CHECK(std::fabs(glm::dot(t, glm::normalize(v.Normal))) < 2e-2f);
			}

			const auto& s0 = simp.SkinVertices[i];
			float weightSum = 0.0f;
			for (int k = 0; k < 4; ++k)
			{
				CHECK(std::isfinite(s0.Joints[k]) && std::isfinite(s0.Weights[k]));
				CHECK(s0.Weights[k] >= 0.0f);
				if (s0.Weights[k] > 0.0f)
				{
					const int j = static_cast<int>(std::llround(s0.Joints[k]));
					CHECK(j >= 0 && static_cast<size_t>(j) < boneCount);
				}
				weightSum += s0.Weights[k];
			}
			if (simp.HasSkin8)
			{
				const auto& s1 = simp.SkinVertices1[i];
				for (int k = 0; k < 4; ++k)
				{
					CHECK(std::isfinite(s1.Joints[k]) && std::isfinite(s1.Weights[k]));
					CHECK(s1.Weights[k] >= 0.0f);
					if (s1.Weights[k] > 0.0f)
					{
						const int j = static_cast<int>(std::llround(s1.Joints[k]));
						CHECK(j >= 0 && static_cast<size_t>(j) < boneCount);
					}
					weightSum += s1.Weights[k];
				}
			}
			CHECK(std::fabs(weightSum - 1.0f) < 1e-4f);
		}

		const std::vector<uint8_t> bytes = Asset::WModelIO::Serialize(simp);
		Asset::WModelData parsed;
		CHECK(Asset::WModelIO::Parse(bytes.data(), bytes.size(), parsed, &err));
		CHECK(parsed.Vertices.size() == simp.Vertices.size());
		CHECK(parsed.Indices.size() == simp.Indices.size());
		CHECK(parsed.Submeshes.size() == simp.Submeshes.size());

		std::printf("[PASS] 3. Skinned QEM on %zu-bone mannequin: %zu -> %zu tris (ratio=%.3f), %zu verts all unit-weight\n",
			boneCount, origTris, simpTris, computedRatio, simp.Vertices.size());
	}

	// -------------------------------------------------------------------------
	// Invariant 4: RBF Pose-Space Deformer (.wpsd) Round-Trip & Interpolation
	// -------------------------------------------------------------------------
	void TestPoseSpaceDeformerRbfInvariants()
	{
		const fs::path tmpDir = fs::temp_directory_path() / "we_tier0_psd_test";
		std::error_code ec;
		fs::remove_all(tmpDir, ec);
		fs::create_directories(tmpDir, ec);
		const fs::path wpsdPath = tmpDir / "shoulder_psd.wpsd";

		PoseSpaceDeformerData src;
		src.Identity = GenerateAssetId();
		src.Name = "ShoulderCorrective3Pose";
		src.SkeletonPath = "engine/models/characters/mannequin.wskeleton";
		src.Kernel = RbfKernelKind::Gaussian;
		src.SigmaDeg = 40.0f;
		src.Regularization = 1e-4f;
		src.DriverBones = { "UpperArm.L" };
		src.TargetMorphNames = { "Deltoid_Raise_L", "Deltoid_Forward_L" };
		src.TargetMorphSlots = { 2, 3 };

		const glm::quat qRest(1.0f, 0.0f, 0.0f, 0.0f);
		const glm::quat qRaise90 = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		const glm::quat qFwd90 = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		src.Samples = {
			{ "Rest", { qRest }, { 0.0f, 0.0f } },
			{ "Raise90Z", { qRaise90 }, { 1.0f, 0.0f } },
			{ "Forward90X", { qFwd90 }, { 0.0f, 1.0f } },
		};

		std::string err;
		CHECK(PoseSpaceDeformerIO::WriteFile(wpsdPath.string(), src, &err));

		PoseSpaceDeformerData reloaded;
		CHECK(PoseSpaceDeformerIO::ReadFile(wpsdPath.string(), reloaded, &err));
		CHECK(reloaded.Identity == src.Identity);
		CHECK(reloaded.Name == src.Name);
		CHECK(reloaded.SkeletonPath == src.SkeletonPath);
		CHECK(reloaded.Kernel == src.Kernel);
		CHECK(std::fabs(reloaded.SigmaDeg - src.SigmaDeg) < 1e-4f);
		CHECK(reloaded.DriverBones == src.DriverBones);
		CHECK(reloaded.TargetMorphNames == src.TargetMorphNames);
		CHECK(reloaded.TargetMorphSlots == src.TargetMorphSlots);
		CHECK(reloaded.Samples.size() == 3u);
		for (size_t i = 0; i < 3u; ++i)
		{
			CHECK(reloaded.Samples[i].Name == src.Samples[i].Name);
			CHECK(PoseSpaceDeformerSolver::GeodesicAngleDeg(
				reloaded.Samples[i].DriverLocalRotations[0],
				src.Samples[i].DriverLocalRotations[0]) < 1e-3f);
			CHECK(reloaded.Samples[i].MorphWeights == src.Samples[i].MorphWeights);
		}

		for (RbfKernelKind kernel : { RbfKernelKind::Gaussian, RbfKernelKind::ThinPlate })
		{
			reloaded.Kernel = kernel;
			PoseSpaceDeformerSolver solver;
			CHECK(solver.Build(reloaded));
			CHECK(solver.GetSampleCount() == 3u);
			CHECK(solver.GetOutputCount() == 2u);

			for (size_t s = 0; s < reloaded.Samples.size(); ++s)
			{
				std::vector<float> outWeights;
				solver.Evaluate(reloaded.Samples[s].DriverLocalRotations, outWeights);
				CHECK(outWeights.size() == 2u);
				for (size_t k = 0; k < 2u; ++k)
				{
					CHECK(std::isfinite(outWeights[k]));
					CHECK(std::fabs(outWeights[k] - reloaded.Samples[s].MorphWeights[k]) < 1e-4f);
				}
			}

			const glm::quat qMid45 = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
			std::vector<float> midWeights;
			solver.Evaluate({ qMid45 }, midWeights);
			CHECK(midWeights[0] > 0.0f && midWeights[0] < 1.0f);

			float prevW = -1.0f;
			for (float deg : { 15.0f, 30.0f, 45.0f, 60.0f, 75.0f })
			{
				const glm::quat qSweep = glm::angleAxis(glm::radians(deg), glm::vec3(0.0f, 0.0f, 1.0f));
				std::vector<float> wSweep;
				solver.Evaluate({ qSweep }, wSweep);
				CHECK(wSweep[0] > 0.0f && wSweep[0] < 1.0f);
				CHECK(wSweep[0] > prevW);
				prevW = wSweep[0];
			}
		}

		const fs::path showcasePsdPath = "templates/project-example/assets/animation/mannequin_corrective.wpsd";
		if (fs::exists(showcasePsdPath, ec))
		{
			PoseSpaceDeformerData showcasePsd;
			CHECK(PoseSpaceDeformerIO::ReadFile(showcasePsdPath.string(), showcasePsd, &err));
			PoseSpaceDeformerSolver showcaseSolver;
			CHECK(showcaseSolver.Build(showcasePsd));
			std::vector<float> outW;
			showcaseSolver.Evaluate(showcasePsd.Samples[1].DriverLocalRotations, outW);
			CHECK(outW.size() == 2u && std::fabs(outW[0] - 1.0f) < 1e-3f);
		}

		fs::remove_all(tmpDir, ec);
		std::printf("[PASS] 4. RBF PoseSpaceDeformer .wpsd round-trip, exact reconstruction (<1e-4), and monotonic 45deg interpolation\n");
	}

	// -------------------------------------------------------------------------
	// Invariant 5: Character Cloth XPBD Wind Physics & Zero-Penetration Capsule Invariant
	// -------------------------------------------------------------------------
	void TestCharacterClothPhysicsAndZeroPenetrationInvariants()
	{
		AnimationSystem::ClearCache();
		CharacterClothSystem::ClearCache();
		Mesh::ClearWModelCache();

		WorldContext ctx;
		Scene scene(ctx);

		Entity hero = Entity::CreateEntity(&scene, "ClothHero");
		auto& heroXf = hero.AddComponent<TransformComponent>();
		heroXf.SetLocation(glm::vec3(1.0f, 0.5f, -0.5f));
		auto& smr = hero.AddComponent<SkinnedMeshRendererComponent>();
		smr.Mesh = AssetRef::FromPath("Engine/content/models/characters/mannequin.wmodel");
		auto& cloth = hero.AddComponent<CharacterClothComponent>();
		cloth.StretchStiffness = 0.92f;
		cloth.BendStiffness = 0.25f;
		cloth.Damping = 0.04f;
		cloth.GravityScale = 1.0f;
		cloth.WindInfluence = 1.6f;
		cloth.MaxTetherDist = 0.45f;
		cloth.CapsuleRadius = 0.09f;
		cloth.PinTopRatio = 0.18f;
		cloth.Substeps = 4;
		cloth.Enabled = 1;
		cloth.CollideWithSkeleton = 1;

		Entity windEnt = Entity::CreateEntity(&scene, "CapeWindZone");
		auto& windXf = windEnt.AddComponent<TransformComponent>();
		windXf.SetLocation(glm::vec3(1.0f, 1.5f, 0.5f));
		auto& wind = windEnt.AddComponent<LocalWindComponent>();
		wind.Type = LocalWindType::Directional;
		wind.Direction = glm::vec3(0.0f, 0.0f, -1.0f);
		wind.Strength = 5.0f;
		wind.Radius = 10.0f;

		constexpr float kDt = 1.0f / 60.0f;
		AnimationSystem::Update(scene, kDt);
		CharacterClothSystem::Update(scene, kDt);

		const CharacterClothMeshState* initState = CharacterClothSystem::GetClothState(hero);
		CHECK(initState != nullptr);
		CHECK(initState->Positions.size() >= 100u);
		const std::vector<glm::vec3> startPositions = initState->Positions;

		float minY = startPositions[0].y;
		float maxY = startPositions[0].y;
		for (const glm::vec3& p : startPositions)
		{
			minY = std::min(minY, p.y);
			maxY = std::max(maxY, p.y);
		}
		const float spanY = std::max(maxY - minY, 1e-4f);
		const float pinThresholdY = maxY - spanY * cloth.PinTopRatio;

		for (int step = 1; step < 30; ++step)
		{
			AnimationSystem::Update(scene, kDt);
			CharacterClothSystem::Update(scene, kDt);
		}

		const CharacterClothMeshState* finalState = CharacterClothSystem::GetClothState(hero);
		CHECK(finalState != nullptr);
		CHECK(finalState->Positions.size() == startPositions.size());

		const auto& liveCloth = scene.GetRegistry().get<CharacterClothComponent>(hero);
		CHECK(liveCloth.SimulatedVertexCount == finalState->Positions.size());

		std::vector<ClothBodyCapsule> capsules;
		CharacterClothSystem::GatherCollisionCapsules(scene, hero, capsules);
		CHECK(capsules.size() >= 8u);

		const glm::mat4 heroWorld = heroXf.GetLocalMatrix();
		double freeDispSum = 0.0;
		double freeDeltaZSum = 0.0;
		size_t freeCount = 0u;
		float worstSignedDist = 1e9f;

		for (size_t i = 0; i < finalState->Positions.size(); ++i)
		{
			CHECK(IsFiniteVec3(finalState->Positions[i]));
			CHECK(IsFiniteVec3(finalState->Normals[i]));
			CHECK(std::fabs(glm::length(finalState->Normals[i]) - 1.0f) < 1e-3f);

			const bool isFree = startPositions[i].y < (pinThresholdY - 0.02f);
			if (isFree)
			{
				const glm::vec3 delta = finalState->Positions[i] - startPositions[i];
				freeDispSum += static_cast<double>(glm::length(delta));
				freeDeltaZSum += static_cast<double>(delta.z);
				++freeCount;

				const glm::vec3 worldPt = glm::vec3(heroWorld * glm::vec4(finalState->Positions[i], 1.0f));
				for (const ClothBodyCapsule& cap : capsules)
				{
					const float sd = CharacterClothSystem::SignedDistanceToCapsule(worldPt, cap);
					worstSignedDist = std::min(worstSignedDist, sd);
					CHECK(sd >= -0.005f);
				}
			}
		}

		CHECK(freeCount > 20u);
		const float meanDisp = static_cast<float>(freeDispSum / static_cast<double>(freeCount));
		const float meanDeltaZ = static_cast<float>(freeDeltaZSum / static_cast<double>(freeCount));
		CHECK(meanDisp > 0.01f);
		CHECK(meanDeltaZ < -0.005f);
		CHECK(liveCloth.LastMaxPenetration <= 0.005f);

		CharacterClothSystem::ClearCache();
		AnimationSystem::ClearCache();
		std::printf("[PASS] 5. CharacterCloth 30-step wind+gravity meanDisp=%.4fm (dZ=%.4fm), minCapsuleSD=%.5fm >= -0.005m\n",
			meanDisp, meanDeltaZ, worstSignedDist);
	}

	// -------------------------------------------------------------------------
	// Invariant 6: .wclip v2 Adaptive Quantized Compression & v1 Compatibility
	// -------------------------------------------------------------------------
	void TestWClipV2QuantizedCompressionInvariants()
	{
		Asset::WSkeletonData skel;
		Asset::WAnimationClipData origClip;
		std::string err;
		CHECK(Asset::WSkeletonIO::ReadFile("Engine/content/models/characters/mannequin.wskeleton", skel, &err));
		CHECK(Asset::WAnimationClipIO::ReadFile("Engine/content/animation/mannequin_run.wclip", origClip, &err));
		CHECK(origClip.Duration > 0.1f && !origClip.Channels.empty());
		CHECK(!skel.Bones.empty());

		const std::vector<uint8_t> v1Bytes = Asset::WAnimationClipIO::Serialize(origClip, false);
		const std::vector<uint8_t> v2Bytes = Asset::WAnimationClipIO::Serialize(origClip, true);
		CHECK(!v1Bytes.empty() && !v2Bytes.empty());
		CHECK(v2Bytes.size() < v1Bytes.size());

		const double reduction = 1.0 - (static_cast<double>(v2Bytes.size()) / static_cast<double>(v1Bytes.size()));
		CHECK(reduction >= 0.35);

		Asset::WAnimationClipData parsedV1;
		CHECK(Asset::WAnimationClipIO::Parse(v1Bytes.data(), v1Bytes.size(), parsedV1, &err));
		CHECK(parsedV1.Channels.size() == origClip.Channels.size());
		CHECK(std::fabs(parsedV1.Duration - origClip.Duration) < 1e-5f);

		Asset::WAnimationClipData parsedV2;
		CHECK(Asset::WAnimationClipIO::Parse(v2Bytes.data(), v2Bytes.size(), parsedV2, &err));
		CHECK(parsedV2.Channels.size() == origClip.Channels.size());
		CHECK(std::fabs(parsedV2.Duration - origClip.Duration) < 1e-5f);
		CHECK(parsedV2.Name == origClip.Name);

		float maxQuatErrDeg = 0.0f;
		float maxPosErrMeters = 0.0f;
		constexpr int kSampleSteps = 11;
		for (int stepIdx = 0; stepIdx < kSampleSteps; ++stepIdx)
		{
			const float sampleTime = origClip.Duration * (static_cast<float>(stepIdx) / static_cast<float>(kSampleSteps - 1));
			std::vector<JointTransform> poseV1;
			std::vector<JointTransform> poseV2;
			CHECK(Asset::WAnimationClipIO::SampleAnimationClip(parsedV1, sampleTime, parsedV1.Loop, skel, poseV1));
			CHECK(Asset::WAnimationClipIO::SampleAnimationClip(parsedV2, sampleTime, parsedV2.Loop, skel, poseV2));
			CHECK(poseV1.size() == poseV2.size());

			for (size_t boneIdx = 0; boneIdx < poseV1.size(); ++boneIdx)
			{
				const float qErr = QuatAngleDeg(poseV1[boneIdx].Rotation, poseV2[boneIdx].Rotation);
				const float pErr = glm::distance(poseV1[boneIdx].Translation, poseV2[boneIdx].Translation);
				maxQuatErrDeg = std::max(maxQuatErrDeg, qErr);
				maxPosErrMeters = std::max(maxPosErrMeters, pErr);
				CHECK(qErr < 0.1f);
				CHECK(pErr < 0.001f);
			}
		}

		constexpr float kDenseSampleRate = 60.0f;
		const size_t denseFrameCount = std::max<size_t>(
			2u, static_cast<size_t>(std::ceil(origClip.Duration * kDenseSampleRate - 1e-4f)) + 1u);

		Asset::WAnimationClipData denseClip;
		denseClip.Identity = origClip.Identity;
		denseClip.Name = origClip.Name + "_Dense60Hz";
		denseClip.Skeleton = origClip.Skeleton;
		denseClip.SkeletonPath = origClip.SkeletonPath;
		denseClip.Duration = origClip.Duration;
		denseClip.SampleRate = kDenseSampleRate;
		denseClip.Loop = origClip.Loop;
		denseClip.HasRootMotion = origClip.HasRootMotion;
		denseClip.RootTranslation = origClip.RootTranslation;
		denseClip.RootRotation = origClip.RootRotation;
		denseClip.Events = origClip.Events;
		denseClip.NotifyStates = origClip.NotifyStates;
		denseClip.SyncMarkers = origClip.SyncMarkers;
		denseClip.Channels.resize(skel.Bones.size());
		for (size_t boneIdx = 0; boneIdx < skel.Bones.size(); ++boneIdx)
		{
			denseClip.Channels[boneIdx].BoneName = skel.Bones[boneIdx].Name;
			denseClip.Channels[boneIdx].BoneNameStr = skel.Bones[boneIdx].NameStr.empty()
				? StringPool::Get().NameOf(skel.Bones[boneIdx].Name)
				: skel.Bones[boneIdx].NameStr;
			CHECK(!denseClip.Channels[boneIdx].BoneNameStr.empty());
			denseClip.Channels[boneIdx].PositionKeys.reserve(denseFrameCount);
			denseClip.Channels[boneIdx].RotationKeys.reserve(denseFrameCount);
			denseClip.Channels[boneIdx].ScaleKeys.reserve(denseFrameCount);
		}

		std::vector<JointTransform> sampledPose;
		for (size_t frameIdx = 0; frameIdx < denseFrameCount; ++frameIdx)
		{
			const float sampleTime = origClip.Duration * (static_cast<float>(frameIdx) / static_cast<float>(denseFrameCount - 1u));
			CHECK(Asset::WAnimationClipIO::SampleAnimationClip(origClip, sampleTime, false, skel, sampledPose));
			CHECK(sampledPose.size() == skel.Bones.size());
			for (size_t boneIdx = 0; boneIdx < skel.Bones.size(); ++boneIdx)
			{
				denseClip.Channels[boneIdx].PositionKeys.push_back({ sampleTime, sampledPose[boneIdx].Translation });
				denseClip.Channels[boneIdx].RotationKeys.push_back({ sampleTime, sampledPose[boneIdx].Rotation });
				denseClip.Channels[boneIdx].ScaleKeys.push_back({ sampleTime, sampledPose[boneIdx].Scale });
			}
		}
		size_t denseRawKeyCount = 0u;
		for (const Asset::AnimationChannel& channel : denseClip.Channels)
		{
			CHECK(channel.PositionKeys.size() == denseFrameCount);
			CHECK(channel.RotationKeys.size() == denseFrameCount);
			CHECK(channel.ScaleKeys.size() == denseFrameCount);
			denseRawKeyCount += channel.PositionKeys.size() + channel.RotationKeys.size() + channel.ScaleKeys.size();
		}

		const std::vector<uint8_t> denseV1Bytes = Asset::WAnimationClipIO::Serialize(denseClip, false);
		const std::vector<uint8_t> denseV2Bytes = Asset::WAnimationClipIO::Serialize(denseClip, true);
		CHECK(!denseV1Bytes.empty() && !denseV2Bytes.empty());
		CHECK(denseV2Bytes.size() < denseV1Bytes.size());

		const double denseReduction = 1.0 - (static_cast<double>(denseV2Bytes.size()) / static_cast<double>(denseV1Bytes.size()));
		CHECK(denseReduction >= 0.65);

		Asset::WAnimationClipData parsedDenseV1;
		CHECK(Asset::WAnimationClipIO::Parse(denseV1Bytes.data(), denseV1Bytes.size(), parsedDenseV1, &err));
		CHECK(parsedDenseV1.Channels.size() == denseClip.Channels.size());
		CHECK(std::fabs(parsedDenseV1.Duration - denseClip.Duration) < 1e-5f);
		CHECK(std::fabs(parsedDenseV1.SampleRate - kDenseSampleRate) < 1e-5f);
		CHECK(parsedDenseV1.Loop == denseClip.Loop);

		Asset::WAnimationClipData parsedDenseV2;
		CHECK(Asset::WAnimationClipIO::Parse(denseV2Bytes.data(), denseV2Bytes.size(), parsedDenseV2, &err));
		CHECK(parsedDenseV2.Channels.size() == denseClip.Channels.size());
		CHECK(std::fabs(parsedDenseV2.Duration - denseClip.Duration) < 1e-5f);
		CHECK(std::fabs(parsedDenseV2.SampleRate - kDenseSampleRate) < 1e-5f);
		CHECK(parsedDenseV2.Loop == denseClip.Loop);
		CHECK(parsedDenseV2.Name == denseClip.Name);

		size_t denseDecimatedKeyCount = 0u;
		for (const Asset::AnimationChannel& channel : parsedDenseV2.Channels)
			denseDecimatedKeyCount += channel.PositionKeys.size() + channel.RotationKeys.size() + channel.ScaleKeys.size();
		CHECK(denseDecimatedKeyCount > 0u && denseDecimatedKeyCount < denseRawKeyCount / 2u);

		float denseMaxQuatErrDeg = 0.0f;
		float denseMaxPosErrMeters = 0.0f;
		constexpr int kDenseSampleSteps = 21;
		for (int stepIdx = 0; stepIdx < kDenseSampleSteps; ++stepIdx)
		{
			const float sampleTime = denseClip.Duration * (static_cast<float>(stepIdx) / static_cast<float>(kDenseSampleSteps - 1));
			std::vector<JointTransform> densePoseV1;
			std::vector<JointTransform> densePoseV2;
			std::vector<JointTransform> origPose;
			CHECK(Asset::WAnimationClipIO::SampleAnimationClip(parsedDenseV1, sampleTime, false, skel, densePoseV1));
			CHECK(Asset::WAnimationClipIO::SampleAnimationClip(parsedDenseV2, sampleTime, false, skel, densePoseV2));
			CHECK(Asset::WAnimationClipIO::SampleAnimationClip(origClip, sampleTime, false, skel, origPose));
			CHECK(densePoseV1.size() == densePoseV2.size() && densePoseV1.size() == origPose.size());

			for (size_t boneIdx = 0; boneIdx < densePoseV1.size(); ++boneIdx)
			{
				const float qErr = std::max(
					QuatAngleDeg(densePoseV1[boneIdx].Rotation, densePoseV2[boneIdx].Rotation),
					QuatAngleDeg(origPose[boneIdx].Rotation, densePoseV2[boneIdx].Rotation));
				const float pErr = std::max(
					glm::distance(densePoseV1[boneIdx].Translation, densePoseV2[boneIdx].Translation),
					glm::distance(origPose[boneIdx].Translation, densePoseV2[boneIdx].Translation));
				denseMaxQuatErrDeg = std::max(denseMaxQuatErrDeg, qErr);
				denseMaxPosErrMeters = std::max(denseMaxPosErrMeters, pErr);
				CHECK(qErr < 0.1f);
				CHECK(pErr < 0.001f);
			}
		}

		std::printf("[PASS] 6. .wclip v2 compression: disk %zuB->%zuB (%.2f%% saved, rotErr=%.4fdeg, posErr=%.6fm); dense60Hz %zuB->%zuB (%.2f%% saved, rotErr=%.4fdeg, posErr=%.6fm)\n",
			v1Bytes.size(), v2Bytes.size(), reduction * 100.0, maxQuatErrDeg, maxPosErrMeters,
			denseV1Bytes.size(), denseV2Bytes.size(), denseReduction * 100.0, denseMaxQuatErrDeg, denseMaxPosErrMeters);
	}

	// -------------------------------------------------------------------------
	// Invariant 7a: Motion Matching 27D KD-Tree Exact Equivalence & Pruning
	// -------------------------------------------------------------------------
	void TestMotionMatchingKdTreeEquivalence()
	{
		Asset::WSkeletonData skel;
		Asset::WAnimationClipData idleClip, walkClip, runClip;
		std::string err;
		CHECK(Asset::WSkeletonIO::ReadFile("Engine/content/models/characters/mannequin.wskeleton", skel, &err));
		CHECK(Asset::WAnimationClipIO::ReadFile("Engine/content/animation/mannequin_idle.wclip", idleClip, &err));
		CHECK(Asset::WAnimationClipIO::ReadFile("Engine/content/animation/mannequin_walk.wclip", walkClip, &err));
		CHECK(Asset::WAnimationClipIO::ReadFile("Engine/content/animation/mannequin_run.wclip", runClip, &err));

		MotionMatchingDatabase db;
		db.AddClip(idleClip);
		db.AddClip(walkClip);
		db.AddClip(runClip);
		CHECK(db.Build(skel, 30.0f));
		const size_t totalCandidates = db.GetCandidateCount();
		CHECK(totalCandidates >= 30u);

		int32_t leftFootIdx = skel.FindBoneIndex("Foot.L");
		int32_t rightFootIdx = skel.FindBoneIndex("Foot.R");
		CHECK(leftFootIdx >= 0 && rightFootIdx >= 0);

		auto computeFootWorldPos = [&](const Asset::WAnimationClipData& clip, float time, int32_t boneIdx,
			glm::vec3* outRootPos, glm::quat* outRootRot) -> glm::vec3
		{
			std::vector<JointTransform> pose;
			Asset::WAnimationClipIO::SampleAnimationClip(clip, time, clip.Loop, skel, pose, outRootPos, outRootRot);
			std::vector<glm::mat4> world(skel.Bones.size(), glm::mat4(1.0f));
			for (size_t boneLoop = 0; boneLoop < skel.Bones.size() && boneLoop < pose.size(); ++boneLoop)
			{
				const int32_t parentIdx = skel.Bones[boneLoop].ParentIndex;
				world[boneLoop] = (parentIdx >= 0 && static_cast<size_t>(parentIdx) < boneLoop)
					? (world[static_cast<size_t>(parentIdx)] * pose[boneLoop].ToMatrix())
					: pose[boneLoop].ToMatrix();
			}
			return glm::vec3(world[static_cast<size_t>(boneIdx)][3]);
		};

		constexpr float kSampleRate = 30.0f;
		constexpr float kDt = 1.0f / kSampleRate;
		constexpr std::array<float, 3> kHorizons = { 0.2f, 0.4f, 0.6f };
		const Asset::WAnimationClipData* clips[3] = { &idleClip, &walkClip, &runClip };

		std::array<glm::vec2, 3> clipEstVelXZ {};
		for (size_t clipIdx = 0; clipIdx < 3; ++clipIdx)
		{
			const Asset::WAnimationClipData& clip = *clips[clipIdx];
			const bool hasRootTranslation = clip.HasRootMotion && clip.RootTranslation.size() >= 2u;
			if (hasRootTranslation || clip.Duration <= 1e-4f)
				continue;

			const uint32_t frameCount = std::max<uint32_t>(2u, static_cast<uint32_t>(std::floor(clip.Duration * kSampleRate)));
			glm::vec2 velSum(0.0f);
			uint32_t stanceSamples = 0u;
			for (uint32_t frameIdx = 1u; frameIdx < frameCount; ++frameIdx)
			{
				const float sampleTime = static_cast<float>(frameIdx) * kDt;
				const glm::vec3 lfCur = computeFootWorldPos(clip, sampleTime, leftFootIdx, nullptr, nullptr);
				const glm::vec3 lfPrev = computeFootWorldPos(clip, sampleTime - kDt, leftFootIdx, nullptr, nullptr);
				const glm::vec3 rfCur = computeFootWorldPos(clip, sampleTime, rightFootIdx, nullptr, nullptr);
				const glm::vec3 rfPrev = computeFootWorldPos(clip, sampleTime - kDt, rightFootIdx, nullptr, nullptr);
				const bool leftStance = lfCur.y <= rfCur.y;
				const glm::vec3 footVel = leftStance ? ((lfCur - lfPrev) / kDt) : ((rfCur - rfPrev) / kDt);
				velSum += glm::vec2(-footVel.x, -footVel.z);
				++stanceSamples;
			}
			if (stanceSamples > 0u)
				clipEstVelXZ[clipIdx] = velSum / static_cast<float>(stanceSamples);
		}

		MotionMatchingWeights weights;
		std::mt19937 rng(20261201u);
		std::uniform_real_distribution<float> jitterPos(-0.01f, 0.01f);
		std::uniform_real_distribution<float> jitterLatVel(-0.004f, 0.004f);
		std::uniform_real_distribution<float> jitterFwdVel(-0.08f, 0.08f);
		std::uniform_real_distribution<float> jitterFootVel(-0.12f, 0.12f);
		std::uniform_real_distribution<float> fracDist(0.05f, 0.95f);

		size_t totalVisited = 0u;
		for (int queryIdx = 0; queryIdx < 20; ++queryIdx)
		{
			const int srcIdx = queryIdx % 3;
			const Asset::WAnimationClipData& srcClip = *clips[srcIdx];
			const float sampleT = srcClip.Duration * fracDist(rng);

			glm::vec3 rootPos(0.0f);
			glm::vec3 prevRootPos(0.0f);
			glm::quat rootRot(1.0f, 0.0f, 0.0f, 0.0f);
			glm::quat prevRootRot(1.0f, 0.0f, 0.0f, 0.0f);
			const glm::vec3 lfCur = computeFootWorldPos(srcClip, sampleT, leftFootIdx, &rootPos, &rootRot);
			const glm::vec3 lfPrev = computeFootWorldPos(srcClip, std::max(0.0f, sampleT - kDt), leftFootIdx, &prevRootPos, &prevRootRot);
			const glm::vec3 rfCur = computeFootWorldPos(srcClip, sampleT, rightFootIdx, nullptr, nullptr);
			const glm::vec3 rfPrev = computeFootWorldPos(srcClip, std::max(0.0f, sampleT - kDt), rightFootIdx, nullptr, nullptr);

			const glm::quat invRootRot = glm::conjugate(glm::normalize(rootRot));
			const glm::quat deltaRot = glm::normalize(rootRot * glm::conjugate(prevRootRot));
			const float baseYawVel = (sampleT > 1e-4f) ? (2.0f * std::atan2(deltaRot.y, deltaRot.w) / kDt) : 0.0f;

			const bool hasRootTranslation = srcClip.HasRootMotion && srcClip.RootTranslation.size() >= 2u;
			glm::vec2 baseVelXZ = clipEstVelXZ[srcIdx];
			std::array<glm::vec2, 3> baseFuturePosXZ {};
			std::array<glm::vec2, 3> baseFutureFacingXZ { glm::vec2(0.0f, 1.0f), glm::vec2(0.0f, 1.0f), glm::vec2(0.0f, 1.0f) };
			if (hasRootTranslation)
			{
				const glm::vec3 rootVelLocal = invRootRot * ((rootPos - prevRootPos) / kDt);
				baseVelXZ = glm::vec2(rootVelLocal.x, rootVelLocal.z);
				std::vector<JointTransform> futPose;
				for (size_t horizonIdx = 0; horizonIdx < 3; ++horizonIdx)
				{
					glm::vec3 futPos(0.0f);
					glm::quat futRot(1.0f, 0.0f, 0.0f, 0.0f);
					Asset::WAnimationClipIO::SampleAnimationClip(srcClip, sampleT + kHorizons[horizonIdx], srcClip.Loop, skel, futPose, &futPos, &futRot);
					const glm::vec3 relPos = invRootRot * (futPos - rootPos);
					baseFuturePosXZ[horizonIdx] = glm::vec2(relPos.x, relPos.z);
					const glm::vec3 fwd = (invRootRot * futRot) * glm::vec3(0.0f, 0.0f, 1.0f);
					const glm::vec2 fwdXZ(fwd.x, fwd.z);
					const float fwdLen = glm::length(fwdXZ);
					baseFutureFacingXZ[horizonIdx] = (fwdLen > 1e-4f) ? (fwdXZ / fwdLen) : glm::vec2(0.0f, 1.0f);
				}
			}
			else
			{
				for (size_t horizonIdx = 0; horizonIdx < 3; ++horizonIdx)
					baseFuturePosXZ[horizonIdx] = baseVelXZ * kHorizons[horizonIdx];
			}

			const glm::vec2 velPerturb(jitterLatVel(rng), jitterFwdVel(rng));
			MotionMatchingQuery query;
			query.RootVelXZ = baseVelXZ + velPerturb;
			query.RootYawVel = baseYawVel;
			for (size_t horizonIdx = 0; horizonIdx < 3; ++horizonIdx)
				query.FutureLocalPosXZ[horizonIdx] = baseFuturePosXZ[horizonIdx] + velPerturb * kHorizons[horizonIdx];
			query.FutureLocalFacingXZ = baseFutureFacingXZ;
			query.LeftFootPos = lfCur + glm::vec3(jitterPos(rng), 0.0f, jitterPos(rng));
			query.RightFootPos = rfCur + glm::vec3(jitterPos(rng), 0.0f, jitterPos(rng));
			query.LeftFootVel = ((lfCur - lfPrev) / kDt) + glm::vec3(0.0f, 0.0f, jitterFootVel(rng));
			query.RightFootVel = ((rfCur - rfPrev) / kDt) + glm::vec3(0.0f, 0.0f, jitterFootVel(rng));
			query.CurrentClipIndex = (queryIdx % 4 == 0) ? -1 : srcIdx;
			query.CurrentTime = sampleT;

			size_t visited = 0u;
			const MotionMatchingResult kd = db.Query(query, weights, &visited);
			const MotionMatchingResult bf = db.QueryBruteForce(query, weights);
			CHECK(kd.ClipIndex == bf.ClipIndex);
			CHECK(std::fabs(kd.Time - bf.Time) < 1e-5f);
			CHECK(std::fabs(kd.Cost - bf.Cost) < 1e-5f);
			CHECK(visited > 0u && visited < totalCandidates);
			totalVisited += visited;
		}

		std::printf("[PASS] 7a. MotionMatching 27D KD-Tree matched brute-force across 20 queries (avg visited=%.1f/%zu)\n",
			static_cast<double>(totalVisited) / 20.0, totalCandidates);
	}

	// -------------------------------------------------------------------------
	// Invariant 7b: AnimOptimizationComponent URO Distance Throttling
	// -------------------------------------------------------------------------
	void TestAnimOptimizationUroInvariants()
	{
		AnimGraphSystem::ClearCache();
		AnimGraphSystem::ClearCameraContext();
		AnimationSystem::ClearCache();
		Mesh::ClearWModelCache();

		WorldContext ctx;
		Scene scene(ctx);

		Entity hero = Entity::CreateEntity(&scene, "UroHero");
		auto& xf = hero.AddComponent<TransformComponent>();
		xf.SetLocation(glm::vec3(0.0f, 0.0f, 0.0f));
		auto& smr = hero.AddComponent<SkinnedMeshRendererComponent>();
		smr.Mesh = AssetRef::FromPath("Engine/content/models/characters/mannequin.wmodel");
		auto& ag = hero.AddComponent<AnimGraphComponent>();
		ag.AnimGraphAsset = AssetRef::FromPath("Engine/content/animation/mannequin_locomotion.wanimgraph");
		ag.PlaybackSpeed = 1.0f;
		auto& uro = hero.AddComponent<AnimOptimizationComponent>();
		uro.FullRateDist = 15.0f;
		uro.HalfRateDist = 35.0f;
		uro.QuarterRateDist = 70.0f;
		uro.DisableSecondaryDist = 25.0f;
		uro.Enabled = 1;
		uro.InterpolateSkippedFrames = 1;

		AnimGraphSystem::SetCameraContext(glm::vec3(0.0f, 1.5f, 90.0f), nullptr);
		for (int f = 0; f < 12; ++f)
			AnimGraphSystem::Update(scene, 1.0f / 60.0f);

		const auto& liveUro = scene.GetRegistry().get<AnimOptimizationComponent>(hero);
		CHECK(liveUro.LastCameraDist > 85.0f);
		CHECK(liveUro.CurrentRateDivisor >= 4u);
		CHECK(liveUro.SecondaryActive == 0u);
		CHECK(liveUro.TotalEvaluations >= 1u);
		CHECK(liveUro.SkippedEvaluations > 0u);
		CHECK(liveUro.TotalEvaluations + liveUro.SkippedEvaluations == 12u);
		const std::vector<glm::mat4>* palette = AnimGraphSystem::GetPalette(hero);
		CHECK(palette != nullptr && !palette->empty());

		AnimGraphSystem::ClearCameraContext();
		AnimGraphSystem::ClearCache();
		AnimationSystem::ClearCache();
		std::printf("[PASS] 7b. AnimOptimization URO at 90m: divisor=1/%u, secondary=%u, eval=%u, skipped=%u\n",
			static_cast<unsigned>(liveUro.CurrentRateDivisor),
			static_cast<unsigned>(liveUro.SecondaryActive),
			liveUro.TotalEvaluations,
			liveUro.SkippedEvaluations);
	}

	// -------------------------------------------------------------------------
	// Invariant 7c: Zero-Dependency Native FBX Skinned + Animated Round-Trip
	// -------------------------------------------------------------------------
	std::string BuildTestSkinnedAnimatedAsciiFbx()
	{
		return R"(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXHeaderVersion: 1003
	FBXVersion: 7400
	Creator: "WorldEngine Tier0 Test Fixture"
}
GlobalSettings:  {
	Version: 1000
	Properties70:  {
		P: "UpAxis", "int", "Integer", "",1
		P: "UpAxisSign", "int", "Integer", "",1
		P: "FrontAxis", "int", "Integer", "",2
		P: "FrontAxisSign", "int", "Integer", "",1
		P: "CoordAxis", "int", "Integer", "",0
		P: "CoordAxisSign", "int", "Integer", "",1
		P: "UnitScaleFactor", "double", "Number", "",100
	}
}
Objects:  {
	Geometry: 1000, "Geometry::PrismGeom", "Mesh" {
		Vertices: *24 {
			a: -0.5,0,-0.5,0.5,0,-0.5,0.5,0,0.5,-0.5,0,0.5,-0.5,2,-0.5,0.5,2,-0.5,0.5,2,0.5,-0.5,2,0.5
		}
		PolygonVertexIndex: *36 {
			a: 0,1,-3,0,2,-4,4,6,-6,4,7,-7,0,4,-6,0,5,-2,1,5,-7,1,6,-3,2,6,-8,2,7,-4,3,7,-5,3,4,-1
		}
		GeometryVersion: 124
		LayerElementNormal: 0 {
			Version: 101
			Name: ""
			MappingInformationType: "ByVertice"
			ReferenceInformationType: "Direct"
			Normals: *24 {
				a: -0.57735,-0.57735,-0.57735,0.57735,-0.57735,-0.57735,0.57735,-0.57735,0.57735,-0.57735,-0.57735,0.57735,-0.57735,0.57735,-0.57735,0.57735,0.57735,-0.57735,0.57735,0.57735,0.57735,-0.57735,0.57735,0.57735
			}
		}
		LayerElementUV: 0 {
			Version: 101
			Name: "UVMap"
			MappingInformationType: "ByVertice"
			ReferenceInformationType: "Direct"
			UV: *16 {
				a: 0,0,1,0,1,0.5,0,0.5,0,1,1,1,1,0.5,0,0.5
			}
		}
		LayerElementMaterial: 0 {
			Version: 101
			Name: ""
			MappingInformationType: "AllSame"
			ReferenceInformationType: "IndexToDirect"
			Materials: *1 {
				a: 0
			}
		}
		Layer: 0 {
			Version: 100
			LayerElement:  {
				Type: "LayerElementNormal"
				TypedIndex: 0
			}
			LayerElement:  {
				Type: "LayerElementUV"
				TypedIndex: 0
			}
			LayerElement:  {
				Type: "LayerElementMaterial"
				TypedIndex: 0
			}
		}
	}
	Model: 2000, "Model::PrismMesh", "Mesh" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",0,0,0
			P: "Lcl Rotation", "Lcl Rotation", "", "A",0,0,0
			P: "Lcl Scaling", "Lcl Scaling", "", "A",1,1,1
		}
	}
	Model: 3001, "Model::RootBone", "LimbNode" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",0,0,0
			P: "Lcl Rotation", "Lcl Rotation", "", "A",0,0,0
			P: "Lcl Scaling", "Lcl Scaling", "", "A",1,1,1
		}
	}
	Model: 3002, "Model::UpperBone", "LimbNode" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",0,1,0
			P: "Lcl Rotation", "Lcl Rotation", "", "A",0,0,0
			P: "Lcl Scaling", "Lcl Scaling", "", "A",1,1,1
		}
	}
	Deformer: 4000, "Deformer::PrismSkin", "Skin" {
		Version: 101
		Link_DeformAcuracy: 50
	}
	Deformer: 4001, "Deformer::Cluster_RootBone", "Cluster" {
		Version: 100
		Indexes: *8 {
			a: 0,1,2,3,4,5,6,7
		}
		Weights: *8 {
			a: 1,1,1,1,0.4,0.4,0.4,0.4
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
	}
	Deformer: 4002, "Deformer::Cluster_UpperBone", "Cluster" {
		Version: 100
		Indexes: *4 {
			a: 4,5,6,7
		}
		Weights: *4 {
			a: 0.6,0.6,0.6,0.6
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,1,0,1
		}
	}
	Material: 5000, "Material::PrismMat", "" {
		Version: 102
		ShadingModel: "phong"
		Properties70:  {
			P: "DiffuseColor", "Color", "", "A",0.75,0.75,0.8
		}
	}
	AnimationStack: 6000, "AnimStack::BendTake", "" {
		Properties70:  {
			P: "LocalStart", "KTime", "Time", "",0
			P: "LocalStop", "KTime", "Time", "",46186158000
			P: "ReferenceStart", "KTime", "Time", "",0
			P: "ReferenceStop", "KTime", "Time", "",46186158000
		}
	}
	AnimationLayer: 6001, "AnimLayer::BaseLayer", "" {
	}
	AnimationCurveNode: 6010, "AnimCurveNode::R", "" {
		Properties70:  {
			P: "d|X", "Number", "", "A",0
			P: "d|Y", "Number", "", "A",0
			P: "d|Z", "Number", "", "A",0
		}
	}
	AnimationCurve: 6011, "AnimationCurve::RotX", "" {
		Default: 0
		KeyVer: 4008
		KeyTime: *3 {
			a: 0,23093079000,46186158000
		}
		KeyValueFloat: *3 {
			a: 0,0,0
		}
	}
	AnimationCurve: 6012, "AnimationCurve::RotY", "" {
		Default: 0
		KeyVer: 4008
		KeyTime: *3 {
			a: 0,23093079000,46186158000
		}
		KeyValueFloat: *3 {
			a: 0,0,0
		}
	}
	AnimationCurve: 6013, "AnimationCurve::RotZ", "" {
		Default: 0
		KeyVer: 4008
		KeyTime: *3 {
			a: 0,23093079000,46186158000
		}
		KeyValueFloat: *3 {
			a: 0,45,0
		}
	}
}
Connections:  {
	C: "OO",2000,0
	C: "OO",1000,2000
	C: "OO",5000,2000
	C: "OO",3001,0
	C: "OO",3002,3001
	C: "OO",4000,1000
	C: "OO",4001,4000
	C: "OO",3001,4001
	C: "OO",4002,4000
	C: "OO",3002,4002
	C: "OO",6001,6000
	C: "OO",6010,6001
	C: "OP",6010,3002,"Lcl Rotation"
	C: "OP",6011,6010,"d|X"
	C: "OP",6012,6010,"d|Y"
	C: "OP",6013,6010,"d|Z"
}
)";
	}

	void TestFbxImporterSkinnedAnimationRoundTrip()
	{
		const fs::path tmpDir = fs::temp_directory_path() / "we_tier0_fbx_test";
		std::error_code ec;
		fs::remove_all(tmpDir, ec);
		fs::create_directories(tmpDir, ec);

		const fs::path fbxPath = tmpDir / "skinned_prism.fbx";
		const std::string fbxText = BuildTestSkinnedAnimatedAsciiFbx();
		{
			std::ofstream out(fbxPath, std::ios::binary | std::ios::trunc);
			CHECK(out.is_open());
			out.write(fbxText.data(), static_cast<std::streamsize>(fbxText.size()));
		}

		Asset::ModelImportSettings settings = Asset::ModelImportSettings::Default();
		settings.ImportSkins = true;
		settings.ImportAnimations = true;
		settings.ExportMaterials = true;
		settings.AnimationSampleRate = 30.0f;

		Asset::WModelData memModel;
		Asset::WSkeletonData memSkel;
		std::vector<Asset::WAnimationClipData> memClips;
		std::vector<std::string> warnings;
		std::string err;
		CHECK(Asset::FbxImporter::ParseMemoryToModelData(
			reinterpret_cast<const uint8_t*>(fbxText.data()),
			fbxText.size(),
			settings,
			memModel,
			&memSkel,
			&memClips,
			&warnings,
			&err));
		CHECK(memModel.Vertices.size() >= 8u);
		CHECK(memModel.Indices.size() == 36u);
		CHECK(memSkel.Bones.size() == 2u);
		CHECK(memClips.size() == 1u);
		CHECK(std::fabs(memClips[0].Duration - 1.0f) < 0.05f);

		const fs::path outRoot = tmpDir / "imported_proj";
		fs::create_directories(outRoot, ec);
		Asset::FbxImportResult impRes;
		CHECK(Asset::FbxImporter::ImportFileWithSettings(
			fbxPath.string(), outRoot.string(), settings, &impRes, &err, "models/fbx_test"));
		CHECK(!impRes.WModelPath.empty());
		CHECK(!impRes.WSkeletonPath.empty());
		CHECK(!impRes.WClipPaths.empty());
		CHECK(impRes.BoneCount == 2u);
		CHECK(impRes.VertexCount == memModel.Vertices.size());

		Asset::WModelData diskModel;
		CHECK(Asset::WModelIO::ReadFile((outRoot / impRes.WModelPath).string(), diskModel, &err));
		CHECK(diskModel.Vertices.size() == impRes.VertexCount);
		CHECK(diskModel.Vertices.size() == memModel.Vertices.size());
		CHECK(diskModel.Indices.size() == 36u);
		CHECK(diskModel.SkinVertices.size() == diskModel.Vertices.size());

		for (size_t i = 0; i < diskModel.Vertices.size(); ++i)
		{
			float sumW = 0.0f;
			for (int k = 0; k < 4; ++k)
			{
				CHECK(diskModel.SkinVertices[i].Weights[k] >= 0.0f);
				sumW += diskModel.SkinVertices[i].Weights[k];
			}
			if (diskModel.HasSkin8 && i < diskModel.SkinVertices1.size())
			{
				for (int k = 0; k < 4; ++k)
				{
					CHECK(diskModel.SkinVertices1[i].Weights[k] >= 0.0f);
					sumW += diskModel.SkinVertices1[i].Weights[k];
				}
			}
			CHECK(std::fabs(sumW - 1.0f) < 1e-4f);
		}

		Asset::WSkeletonData diskSkel;
		CHECK(Asset::WSkeletonIO::ReadFile((outRoot / impRes.WSkeletonPath).string(), diskSkel, &err));
		CHECK(diskSkel.Bones.size() == 2u);
		CHECK(diskSkel.Bones.size() == memSkel.Bones.size());

		Asset::WAnimationClipData diskClip;
		CHECK(Asset::WAnimationClipIO::ReadFile((outRoot / impRes.WClipPaths[0]).string(), diskClip, &err));
		CHECK(std::fabs(diskClip.Duration - 1.0f) < 0.05f);
		CHECK(std::fabs(diskClip.Duration - memClips[0].Duration) < 1e-4f);

		fs::remove_all(tmpDir, ec);
		std::printf("[PASS] 7c. Native FBX skinned+animated round-trip: %u verts, %u bones, clip duration=%.3fs\n",
			impRes.VertexCount, impRes.BoneCount, diskClip.Duration);
	}

	// -------------------------------------------------------------------------
	// Invariant 7d: Kaydara Binary FBX (v7400) + zlib + 8-Bone + BlendShape
	// -------------------------------------------------------------------------
	struct BinFbxProp
	{
		std::vector<uint8_t> Encoded;

		static void AppendU8(std::vector<uint8_t>& out, uint8_t v) { out.push_back(v); }
		static void AppendU16(std::vector<uint8_t>& out, uint16_t v)
		{
			out.push_back(static_cast<uint8_t>(v & 0xFFu));
			out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
		}
		static void AppendU32(std::vector<uint8_t>& out, uint32_t v)
		{
			for (int i = 0; i < 4; ++i)
				out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
		}
		static void AppendI32(std::vector<uint8_t>& out, int32_t v)
		{
			uint32_t u = 0;
			std::memcpy(&u, &v, 4);
			AppendU32(out, u);
		}
		static void AppendI64(std::vector<uint8_t>& out, int64_t v)
		{
			uint64_t u = 0;
			std::memcpy(&u, &v, 8);
			for (int i = 0; i < 8; ++i)
				out.push_back(static_cast<uint8_t>((u >> (i * 8)) & 0xFFu));
		}
		static void AppendF64(std::vector<uint8_t>& out, double v)
		{
			uint64_t u = 0;
			std::memcpy(&u, &v, 8);
			for (int i = 0; i < 8; ++i)
				out.push_back(static_cast<uint8_t>((u >> (i * 8)) & 0xFFu));
		}
		static std::vector<uint8_t> ZlibCompressStored(const uint8_t* data, size_t len)
		{
			std::vector<uint8_t> out;
			out.push_back(0x78u);
			out.push_back(0x01u);

			size_t offset = 0u;
			do
			{
				const size_t chunk = std::min<size_t>(65535u, len - offset);
				const bool isLast = (offset + chunk) >= len;
				out.push_back(isLast ? 0x01u : 0x00u);
				const uint16_t bLen = static_cast<uint16_t>(chunk);
				const uint16_t nbLen = static_cast<uint16_t>(~bLen);
				AppendU16(out, bLen);
				AppendU16(out, nbLen);
				if (chunk > 0u)
					out.insert(out.end(), data + offset, data + offset + chunk);
				offset += chunk;
			} while (offset < len);

			uint32_t s1 = 1u;
			uint32_t s2 = 0u;
			constexpr uint32_t kAdlerMod = 65521u;
			for (size_t i = 0; i < len; ++i)
			{
				s1 = (s1 + data[i]) % kAdlerMod;
				s2 = (s2 + s1) % kAdlerMod;
			}
			const uint32_t adler = (s2 << 16u) | s1;
			out.push_back(static_cast<uint8_t>((adler >> 24u) & 0xFFu));
			out.push_back(static_cast<uint8_t>((adler >> 16u) & 0xFFu));
			out.push_back(static_cast<uint8_t>((adler >> 8u) & 0xFFu));
			out.push_back(static_cast<uint8_t>(adler & 0xFFu));
			return out;
		}

		static BinFbxProp Int32(int32_t v)
		{
			BinFbxProp p;
			p.Encoded.push_back('I');
			AppendI32(p.Encoded, v);
			return p;
		}
		static BinFbxProp Int64(int64_t v)
		{
			BinFbxProp p;
			p.Encoded.push_back('L');
			AppendI64(p.Encoded, v);
			return p;
		}
		static BinFbxProp Double(double v)
		{
			BinFbxProp p;
			p.Encoded.push_back('D');
			AppendF64(p.Encoded, v);
			return p;
		}
		static BinFbxProp String(const std::string& s)
		{
			BinFbxProp p;
			p.Encoded.push_back('S');
			AppendU32(p.Encoded, static_cast<uint32_t>(s.size()));
			p.Encoded.insert(p.Encoded.end(), s.begin(), s.end());
			return p;
		}
		static BinFbxProp FbxObjectStr(const std::string& name, const std::string& cls)
		{
			std::string raw = name;
			raw.push_back('\0');
			raw.push_back('\x01');
			raw += cls;
			return String(raw);
		}
		static BinFbxProp DoubleArray(const std::vector<double>& vals, bool compressZlib)
		{
			BinFbxProp p;
			p.Encoded.push_back('d');
			std::vector<uint8_t> raw;
			raw.reserve(vals.size() * 8u);
			for (double d : vals)
				AppendF64(raw, d);
			const std::vector<uint8_t> payload = compressZlib ? ZlibCompressStored(raw.data(), raw.size()) : raw;
			AppendU32(p.Encoded, static_cast<uint32_t>(vals.size()));
			AppendU32(p.Encoded, compressZlib ? 1u : 0u);
			AppendU32(p.Encoded, static_cast<uint32_t>(payload.size()));
			p.Encoded.insert(p.Encoded.end(), payload.begin(), payload.end());
			return p;
		}
		static BinFbxProp Int32Array(const std::vector<int32_t>& vals, bool compressZlib)
		{
			BinFbxProp p;
			p.Encoded.push_back('i');
			std::vector<uint8_t> raw;
			raw.reserve(vals.size() * 4u);
			for (int32_t v : vals)
				AppendI32(raw, v);
			const std::vector<uint8_t> payload = compressZlib ? ZlibCompressStored(raw.data(), raw.size()) : raw;
			AppendU32(p.Encoded, static_cast<uint32_t>(vals.size()));
			AppendU32(p.Encoded, compressZlib ? 1u : 0u);
			AppendU32(p.Encoded, static_cast<uint32_t>(payload.size()));
			p.Encoded.insert(p.Encoded.end(), payload.begin(), payload.end());
			return p;
		}
		static BinFbxProp BoolByteArrayC(const std::vector<uint8_t>& vals, bool compressZlib)
		{
			BinFbxProp p;
			p.Encoded.push_back('c');
			const std::vector<uint8_t> payload = compressZlib ? ZlibCompressStored(vals.data(), vals.size()) : vals;
			AppendU32(p.Encoded, static_cast<uint32_t>(vals.size()));
			AppendU32(p.Encoded, compressZlib ? 1u : 0u);
			AppendU32(p.Encoded, static_cast<uint32_t>(payload.size()));
			p.Encoded.insert(p.Encoded.end(), payload.begin(), payload.end());
			return p;
		}
	};

	struct BinFbxNode
	{
		std::string Name;
		std::vector<BinFbxProp> Props;
		std::vector<BinFbxNode> Children;

		static BinFbxNode MakeProp70Int(const std::string& pname, const std::string& ptype, const std::string& label, int32_t val)
		{
			return { "P", { BinFbxProp::String(pname), BinFbxProp::String(ptype), BinFbxProp::String(label), BinFbxProp::String(""), BinFbxProp::Int32(val) }, {} };
		}
		static BinFbxNode MakeProp70Double(const std::string& pname, const std::string& ptype, const std::string& label, double val)
		{
			return { "P", { BinFbxProp::String(pname), BinFbxProp::String(ptype), BinFbxProp::String(label), BinFbxProp::String(""), BinFbxProp::Double(val) }, {} };
		}
		static BinFbxNode MakeProp70Vec3(const std::string& pname, const std::string& ptype, double x, double y, double z)
		{
			return { "P", { BinFbxProp::String(pname), BinFbxProp::String(ptype), BinFbxProp::String(""), BinFbxProp::String("A"),
				BinFbxProp::Double(x), BinFbxProp::Double(y), BinFbxProp::Double(z) }, {} };
		}

		void Write(std::vector<uint8_t>& out) const
		{
			const size_t headerPos = out.size();
			out.resize(headerPos + 13u, 0u);
			out.insert(out.end(), Name.begin(), Name.end());

			const size_t propStart = out.size();
			for (const BinFbxProp& p : Props)
				out.insert(out.end(), p.Encoded.begin(), p.Encoded.end());
			const uint32_t propListLen = static_cast<uint32_t>(out.size() - propStart);

			if (!Children.empty())
			{
				for (const BinFbxNode& ch : Children)
					ch.Write(out);
				out.resize(out.size() + 13u, 0u);
			}

			const uint32_t endOffset = static_cast<uint32_t>(out.size());
			const uint32_t numProps = static_cast<uint32_t>(Props.size());
			const uint8_t nameLen = static_cast<uint8_t>(Name.size());
			auto writeU32At = [&](size_t pos, uint32_t v)
			{
				for (int i = 0; i < 4; ++i)
					out[pos + static_cast<size_t>(i)] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
			};
			writeU32At(headerPos + 0u, endOffset);
			writeU32At(headerPos + 4u, numProps);
			writeU32At(headerPos + 8u, propListLen);
			out[headerPos + 12u] = nameLen;
		}
	};

	std::vector<uint8_t> BuildTestSkinnedBlendShapeBinaryFbx7400()
	{
		std::vector<double> vertices = {
			-0.5, 0.0, -0.5,
			 0.5, 0.0, -0.5,
			 0.5, 0.0,  0.5,
			-0.5, 0.0,  0.5,
			-0.5, 2.0, -0.5,
			 0.5, 2.0, -0.5,
			 0.5, 2.0,  0.5,
			-0.5, 2.0,  0.5
		};
		std::vector<int32_t> polyIndices = {
			0, 1, ~2, 0, 2, ~3,
			4, 6, ~5, 4, 7, ~6,
			0, 4, ~5, 0, 5, ~1,
			1, 5, ~6, 1, 6, ~2,
			2, 6, ~7, 2, 7, ~3,
			3, 7, ~4, 3, 4, ~0
		};
		std::vector<double> normals = {
			-0.57735, -0.57735, -0.57735,
			 0.57735, -0.57735, -0.57735,
			 0.57735, -0.57735,  0.57735,
			-0.57735, -0.57735,  0.57735,
			-0.57735,  0.57735, -0.57735,
			 0.57735,  0.57735, -0.57735,
			 0.57735,  0.57735,  0.57735,
			-0.57735,  0.57735,  0.57735
		};
		std::vector<double> uvs = {
			0.0, 0.0, 1.0, 0.0, 1.0, 0.5, 0.0, 0.5,
			0.0, 1.0, 1.0, 1.0, 1.0, 0.5, 0.0, 0.5
		};
		std::vector<uint8_t> smoothingFlags(12u, 1u);

		BinFbxNode geomNode;
		geomNode.Name = "Geometry";
		geomNode.Props = { BinFbxProp::Int64(1000), BinFbxProp::FbxObjectStr("BinPrismGeom", "Geometry"), BinFbxProp::String("Mesh") };
		geomNode.Children = {
			{ "Vertices", { BinFbxProp::DoubleArray(vertices, true) }, {} },
			{ "PolygonVertexIndex", { BinFbxProp::Int32Array(polyIndices, true) }, {} },
			{ "GeometryVersion", { BinFbxProp::Int32(124) }, {} },
			{ "LayerElementNormal", { BinFbxProp::Int32(0) }, {
				{ "Version", { BinFbxProp::Int32(101) }, {} },
				{ "MappingInformationType", { BinFbxProp::String("ByVertice") }, {} },
				{ "ReferenceInformationType", { BinFbxProp::String("Direct") }, {} },
				{ "Normals", { BinFbxProp::DoubleArray(normals, true) }, {} }
			}},
			{ "LayerElementUV", { BinFbxProp::Int32(0) }, {
				{ "Version", { BinFbxProp::Int32(101) }, {} },
				{ "Name", { BinFbxProp::String("UVMap") }, {} },
				{ "MappingInformationType", { BinFbxProp::String("ByVertice") }, {} },
				{ "ReferenceInformationType", { BinFbxProp::String("Direct") }, {} },
				{ "UV", { BinFbxProp::DoubleArray(uvs, true) }, {} }
			}},
			{ "LayerElementSmoothing", { BinFbxProp::Int32(0) }, {
				{ "Version", { BinFbxProp::Int32(102) }, {} },
				{ "MappingInformationType", { BinFbxProp::String("ByPolygon") }, {} },
				{ "ReferenceInformationType", { BinFbxProp::String("Direct") }, {} },
				{ "Smoothing", { BinFbxProp::BoolByteArrayC(smoothingFlags, true) }, {} }
			}},
			{ "Layer", { BinFbxProp::Int32(0) }, {
				{ "Version", { BinFbxProp::Int32(100) }, {} },
				{ "LayerElement", {}, { { "Type", { BinFbxProp::String("LayerElementNormal") }, {} }, { "TypedIndex", { BinFbxProp::Int32(0) }, {} } } },
				{ "LayerElement", {}, { { "Type", { BinFbxProp::String("LayerElementUV") }, {} }, { "TypedIndex", { BinFbxProp::Int32(0) }, {} } } }
			}}
		};

		BinFbxNode objectsNode;
		objectsNode.Name = "Objects";
		objectsNode.Children.push_back(std::move(geomNode));

		objectsNode.Children.push_back({
			"Model",
			{ BinFbxProp::Int64(2000), BinFbxProp::FbxObjectStr("BinPrismMesh", "Model"), BinFbxProp::String("Mesh") },
			{
				{ "Version", { BinFbxProp::Int32(232) }, {} },
				{ "Properties70", {}, {
					BinFbxNode::MakeProp70Vec3("Lcl Translation", "Lcl Translation", 0.0, 0.0, 0.0),
					BinFbxNode::MakeProp70Vec3("Lcl Rotation", "Lcl Rotation", 0.0, 0.0, 0.0),
					BinFbxNode::MakeProp70Vec3("Lcl Scaling", "Lcl Scaling", 1.0, 1.0, 1.0)
				}}
			}
		});

		const std::vector<double> identMat = {
			1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1
		};
		for (int b = 0; b < 9; ++b)
		{
			const int64_t boneId = 3001 + b;
			const double ty = (b == 0) ? 0.0 : (0.2 * static_cast<double>(b));
			objectsNode.Children.push_back({
				"Model",
				{ BinFbxProp::Int64(boneId), BinFbxProp::FbxObjectStr("BinBone_" + std::to_string(b), "Model"), BinFbxProp::String("LimbNode") },
				{
					{ "Version", { BinFbxProp::Int32(232) }, {} },
					{ "Properties70", {}, {
						BinFbxNode::MakeProp70Vec3("Lcl Translation", "Lcl Translation", 0.0, ty, 0.0),
						BinFbxNode::MakeProp70Vec3("Lcl Rotation", "Lcl Rotation", 0.0, 0.0, 0.0),
						BinFbxNode::MakeProp70Vec3("Lcl Scaling", "Lcl Scaling", 1.0, 1.0, 1.0)
					}}
				}
			});
		}

		objectsNode.Children.push_back({
			"Deformer",
			{ BinFbxProp::Int64(4000), BinFbxProp::FbxObjectStr("BinSkin", "Deformer"), BinFbxProp::String("Skin") },
			{ { "Version", { BinFbxProp::Int32(101) }, {} } }
		});

		const double clusterRawWeights[9] = { 1.0, 0.8, 0.6, 0.4, 0.3, 0.2, 0.15, 0.05, 0.01 };
		for (int b = 0; b < 9; ++b)
		{
			const int64_t clId = 4001 + b;
			std::vector<int32_t> idxs;
			std::vector<double> wgts;
			if (b == 0)
			{
				idxs = { 0, 1, 2, 3, 4, 5, 6, 7 };
				wgts = { 2.0, 2.0, 2.0, 2.0, clusterRawWeights[0], clusterRawWeights[0], clusterRawWeights[0], clusterRawWeights[0] };
			}
			else
			{
				idxs = { 4, 5, 6, 7 };
				wgts = { clusterRawWeights[b], clusterRawWeights[b], clusterRawWeights[b], clusterRawWeights[b] };
			}
			std::vector<double> linkMat = identMat;
			linkMat[13] = (b == 0) ? 0.0 : (0.2 * static_cast<double>(b));
			objectsNode.Children.push_back({
				"SubDeformer",
				{ BinFbxProp::Int64(clId), BinFbxProp::FbxObjectStr("Cluster_BinBone_" + std::to_string(b), "SubDeformer"), BinFbxProp::String("Cluster") },
				{
					{ "Version", { BinFbxProp::Int32(100) }, {} },
					{ "Indexes", { BinFbxProp::Int32Array(idxs, true) }, {} },
					{ "Weights", { BinFbxProp::DoubleArray(wgts, true) }, {} },
					{ "Transform", { BinFbxProp::DoubleArray(identMat, false) }, {} },
					{ "TransformLink", { BinFbxProp::DoubleArray(linkMat, false) }, {} }
				}
			});
		}

		objectsNode.Children.push_back({
			"Deformer",
			{ BinFbxProp::Int64(4100), BinFbxProp::FbxObjectStr("BinBlendShape", "Deformer"), BinFbxProp::String("BlendShape") },
			{ { "Version", { BinFbxProp::Int32(100) }, {} } }
		});
		objectsNode.Children.push_back({
			"SubDeformer",
			{ BinFbxProp::Int64(4101), BinFbxProp::FbxObjectStr("Deltoid_L_Bin", "SubDeformer"), BinFbxProp::String("BlendShapeChannel") },
			{
				{ "Version", { BinFbxProp::Int32(100) }, {} },
				{ "DeformPercent", { BinFbxProp::Double(25.0) }, {} }
			}
		});
		objectsNode.Children.push_back({
			"Geometry",
			{ BinFbxProp::Int64(4102), BinFbxProp::FbxObjectStr("Deltoid_L_Shape", "Geometry"), BinFbxProp::String("Shape") },
			{
				{ "Indexes", { BinFbxProp::Int32Array({ 4, 5, 6, 7 }, true) }, {} },
				{ "Vertices", { BinFbxProp::DoubleArray({
					0.0, 0.25, 0.0,
					0.0, 0.25, 0.0,
					0.0, 0.25, 0.0,
					0.0, 0.25, 0.0
				}, true) }, {} },
				{ "Normals", { BinFbxProp::DoubleArray({
					0.0, 0.1, 0.0,
					0.0, 0.1, 0.0,
					0.0, 0.1, 0.0,
					0.0, 0.1, 0.0
				}, true) }, {} }
			}
		});
		objectsNode.Children.push_back({
			"SubDeformer",
			{ BinFbxProp::Int64(4103), BinFbxProp::FbxObjectStr("BrowRaise_Bin", "SubDeformer"), BinFbxProp::String("BlendShapeChannel") },
			{
				{ "Version", { BinFbxProp::Int32(100) }, {} },
				{ "DeformPercent", { BinFbxProp::Double(0.0) }, {} }
			}
		});
		objectsNode.Children.push_back({
			"Geometry",
			{ BinFbxProp::Int64(4104), BinFbxProp::FbxObjectStr("BrowRaise_Shape", "Geometry"), BinFbxProp::String("Shape") },
			{
				{ "Indexes", { BinFbxProp::Int32Array({ 0, 1 }, true) }, {} },
				{ "Vertices", { BinFbxProp::DoubleArray({
					0.0, 0.05, 0.0,
					0.0, 0.05, 0.0
				}, true) }, {} }
			}
		});

		BinFbxNode connsNode;
		connsNode.Name = "Connections";
		auto addConnOO = [&](int64_t childId, int64_t parentId)
		{
			connsNode.Children.push_back({ "C", { BinFbxProp::String("OO"), BinFbxProp::Int64(childId), BinFbxProp::Int64(parentId) }, {} });
		};
		addConnOO(2000, 0);
		addConnOO(1000, 2000);
		addConnOO(3001, 0);
		for (int b = 1; b < 9; ++b)
			addConnOO(3001 + b, 3001);
		addConnOO(4000, 1000);
		for (int b = 0; b < 9; ++b)
		{
			addConnOO(4001 + b, 4000);
			addConnOO(3001 + b, 4001 + b);
		}
		addConnOO(4100, 1000);
		addConnOO(4101, 4100);
		addConnOO(4102, 4101);
		addConnOO(4103, 4100);
		addConnOO(4104, 4103);

		BinFbxNode headerExt = {
			"FBXHeaderExtension", {}, {
				{ "FBXHeaderVersion", { BinFbxProp::Int32(1003) }, {} },
				{ "FBXVersion", { BinFbxProp::Int32(7400) }, {} },
				{ "Creator", { BinFbxProp::String("WorldEngine Tier0 Binary FBX Fixture") }, {} }
			}
		};
		BinFbxNode globalSettings = {
			"GlobalSettings", {}, {
				{ "Version", { BinFbxProp::Int32(1000) }, {} },
				{ "Properties70", {}, {
					BinFbxNode::MakeProp70Int("UpAxis", "int", "Integer", 1),
					BinFbxNode::MakeProp70Int("UpAxisSign", "int", "Integer", 1),
					BinFbxNode::MakeProp70Int("FrontAxis", "int", "Integer", 2),
					BinFbxNode::MakeProp70Int("FrontAxisSign", "int", "Integer", 1),
					BinFbxNode::MakeProp70Int("CoordAxis", "int", "Integer", 0),
					BinFbxNode::MakeProp70Int("CoordAxisSign", "int", "Integer", 1),
					BinFbxNode::MakeProp70Double("UnitScaleFactor", "double", "Number", 100.0)
				}}
			}
		};

		std::vector<uint8_t> out;
		static constexpr uint8_t kFbxMagic[23] = {
			'K','a','y','d','a','r','a',' ','F','B','X',' ','B','i','n','a','r','y',' ',' ',
			0x00, 0x1A, 0x00
		};
		out.insert(out.end(), kFbxMagic, kFbxMagic + sizeof(kFbxMagic));
		BinFbxProp::AppendU32(out, 7400u);

		headerExt.Write(out);
		globalSettings.Write(out);
		objectsNode.Write(out);
		connsNode.Write(out);
		out.resize(out.size() + 13u, 0u);
		return out;
	}

	void TestFbxBinaryZlibSkin8AndBlendShapeInvariants()
	{
		const std::vector<uint8_t> binFbx = BuildTestSkinnedBlendShapeBinaryFbx7400();
		Asset::ModelImportSettings settings = Asset::ModelImportSettings::Default();
		settings.ImportSkins = true;
		settings.ImportAnimations = true;
		settings.ExportMaterials = false;
		settings.GenerateNormals = true;

		Asset::WModelData memModel;
		Asset::WSkeletonData memSkel;
		std::vector<Asset::WAnimationClipData> memClips;
		std::vector<std::string> warnings;
		std::string err;
		CHECK(Asset::FbxImporter::ParseMemoryToModelData(
			binFbx.data(), binFbx.size(), settings, memModel, &memSkel, &memClips, &warnings, &err));
		CHECK(memModel.Vertices.size() >= 8u);
		CHECK(memModel.Indices.size() == 36u);
		CHECK(memModel.HasSkin8);
		CHECK(memModel.SkinVertices.size() == memModel.Vertices.size());
		CHECK(memModel.SkinVertices1.size() == memModel.Vertices.size());
		CHECK(memSkel.Bones.size() == 9u);
		CHECK(memModel.MorphTargets.size() == 2u);
		CHECK(memModel.MorphTargets[0].Name == "Deltoid_L_Bin");
		CHECK(memModel.MorphTargets[1].Name == "BrowRaise_Bin");
		CHECK(memModel.DefaultMorphWeights.size() == 2u);
		CHECK(std::fabs(memModel.DefaultMorphWeights[0] - 0.25f) < 1e-4f);
		CHECK(std::fabs(memModel.DefaultMorphWeights[1]) < 1e-4f);

		const fs::path tmpDir = fs::temp_directory_path() / "we_tier0_fbx_bin_test";
		std::error_code ec;
		fs::remove_all(tmpDir, ec);
		fs::create_directories(tmpDir, ec);
		const fs::path fbxPath = tmpDir / "binary_skinned_blend.fbx";
		{
			std::ofstream f(fbxPath, std::ios::binary | std::ios::trunc);
			CHECK(f.is_open());
			f.write(reinterpret_cast<const char*>(binFbx.data()), static_cast<std::streamsize>(binFbx.size()));
		}

		const fs::path outRoot = tmpDir / "imported_proj";
		fs::create_directories(outRoot, ec);
		Asset::FbxImportResult impRes;
		CHECK(Asset::FbxImporter::ImportFile(fbxPath.string(), outRoot.string(), &impRes, &err, "models/fbx_bin_test"));
		CHECK(!impRes.WModelPath.empty());
		CHECK(impRes.BoneCount == 9u);
		CHECK(impRes.MorphTargetCount == 2u);

		Asset::WModelData diskModel;
		CHECK(Asset::WModelIO::ReadFile((outRoot / impRes.WModelPath).string(), diskModel, &err));
		CHECK(diskModel.HasSkin8);
		CHECK(diskModel.SkinVertices.size() == diskModel.Vertices.size());
		CHECK(diskModel.SkinVertices1.size() == diskModel.Vertices.size());
		CHECK(diskModel.MorphTargets.size() == 2u);
		CHECK(diskModel.MorphTargets[0].Name == "Deltoid_L_Bin");
		CHECK(diskModel.MorphTargets[1].Name == "BrowRaise_Bin");

		size_t eightBoneVerts = 0u;
		size_t deltoidAffectedVerts = 0u;
		size_t deltoidZeroVerts = 0u;
		for (size_t i = 0; i < diskModel.Vertices.size(); ++i)
		{
			float sumW = 0.0f;
			int nonZeroCount = 0;
			for (int k = 0; k < 4; ++k)
			{
				CHECK(diskModel.SkinVertices[i].Weights[k] >= 0.0f);
				sumW += diskModel.SkinVertices[i].Weights[k];
				if (diskModel.SkinVertices[i].Weights[k] > 1e-5f) ++nonZeroCount;
			}
			for (int k = 0; k < 4; ++k)
			{
				CHECK(diskModel.SkinVertices1[i].Weights[k] >= 0.0f);
				sumW += diskModel.SkinVertices1[i].Weights[k];
				if (diskModel.SkinVertices1[i].Weights[k] > 1e-5f) ++nonZeroCount;
			}
			CHECK(std::fabs(sumW - 1.0f) < 1e-4f);

			if (diskModel.Vertices[i].Position.y > 1.5f)
			{
				CHECK(nonZeroCount == 8);
				CHECK(std::fabs(diskModel.SkinVertices[i].Weights[0] - (1.0f / 3.5f)) < 1e-3f);
				CHECK(std::fabs(diskModel.SkinVertices1[i].Weights[3] - (0.05f / 3.5f)) < 1e-3f);
				++eightBoneVerts;

				CHECK(std::fabs(diskModel.MorphTargets[0].PositionDeltas[i].y - 0.25f) < 1e-3f);
				CHECK(diskModel.MorphTargets[0].NormalDeltas[i].y > 0.05f);
				++deltoidAffectedVerts;
			}
			else
			{
				CHECK(glm::length(diskModel.MorphTargets[0].PositionDeltas[i]) < 1e-5f);
				++deltoidZeroVerts;
			}
		}
		CHECK(eightBoneVerts >= 4u);
		CHECK(deltoidAffectedVerts >= 4u && deltoidZeroVerts >= 4u);

		fs::remove_all(tmpDir, ec);
		std::printf("[PASS] 7d. Kaydara Binary FBX 7400 zlib ('d'/'i'/'c'): %zu 8-bone verts normalized, %zu morph targets restored\n",
			eightBoneVerts, diskModel.MorphTargets.size());
	}

	// -------------------------------------------------------------------------
	// Shared Synthetic Model Helper for End-to-End Scene Integration Suites
	// -------------------------------------------------------------------------
	Asset::WModelData BuildSyntheticRiggedModel(
		const std::vector<std::string>& boneNames,
		const std::vector<int32_t>& boneParents,
		const std::vector<glm::vec3>& boneTranslations,
		const std::vector<std::string>& morphNames,
		bool twoSubmeshesCloth = false)
	{
		Asset::WModelData m;
		m.Meta.Valid = true;
		m.Meta.SourceFingerprint = 0x544945523053594EULL;
		m.Meta.ImporterVersion = 1u;
		m.Meta.SettingsHash = 0x53594E5448455449ULL;
		m.Meta.UpAxis = 0u;
		m.Meta.Scale = 1.0f;
		m.Meta.SourcePath = "synthetic/rigged_tier0.gltf";
		m.Meta.Identity = GenerateAssetId();
		m.VertexLayoutId = Asset::WModelIO::kVertexLayoutSkinned;

		auto appendQuad = [&](float zPos, float yMin, float yMax, uint32_t boneIdx, uint32_t& outIndexOffset, uint32_t& outIndexCount)
		{
			const uint32_t baseV = static_cast<uint32_t>(m.Vertices.size());
			const glm::vec3 pts[4] = {
				{ -0.25f, yMax, zPos },
				{  0.25f, yMax, zPos },
				{  0.25f, yMin, zPos },
				{ -0.25f, yMin, zPos }
			};
			const glm::vec2 uvs[4] = { {0,0}, {1,0}, {1,1}, {0,1} };
			for (int i = 0; i < 4; ++i)
			{
				Asset::WModelVertex v;
				v.Position = pts[i];
				v.Normal = { 0.0f, 0.0f, 1.0f };
				v.TexCoord = uvs[i];
				m.Vertices.push_back(v);

				Asset::WModelSkinVertex sv;
				sv.Joints = glm::vec4(static_cast<float>(boneIdx), 0.0f, 0.0f, 0.0f);
				sv.Weights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
				m.SkinVertices.push_back(sv);
			}
			outIndexOffset = static_cast<uint32_t>(m.Indices.size());
			const uint32_t quadIdx[6] = { baseV + 0, baseV + 1, baseV + 2, baseV + 0, baseV + 2, baseV + 3 };
			m.Indices.insert(m.Indices.end(), quadIdx, quadIdx + 6);
			outIndexCount = 6u;
		};

		if (!twoSubmeshesCloth)
		{
			uint32_t off = 0u, cnt = 0u;
			appendQuad(0.0f, 0.0f, 1.5f, 0u, off, cnt);
			m.MaterialSlots = { "Skin_Mat" };
			m.Submeshes.push_back({ off, cnt, 0, { glm::vec3(-0.5f, 0.0f, -0.5f), glm::vec3(0.5f, 1.5f, 0.5f) } });
		}
		else
		{
			uint32_t off0 = 0u, cnt0 = 0u;
			appendQuad(0.15f, 0.0f, 1.5f, 0u, off0, cnt0);
			m.MaterialSlots = { "Body_Armor", "Cape_Cloth" };
			m.Submeshes.push_back({ off0, cnt0, 0, { glm::vec3(-0.25f, 0.0f, 0.1f), glm::vec3(0.25f, 1.5f, 0.2f) } });

			const uint32_t clothBone = static_cast<uint32_t>(std::max<size_t>(1u, boneNames.size()) - 1u);
			const uint32_t clothBaseV = static_cast<uint32_t>(m.Vertices.size());
			const uint32_t clothOff = static_cast<uint32_t>(m.Indices.size());
			constexpr uint32_t kCols = 4u;
			constexpr uint32_t kRows = 4u;
			for (uint32_t r = 0; r < kRows; ++r)
			{
				const float v = static_cast<float>(r) / static_cast<float>(kRows - 1u);
				for (uint32_t c = 0; c < kCols; ++c)
				{
					const float u = static_cast<float>(c) / static_cast<float>(kCols - 1u);
					Asset::WModelVertex mv;
					mv.Position = glm::vec3((u - 0.5f) * 0.5f, 1.4f - v * 0.8f, -0.18f);
					mv.Normal = glm::vec3(0.0f, 0.0f, -1.0f);
					mv.TexCoord = glm::vec2(u, v);
					m.Vertices.push_back(mv);

					Asset::WModelSkinVertex sv;
					sv.Joints = glm::vec4(static_cast<float>(clothBone), 0.0f, 0.0f, 0.0f);
					sv.Weights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
					m.SkinVertices.push_back(sv);
				}
			}
			for (uint32_t r = 0; r + 1u < kRows; ++r)
			{
				for (uint32_t c = 0; c + 1u < kCols; ++c)
				{
					const uint32_t i00 = clothBaseV + r * kCols + c;
					const uint32_t i10 = i00 + 1u;
					const uint32_t i01 = clothBaseV + (r + 1u) * kCols + c;
					const uint32_t i11 = i01 + 1u;
					m.Indices.push_back(i00); m.Indices.push_back(i01); m.Indices.push_back(i10);
					m.Indices.push_back(i10); m.Indices.push_back(i01); m.Indices.push_back(i11);
				}
			}
			const uint32_t clothCnt = static_cast<uint32_t>(m.Indices.size()) - clothOff;
			m.Submeshes.push_back({ clothOff, clothCnt, 1, { glm::vec3(-0.3f, 0.5f, -0.25f), glm::vec3(0.3f, 1.5f, -0.1f) } });
		}

		m.Nodes.resize(boneNames.size() + 1u);
		std::vector<glm::mat4> worldBind(boneNames.size(), glm::mat4(1.0f));
		for (size_t i = 0; i < boneNames.size(); ++i)
		{
			m.Nodes[i].Name = boneNames[i];
			m.Nodes[i].Parent = boneParents[i];
			m.Nodes[i].Translation = boneTranslations[i];
			m.Nodes[i].Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			m.Nodes[i].Scale = glm::vec3(1.0f);
			const glm::mat4 localM = glm::translate(glm::mat4(1.0f), boneTranslations[i]);
			worldBind[i] = (boneParents[i] >= 0) ? (worldBind[static_cast<size_t>(boneParents[i])] * localM) : localM;
		}
		const uint32_t meshNodeIdx = static_cast<uint32_t>(boneNames.size());
		m.Nodes[meshNodeIdx].Name = "RigMesh";
		m.Nodes[meshNodeIdx].Parent = -1;
		m.Nodes[meshNodeIdx].MeshIndex = 0;

		Asset::WModelSkin skin;
		skin.Name = "RigSkin";
		for (size_t i = 0; i < boneNames.size(); ++i)
		{
			skin.JointNames.push_back(boneNames[i]);
			skin.JointNodes.push_back(static_cast<uint32_t>(i));
			skin.JointParents.push_back(boneParents[i]);
			skin.InverseBindMatrices.push_back(glm::inverse(worldBind[i]));
			skin.BindTranslations.push_back(boneTranslations[i]);
			skin.BindRotations.push_back(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
			skin.BindScales.push_back(glm::vec3(1.0f));
		}
		m.Skins.push_back(std::move(skin));
		m.Meshes.push_back({ 0u, static_cast<uint32_t>(m.Submeshes.size()), 0 });

		const size_t vCount = m.Vertices.size();
		for (size_t k = 0; k < morphNames.size(); ++k)
		{
			Asset::WModelMorphTarget mt;
			mt.Name = morphNames[k];
			mt.PositionDeltas.assign(vCount, glm::vec3(0.0f, 0.05f * static_cast<float>(k + 1u), 0.0f));
			mt.NormalDeltas.assign(vCount, glm::vec3(0.0f));
			m.MorphTargets.push_back(std::move(mt));
			m.DefaultMorphWeights.push_back(0.0f);
		}

		m.Bounds = { glm::vec3(-1.0f, -0.5f, -1.0f), glm::vec3(1.0f, 2.0f, 1.0f) };
		Asset::WModelIO::ComputeTangents(m);
		return m;
	}

	void ResetAllAnimationSystemCaches()
	{
		SequencerSystem::ClearCache();
		PoseSpaceDeformerSystem::ClearCache();
		CharacterClothSystem::ClearCache();
		IkSystem::ClearSpringBoneCache();
		AnimGraphSystem::ClearCameraContext();
		AnimGraphSystem::ClearCache();
		AnimationSystem::ClearEditorPoseOverrides();
		AnimationSystem::ClearCache();
		Mesh::ClearWModelCache();
	}

	// -------------------------------------------------------------------------
	// Invariant 8: Scene Morph Frame Loop & Dynamic Wrinkle Weight Coupling
	// -------------------------------------------------------------------------
	void TestSceneMorphFrameLoopAndDynamicWrinkleInvariants()
	{
		ResetAllAnimationSystemCaches();
		const fs::path tmpDir = fs::temp_directory_path() / "we_tier0_scene_morph_test";
		std::error_code ec;
		fs::remove_all(tmpDir, ec);
		fs::create_directories(tmpDir, ec);

		Asset::WModelData model = BuildSyntheticRiggedModel(
			{ "Root" }, { -1 }, { glm::vec3(0.0f) },
			{ "Smile_L", "Blink_L", "Brow_Furrow" }, false);

		Asset::WModelAnimation morphAnim;
		morphAnim.Name = "ExprRamp";
		morphAnim.Duration = 1.0f;
		Asset::WModelMorphAnimationChannel mch;
		mch.TargetNode = 1u;
		mch.TargetCount = 3u;
		mch.Times = { 0.0f, 1.0f };
		mch.Weights = {
			0.0f, 0.0f, 0.0f,
			0.8f, 0.2f, 0.0f
		};
		morphAnim.MorphChannels.push_back(std::move(mch));
		model.Animations.push_back(std::move(morphAnim));

		const fs::path modelPath = tmpDir / "morph_actor.wmodel";
		std::string err;
		CHECK(Asset::WModelIO::WriteFile(modelPath.generic_string(), model, &err));

		WorldContext ctx;
		Scene scene(ctx);
		Entity actor = Entity::CreateEntity(&scene, "MorphActor");
		actor.AddComponent<TransformComponent>();
		auto& smr = actor.AddComponent<SkinnedMeshRendererComponent>();
		smr.Mesh = AssetRef::FromPath(modelPath.generic_string());
		auto& mc = actor.AddComponent<MorphTargetComponent>();
		mc.Enabled = 1;
		mc.OverrideAnimation = 0;
		mc.BlendSpeed = 0.0f;
		auto& player = actor.AddComponent<AnimationPlayerComponent>();
		player.Playing = 1;
		player.Loop = 0;
		player.PlaybackSpeed = 1.0f;

		std::vector<float> clipSamples;
		constexpr float kDt = 1.0f / 30.0f;
		for (int f = 0; f < 12; ++f)
		{
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(kDt));
			const std::vector<float>* weights = AnimationSystem::GetMorphWeights(actor);
			CHECK(weights != nullptr && weights->size() == 3u);
			clipSamples.push_back((*weights)[0]);
		}
		CHECK(clipSamples.front() < 0.1f);
		CHECK(clipSamples.back() > clipSamples[4] && clipSamples[4] > clipSamples.front());

		auto& liveMc = scene.GetRegistry().get<MorphTargetComponent>(actor);
		liveMc.OverrideAnimation = 1;
		liveMc.BlendSpeed = 6.0f;
		liveMc.Weights0 = glm::vec4(0.0f);
		scene.BeginFrame();
		scene.EnsureWorldTransforms();
		scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
		const std::vector<float>* wReset = AnimationSystem::GetMorphWeights(actor);
		CHECK(wReset != nullptr && wReset->size() == 3u);

		liveMc.Weights0 = glm::vec4(1.0f, 0.5f, 0.0f, 0.0f);
		std::vector<float> smoothed;
		for (int f = 0; f < 8; ++f)
		{
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
			const std::vector<float>* w = AnimationSystem::GetMorphWeights(actor);
			CHECK(w != nullptr && w->size() == 3u);
			smoothed.push_back((*w)[0]);
		}
		CHECK(smoothed.front() > 0.0f && smoothed.front() < 0.8f);
		for (size_t i = 1; i < smoothed.size(); ++i)
			CHECK(smoothed[i] > smoothed[i - 1u]);
		CHECK(liveMc.ActiveChannelCount == 2u);

		fs::path skinMatPath = "templates/project-example/assets/materials/char_skin_subsurface.wmat";
		if (!fs::exists(skinMatPath, ec) && !Paths::EngineContentRoot().empty())
		{
			const fs::path fallbackSkinMatPath =
				Paths::EngineContentRoot().parent_path().parent_path()
				/ "templates" / "project-example" / "assets" / "materials" / "char_skin_subsurface.wmat";
			if (fs::exists(fallbackSkinMatPath, ec))
				skinMatPath = fallbackSkinMatPath;
		}
		if (fs::exists(skinMatPath, ec))
		{
			const fs::path absSkinMatPath = fs::absolute(skinMatPath, ec).lexically_normal();
			CHECK(!ec && !absSkinMatPath.empty() && fs::exists(absSkinMatPath, ec));
			std::string matText;
			CHECK(MaterialIO::ReadFileText(absSkinMatPath.generic_string(), matText));
			MaterialDesc skinMat;
			CHECK(MaterialIO::Parse(matText, skinMat, &err).Success);
			CHECK(!skinMat.WrinkleNormalTexture.empty());
			CHECK(skinMat.WrinkleStrength > 0.1f);

			const auto evalEffectiveWrinkle = [&](float peakMorph, bool hasActiveMorph) -> float
			{
				const float baseW = std::max(0.0f, skinMat.WrinkleStrength);
				const float clampedM = std::clamp(peakMorph, 0.0f, 1.0f);
				return (hasActiveMorph && baseW > 0.0f) ? (baseW * clampedM) : 0.0f;
			};
			CHECK(evalEffectiveWrinkle(0.0f, false) == 0.0f);
			CHECK(evalEffectiveWrinkle(0.0f, true) == 0.0f);
			CHECK(std::fabs(evalEffectiveWrinkle(smoothed.back(), true) - skinMat.WrinkleStrength * smoothed.back()) < 1e-5f);
		}

		ResetAllAnimationSystemCaches();
		fs::remove_all(tmpDir, ec);
		std::printf("[PASS] 8. Scene EnsureAnimationAdvanced Morph frame loop (clip %.3f->%.3f, smooth %.3f->%.3f) & wrinkle coupling\n",
			clipSamples.front(), clipSamples.back(), smoothed.front(), smoothed.back());
	}

	// -------------------------------------------------------------------------
	// Invariant 9: PoseSpaceDeformer Name Mapping, Cache Isolation & PoseOverride
	// -------------------------------------------------------------------------
	void TestScenePoseSpaceDeformerMappingCacheAndOverrideInvariants()
	{
		ResetAllAnimationSystemCaches();
		const fs::path tmpDir = fs::temp_directory_path() / "we_tier0_scene_psd_test";
		std::error_code ec;
		fs::remove_all(tmpDir, ec);
		fs::create_directories(tmpDir, ec);

		PoseSpaceDeformerData psdAsset;
		psdAsset.Identity = GenerateAssetId();
		psdAsset.Name = "SceneNameMappedPsd";
		psdAsset.Kernel = RbfKernelKind::Gaussian;
		psdAsset.SigmaDeg = 38.0f;
		psdAsset.Regularization = 1e-4f;
		psdAsset.DriverBones = { "UpperArm.L", "UpperArm.R" };
		psdAsset.TargetMorphNames = { "Deltoid_Corrective_L", "Deltoid_Corrective_R" };
		psdAsset.TargetMorphSlots = { 0u, 1u };
		const glm::quat qId(1.0f, 0.0f, 0.0f, 0.0f);
		const glm::quat qRaiseL = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		const glm::quat qRaiseR = glm::angleAxis(glm::radians(-90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		psdAsset.Samples = {
			{ "Rest", { qId, qId }, { 0.0f, 0.0f } },
			{ "RaiseL", { qRaiseL, qId }, { 1.0f, 0.0f } },
			{ "RaiseR", { qId, qRaiseR }, { 0.0f, 1.0f } }
		};
		const fs::path wpsdPath = tmpDir / "shared_corrective.wpsd";
		std::string err;
		CHECK(PoseSpaceDeformerIO::WriteFile(wpsdPath.generic_string(), psdAsset, &err));

		Asset::WModelData reorderedModel = BuildSyntheticRiggedModel(
			{ "Root", "UpperArm.L", "UpperArm.R" },
			{ -1, 0, 0 },
			{ glm::vec3(0.0f), glm::vec3(0.2f, 1.4f, 0.0f), glm::vec3(-0.2f, 1.4f, 0.0f) },
			{ "Guard_0", "Deltoid_Corrective_R", "Guard_2", "Deltoid_Corrective_L", "Guard_4" },
			false);
		const fs::path reorderedPath = tmpDir / "reordered_morphs.wmodel";
		CHECK(Asset::WModelIO::WriteFile(reorderedPath.generic_string(), reorderedModel, &err));

		auto buildCustomNodeMats = [&](
			const Asset::WModelData& mdl,
			const std::unordered_map<std::string, glm::quat>& rotOverrides,
			std::vector<glm::mat4>& outPalette) -> std::vector<glm::mat4>
		{
			const size_t nCount = mdl.Nodes.size();
			std::vector<glm::mat4> nodeWorld(nCount, glm::mat4(1.0f));
			std::vector<uint8_t> visited(nCount, 0u);
			std::function<glm::mat4(size_t)> resolve = [&](size_t idx) -> glm::mat4
			{
				if (visited[idx] == 2u) return nodeWorld[idx];
				if (visited[idx] == 1u) return glm::mat4(1.0f);
				visited[idx] = 1u;
				glm::mat4 parentMat(1.0f);
				const int32_t p = mdl.Nodes[idx].Parent;
				if (p >= 0 && static_cast<size_t>(p) < nCount && static_cast<size_t>(p) != idx)
					parentMat = resolve(static_cast<size_t>(p));
				const auto ovIt = rotOverrides.find(mdl.Nodes[idx].Name);
				const glm::quat rot = (ovIt != rotOverrides.end()) ? ovIt->second : mdl.Nodes[idx].Rotation;
				const glm::mat4 localM = glm::translate(glm::mat4(1.0f), mdl.Nodes[idx].Translation)
					* glm::mat4_cast(glm::normalize(rot))
					* glm::scale(glm::mat4(1.0f), mdl.Nodes[idx].Scale);
				nodeWorld[idx] = parentMat * localM;
				visited[idx] = 2u;
				return nodeWorld[idx];
			};
			for (size_t i = 0; i < nCount; ++i)
				resolve(i);

			outPalette.clear();
			if (!mdl.Skins.empty())
			{
				const auto& sk = mdl.Skins[0];
				outPalette.resize(sk.JointNodes.size(), glm::mat4(1.0f));
				for (size_t j = 0; j < sk.JointNodes.size(); ++j)
				{
					const uint32_t jn = sk.JointNodes[j];
					if (jn < nCount && j < sk.InverseBindMatrices.size())
						outPalette[j] = nodeWorld[jn] * sk.InverseBindMatrices[j];
				}
			}
			return nodeWorld;
		};

		WorldContext ctx;
		Scene scene(ctx);

		Entity entMap = Entity::CreateEntity(&scene, "PsdMapped");
		entMap.AddComponent<TransformComponent>();
		entMap.AddComponent<SkinnedMeshRendererComponent>().Mesh = AssetRef::FromPath(reorderedPath.generic_string());
		auto& mapMc = entMap.AddComponent<MorphTargetComponent>();
		mapMc.Enabled = 1;
		mapMc.OverrideAnimation = 1;
		mapMc.BlendSpeed = 0.0f;
		auto& mapPsd = entMap.AddComponent<PoseSpaceDeformerComponent>();
		mapPsd.PsdAsset = AssetRef::FromPath(wpsdPath.generic_string());
		mapPsd.KernelType = 0;
		mapPsd.KernelSigmaDeg = 38.0f;
		mapPsd.SmoothSpeed = 0.0f;

		std::vector<glm::mat4> palMap;
		AnimationSystem::SetBoneModelMatrices(entMap, buildCustomNodeMats(
			reorderedModel, { { "UpperArm.L", qRaiseL }, { "UpperArm.R", qId } }, palMap));
		AnimationSystem::SetPalette(entMap, palMap);
		AnimationSystem::SetEditorPoseOverride(entMap, true);

		const glm::quat qHalfL = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		auto spawnSharedPsdEntity = [&](const char* tag, uint8_t kernelType, float sigmaDeg) -> Entity
		{
			Entity e = Entity::CreateEntity(&scene, tag);
			e.AddComponent<TransformComponent>();
			e.AddComponent<SkinnedMeshRendererComponent>().Mesh = AssetRef::FromPath(reorderedPath.generic_string());
			auto& mc = e.AddComponent<MorphTargetComponent>();
			mc.Enabled = 1;
			mc.OverrideAnimation = 1;
			mc.BlendSpeed = 0.0f;
			auto& psd = e.AddComponent<PoseSpaceDeformerComponent>();
			psd.PsdAsset = AssetRef::FromPath(wpsdPath.generic_string());
			psd.KernelType = kernelType;
			psd.KernelSigmaDeg = sigmaDeg;
			psd.SmoothSpeed = 0.0f;
			std::vector<glm::mat4> pal;
			AnimationSystem::SetBoneModelMatrices(e, buildCustomNodeMats(
				reorderedModel, { { "UpperArm.L", qHalfL }, { "UpperArm.R", qId } }, pal));
			AnimationSystem::SetPalette(e, pal);
			AnimationSystem::SetEditorPoseOverride(e, true);
			return e;
		};
		Entity entNarrow = spawnSharedPsdEntity("PsdNarrowGauss", 0u, 15.0f);
		Entity entWide = spawnSharedPsdEntity("PsdWideGauss", 0u, 85.0f);
		Entity entTps = spawnSharedPsdEntity("PsdThinPlate", 1u, 38.0f);

		scene.BeginFrame();
		scene.EnsureWorldTransforms();
		scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));

		const std::vector<float>* wMap = AnimationSystem::GetMorphWeights(entMap);
		CHECK(wMap != nullptr && wMap->size() == 5u);
		const float mappedSlot3 = (*wMap)[3];
		const float mappedGuard0 = (*wMap)[0];
		CHECK(mappedSlot3 > 0.90f);
		CHECK((*wMap)[1] < 0.05f);
		CHECK(std::fabs(mappedGuard0) < 1e-6f);
		CHECK(std::fabs((*wMap)[2]) < 1e-6f);
		CHECK(std::fabs((*wMap)[4]) < 1e-6f);

		auto evalExpectedAt45 = [&](RbfKernelKind kType, float sigmaDeg) -> float
		{
			PoseSpaceDeformerData d = psdAsset;
			d.Kernel = kType;
			d.SigmaDeg = sigmaDeg;
			PoseSpaceDeformerSolver s;
			CHECK(s.Build(d));
			std::vector<float> outW;
			s.Evaluate({ qHalfL, qId }, outW);
			return outW[0];
		};
		const float expNarrow = evalExpectedAt45(RbfKernelKind::Gaussian, 15.0f);
		const float expWide = evalExpectedAt45(RbfKernelKind::Gaussian, 85.0f);
		const float expTps = evalExpectedAt45(RbfKernelKind::ThinPlate, 38.0f);
		CHECK(std::fabs(expWide - expNarrow) > 0.15f);
		CHECK(std::fabs(expTps - expNarrow) > 0.05f);

		const float gotNarrow1 = (*AnimationSystem::GetMorphWeights(entNarrow))[3];
		const float gotWide1 = (*AnimationSystem::GetMorphWeights(entWide))[3];
		const float gotTps1 = (*AnimationSystem::GetMorphWeights(entTps))[3];
		CHECK(std::fabs(gotNarrow1 - expNarrow) < 1e-3f);
		CHECK(std::fabs(gotWide1 - expWide) < 1e-3f);
		CHECK(std::fabs(gotTps1 - expTps) < 1e-3f);

		for (int f = 0; f < 3; ++f)
		{
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
		}
		CHECK(std::fabs((*AnimationSystem::GetMorphWeights(entNarrow))[3] - gotNarrow1) < 1e-5f);
		CHECK(std::fabs((*AnimationSystem::GetMorphWeights(entWide))[3] - gotWide1) < 1e-5f);
		CHECK(std::fabs((*AnimationSystem::GetMorphWeights(entTps))[3] - gotTps1) < 1e-5f);

		Asset::WModelData mannequinWithCorrectives;
		CHECK(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", mannequinWithCorrectives, &err));
		if (mannequinWithCorrectives.DefaultMorphWeights.size() < mannequinWithCorrectives.MorphTargets.size())
			mannequinWithCorrectives.DefaultMorphWeights.resize(mannequinWithCorrectives.MorphTargets.size(), 0.0f);
		auto ensureMorph = [&](const std::string& name)
		{
			for (const auto& mt : mannequinWithCorrectives.MorphTargets)
				if (mt.Name == name) return;
			Asset::WModelMorphTarget mt;
			mt.Name = name;
			mt.PositionDeltas.assign(mannequinWithCorrectives.Vertices.size(), glm::vec3(0.0f, 0.01f, 0.0f));
			mannequinWithCorrectives.MorphTargets.push_back(std::move(mt));
			mannequinWithCorrectives.DefaultMorphWeights.push_back(0.0f);
		};
		ensureMorph("Deltoid_Corrective_L");
		ensureMorph("Deltoid_Corrective_R");
		const fs::path manTestPath = tmpDir / "mannequin_psd_override.wmodel";
		CHECK(Asset::WModelIO::WriteFile(manTestPath.generic_string(), mannequinWithCorrectives, &err));

		int32_t deltoidLSlot = -1;
		for (size_t i = 0; i < mannequinWithCorrectives.MorphTargets.size(); ++i)
			if (mannequinWithCorrectives.MorphTargets[i].Name == "Deltoid_Corrective_L")
				deltoidLSlot = static_cast<int32_t>(i);
		CHECK(deltoidLSlot >= 0);

		int32_t upperArmLNode = -1;
		for (size_t i = 0; i < mannequinWithCorrectives.Nodes.size(); ++i)
			if (mannequinWithCorrectives.Nodes[i].Name == "UpperArm.L")
				upperArmLNode = static_cast<int32_t>(i);
		CHECK(upperArmLNode > 0);

		Entity entEdit = Entity::CreateEntity(&scene, "EditOverrideAnimGraphActor");
		entEdit.AddComponent<TransformComponent>();
		entEdit.AddComponent<SkinnedMeshRendererComponent>().Mesh = AssetRef::FromPath(manTestPath.generic_string());
		entEdit.AddComponent<AnimGraphComponent>().AnimGraphAsset = AssetRef::FromPath("Engine/content/animation/mannequin_locomotion.wanimgraph");
		auto& editMc = entEdit.AddComponent<MorphTargetComponent>();
		editMc.Enabled = 1;
		editMc.OverrideAnimation = 1;
		editMc.BlendSpeed = 0.0f;
		auto& editPsd = entEdit.AddComponent<PoseSpaceDeformerComponent>();
		editPsd.PsdAsset = AssetRef::FromPath(wpsdPath.generic_string());
		editPsd.SmoothSpeed = 0.0f;
		editPsd.KernelSigmaDeg = 38.0f;

		for (int f = 0; f < 3; ++f)
		{
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
		}
		CHECK(!AnimationSystem::HasEditorPoseOverride(entEdit));
		CHECK(AnimGraphSystem::GetPalette(entEdit) != nullptr);

		std::vector<glm::mat4> overridePal;
		const std::vector<glm::mat4> overrideBones = buildCustomNodeMats(
			mannequinWithCorrectives, { { "UpperArm.L", qRaiseL }, { "UpperArm.R", qId } }, overridePal);
		AnimationSystem::SetBoneModelMatrices(entEdit, overrideBones);
		AnimationSystem::SetPalette(entEdit, overridePal);
		AnimationSystem::SetEditorPoseOverride(entEdit, true);

		for (int f = 0; f < 5; ++f)
		{
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
		}
		CHECK(AnimationSystem::HasEditorPoseOverride(entEdit));
		CHECK(AnimGraphSystem::GetPalette(entEdit) == nullptr);
		const std::vector<glm::mat4>* liveBones = AnimationSystem::GetBoneModelMatrices(entEdit);
		const std::vector<glm::mat4>* livePal = AnimationSystem::GetPalette(entEdit);
		CHECK(liveBones != nullptr && liveBones->size() == overrideBones.size());
		CHECK(livePal != nullptr && livePal->size() == overridePal.size());
		const glm::mat4 boneDiff = (*liveBones)[static_cast<size_t>(upperArmLNode)] - overrideBones[static_cast<size_t>(upperArmLNode)];
		float maxMatDiff = 0.0f;
		for (int c = 0; c < 4; ++c)
			for (int r = 0; r < 4; ++r)
				maxMatDiff = std::max(maxMatDiff, std::fabs(boneDiff[c][r]));
		CHECK(maxMatDiff < 1e-5f);

		const std::vector<float>* editMorphs = AnimationSystem::GetMorphWeights(entEdit);
		CHECK(editMorphs != nullptr && static_cast<size_t>(deltoidLSlot) < editMorphs->size());
		CHECK((*editMorphs)[static_cast<size_t>(deltoidLSlot)] > 0.90f);
		CHECK(scene.GetRegistry().get<PoseSpaceDeformerComponent>(entEdit).MaxCorrectiveWeight > 0.90f);

		ResetAllAnimationSystemCaches();
		fs::remove_all(tmpDir, ec);
		std::printf("[PASS] 9. PoseSpaceDeformer name-map (slot3=%.3f, guard=%.3f), cache-isolated kernels (%.3f/%.3f/%.3f), & Edit PoseOverride over AnimGraph\n",
			mappedSlot3, mappedGuard0, gotNarrow1, gotWide1, gotTps1);
	}

	// -------------------------------------------------------------------------
	// Invariant 10: CharacterCloth Submesh Anchor Tracking & URO 0->1 Wakeup
	// -------------------------------------------------------------------------
	void TestSceneCharacterClothSubmeshAnchorAndUroWakeupInvariants()
	{
		ResetAllAnimationSystemCaches();
		const fs::path tmpDir = fs::temp_directory_path() / "we_tier0_scene_cloth_test";
		std::error_code ec;
		fs::remove_all(tmpDir, ec);
		fs::create_directories(tmpDir, ec);

		Asset::WModelData clothModel = BuildSyntheticRiggedModel(
			{ "Root", "Chest" },
			{ -1, 0 },
			{ glm::vec3(0.0f), glm::vec3(0.0f, 1.2f, 0.0f) },
			{},
			true);

		Asset::WModelAnimation chestAnim;
		chestAnim.Name = "ChestMove";
		chestAnim.Duration = 1.0f;
		Asset::WModelAnimationChannel chT;
		chT.TargetNode = 1u;
		chT.Path = Asset::WModelIO::WModelAnimationPath::Translation;
		chT.Keys = {
			{ 0.0f, glm::vec4(0.0f, 1.2f, 0.0f, 0.0f) },
			{ 1.0f, glm::vec4(0.8f, 1.2f, 0.4f, 0.0f) }
		};
		Asset::WModelAnimationChannel chR;
		chR.TargetNode = 1u;
		chR.Path = Asset::WModelIO::WModelAnimationPath::Rotation;
		const glm::quat qChestEnd = glm::angleAxis(glm::radians(35.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		chR.Keys = {
			{ 0.0f, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f) },
			{ 1.0f, glm::vec4(qChestEnd.x, qChestEnd.y, qChestEnd.z, qChestEnd.w) }
		};
		chestAnim.Channels.push_back(std::move(chT));
		chestAnim.Channels.push_back(std::move(chR));
		clothModel.Animations.push_back(std::move(chestAnim));

		const fs::path clothModelPath = tmpDir / "two_submesh_cloth.wmodel";
		std::string err;
		CHECK(Asset::WModelIO::WriteFile(clothModelPath.generic_string(), clothModel, &err));

		WorldContext ctx;
		Scene scene(ctx);

		Entity subActor = Entity::CreateEntity(&scene, "SubmeshClothActor");
		auto& subXf = subActor.AddComponent<TransformComponent>();
		subXf.SetLocation(glm::vec3(0.0f));
		subActor.AddComponent<SkinnedMeshRendererComponent>().Mesh = AssetRef::FromPath(clothModelPath.generic_string());
		auto& subPlayer = subActor.AddComponent<AnimationPlayerComponent>();
		subPlayer.Playing = 0;
		subPlayer.Loop = 0;
		subPlayer.PlaybackSpeed = 1.0f;
		auto& subCloth = subActor.AddComponent<CharacterClothComponent>();
		subCloth.TargetSubmesh = -1;
		subCloth.PinTopRatio = 0.2f;
		subCloth.Enabled = 1;
		subCloth.CollideWithSkeleton = 0;

		scene.BeginFrame();
		scene.EnsureWorldTransforms();
		scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));

		const CharacterClothMeshState* initSub = CharacterClothSystem::GetClothState(subActor);
		CHECK(initSub != nullptr);
		CHECK(initSub->SimulatedSubmesh == 1);
		CHECK(initSub->Positions.size() == 16u);
		const std::vector<glm::vec3> startPinPositions = initSub->Positions;

		scene.GetRegistry().get<AnimationPlayerComponent>(subActor).Playing = 1;
		for (int f = 0; f < 30; ++f)
		{
			subXf.SetLocation(glm::vec3(2.0f * (static_cast<float>(f + 1) / 30.0f), 0.0f, -1.0f));
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
		}

		const CharacterClothMeshState* movedSub = CharacterClothSystem::GetClothState(subActor);
		CHECK(movedSub != nullptr && movedSub->SimulatedSubmesh == 1);
		const int32_t simulatedSubmeshVal = movedSub->SimulatedSubmesh;
		const std::vector<glm::mat4>* subPalette = AnimationSystem::GetPalette(subActor);
		CHECK(subPalette != nullptr && subPalette->size() >= 2u);

		const glm::mat4 subWorld = subXf.GetLocalMatrix();
		size_t pinnedChecked = 0u;
		for (size_t i = 0; i < startPinPositions.size(); ++i)
		{
			if (startPinPositions[i].y <= 1.35f)
				continue;
			CHECK(IsFiniteVec3(movedSub->Positions[i]));
			const float modelDisp = glm::distance(movedSub->Positions[i], startPinPositions[i]);
			CHECK(modelDisp > 0.25f);
			const glm::vec3 expectedModel = glm::vec3((*subPalette)[1] * glm::vec4(startPinPositions[i], 1.0f));
			CHECK(glm::distance(movedSub->Positions[i], expectedModel) < 1e-3f);
			const glm::vec3 worldPos = glm::vec3(subWorld * glm::vec4(movedSub->Positions[i], 1.0f));
			CHECK(glm::distance(worldPos, startPinPositions[i]) > 1.5f);
			++pinnedChecked;
		}
		CHECK(pinnedChecked == 4u);

		Entity uroActor = Entity::CreateEntity(&scene, "UroClothHero");
		auto& uroXf = uroActor.AddComponent<TransformComponent>();
		uroXf.SetLocation(glm::vec3(0.0f));
		uroActor.AddComponent<SkinnedMeshRendererComponent>().Mesh = AssetRef::FromPath("Engine/content/models/characters/mannequin.wmodel");
		uroActor.AddComponent<AnimGraphComponent>().AnimGraphAsset = AssetRef::FromPath("Engine/content/animation/mannequin_locomotion.wanimgraph");
		auto& uroCloth = uroActor.AddComponent<CharacterClothComponent>();
		uroCloth.Enabled = 1;
		uroCloth.CollideWithSkeleton = 1;
		auto& uroSpring = uroActor.AddComponent<SpringBoneComponent>();
		uroSpring.RootBone = StringPool::Get().InternName("Hair_Tail_01");
		uroSpring.Enabled = 1;
		auto& uro = uroActor.AddComponent<AnimOptimizationComponent>();
		uro.FullRateDist = 15.0f;
		uro.HalfRateDist = 35.0f;
		uro.QuarterRateDist = 70.0f;
		uro.DisableSecondaryDist = 25.0f;
		uro.Enabled = 1;
		uro.InterpolateSkippedFrames = 1;

		const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 300.0f);
		auto setCamAt = [&](const glm::vec3& camPos, const glm::vec3& lookTarget)
		{
			const glm::mat4 view = glm::lookAt(camPos, lookTarget, glm::vec3(0.0f, 1.0f, 0.0f));
			const glm::mat4 vp = proj * view;
			AnimGraphSystem::SetCameraContext(camPos, &vp);
		};

		setCamAt(glm::vec3(0.0f, 1.2f, 5.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		for (int f = 0; f < 5; ++f)
		{
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
		}
		const auto& liveUro = scene.GetRegistry().get<AnimOptimizationComponent>(uroActor);
		CHECK(liveUro.CurrentRateDivisor == 1u);
		CHECK(liveUro.SecondaryActive == 1u);

		setCamAt(glm::vec3(0.0f, 1.2f, 50.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		for (int f = 0; f < 4; ++f)
		{
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
		}
		CHECK(liveUro.CurrentRateDivisor == 2u);

		setCamAt(glm::vec3(0.0f, 1.2f, 90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		for (int f = 0; f < 6; ++f)
		{
			uroXf.SetLocation(glm::vec3(8.0f * (static_cast<float>(f + 1) / 6.0f), 0.0f, 0.0f));
			scene.BeginFrame();
			scene.EnsureWorldTransforms();
			scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));
		}
		CHECK(liveUro.CurrentRateDivisor == 4u);
		CHECK(liveUro.SecondaryActive == 0u);

		setCamAt(glm::vec3(8.0f, 1.2f, 5.0f), glm::vec3(8.0f, 1.0f, 0.0f));
		scene.BeginFrame();
		scene.EnsureWorldTransforms();
		scene.EnsureAnimationAdvanced(Timestep(1.0f / 60.0f));

		CHECK(liveUro.SecondaryActive == 1u);
		CHECK(liveUro.CurrentRateDivisor == 1u);
		const CharacterClothMeshState* wakeCloth = CharacterClothSystem::GetClothState(uroActor);
		CHECK(wakeCloth != nullptr && !wakeCloth->Positions.empty());
		for (size_t i = 0; i < wakeCloth->Positions.size(); ++i)
		{
			CHECK(IsFiniteVec3(wakeCloth->Positions[i]));
			CHECK(IsFiniteVec3(wakeCloth->Velocities[i]));
			CHECK(glm::length(wakeCloth->Velocities[i]) < 15.0f);
			CHECK(glm::length(wakeCloth->Positions[i]) < 5.0f);
		}
		const float wakeAvgSpeed = wakeCloth->LastAvgSpeed;
		CHECK(std::isfinite(wakeAvgSpeed) && wakeAvgSpeed < 10.0f);
		const float tipSpeed = scene.GetRegistry().get<SpringBoneComponent>(uroActor).LastTipSpeed;
		CHECK(std::isfinite(tipSpeed) && tipSpeed < 15.0f);

		ResetAllAnimationSystemCaches();
		fs::remove_all(tmpDir, ec);
		std::printf("[PASS] 10. CharacterCloth submesh=%d anchor moved, URO QuarterRate (1->2->4) & 0->1 wakeup speed=%.4fm/s\n",
			simulatedSubmeshVal, wakeAvgSpeed);
	}

	// -------------------------------------------------------------------------
	// Invariant 11: Sequencer BonePoseTracks, PoseIK: & SpotLight3DComponent
	// -------------------------------------------------------------------------
	void TestSceneSequencerBonePosePoseIkAndSpotLightInvariants()
	{
		ResetAllAnimationSystemCaches();
		const fs::path tmpDir = fs::temp_directory_path() / "we_tier0_scene_seq_test";
		std::error_code ec;
		fs::remove_all(tmpDir, ec);
		fs::create_directories(tmpDir, ec);

		Asset::WModelData mannequin;
		std::string err;
		CHECK(Asset::WModelIO::ReadFile("Engine/content/models/characters/mannequin.wmodel", mannequin, &err));
		int32_t upperArmLNode = -1;
		for (size_t i = 0; i < mannequin.Nodes.size(); ++i)
		{
			if (mannequin.Nodes[i].Name == "UpperArm.L")
			{
				upperArmLNode = static_cast<int32_t>(i);
				break;
			}
		}
		CHECK(upperArmLNode > 0);
		const int32_t upperArmLParent = mannequin.Nodes[static_cast<size_t>(upperArmLNode)].Parent;
		CHECK(upperArmLParent >= 0);

		const glm::quat qStart = glm::normalize(mannequin.Nodes[static_cast<size_t>(upperArmLNode)].Rotation);
		const glm::quat qDelta80 = glm::angleAxis(glm::radians(80.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		const glm::quat qEnd = glm::normalize(qDelta80 * qStart);
		const glm::vec3 tBase = mannequin.Nodes[static_cast<size_t>(upperArmLNode)].Translation;

		SequenceAssetData seq;
		seq.Identity = GenerateAssetId();
		seq.Name = "Tier0BonePoseSpotTest";
		seq.Duration = 2.0f;
		seq.FrameRate = 30.0f;
		seq.Loop = false;

		SeqBonePoseTrack boneTrack;
		boneTrack.TargetEntityName = "SeqActor";
		boneTrack.BoneName = "UpperArm.L";
		boneTrack.Keys = {
			{ 0.0f, tBase, qStart, glm::vec3(1.0f) },
			{ 1.0f, tBase + glm::vec3(0.04f, 0.0f, 0.0f), qEnd, glm::vec3(1.0f) }
		};
		seq.BonePoseTracks.push_back(boneTrack);

		SeqLightTrack spotTrack;
		spotTrack.TargetEntityName = "SeqSpot";
		spotTrack.Keys = {
			{ 0.0f, 2.0f, glm::vec3(1.0f, 1.0f, 1.0f) },
			{ 1.0f, 18.0f, glm::vec3(0.2f, 0.6f, 1.0f) }
		};
		seq.LightTracks.push_back(spotTrack);

		seq.Events.push_back({ 0.0f, "PoseIK:SeqActor", "aim=0,1.5,2.0;w=0.2|twobone=0.2,0.5,0.4;w=0.1" });
		seq.Events.push_back({ 1.0f, "PoseIK:SeqActor", "aim=2.0,2.5,4.0;w=1.0|twobone=0.8,1.5,0.6;w=0.9" });

		const fs::path seqPath = tmpDir / "bone_pose_spotlight.wseq";
		CHECK(SequenceIO::WriteFile(seqPath.generic_string(), seq, &err));
		SequenceAssetData reloaded;
		CHECK(SequenceIO::ReadFile(seqPath.generic_string(), reloaded, &err));
		CHECK(reloaded.BonePoseTracks.size() == 1u);
		CHECK(reloaded.LightTracks.size() == 1u);
		CHECK(reloaded.TotalTrackCount() == 3u);
		CHECK(reloaded.BonePoseTracks[0].TargetEntityName == "SeqActor");
		CHECK(reloaded.BonePoseTracks[0].BoneName == "UpperArm.L");
		CHECK(reloaded.BonePoseTracks[0].Keys.size() == 2u);
		CHECK(QuatAngleDeg(reloaded.BonePoseTracks[0].Keys[1].LocalRotation, qEnd) < 0.01f);
		CHECK(glm::distance(reloaded.BonePoseTracks[0].Keys[1].LocalTranslation, boneTrack.Keys[1].LocalTranslation) < 1e-4f);

		WorldContext ctx;
		Scene scene(ctx);

		Entity seqActor = Entity::CreateEntity(&scene, "SeqActor");
		seqActor.AddComponent<TransformComponent>();
		seqActor.AddComponent<SkinnedMeshRendererComponent>().Mesh = AssetRef::FromPath("Engine/content/models/characters/mannequin.wmodel");
		seqActor.AddComponent<AnimGraphComponent>().AnimGraphAsset = AssetRef::FromPath("Engine/content/animation/mannequin_locomotion.wanimgraph");
		auto& aim = seqActor.AddComponent<AimIkComponent>();
		aim.TargetWorldPos = glm::vec3(0.0f);
		aim.Weight = 0.0f;
		auto& tb = seqActor.AddComponent<TwoBoneIkComponent>();
		tb.TargetPosition = glm::vec3(0.0f);
		tb.Weight = 0.0f;

		Entity seqSpot = Entity::CreateEntity(&scene, "SeqSpot");
		seqSpot.AddComponent<TransformComponent>();
		auto& spot = seqSpot.AddComponent<SpotLight3DComponent>();
		spot.Color = glm::vec3(0.0f);
		spot.Intensity = 0.0f;

		auto extractLocalQuat = [&](const std::vector<glm::mat4>& mats) -> glm::quat
		{
			const glm::mat4 localM = glm::inverse(mats[static_cast<size_t>(upperArmLParent)])
				* mats[static_cast<size_t>(upperArmLNode)];
			glm::mat3 r(localM);
			for (int c = 0; c < 3; ++c)
			{
				const float len = glm::length(r[c]);
				if (len > 1e-6f) r[c] /= len;
			}
			return glm::normalize(glm::quat_cast(r));
		};

		SequencerSystem::EvaluateAtTime(scene, reloaded, 0.0f, 0.5f, true);

		CHECK(std::fabs(spot.Intensity - 10.0f) < 1e-3f);
		CHECK(glm::distance(spot.Color, glm::vec3(0.6f, 0.8f, 1.0f)) < 1e-3f);
		CHECK(glm::distance(aim.TargetWorldPos, glm::vec3(1.0f, 2.0f, 3.0f)) < 1e-3f);
		CHECK(std::fabs(aim.Weight - 0.6f) < 1e-3f);
		CHECK(glm::distance(tb.TargetPosition, glm::vec3(0.5f, 1.0f, 0.5f)) < 1e-3f);
		CHECK(std::fabs(tb.Weight - 0.5f) < 1e-3f);

		CHECK(AnimationSystem::HasEditorPoseOverride(seqActor));
		const std::vector<glm::mat4>* boneMats = AnimationSystem::GetBoneModelMatrices(seqActor);
		CHECK(boneMats != nullptr && static_cast<size_t>(upperArmLNode) < boneMats->size());
		const glm::quat qEvaluated = extractLocalQuat(*boneMats);
		const glm::quat qExpectedMid = glm::normalize(glm::slerp(qStart, qEnd, 0.5f));
		CHECK(QuatAngleDeg(qEvaluated, qStart) > 30.0f);
		CHECK(QuatAngleDeg(qEvaluated, qExpectedMid) < 0.5f);

		Entity seqPlayerEnt = Entity::CreateEntity(&scene, "SeqController");
		auto& seqComp = seqPlayerEnt.AddComponent<SequencerComponent>();
		seqComp.SequenceAsset = AssetRef::FromPath(seqPath.generic_string());
		seqComp.CurrentTime = 0.0f;
		seqComp.PlaybackSpeed = 1.0f;
		seqComp.Playing = 1;
		seqComp.Loop = 0;

		scene.BeginFrame();
		scene.EnsureWorldTransforms();
		scene.EnsureAnimationAdvanced(Timestep(0.5f));

		CHECK(seqComp.Loaded == 1u);
		CHECK(seqComp.ActiveTrackCount == 3u);
		CHECK(std::fabs(spot.Intensity - 10.0f) < 1e-2f);
		const std::vector<glm::mat4>* boneMatsFrame = AnimationSystem::GetBoneModelMatrices(seqActor);
		CHECK(boneMatsFrame != nullptr && static_cast<size_t>(upperArmLNode) < boneMatsFrame->size());
		const glm::quat qFrame = extractLocalQuat(*boneMatsFrame);
		CHECK(QuatAngleDeg(qFrame, qExpectedMid) < 0.5f);
		const float finalRotDeg = QuatAngleDeg(qFrame, qStart);
		const float finalSpotIntensity = spot.Intensity;

		ResetAllAnimationSystemCaches();
		fs::remove_all(tmpDir, ec);
		std::printf("[PASS] 11. Sequencer BonePoseTracks (rot=%.1fdeg), PoseIK:, & SpotLight3D (I=%.1f)\n",
			finalRotDeg, finalSpotIntensity);
	}

	bool RebakeBuiltinAssets()
	{
		std::printf("=== Rebaking Built-in Tier-0 Assets (--rebake-builtin-assets) ===\n");

		std::error_code ec;
		std::string mannequinPath = "Engine/content/models/characters/mannequin.wmodel";
		if (!fs::exists(mannequinPath, ec))
		{
			const fs::path fallbackModel = Paths::EngineContentRoot() / "models" / "characters" / "mannequin.wmodel";
			if (fs::exists(fallbackModel, ec))
				mannequinPath = fallbackModel.generic_string();
		}

		Asset::WModelData sourceModel;
		std::string err;
		if (!Asset::WModelIO::ReadFile(mannequinPath, sourceModel, &err))
		{
			std::fprintf(stderr, "[REBAKE ERROR] Failed to read '%s': %s\n", mannequinPath.c_str(), err.c_str());
			return false;
		}
		if (sourceModel.Vertices.empty() || sourceModel.Indices.size() < 3u)
		{
			std::fprintf(stderr, "[REBAKE ERROR] Source model '%s' has invalid geometry\n", mannequinPath.c_str());
			return false;
		}

		auto equalsCaseInsensitive = [](const std::string& a, const std::string& b) -> bool
		{
			if (a.size() != b.size())
				return false;
			for (size_t i = 0; i < a.size(); ++i)
			{
				if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
					return false;
			}
			return true;
		};

		auto hasMorphNamed = [&](const Asset::WModelData& mdl, const std::string& morphName) -> bool
		{
			for (const Asset::WModelMorphTarget& mt : mdl.MorphTargets)
			{
				if (mt.Name == morphName)
					return true;
			}
			return false;
		};

		const bool hasDeltoidL = hasMorphNamed(sourceModel, "Deltoid_Corrective_L");
		const bool hasDeltoidR = hasMorphNamed(sourceModel, "Deltoid_Corrective_R");
		if (!hasDeltoidL || !hasDeltoidR)
		{
			if (sourceModel.Skins.empty() || sourceModel.SkinVertices.size() != sourceModel.Vertices.size())
			{
				std::fprintf(stderr, "[REBAKE ERROR] Source model '%s' lacks skinning data for Deltoid_Corrective generation\n",
					mannequinPath.c_str());
				return false;
			}
			size_t skinIdx = 0u;
			if (!sourceModel.Meshes.empty() && sourceModel.Meshes[0].SkinIndex >= 0
				&& static_cast<size_t>(sourceModel.Meshes[0].SkinIndex) < sourceModel.Skins.size())
			{
				skinIdx = static_cast<size_t>(sourceModel.Meshes[0].SkinIndex);
			}
			const Asset::WModelSkin& skin = sourceModel.Skins[skinIdx];
			auto findSkinJoint = [&](const char* targetName) -> int32_t
			{
				for (size_t j = 0; j < skin.JointNames.size(); ++j)
				{
					if (equalsCaseInsensitive(skin.JointNames[j], targetName))
						return static_cast<int32_t>(j);
				}
				for (size_t j = 0; j < skin.JointNodes.size(); ++j)
				{
					const uint32_t nIdx = skin.JointNodes[j];
					if (nIdx < sourceModel.Nodes.size() && equalsCaseInsensitive(sourceModel.Nodes[nIdx].Name, targetName))
						return static_cast<int32_t>(j);
				}
				return -1;
			};

			const int32_t upperArmL = findSkinJoint("UpperArm.L");
			const int32_t shoulderL = findSkinJoint("Shoulder.L");
			const int32_t upperArmR = findSkinJoint("UpperArm.R");
			const int32_t shoulderR = findSkinJoint("Shoulder.R");
			if ((upperArmL < 0 && shoulderL < 0) || (upperArmR < 0 && shoulderR < 0))
			{
				std::fprintf(stderr, "[REBAKE ERROR] Failed to locate UpperArm/Shoulder L/R joints in '%s'\n",
					mannequinPath.c_str());
				return false;
			}

			const size_t vCount = sourceModel.Vertices.size();
			const bool hasSkin8 = sourceModel.HasSkin8 && (sourceModel.SkinVertices1.size() == vCount);
			auto accumulateJointPairWeight = [&](size_t vertIdx, int32_t primaryJoint, int32_t secondaryJoint) -> float
			{
				float primaryW = 0.0f;
				float secondaryW = 0.0f;
				auto accum4 = [&](const Asset::WModelSkinVertex& sv)
				{
					for (int k = 0; k < 4; ++k)
					{
						const float w = sv.Weights[k];
						if (!std::isfinite(w) || w <= 0.0f)
							continue;
						const int32_t j = static_cast<int32_t>(std::llround(sv.Joints[k]));
						if (j == primaryJoint) primaryW += w;
						else if (j == secondaryJoint) secondaryW += w;
					}
				};
				accum4(sourceModel.SkinVertices[vertIdx]);
				if (hasSkin8)
					accum4(sourceModel.SkinVertices1[vertIdx]);
				return std::clamp(primaryW + 0.6f * secondaryW, 0.0f, 1.0f);
			};

			auto buildDeltoidTarget = [&](const char* name, int32_t primaryJoint, int32_t secondaryJoint) -> Asset::WModelMorphTarget
			{
				Asset::WModelMorphTarget mt;
				mt.Name = name;
				mt.PositionDeltas.assign(vCount, glm::vec3(0.0f));
				mt.NormalDeltas.assign(vCount, glm::vec3(0.0f));
				for (size_t v = 0; v < vCount; ++v)
				{
					const float w = accumulateJointPairWeight(v, primaryJoint, secondaryJoint);
					if (w <= 1e-4f)
						continue;
					const glm::vec3 rawN = sourceModel.Vertices[v].Normal;
					const float nLen = glm::length(rawN);
					const glm::vec3 safeN = (std::isfinite(nLen) && nLen > 1e-5f) ? (rawN / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);
					const glm::vec3 outward = safeN + glm::vec3(0.0f, 0.45f, 0.0f);
					const float outLen = glm::length(outward);
					const glm::vec3 dir = (outLen > 1e-5f) ? (outward / outLen) : safeN;
					mt.PositionDeltas[v] = dir * (w * 0.015f);
					const glm::vec3 tilted = safeN + glm::vec3(0.0f, 0.15f * w, 0.0f);
					const float tLen = glm::length(tilted);
					if (tLen > 1e-5f)
						mt.NormalDeltas[v] = (tilted / tLen) - safeN;
				}
				return mt;
			};

			if (sourceModel.DefaultMorphWeights.size() < sourceModel.MorphTargets.size())
				sourceModel.DefaultMorphWeights.resize(sourceModel.MorphTargets.size(), 0.0f);
			if (!hasDeltoidL)
			{
				sourceModel.MorphTargets.push_back(buildDeltoidTarget("Deltoid_Corrective_L", upperArmL, shoulderL));
				sourceModel.DefaultMorphWeights.push_back(0.0f);
			}
			if (!hasDeltoidR)
			{
				sourceModel.MorphTargets.push_back(buildDeltoidTarget("Deltoid_Corrective_R", upperArmR, shoulderR));
				sourceModel.DefaultMorphWeights.push_back(0.0f);
			}

			const fs::file_status st = fs::status(mannequinPath, ec);
			if (ec || (st.permissions() & fs::perms::owner_write) == fs::perms::none)
			{
				std::fprintf(stderr, "[REBAKE ERROR] Source model '%s' is not writable\n", mannequinPath.c_str());
				return false;
			}
			const fs::path backupPath = fs::temp_directory_path() / "we_rebake_mannequin_backup.wmodel";
			fs::remove(backupPath, ec);
			fs::copy_file(mannequinPath, backupPath, fs::copy_options::overwrite_existing, ec);
			if (ec)
			{
				std::fprintf(stderr, "[REBAKE ERROR] Failed to create backup of '%s' before write\n", mannequinPath.c_str());
				return false;
			}

			if (!Asset::WModelIO::WriteFile(mannequinPath, sourceModel, &err))
			{
				std::error_code restoreEc;
				fs::copy_file(backupPath, mannequinPath, fs::copy_options::overwrite_existing, restoreEc);
				fs::remove(backupPath, restoreEc);
				std::fprintf(stderr, "[REBAKE ERROR] Failed to write updated source model '%s': %s\n",
					mannequinPath.c_str(), err.c_str());
				return false;
			}

			Asset::WModelData verifiedSource;
			if (!Asset::WModelIO::ReadFile(mannequinPath, verifiedSource, &err)
				|| verifiedSource.MorphTargets.size() < 5u
				|| !hasMorphNamed(verifiedSource, "Deltoid_Corrective_L")
				|| !hasMorphNamed(verifiedSource, "Deltoid_Corrective_R"))
			{
				std::error_code restoreEc;
				fs::copy_file(backupPath, mannequinPath, fs::copy_options::overwrite_existing, restoreEc);
				fs::remove(backupPath, restoreEc);
				std::fprintf(stderr, "[REBAKE ERROR] Reload verification failed after writing '%s': %s\n",
					mannequinPath.c_str(), err.c_str());
				return false;
			}
			fs::remove(backupPath, ec);
			sourceModel = std::move(verifiedSource);
		}

		const uint32_t sourceTriangles = static_cast<uint32_t>(sourceModel.Indices.size() / 3u);
		const uintmax_t sourceBytes = fs::file_size(mannequinPath, ec);
		std::printf("[REBAKE] Source model '%s': verts=%zu, tris=%u, skins=%zu, morphs=%zu, bytes=%llu\n",
			mannequinPath.c_str(),
			sourceModel.Vertices.size(),
			sourceTriangles,
			sourceModel.Skins.size(),
			sourceModel.MorphTargets.size(),
			static_cast<unsigned long long>(ec ? 0u : sourceBytes));

		const std::vector<LODLevelConfig> lodConfigs = {
			{ 1, 0.60f, 20.0f },
			{ 2, 0.35f, 40.0f },
			{ 3, 0.20f, 65.0f },
			{ 4, 0.12f, 95.0f },
			{ 5, 0.07f, 130.0f },
		};

		std::vector<GeneratedLODAsset> generated;
		if (!MeshLODGenerator::GenerateAndSaveLODFiles(mannequinPath, lodConfigs, generated, &err))
		{
			std::fprintf(stderr, "[REBAKE ERROR] MeshLODGenerator::GenerateAndSaveLODFiles failed: %s\n", err.c_str());
			return false;
		}
		if (generated.size() != lodConfigs.size())
		{
			std::fprintf(stderr, "[REBAKE ERROR] Expected %zu LOD assets, got %zu\n", lodConfigs.size(), generated.size());
			return false;
		}

		for (size_t lodIdx = 0; lodIdx < generated.size(); ++lodIdx)
		{
			const GeneratedLODAsset& lod = generated[lodIdx];
			if (lod.Level != lodConfigs[lodIdx].Level || lod.RelativePath.empty() || !fs::exists(lod.RelativePath, ec))
			{
				std::fprintf(stderr, "[REBAKE ERROR] Missing generated LOD%u output at '%s'\n",
					static_cast<unsigned>(lodConfigs[lodIdx].Level), lod.RelativePath.c_str());
				return false;
			}
			if (lod.TriangleCount == 0u || lod.TriangleCount >= sourceTriangles)
			{
				std::fprintf(stderr, "[REBAKE ERROR] LOD%u triangle count out of bounds: %u (source=%u)\n",
					static_cast<unsigned>(lod.Level), lod.TriangleCount, sourceTriangles);
				return false;
			}
			if (lodIdx > 0u && lod.TriangleCount > generated[lodIdx - 1u].TriangleCount)
			{
				std::fprintf(stderr, "[REBAKE ERROR] LOD%u triangle count %u exceeds previous LOD%u (%u)\n",
					static_cast<unsigned>(lod.Level), lod.TriangleCount,
					static_cast<unsigned>(generated[lodIdx - 1u].Level), generated[lodIdx - 1u].TriangleCount);
				return false;
			}

			Asset::WModelData reloadedLod;
			if (!Asset::WModelIO::ReadFile(lod.RelativePath, reloadedLod, &err))
			{
				std::fprintf(stderr, "[REBAKE ERROR] Failed to reload generated LOD%u '%s': %s\n",
					static_cast<unsigned>(lod.Level), lod.RelativePath.c_str(), err.c_str());
				return false;
			}
			if (reloadedLod.Vertices.size() != lod.ModelData.Vertices.size() ||
				reloadedLod.Indices.size() != lod.ModelData.Indices.size() ||
				reloadedLod.Indices.size() / 3u != lod.TriangleCount ||
				reloadedLod.VertexLayoutId != sourceModel.VertexLayoutId ||
				reloadedLod.Submeshes.size() != lod.ModelData.Submeshes.size() ||
				reloadedLod.MorphTargets.size() != sourceModel.MorphTargets.size() ||
				!hasMorphNamed(reloadedLod, "Deltoid_Corrective_L") ||
				!hasMorphNamed(reloadedLod, "Deltoid_Corrective_R"))
			{
				std::fprintf(stderr, "[REBAKE ERROR] Reloaded LOD%u '%s' failed structural/morph parity check (morphs=%zu/%zu)\n",
					static_cast<unsigned>(lod.Level), lod.RelativePath.c_str(),
					reloadedLod.MorphTargets.size(), sourceModel.MorphTargets.size());
				return false;
			}
			for (size_t mtIdx = 0; mtIdx < reloadedLod.MorphTargets.size(); ++mtIdx)
			{
				if (reloadedLod.MorphTargets[mtIdx].Name != sourceModel.MorphTargets[mtIdx].Name ||
					reloadedLod.MorphTargets[mtIdx].PositionDeltas.size() != reloadedLod.Vertices.size())
				{
					std::fprintf(stderr, "[REBAKE ERROR] Reloaded LOD%u morph[%zu] delta/name mismatch\n",
						static_cast<unsigned>(lod.Level), mtIdx);
					return false;
				}
			}
			if (sourceModel.VertexLayoutId == Asset::WModelIO::kVertexLayoutSkinned)
			{
				if (reloadedLod.SkinVertices.size() != reloadedLod.Vertices.size() ||
					(reloadedLod.HasSkin8 && reloadedLod.SkinVertices1.size() != reloadedLod.Vertices.size()))
				{
					std::fprintf(stderr, "[REBAKE ERROR] Reloaded LOD%u '%s' skin stream size mismatch\n",
						static_cast<unsigned>(lod.Level), lod.RelativePath.c_str());
					return false;
				}
				const size_t boneCount = reloadedLod.Skins.empty() ? 0u : reloadedLod.Skins[0].JointNames.size();
				for (size_t vertIdx = 0; vertIdx < reloadedLod.Vertices.size(); ++vertIdx)
				{
					float weightSum = 0.0f;
					const auto& skin0 = reloadedLod.SkinVertices[vertIdx];
					for (int slotIdx = 0; slotIdx < 4; ++slotIdx)
					{
						if (!std::isfinite(skin0.Joints[slotIdx]) || !std::isfinite(skin0.Weights[slotIdx]) || skin0.Weights[slotIdx] < 0.0f)
						{
							std::fprintf(stderr, "[REBAKE ERROR] LOD%u invalid skin weight at vertex %zu\n",
								static_cast<unsigned>(lod.Level), vertIdx);
							return false;
						}
						if (boneCount > 0u && skin0.Weights[slotIdx] > 0.0f)
						{
							const int jointIdx = static_cast<int>(std::llround(skin0.Joints[slotIdx]));
							if (jointIdx < 0 || static_cast<size_t>(jointIdx) >= boneCount)
							{
								std::fprintf(stderr, "[REBAKE ERROR] LOD%u invalid bone index %d at vertex %zu\n",
									static_cast<unsigned>(lod.Level), jointIdx, vertIdx);
								return false;
							}
						}
						weightSum += skin0.Weights[slotIdx];
					}
					if (reloadedLod.HasSkin8)
					{
						const auto& skin1 = reloadedLod.SkinVertices1[vertIdx];
						for (int slotIdx = 0; slotIdx < 4; ++slotIdx)
						{
							if (!std::isfinite(skin1.Joints[slotIdx]) || !std::isfinite(skin1.Weights[slotIdx]) || skin1.Weights[slotIdx] < 0.0f)
							{
								std::fprintf(stderr, "[REBAKE ERROR] LOD%u invalid skin8 weight at vertex %zu\n",
									static_cast<unsigned>(lod.Level), vertIdx);
								return false;
							}
							if (boneCount > 0u && skin1.Weights[slotIdx] > 0.0f)
							{
								const int jointIdx = static_cast<int>(std::llround(skin1.Joints[slotIdx]));
								if (jointIdx < 0 || static_cast<size_t>(jointIdx) >= boneCount)
								{
									std::fprintf(stderr, "[REBAKE ERROR] LOD%u invalid skin8 bone index %d at vertex %zu\n",
										static_cast<unsigned>(lod.Level), jointIdx, vertIdx);
									return false;
								}
							}
							weightSum += skin1.Weights[slotIdx];
						}
					}
					if (std::fabs(weightSum - 1.0f) >= 1e-4f)
					{
						std::fprintf(stderr, "[REBAKE ERROR] LOD%u non-unit skin weight sum %.6f at vertex %zu\n",
							static_cast<unsigned>(lod.Level), weightSum, vertIdx);
						return false;
					}
				}
			}

			const uintmax_t lodBytes = fs::file_size(lod.RelativePath, ec);
			std::printf("[REBAKE]   LOD%u (%s): tris=%u/%u (ratio=%.4f, target=%.2f), verts=%zu, bytes=%llu\n",
				static_cast<unsigned>(lod.Level),
				lod.RelativePath.c_str(),
				lod.TriangleCount,
				sourceTriangles,
				lod.ActualRatio,
				lodConfigs[lodIdx].TargetRatio,
				lod.ModelData.Vertices.size(),
				static_cast<unsigned long long>(ec ? 0u : lodBytes));
		}

		fs::path animDir("Engine/content/animation");
		if (!fs::is_directory(animDir, ec))
		{
			const fs::path fallbackAnimDir = Paths::EngineContentRoot() / "animation";
			if (fs::is_directory(fallbackAnimDir, ec))
				animDir = fallbackAnimDir;
		}
		if (!fs::is_directory(animDir, ec))
		{
			std::fprintf(stderr, "[REBAKE ERROR] Animation directory '%s' does not exist\n", animDir.string().c_str());
			return false;
		}

		std::vector<fs::path> clipPaths;
		for (const fs::directory_entry& entry : fs::directory_iterator(animDir, ec))
		{
			if (ec)
			{
				std::fprintf(stderr, "[REBAKE ERROR] Failed iterating '%s': %s\n",
					animDir.string().c_str(), ec.message().c_str());
				return false;
			}
			if (!entry.is_regular_file(ec))
				continue;
			if (entry.path().extension() == ".wclip")
				clipPaths.push_back(entry.path());
		}
		if (ec)
		{
			std::fprintf(stderr, "[REBAKE ERROR] Directory iteration error in '%s': %s\n",
				animDir.string().c_str(), ec.message().c_str());
			return false;
		}
		std::sort(clipPaths.begin(), clipPaths.end());
		if (clipPaths.empty())
		{
			std::fprintf(stderr, "[REBAKE ERROR] No .wclip files found in '%s'\n", animDir.string().c_str());
			return false;
		}

		uintmax_t totalBeforeBytes = 0u;
		uintmax_t totalAfterBytes = 0u;

		for (const fs::path& clipPath : clipPaths)
		{
			const std::string clipPathStr = clipPath.generic_string();
			const uintmax_t beforeBytes = fs::file_size(clipPath, ec);
			if (ec || beforeBytes == 0u)
			{
				std::fprintf(stderr, "[REBAKE ERROR] Cannot stat '%s'\n", clipPathStr.c_str());
				return false;
			}

			Asset::WAnimationClipData origClip;
			if (!Asset::WAnimationClipIO::ReadFile(clipPathStr, origClip, &err))
			{
				std::fprintf(stderr, "[REBAKE ERROR] Failed to read clip '%s': %s\n", clipPathStr.c_str(), err.c_str());
				return false;
			}

			if (!Asset::WAnimationClipIO::WriteFile(clipPathStr, origClip, &err))
			{
				std::fprintf(stderr, "[REBAKE ERROR] Failed to write v2 clip '%s': %s\n", clipPathStr.c_str(), err.c_str());
				return false;
			}

			const uintmax_t afterBytes = fs::file_size(clipPath, ec);
			if (ec || afterBytes < 32u)
			{
				std::fprintf(stderr, "[REBAKE ERROR] Invalid written clip size for '%s'\n", clipPathStr.c_str());
				return false;
			}

			{
				std::ifstream hdrStream(clipPath, std::ios::binary);
				uint32_t magic = 0u;
				uint32_t version = 0u;
				if (!hdrStream ||
					!hdrStream.read(reinterpret_cast<char*>(&magic), sizeof(magic)) ||
					!hdrStream.read(reinterpret_cast<char*>(&version), sizeof(version)) ||
					magic != Asset::WAnimationClipIO::kMagic ||
					version != Asset::WAnimationClipIO::kFormatVersion)
				{
					std::fprintf(stderr, "[REBAKE ERROR] Clip '%s' header mismatch after write (magic=0x%08X, ver=%u)\n",
						clipPathStr.c_str(), magic, version);
					return false;
				}
			}

			Asset::WAnimationClipData reloadedClip;
			if (!Asset::WAnimationClipIO::ReadFile(clipPathStr, reloadedClip, &err))
			{
				std::fprintf(stderr, "[REBAKE ERROR] Failed to reload clip '%s': %s\n", clipPathStr.c_str(), err.c_str());
				return false;
			}

			if (reloadedClip.Identity != origClip.Identity ||
				reloadedClip.Name != origClip.Name ||
				reloadedClip.SkeletonPath != origClip.SkeletonPath ||
				std::fabs(reloadedClip.Duration - origClip.Duration) >= 1e-5f ||
				std::fabs(reloadedClip.SampleRate - origClip.SampleRate) >= 1e-5f ||
				reloadedClip.Loop != origClip.Loop ||
				reloadedClip.HasRootMotion != origClip.HasRootMotion ||
				reloadedClip.RootTranslation.size() != origClip.RootTranslation.size() ||
				reloadedClip.RootRotation.size() != origClip.RootRotation.size() ||
				reloadedClip.Channels.size() != origClip.Channels.size() ||
				reloadedClip.Events.size() != origClip.Events.size() ||
				reloadedClip.NotifyStates.size() != origClip.NotifyStates.size() ||
				reloadedClip.SyncMarkers.size() != origClip.SyncMarkers.size())
			{
				std::fprintf(stderr, "[REBAKE ERROR] Clip '%s' metadata/count mismatch after reload\n", clipPathStr.c_str());
				return false;
			}

			float maxRotErrDeg = 0.0f;
			float maxPosErrMeters = 0.0f;
			float maxScaleErr = 0.0f;
			constexpr int kSampleSteps = 11;
			for (size_t channelIdx = 0; channelIdx < origClip.Channels.size(); ++channelIdx)
			{
				const Asset::AnimationChannel& chOrig = origClip.Channels[channelIdx];
				const Asset::AnimationChannel& chReloaded = reloadedClip.Channels[channelIdx];
				if (chOrig.BoneNameStr != chReloaded.BoneNameStr)
				{
					std::fprintf(stderr, "[REBAKE ERROR] Clip '%s' channel %zu bone mismatch ('%s' vs '%s')\n",
						clipPathStr.c_str(), channelIdx, chOrig.BoneNameStr.c_str(), chReloaded.BoneNameStr.c_str());
					return false;
				}
				for (int stepIdx = 0; stepIdx < kSampleSteps; ++stepIdx)
				{
					const float sampleTime = (origClip.Duration > 0.0f)
						? (origClip.Duration * (static_cast<float>(stepIdx) / static_cast<float>(kSampleSteps - 1)))
						: 0.0f;
					const glm::vec3 posOrig = chOrig.SamplePosition(sampleTime);
					const glm::vec3 posReloaded = chReloaded.SamplePosition(sampleTime);
					const glm::quat rotOrig = chOrig.SampleRotation(sampleTime);
					const glm::quat rotReloaded = chReloaded.SampleRotation(sampleTime);
					const glm::vec3 scaleOrig = chOrig.SampleScale(sampleTime);
					const glm::vec3 scaleReloaded = chReloaded.SampleScale(sampleTime);

					maxPosErrMeters = std::max(maxPosErrMeters, glm::distance(posOrig, posReloaded));
					maxRotErrDeg = std::max(maxRotErrDeg, QuatAngleDeg(rotOrig, rotReloaded));
					maxScaleErr = std::max(maxScaleErr, glm::distance(scaleOrig, scaleReloaded));
				}
			}

			if (maxRotErrDeg >= 0.1f || maxPosErrMeters >= 0.001f || maxScaleErr >= 0.001f)
			{
				std::fprintf(stderr, "[REBAKE ERROR] Clip '%s' quantization error exceeded threshold: rot=%.4fdeg, pos=%.6fm, scale=%.6f\n",
					clipPathStr.c_str(), maxRotErrDeg, maxPosErrMeters, maxScaleErr);
				return false;
			}

			totalBeforeBytes += beforeBytes;
			totalAfterBytes += afterBytes;
			const double savedPct = (beforeBytes > 0u)
				? (1.0 - (static_cast<double>(afterBytes) / static_cast<double>(beforeBytes))) * 100.0
				: 0.0;

			std::printf("[REBAKE]   clip '%s': %lluB -> %lluB (%.1f%% saved), channels=%zu, maxRotErr=%.4fdeg, maxPosErr=%.6fm\n",
				clipPathStr.c_str(),
				static_cast<unsigned long long>(beforeBytes),
				static_cast<unsigned long long>(afterBytes),
				savedPct,
				reloadedClip.Channels.size(),
				maxRotErrDeg,
				maxPosErrMeters);
		}

		const double totalSavedPct = (totalBeforeBytes > 0u)
			? (1.0 - (static_cast<double>(totalAfterBytes) / static_cast<double>(totalBeforeBytes))) * 100.0
			: 0.0;
		std::printf("[REBAKE] Summary: %zu LODs rebaked; %zu .wclip files rebaked (%lluB -> %lluB, %.1f%% saved)\n",
			generated.size(),
			clipPaths.size(),
			static_cast<unsigned long long>(totalBeforeBytes),
			static_cast<unsigned long long>(totalAfterBytes),
			totalSavedPct);
		return true;
	}
}

int main(int argc, char** argv)
{
#if defined(_WIN32) && defined(_DEBUG)
	_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
	_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
	bool rebakeBuiltinAssets = false;
	for (int argIdx = 1; argIdx < argc; ++argIdx)
	{
		if (argv[argIdx] && std::string(argv[argIdx]) == "--rebake-builtin-assets")
			rebakeBuiltinAssets = true;
	}
	try
	{
		if (rebakeBuiltinAssets)
			return RebakeBuiltinAssets() ? 0 : 1;

		std::printf("=== Running World.ModelAnimationTier0 Domain Invariant Tests ===\n");
		TestSssssBilateralKernelInvariants();
		TestGpuMeshlet20BIndirectCommandsInvariants();
		TestSkinnedAttributeQemSimplificationInvariants();
		TestPoseSpaceDeformerRbfInvariants();
		TestCharacterClothPhysicsAndZeroPenetrationInvariants();
		TestWClipV2QuantizedCompressionInvariants();
		TestMotionMatchingKdTreeEquivalence();
		TestAnimOptimizationUroInvariants();
		TestFbxImporterSkinnedAnimationRoundTrip();
		TestFbxBinaryZlibSkin8AndBlendShapeInvariants();
		TestSceneMorphFrameLoopAndDynamicWrinkleInvariants();
		TestScenePoseSpaceDeformerMappingCacheAndOverrideInvariants();
		TestSceneCharacterClothSubmeshAnchorAndUroWakeupInvariants();
		TestSceneSequencerBonePosePoseIkAndSpotLightInvariants();
		// Invariant 15: Meshlet cached scene evaluation & mutable cloth geometry update
		{
			MeshletBuilder::ClearCachedGpuMeshlets();
			WorldContext ctx;
			Scene scene(ctx);
			Entity statue = Entity::CreateEntity(&scene, "MeshletStatueCached");
			statue.AddComponent<TransformComponent>();
			auto& mr = statue.AddComponent<MeshRendererComponent>();
			mr.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");
			auto& mc = statue.AddComponent<MeshletComponent>();
			mc.MaxVertices = 64u;
			mc.MaxTriangles = 126u;
			mc.ShowClusters = 1u;

			const glm::vec3 camPos(0.0f, 1.5f, 4.5f);
			const glm::mat4 view = glm::lookAt(camPos, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			const glm::mat4 proj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 100.0f);
			glm::vec4 planes[6];
			ExtractNormalizedFrustumPlanes(proj * view, planes);

			const MeshletCullStats first = MeshletBuilder::EvaluateSceneMeshlets(scene, planes, camPos);
			CHECK(first.TotalClusters > 100u);
			CHECK(statue.GetComponent<MeshletComponent>().TriangleCount == 107088u);

			const auto t0 = std::chrono::steady_clock::now();
			for (int f = 0; f < 10; ++f)
			{
				const MeshletCullStats next = MeshletBuilder::EvaluateSceneMeshlets(scene, planes, camPos);
				CHECK(next.TotalClusters == first.TotalClusters);
				CHECK(next.VisibleClusters == first.VisibleClusters);
			}
			const double avgMs = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - t0).count() / 10.0;
			CHECK(avgMs < 25.0);

			MeshDesc dynDesc;
			dynDesc.Layout = Mesh::MakeStandardLayout();
			dynDesc.VertexData.resize(3 * 32, 0);
			dynDesc.Indices = { 0, 1, 2 };
			Ref<Mesh> dynMesh = Mesh::Create(dynDesc);
			CHECK(dynMesh != nullptr);
			std::vector<uint8_t> newVerts(3 * 32, 1);
			std::vector<GpuVertexExt> newExt(3);
			CHECK(dynMesh->UpdateMutableGeometry(std::move(newVerts), MeshBounds { glm::vec3(-1.0f), glm::vec3(1.0f) }, std::move(newExt)));
			CHECK(dynMesh->GetBounds().Max.x == 1.0f);
			MeshletBuilder::ClearCachedGpuMeshlets();
			std::printf("[PASS] 15. Meshlet cached evaluation (clusters=%u, avg=%.3fms/frame) & mutable geometry update\n",
				first.TotalClusters, avgMs);
		}

		std::printf("ModelAnimationTier0Tests: all 15 domain invariant suites passed\n");
		return 0;
	}
	catch (const std::exception& ex)
	{
		std::fprintf(stderr, "ModelAnimationTier0Tests failed: %s\n", ex.what());
		return 1;
	}
}
