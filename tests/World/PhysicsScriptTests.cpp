#include "World/Physics/PhysicsMaterial.h"
#include <filesystem>
#include "wldpch.h"
#include "World/Core/WorldContext.h"
#include "World/Physics/ClothSystem.h"
#include "World/Physics/Physics3D.h"
#include "World/Physics/PhysicsSettings.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Script/Bindings/BindPhysics.h"
#include "World/Script/Bindings/BindServices.h"
#include "World/Script/Runtime/LuaStubGenerator.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
	using namespace World;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	void RunOk(const std::string& source, const char* chunk, int line)
	{
		std::string error;
		if (!ScriptEngine::GetState().RunString(source, chunk, &error))
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + chunk +
				" failed: " + error);
	}
#define RUN_OK(source, chunk) RunOk(source, chunk, __LINE__)

	void RunFail(const std::string& source, const char* chunk, int line)
	{
		std::string error;
		if (ScriptEngine::GetState().RunString(source, chunk, &error))
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + chunk +
				" unexpectedly succeeded");
	}
#define RUN_FAIL(source, chunk) RunFail(source, chunk, __LINE__)

	void TestClothScript(WorldContext& context)
	{
		std::string stub, error;
		CHECK(LuaStubGenerator::Render(LuaReflectionRegistry::GetTable(), {}, { PhysicsServiceBindings(nullptr) }, stub, error));
		for (const char* name : { "ClothRaycast", "ClothGrab", "ClothRelease", "ClothCut", "ClothCutStroke", "ClothCutSurfaceStroke", "ClothReset", "ClothSetPaused", "ClothStep", "ClothStats", "ResetRigidBody3D" })
			CHECK(stub.find(std::string("function Physics:") + name + "(") != std::string::npos);
		CHECK(stub.find("---@param entity Entity|number") != std::string::npos);
		CHECK(stub.find("---@param vertex number?") != std::string::npos);
		CHECK(stub.find("GpuMs (-1 if unavailable)") != std::string::npos);
		CHECK(stub.find("Resting (boolean)") != std::string::npos);
		RUN_FAIL("Physics.ClothStats(0)", "ClothNoActiveScene");
		RUN_OK("assert(not Physics.ResetRigidBody3D(0))", "ResetNoActiveScene");

		const auto path = std::filesystem::absolute("templates/project-example/assets/cloth/curtain.wcloth").generic_u8string();
		Asset::ClothAsset asset;
		CHECK(Asset::ClothAssetIO::ReadFile(path, asset, &error));
		Scene scene(context);
		ScriptEngine::SetActiveScene(&scene);
		Entity curtain = Entity::CreateEntity(&scene, "ScriptCurtain");
		curtain.AddComponent<TransformComponent>();
		curtain.AddComponent<ClothComponent>().Fabric = AssetRef::FromPath(path);
		auto& interaction = curtain.AddComponent<ClothInteractionComponent>();
		ClothSystem::PrepareFrame(scene, 0.f);
		const auto* frame = ClothSystem::GetFrame(scene, curtain);
		CHECK(frame && frame->Error.empty() && frame->Positions.size() == asset.Vertices.size());
		CHECK(ClothSystem::PeekAsset(scene, curtain) && ClothSystem::PeekAsset(scene, curtain)->Id == asset.Id);

		// Shoot through an interior point of an actual triangle, away from
		// shared edges. Size the stroke and the grab from this curtain's mesh.
		const auto tri = asset.Indices.size() / 6 * 3;
		const auto& a = asset.Vertices[asset.Indices[tri]];
		const auto& b = asset.Vertices[asset.Indices[tri + 1]];
		const auto& c = asset.Vertices[asset.Indices[tri + 2]];
		const glm::vec3 hit = 0.75f * a.Position + 0.125f * (b.Position + c.Position);
		const float travel = glm::distance(a.Position, b.Position);
		glm::vec3 lo = hit, hi = hit;
		for (const auto& v : asset.Vertices) { lo = glm::min(lo, v.Position); hi = glm::max(hi, v.Position); }
		const float reach = hi.z - lo.z + asset.Fabric.Thickness;
		auto number = [](const char* name, double value) { CHECK(ScriptEngine::GetState().SetGlobal(name, ScriptValue::Number(value))); };
		number("clothId", static_cast<uint32_t>(curtain));
		number("clothVertex", asset.Indices[tri]);
		number("clothTriangle", static_cast<double>(tri / 3));
		number("clothX", hit.x); number("clothY", hit.y); number("clothZ", hit.z);
		number("clothTravel", travel); number("clothReach", reach);
		number("clothLeft", lo.x - reach); number("clothRight", hi.x + reach);
		number("clothCutY", glm::mix(lo.y, hi.y, 0.463f)); number("clothCutZ", (lo.z + hi.z) * 0.5f);
		const float dt = 1.f / static_cast<float>(PhysicsSettings::Get().FixedStepHz);
		auto tick = [&]() { ClothSystem::FixedUpdate(scene, dt); ClothSystem::PrepareFrame(scene, 0.f); };
		auto checkTelemetry = [&]()
		{
			RUN_OK(R"lua(
				clothTelemetry = Physics.ClothStats(clothId, clothVertex)
				assert(Physics.ClothStats(clothOwner).Resting == nil)
				assert(clothTelemetry.PerformancePressure >= 0 and clothTelemetry.PerformancePressure <= 1)
				assert(clothTelemetry.GpuMs == -1) -- no renderer in this test
			)lua", "ClothFrameTelemetry");
			ScriptTableRef sample;
			CHECK(ScriptEngine::GetState().GetGlobal("clothTelemetry").AsTable(&sample));
			auto matches = [&](const char* name, double expected)
			{
				double value = 0.;
				CHECK(sample.GetField(name).AsNumber(&value) && value == expected);
			};
			matches("ActiveFragments", frame->ActiveFragments);
			matches("SleepingFragments", frame->SleepingFragments);
			matches("ActiveVertices", frame->ActiveVertices);
			matches("ContactConstraints", frame->ContactConstraints);
			matches("RecycledFragments", frame->RecycledFragments);
			matches("PerformancePressure", frame->PerformancePressure);
			matches("SolveMs", frame->SolveMs);
			matches("CollisionMs", frame->CollisionMs);
			matches("TopologyMs", frame->TopologyMs);
			matches("PublishMs", frame->PublishMs);
			matches("GpuMs", frame->GpuMs);
			const auto vertex = asset.Indices[tri];
			bool resting = false;
			CHECK(sample.GetField("Resting").AsBool(&resting));
			CHECK(resting == (vertex < frame->Resting.size() && frame->Resting[vertex] != 0));
		};
		RUN_OK(R"lua(
			clothOwner = ecs.FindByTag("ScriptCurtain")
			assert(clothOwner ~= nil and Physics.ClothSetPaused(clothOwner, true))
			local hit = Physics.ClothRaycast(clothOwner, clothX, clothY, clothZ + clothReach, 0, 0, -1)
			assert(hit.Hit and hit.Triangle == clothTriangle and hit.Vertex == clothVertex)
			assert(hit.BodyDistance == -1)
			assert(math.abs(hit.Point.z - clothZ) < 0.0001 and math.abs(hit.Distance - clothReach) < 0.0001)
			assert(not Physics.ClothRaycast(clothOwner, clothX, clothY, clothZ + clothReach, 0, 0, 1).Hit)
			clothBefore = Physics:ClothStats(clothId, hit.Vertex)
			local p = clothBefore.Position
			assert(clothBefore.Ready and clothBefore.Paused and clothBefore.Pin == 0 and clothBefore.Error == "")
			assert(Physics.ClothStats(clothOwner, 0).Pin == 1 and not Physics.ClothGrab(clothOwner, 0, p.x, p.y, p.z))
			assert(Physics.ClothGrab(clothOwner, hit.Vertex, p.x, p.y, p.z + clothTravel))
		)lua", "ClothRayAndGrab");
		tick();
		CHECK(glm::distance(frame->Positions[asset.Indices[tri]], a.Position) < 1.e-5f);
		RUN_OK("assert(Physics.ClothStep(clothOwner))", "ClothSingleStep");
		tick();
		const auto grabbed = frame->Positions[asset.Indices[tri]];
		// A compliant grip constrains a patch. The picked corner may lead or
		// lag the cursor, but both the corner and nearby cloth must respond.
		CHECK(std::abs(grabbed.z - a.Position.z - travel) < .5f * travel);
		CHECK(frame->Positions[asset.Indices[tri+1]].z > b.Position.z);
		// A curtain still attached to its rail has active vertices but no loose pieces.
		CHECK(frame->ActiveFragments == 0 && frame->SleepingFragments == 0);
		CHECK(frame->ActiveVertices == frame->Positions.size());
		checkTelemetry();
		number("clothSolvedX",grabbed.x);
		number("clothSolvedY",grabbed.y);
		number("clothSolvedZ",grabbed.z);
		tick();
		CHECK(glm::distance(grabbed, frame->Positions[asset.Indices[tri]]) < 1.e-5f);
		CHECK(glm::distance(frame->Positions.front(), asset.Vertices.front().Position) < 1.e-5f);
		RUN_OK(R"lua(
			local moved = Physics.ClothStats(clothOwner, clothVertex)
			assert(math.abs(moved.Position.x - clothSolvedX) < 0.00001)
			assert(math.abs(moved.Position.y - clothSolvedY) < 0.00001)
			assert(math.abs(moved.Position.z - clothSolvedZ) < 0.00001)
			assert(moved.Position.z > clothBefore.Position.z and not moved.GripSlipped)
			assert(moved.LayerContacts == 0 and moved.TornLength == 0)
			assert(moved.SolverMs >= 0 and moved.MaxSpeed > 0 and moved.MaxPenetration >= 0)
			assert(moved.Contacts >= 0 and moved.Contact >= 0 and moved.Stress >= 0 and moved.TornEdges == 0)
			assert(Physics.ClothRelease(clothOwner) and Physics.ClothReset(clothOwner))
		)lua", "ClothReleaseAndReset");
		ClothSystem::PrepareFrame(scene, 0.f);
		RUN_OK(R"lua(
			function cutCurtain()
				return Physics.ClothCut(clothOwner, clothLeft, clothCutY, clothCutZ, clothRight, clothCutY, clothCutZ, clothReach)
			end
			function curtainRay(x, limit)
				return {originX=x, originY=clothCutY, originZ=clothCutZ+clothReach, dirX=0, dirY=0, dirZ=-1, limit=limit}
			end
			curtainRays = { curtainRay(clothLeft, 1e30), curtainRay(clothRight, 1e30) }
			assert(cutCurtain() == 0) -- interaction permission is off
			assert(Physics.ClothCutSurfaceStroke(clothOwner, curtainRays, .012, false) == 0)
		)lua", "ClothCutDisabled");
		interaction.Cutting = 1;
		RUN_OK(R"lua(
			local before = Physics.ClothStats(clothOwner)
			local count = cutCurtain()
			local after = Physics.ClothStats(clothOwner)
			assert(count > 0 and after.CutSegments == count and after.TopologyRevision > before.TopologyRevision)
			assert(after.Vertices > before.Vertices and after.Triangles > before.Triangles)
			assert(Physics.ClothReset(clothOwner))
		)lua", "ClothCutTopology");
		ClothSystem::PrepareFrame(scene, 0.f);
		CHECK(frame->Indices == asset.Indices && frame->CutSegments == 0);
		CHECK(glm::distance(frame->Positions[asset.Indices[tri]], a.Position) < 1.e-5f);
		RUN_OK(R"lua(
			-- The same sweep starts and ends off the real curtain. First place
			-- the depth limit between the near plane and its closest pleat.
			local before = Physics.ClothStats(clothOwner)
			for _, limit in {0, clothReach * .25} do
				local blocked = { curtainRay(clothLeft, limit), curtainRay(clothRight, limit) }
				assert(Physics.ClothCutSurfaceStroke(clothOwner, blocked, .012, false) == 0)
			end
			assert(Physics.ClothStats(clothOwner).TopologyRevision == before.TopologyRevision)
			local n = Physics:ClothCutSurfaceStroke(clothId, curtainRays, .012, false)
			local after = Physics.ClothStats(clothOwner)
			assert(n > 0 and after.CutSegments == n and after.TopologyRevision > before.TopologyRevision)
			assert(after.Vertices > before.Vertices and after.Triangles > before.Triangles)
		)lua", "ClothSurfaceBlade");
		CHECK(frame->CutSegments > 0 && frame->Indices != asset.Indices);
		CHECK(frame->ActiveFragments > 0 && frame->SleepingFragments == 0);
		checkTelemetry();
		RUN_OK("assert(Physics.ClothReset(clothOwner))", "ClothSurfaceReset");
		ClothSystem::PrepareFrame(scene, 0.f);
		CHECK(frame->Indices == asset.Indices && frame->CutSegments == 0);
		RUN_OK("assert(Physics.ClothSetPaused(clothId, false) and not Physics.ClothStats(clothOwner).Paused)", "ClothResume");
		RUN_FAIL("Physics.ClothStats(0/0)", "ClothInvalidOwner");
		RUN_FAIL("Physics.ClothStats(clothOwner, -1)", "ClothNegativeVertex");
		RUN_FAIL("Physics.ClothStats(clothOwner, clothBefore.Vertices)", "ClothPastEndVertex");
		RUN_FAIL("Physics.ClothGrab(clothOwner, 0.5, 0, 0, 0)", "ClothFractionalVertex");
		RUN_FAIL("Physics.ClothGrab(clothOwner, clothVertex, math.huge, 0, 0)", "ClothNonfinitePoint");
		RUN_FAIL("Physics.ClothCut(clothOwner, 0, 0, 0, 1, 1, 1, 0/0)", "ClothNonfiniteRadius");
		RUN_FAIL("Physics.ClothCutStroke(clothOwner, {}, 0.01)", "ClothEmptyStroke");
		RUN_FAIL("Physics.ClothCutStroke(clothOwner, {{x=1,y=2,z=3},{x=2,y=2,z=0/0}}, 0.01)", "ClothInvalidStrokePoint");
		RUN_FAIL("Physics.ClothCutStroke(clothOwner, table.create(66,{x=1,y=2,z=3}), 0.01)", "ClothOversizedStroke");
		RUN_FAIL("Physics.ClothCutSurfaceStroke(clothOwner, {curtainRays[1]}, .012, false)", "ClothBladeShort");
		RUN_FAIL("Physics.ClothCutSurfaceStroke(clothOwner, table.create(66,curtainRays[1]), .012, false)", "ClothBladeOversized");
		RUN_FAIL("Physics.ClothCutSurfaceStroke(clothOwner, curtainRays, 0/0, false)", "ClothBladeInvalidRadius");
		RUN_FAIL("Physics.ClothCutSurfaceStroke(clothOwner, curtainRays, .012, 1)", "ClothBladeInvalidResume");
		RUN_FAIL("Physics.ClothCutSurfaceStroke(clothOwner, {curtainRays[1],curtainRay(clothRight,-1)}, .012, false)", "ClothBladeNegativeLimit");
		RUN_FAIL("Physics.ClothCutSurfaceStroke(clothOwner, {curtainRays[1],curtainRay(clothRight,math.huge)}, .012, false)", "ClothBladeNonfiniteLimit");
		RUN_FAIL("Physics.ClothCutSurfaceStroke(clothOwner, {curtainRays[1],curtainRay(clothRight,nil)}, .012, false)", "ClothBladeMissingLimit");
		RUN_FAIL("Physics.ClothCutSurfaceStroke(clothOwner, {curtainRays[1],curtainRay(0/0,1e30)}, .012, false)", "ClothBladeNonfiniteOrigin");
		RUN_FAIL("local r=curtainRay(clothRight,1e30) r.dirZ=0 Physics.ClothCutSurfaceStroke(clothOwner, {curtainRays[1],r}, .012, false)", "ClothBladeZeroDirection");
		CHECK(frame->Indices == asset.Indices && frame->CutSegments == 0);
		RUN_FAIL("Physics.ClothSetPaused(clothOwner, 1)", "ClothWrongType");
		RUN_FAIL("Physics.ClothRaycast(clothOwner, 0, 0, 0, 0, 0, 0)", "ClothInvalidDirection");
		Entity::DestroyEntity(&scene, curtain);
		RUN_FAIL("Physics.ClothStats(clothOwner)", "ClothStaleEntity");
		RUN_FAIL("Physics.ClothReset(clothId)", "ClothStaleNumericHandle");

		// Bind real mannequin bones. Use the resulting world-space endpoints
		// so the expected distance remains independent of the authored pose.
		auto rig = Entity::CreateEntity(&scene, "ClothRayRig");
		auto& root = rig.AddComponent<TransformComponent>();
		root.Location = hit;
		root.Scale = glm::vec3(1.25f);
		rig.AddComponent<SkinnedMeshRendererComponent>().Mesh = AssetRef::FromPath(
			std::filesystem::absolute("Engine/content/models/characters/mannequin.wmodel").generic_u8string());
		auto& cape = rig.AddComponent<ClothComponent>();
		cape.Fabric = AssetRef::FromPath(std::filesystem::absolute("templates/project-example/assets/cloth/cape.wcloth").generic_u8string());
		cape.Shape = 2;
		auto& options = rig.AddComponent<ClothInteractionComponent>();
		options.CollideSkeleton = 1;
		ClothSystem::PrepareFrame(scene, 0.f);
		Asset::ClothAsset garment;
		CHECK(ClothSystem::GetAsset(scene, rig, garment));
		number("rayRig", static_cast<uint32_t>(rig));
		auto bind = [&]()
		{
			CHECK(ClothSystem::SetPreviewAsset(scene, rig, garment));
			tick();
			const auto* f = ClothSystem::GetFrame(scene, rig);
			CHECK(f && f->Error.empty() && f->Capsules.size() == garment.Colliders.size());
			return f->Capsules.back();
		};
		auto ray = [&](const glm::vec3& center, const glm::vec3& axis, float radius)
		{
			const auto eye = center + axis * (3.0f * radius);
			number("eyeX", eye.x); number("eyeY", eye.y); number("eyeZ", eye.z);
			number("axisX", axis.x); number("axisY", axis.y); number("axisZ", axis.z);
			number("bodyRadius", radius);
			RUN_OK(R"lua(
				local r = Physics:ClothRaycast(rayRig, eyeX, eyeY, eyeZ, -2*axisX, -2*axisY, -2*axisZ)
				assert(math.abs(r.BodyDistance - 2*bodyRadius) < 0.0001)
				assert(Physics.ClothRaycast(rayRig, eyeX, eyeY, eyeZ, axisX, axisY, axisZ).BodyDistance == -1)
				assert(Physics.ClothRaycast(rayRig, eyeX-3*bodyRadius*axisX, eyeY-3*bodyRadius*axisY,
					eyeZ-3*bodyRadius*axisZ, axisX, axisY, axisZ).BodyDistance == 0)
			)lua", "ClothRigDistance");
		};
		const float r = options.CapsuleRadius;
		garment.Colliders = {{"Hips", "Spine", r * 0.5f}, {"Hips", "Spine", r}};
		const auto capsule = bind();
		const auto bone = glm::normalize(capsule.PointB - capsule.PointA);
		const auto side = glm::normalize(glm::cross(bone, glm::vec3(1, 0, 0)));
		ray((capsule.PointA + capsule.PointB) * 0.5f, side, capsule.Radius);
		ray(capsule.PointB, bone, capsule.Radius);
		garment.Colliders = {{"Head", "Head", r}};
		const auto head = bind();
		CHECK(head.PointA == head.PointB);
		ray(head.PointA, glm::vec3(1, 0, 0), head.Radius);
		RUN_OK(R"lua(
			local r = Physics.ClothRaycast(rayRig, eyeX, eyeY, eyeZ, -1, 0, 0)
			assert(not r.Hit and r.BodyDistance > 0)
		)lua", "ClothMissStillHitsBody");
		options.CollideSkeleton = 0;
		RUN_OK("assert(Physics.ClothRaycast(rayRig, eyeX, eyeY, eyeZ, -1, 0, 0).BodyDistance == -1)", "DisabledBody");
		ScriptEngine::SetActiveScene(nullptr);
	}
}

int main()
{
	try
	{
		WorldContext context;
		ScriptEngine::Init();
		TestClothScript(context);

		RUN_OK(R"(
			assert(type(Physics) == "table", "Physics table must exist")
			assert(type(Physics.Raycast) == "function", "Physics.Raycast must be a function")
			assert(type(Physics.Raycast2D) == "function", "Physics.Raycast2D must be a function")
			assert(type(Physics.SphereCast) == "function", "Physics.SphereCast must be a function")
			assert(type(Physics.OverlapSphere) == "function", "Physics.OverlapSphere must be a function")
			assert(type(Physics.OverlapCircle) == "function", "Physics.OverlapCircle must be a function")
			assert(type(Physics.MoveAndSlide) == "function", "Physics.MoveAndSlide must be a function")
			assert(type(Physics.CanJump) == "function", "Physics.CanJump must be a function")
			assert(type(Physics.TryJump) == "function", "Physics.TryJump must be a function")
			assert(type(Physics.LoadMaterial) == "function", "Physics.LoadMaterial must be a function")
			assert(type(Physics.ApplyMaterial) == "function", "Physics.ApplyMaterial must be a function")
		)", "PhysicsTableCheck");

		RUN_FAIL(R"(
			Physics.ReadOnlyTest = 123
		)", "PhysicsReadOnlyCheck");

		Scene scene(context);
		ScriptEngine::SetActiveScene(&scene);

		Entity box3D = Entity::CreateEntity(&scene, "Box3D");
		auto& box3DTr = box3D.AddComponent<TransformComponent>();
		box3DTr.Location = glm::vec3(0.0f, 0.0f, 5.0f);
		auto& box3DComp = box3D.AddComponent<BoxCollider3DComponent>();
		box3DComp.HalfExtents = glm::vec3(1.0f, 1.0f, 1.0f);

		Entity box2D = Entity::CreateEntity(&scene, "Box2D");
		auto& box2DTr = box2D.AddComponent<TransformComponent>();
		box2DTr.Location = glm::vec3(5.0f, 0.0f, 0.0f);
		auto& box2DComp = box2D.AddComponent<BoxCollider2DComponent>();
		box2DComp.Size = glm::vec2(1.0f, 1.0f);

		Entity kccEntity = Entity::CreateEntity(&scene, "KCC");
		auto& kccTr = kccEntity.AddComponent<TransformComponent>();
		kccTr.Location = glm::vec3(0.0f, 0.0f, -5.0f);
		auto& kccComp = kccEntity.AddComponent<CharacterControllerComponent>();
		kccComp.Grounded = 1;
		kccComp.CoyoteDuration = 0.12f;
		kccComp.CoyoteTimer = 0.12f;
		auto& kccSphere = kccEntity.AddComponent<SphereCollider3DComponent>();
		kccSphere.Radius = 0.5f;

		uint32_t kccId = static_cast<uint32_t>(static_cast<entt::entity>(kccEntity));
		uint32_t box3DId = static_cast<uint32_t>(static_cast<entt::entity>(box3D));
		uint32_t box2DId = static_cast<uint32_t>(static_cast<entt::entity>(box2D));

		PhysicsMaterial scriptMat;
		scriptMat.Friction = 0.08f;
		scriptMat.Restitution = 0.92f;
		scriptMat.FrictionCombine = PhysMatCombineMode::Minimum;
		scriptMat.RestitutionCombine = PhysMatCombineMode::Maximum;
		scriptMat.SaveToFile("test_script_material.wphysmat");

		std::string setupScript = "KCC_ID = " + std::to_string(kccId) + "\n" +
		                          "BOX3D_ID = " + std::to_string(box3DId) + "\n" +
		                          "BOX2D_ID = " + std::to_string(box2DId) + "\n";
		RUN_OK(setupScript, "SetupEntityIds");

		RUN_OK(R"(
			-- 命中测试
			local hit = Physics.Raycast(0, 0, 0, 0, 0, 1, 10.0)
			assert(hit.Hit == true, "Raycast hit should be true")
			print("[DEBUG Raycast3D] hit.Hit=" .. tostring(hit.Hit) .. " hit.Distance=" .. tostring(hit.Distance))
assert(math.abs(hit.Distance - 4.0) < 0.05, "Raycast distance mismatch")
			assert(math.abs(hit.Point.z - 4.0) < 0.05, "Raycast Point.z mismatch")
			assert(hit.Normal.z < -0.9, "Raycast Normal.z mismatch")
			assert(hit.Entity == BOX3D_ID, "Raycast Entity id mismatch")

			-- 未命中测试
			local miss = Physics.Raycast(0, 0, 0, 0, 1, 0, 10.0)
			assert(miss.Hit == false, "Raycast miss Hit should be false")
			assert(miss.Distance == 0, "Raycast miss Distance should be 0")
		)", "Raycast3DScriptTest");

		RUN_OK(R"(
			-- 2D 命中测试 (沿 +X 探测)
			local hit2d = Physics.Raycast2D(0, 0, 1, 0, 10.0)
			assert(hit2d.Hit == true, "Raycast2D hit should be true")
			assert(math.abs(hit2d.Distance - 4.0) < 0.05, "Raycast2D distance mismatch")
			assert(math.abs(hit2d.Point.x - 4.0) < 0.05, "Raycast2D Point.x mismatch")
			assert(hit2d.Normal.x < -0.9, "Raycast2D Normal.x mismatch")
			assert(hit2d.Entity == BOX2D_ID, "Raycast2D Entity id mismatch")

			-- 2D 未命中测试
			local miss2d = Physics.Raycast2D(0, 0, 0, 1, 10.0)
			assert(miss2d.Hit == false, "Raycast2D miss Hit should be false")
		)", "Raycast2DScriptTest");

		RUN_OK(R"(
			-- 球体扫掠测试 (半径 0.5 沿 +Z 扫掠)
			local scHit = Physics.SphereCast(0, 0, 0, 0.5, 0, 0, 1, 10.0)
			assert(scHit.Hit == true, "SphereCast hit should be true")
			assert(math.abs(scHit.Distance - 3.5) < 0.05, "SphereCast distance mismatch")
			assert(math.abs(scHit.Point.z - 3.5) < 0.05, "SphereCast Point.z mismatch")
			assert(scHit.PenetrationDepth ~= nil, "SphereCast PenetrationDepth should be present")
		)", "SphereCastScriptTest");

		RUN_OK(R"(
			-- 3D 球体重叠查询
			local overlaps = Physics.OverlapSphere(0, 0, 5, 2.0)
			assert(overlaps.Count >= 1, "OverlapSphere should return >= 1 entity")
			assert(overlaps[1] == BOX3D_ID, "OverlapSphere first element should match Box3D")

			-- 2D 圆形重叠查询
			local overlaps2d = Physics.OverlapCircle(5, 0, 2.0)
			assert(overlaps2d.Count >= 1, "OverlapCircle should return >= 1 entity")
			assert(overlaps2d[1] == BOX2D_ID, "OverlapCircle first element should match Box2D")

			-- 范围外无重叠测试
			local none = Physics.OverlapSphere(100, 100, 100, 1.0)
			assert(none.Count == 0, "Empty OverlapSphere should return 0 count")
		)", "OverlapScriptTest");

		RUN_OK(R"(
			-- 当前处于 Grounded / 土狼时间内，预期 CanJump == true
			local canJump = Physics.CanJump(KCC_ID)
			assert(canJump == true, "CanJump should return true when grounded")

			-- 触发跳跃
			local jumped = Physics.TryJump(KCC_ID, 6.0)
			assert(jumped == true, "TryJump should return true")

			-- 跳跃后 CoyoteTimer 被清空且处于离地状态，CanJump 预期变为 false
			local canJumpAfter = Physics.CanJump(KCC_ID)
			assert(canJumpAfter == false, "CanJump should return false after jumping")
		)", "JumpScriptTest");

		RUN_OK(R"(
			local disp = Physics.MoveAndSlide(KCC_ID, 1.0, 0.0, 0.0, 0.016)
			assert(type(disp) == "table", "MoveAndSlide must return table")
			assert(type(disp.x) == "number", "MoveAndSlide result x must be number")
			assert(type(disp.y) == "number", "MoveAndSlide result y must be number")
			assert(type(disp.z) == "number", "MoveAndSlide result z must be number")
		)", "MoveAndSlideScriptTest");

		// 8.1. MoveAndSlide2D kinematic character sliding movement invariant verification
		RUN_OK(R"(
			-- 静态墙壁放在 x=5.0 处, 宽度 1.0 (左表面在 x=4.5)
			local wall = ecs.CreateBox2D("Wall", 5.0, 0.0, 1.0, 10.0, false)
			-- 玩家放在 x=0.0, 0.0, 尺寸 1.0 (半宽 0.5)
			local player = ecs.CreateBox2D("Player", 0.0, 0.0, 1.0, 1.0, true)

			-- 角色斜向冲撞右侧墙体: vx=10.0 (按无阻挡 0.6 秒将到达 x=6.0 穿透墙壁), vy=5.0 (垂直切向滑动)
			local move = Physics.MoveAndSlide2D(player, 10.0, 5.0, 0.6)
			assert(type(move) == "table", "MoveAndSlide2D must return table")
			assert(move.collided == true, "MoveAndSlide2D must report collision with wall")
			-- 不变量 1: 绝对阻挡防穿模: 玩家右边缘不得穿过 x=4.5 墙壁表面 (玩家中心不得超过 4.01)
			assert(move.x <= 4.05, string.format("Player penetrated wall! move.x=%.3f, expected <= 4.05", move.x))
			-- 不变量 2: 冲向法线垂直分量被消除 (vx 归零或不再向右加速)
			assert(move.vx <= 0.001, string.format("Normal velocity not eliminated! move.vx=%.3f", move.vx))
			-- 不变量 3: 切线滑动保持: Y 轴分量保持并产生正向位移
			assert(move.y > 0.5, string.format("Tangential slide failed! move.y=%.3f", move.y))
		)", "MoveAndSlide2DInvariantTest");

		// 8.2. MoveAndSlide2D parallel-axis non-collision invariant test (overhead floating box & distant lateral box)
		RUN_OK(R"(
			-- 隔离区域测试: y=50.0 区域远离前述测试实体
			-- 高空悬空方块: x=3.0, y=55.0, 尺寸 2.0x2.0 (底部 y=54.0)
			local highBox = ecs.CreateBox2D("HighBox", 3.0, 55.0, 2.0, 2.0, false)
			-- 远方侧向方块: x=25.0, y=50.0, 尺寸 2.0x2.0
			local farBox = ecs.CreateBox2D("FarBox", 25.0, 50.0, 2.0, 2.0, false)

			-- 测试角色在 (0.0, 50.0), 尺寸 1.0x1.0 (半宽/高 0.5)
			local walker = ecs.CreateBox2D("Walker", 0.0, 50.0, 1.0, 1.0, true)

			-- 不变量 1: 纯水平移动 (vy = 0) 不得被高空悬空方块 (y=55) 当作通天空气墙拦截
			-- 0.8秒在 vx=5.0 下无阻挡位移为 4.0 (穿过 x=3.0 正下方)，且不得误报碰撞
			local moveH = Physics.MoveAndSlide2D(walker, 5.0, 0.0, 0.8)
			assert(moveH.x > 3.0, string.format("Horizontal move blocked by overhead box! moveH.x=%.3f, expected > 3.0", moveH.x))
			assert(moveH.collided == false, "Must not report collision against overhead box during horizontal walk")

			-- 重置到起始测试垂直跳跃
			walker:SetPosition2D(0.0, 50.0)
			-- 不变量 2: 纯垂直移动 (vx = 0) 不得被远方侧向方块 (x=25) 拦截当作天花板
			local moveV = Physics.MoveAndSlide2D(walker, 0.0, 5.0, 0.8)
			assert(moveV.y > 53.0, string.format("Vertical jump blocked by lateral distant box! moveV.y=%.3f, expected > 53.0", moveV.y))
			assert(moveV.collided == false, "Must not report collision against lateral box during vertical jump")
		)", "MoveAndSlide2DParallelAxisInvariantTest");

		auto drop = Entity::CreateEntity(&scene, "ScriptDrop");
		const glm::vec3 spawn = box3D.GetComponent<TransformComponent>().Location;
		drop.AddComponent<TransformComponent>().Location = spawn;
		drop.AddComponent<SphereCollider3DComponent>().Radius = box3D.GetComponent<BoxCollider3DComponent>().HalfExtents.x * 0.5f;
		drop.AddComponent<RigidBody3DComponent>().Type = RigidBody3DComponent::MotionType::Dynamic;
		drop.AddComponent<LevelEntityComponent>().DataLayerMask = 2;
		CHECK(ScriptEngine::GetState().SetGlobal("dropId", ScriptValue::Number(static_cast<uint32_t>(drop))));
		RUN_OK("assert(not Physics.ResetRigidBody3D(dropId))", "ResetNoWorld");
		scene.OnRuntimeStart();
		auto* dynamics = scene.GetPhysics3DWorld();
		CHECK(dynamics);
		const float step = 1.0f / static_cast<float>(PhysicsSettings::Get().FixedStepHz);
		dynamics->Step(step);
		dynamics->SyncTransforms();
		CHECK(drop.GetComponent<TransformComponent>().Location.y < spawn.y);
		RUN_OK(R"lua(
			local e = ecs.FindByTag("ScriptDrop")
			assert(e and Physics.ResetRigidBody3D(e))
			assert(Physics:GetLinearVelocity(dropId).y == 0)
			assert(not Physics.ResetRigidBody3D(0/0))
		)lua", "ResetActiveDynamicBody");
		CHECK(glm::distance(drop.GetComponent<TransformComponent>().Location, spawn) < 1e-5f);
		scene.SetActiveDataLayers(1);
		dynamics->Step(step);
		RUN_OK("assert(not Physics.ResetRigidBody3D(dropId))", "ResetHiddenBody");
		scene.SetActiveDataLayers(~uint32_t{0});
		RUN_OK("assert(not Physics.ResetRigidBody3D(dropId))", "ResetNotYetAdded");
		dynamics->Step(step);
		RUN_OK("assert(Physics:ResetRigidBody3D(dropId))", "ResetReactivatedBody");
		RUN_OK(R"(
			local p = ecs.FindByTag("Player")
			assert(p ~= nil, "Player entity should be found by tag")
			local move = Physics.MoveAndSlide2D(p, 5.0, 2.0, 0.016)
			assert(type(move) == "table", "MoveAndSlide2D in active runtime must return table")
			assert(type(move.x) == "number", "MoveAndSlide2D result x must be number")
			local ray = Physics.Raycast2D(0.0, 0.0, 1.0, 0.0, 10.0)
			assert(type(ray) == "table", "Raycast2D in active runtime must succeed")
		)", "MoveAndSlide2DActiveRuntimeTest");
		scene.OnRuntimeStop();

		RUN_OK(R"(
			local map = ecs.CreateTilemap("TestDungeonMap", 1.0, 1.0, 20, 10, "", true)
			assert(map ~= nil, "CreateTilemap must return entity handle")

			local setOk = Tilemap.SetTile(map, 3, 4, 7, true)
			assert(setOk == true, "Tilemap.SetTile should succeed")
			assert(Tilemap.GetTile(map, 3, 4) == 7, "Tilemap.GetTile should return 7")
			assert(Tilemap.IsSolid(map, 3, 4) == true, "Tilemap.IsSolid should return true")

			local fillOk = Tilemap.Fill(map, 0, 0, 5, 5, 2, false)
			assert(fillOk == true, "Tilemap.Fill should succeed")
			assert(Tilemap.GetTile(map, 2, 2) == 2, "Tilemap.GetTile in fill region should be 2")
			assert(Tilemap.IsSolid(map, 2, 2) == false, "Tilemap.IsSolid in fill region should be false")
		)", "TilemapServiceTest");

		RUN_OK(R"(
			local cam2d = ecs.CreateCamera2D("MainCam2D", 0.0, 0.0, 5.0, true)
			assert(cam2d ~= nil, "CreateCamera2D must return entity")

			-- 屏幕中心 (640, 360) 必须精确对齐世界坐标 (0.0, 0.0)
			local centerWorld = Camera.ScreenToWorld2D(640.0, 360.0)
			assert(math.abs(centerWorld.x) < 0.001, string.format("Center World X mismatch: %.4f", centerWorld.x))
			assert(math.abs(centerWorld.y) < 0.001, string.format("Center World Y mismatch: %.4f", centerWorld.y))

			-- 任意 2D 世界点往返一致性测试: World -> Screen -> World 误差 < 0.001
			local testWorldX = 2.5
			local testWorldY = -1.8
			local screenPos = Camera.WorldToScreen2D(testWorldX, testWorldY)
			local roundTrip = Camera.ScreenToWorld2D(screenPos.x, screenPos.y)
			assert(math.abs(roundTrip.x - testWorldX) < 0.001, "RoundTrip X mismatch")
			assert(math.abs(roundTrip.y - testWorldY) < 0.001, "RoundTrip Y mismatch")
		)", "Camera2DCoordinateParityTest");

		RunOk(R"lua(
			local mat = Physics.LoadMaterial("test_script_material.wphysmat")
			assert(type(mat) == "table", "Physics.LoadMaterial should return table")
			assert(math.abs(mat.Friction - 0.08) < 0.01, "Material Friction mismatch")
			assert(math.abs(mat.Restitution - 0.92) < 0.01, "Material Restitution mismatch")
			assert(mat.FrictionCombine == 1, "FrictionCombine mismatch (1=Minimum)")
			assert(mat.RestitutionCombine == 3, "RestitutionCombine mismatch (3=Maximum)")

			local applied = Physics.ApplyMaterial(BOX3D_ID, "test_script_material.wphysmat")
			assert(applied == true, "ApplyMaterial should succeed")

			local appliedTbl = Physics.ApplyMaterial(BOX2D_ID, {
				Friction = 0.35,
				Restitution = 0.5,
				FrictionCombine = 2,
				RestitutionCombine = 0
			})
			assert(appliedTbl == true, "ApplyMaterial with table should succeed")
		)lua", "PhysicsMaterialScriptTest", __LINE__);

		std::filesystem::remove("test_script_material.wphysmat");

		RUN_FAIL(R"(
			Physics.Raycast(1, 2)
		)", "InsufficientArgsRaycast");

		RUN_FAIL(R"(
			Physics.TryJump(KCC_ID)
		)", "InsufficientArgsTryJump");

		ScriptEngine::SetActiveScene(nullptr);
		ScriptEngine::Shutdown();

		std::printf("World.PhysicsScript: all checks passed\n");
		return 0;
	}
	catch (const std::exception& ex)
	{
		std::fprintf(stderr, "World.PhysicsScript: fatal: %s\n", ex.what());
		return 1;
	}
}
