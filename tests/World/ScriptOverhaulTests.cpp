#include "wldpch.h"

#include "World/Core/Log.h"
#include "World/Core/Timestep.h"
#include "World/Core/UUID.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Framework/BehaviorTree.h"
#include "World/Gameplay/Framework/BehaviorTreeAsset.h"
#include "World/Gameplay/Framework/Blackboard.h"
#include "World/Gameplay/Runtime/GameApp.h"
#include "World/Level/Authoring/LevelPackage.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Hierarchy.h"
#include "World/Scene/Scene.h"
#include "World/Schema/Schema.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptScope.h"
#include "World/Script/Runtime/ScriptTaskScheduler.h"
#include "World/Script/Vm/LuauVm.h"
#include "World/Script/Vm/ScriptRef.h"
#include "World/Script/Vm/ScriptValue.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiContext.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <glm/glm.hpp>
#include <memory>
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

	void RunLuaOk(const std::string& source, const char* chunkName, int line)
	{
		std::string error;
		if (!ScriptEngine::GetState().RunString(source, chunkName, &error))
		{
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": [" +
				chunkName + "] failed: " + error);
		}
	}
#define RUN_LUA_OK(source, chunkName) RunLuaOk(source, chunkName, __LINE__)

	bool NearlyEqual(float lhs, float rhs, float eps = 1e-3f)
	{
		return std::fabs(lhs - rhs) <= eps;
	}

	std::string ReadTextFile(const fs::path& filePath)
	{
		std::ifstream input(filePath, std::ios::binary);
		if (!input.is_open())
			throw std::runtime_error("cannot read file: " + filePath.generic_string());
		return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
	}

	void WriteTextFile(const fs::path& filePath, const std::string& content)
	{
		std::error_code dirError;
		fs::create_directories(filePath.parent_path(), dirError);
		std::ofstream output(filePath, std::ios::binary | std::ios::trunc);
		output.write(content.data(), static_cast<std::streamsize>(content.size()));
		output.flush();
		if (!output.good())
			throw std::runtime_error("cannot write file: " + filePath.generic_string());
	}

	fs::path MakeTempRoot(const char* suffix)
	{
		return fs::temp_directory_path() /
			(std::string("WorldScriptOverhaulTests-") +
				std::to_string(static_cast<unsigned long long>(GetCurrentProcessId())) + "-" + suffix);
	}

	struct TempDirGuard
	{
		fs::path Path;
		~TempDirGuard()
		{
			std::error_code ignored;
			fs::remove_all(Path, ignored);
		}
	};

	struct AssetRootGuard
	{
		fs::path Previous;
		explicit AssetRootGuard(const fs::path& nextRoot)
			: Previous(Paths::AssetRoot())
		{
			Paths::SetAssetRootOverride(nextRoot);
		}
		~AssetRootGuard()
		{
			Paths::SetAssetRootOverride(Previous);
		}
	};

	double ReadProbeNumber(const ScriptTableRef& probe, const char* fieldName)
	{
		double result = -1.0;
		const ScriptValue value = probe.GetField(fieldName);
		CHECK(value.AsNumber(&result));
		return result;
	}

	const Schema::FieldSchema* FindSchemaField(const Schema::TypeSchema& schema, const char* fieldName)
	{
		for (const Schema::FieldSchema& field : schema.Fields)
		{
			if (field.Name == fieldName)
				return &field;
		}
		return nullptr;
	}

	fs::path ExampleAssetsDirectory()
	{
		const fs::path repoRelative = fs::current_path() / "templates" / "project-example" / "assets";
		CHECK(fs::is_directory(repoRelative));
		return repoRelative;
	}

	// =========================================================================
	// Test 1: Native LUA_TVECTOR immutability enforcement + Query:Iter(512)
	// =========================================================================
	void Test1NativeVectorImmutabilityAndQueryIter()
	{
		WorldContext context;
		Scene scene(context);
		ScriptEngine::SetActiveScene(&scene);

		Entity mover = Entity::CreateEntity(&scene, "VectorMover");
		auto& transform = mover.AddComponent<TransformComponent>();
		transform.SetLocation(glm::vec3(1.0f, 2.0f, 3.0f));
		auto& velocity = mover.AddComponent<VelocityComponent>();
		velocity.Linear = glm::vec3(4.0f, -2.0f, 6.0f);

		RUN_LUA_OK(R"luau(
			local ent = ecs:FindByTag("VectorMover")
			assert(ent ~= nil and ent:IsValid(), "VectorMover entity must exist")
			local tr = ent:GetComponent(Comp.Transform)
			local vel = ent:GetComponent(Comp.Velocity)
			assert(tr ~= nil and vel ~= nil, "Transform and Velocity components must resolve")

			assert(typeof(tr.Location) == "vector", "Transform.Location must be native Luau vector")
			local vA = vec3.new(1, 2, 3)
			local vB = vector.create(1, 2, 3)
			assert(vA == vB, "vec3.new(1,2,3) must equal vector.create(1,2,3)")
			assert(math.abs(vec3.new(3, 4, 0):length() - 5.0) < 1e-4, "v:length() mismatch")
			local norm = vec3.new(0, 5, 0):normalize()
			assert(math.abs(norm.y - 1.0) < 1e-4 and math.abs(norm.x) < 1e-4, "v:normalize() mismatch")
			assert(math.abs(vec3.new(1, 2, 3):dot(vec3.new(4, 5, 6)) - 32.0) < 1e-4, "v:dot() mismatch")
			local cross = vec3.new(1, 0, 0):cross(vec3.new(0, 1, 0))
			assert(math.abs(cross.z - 1.0) < 1e-4, "v:cross() mismatch")
			assert(math.abs(vec3.new(1, 0, 0):distance(vec3.new(4, 4, 0)) - 5.0) < 1e-4, "v:distance() mismatch")

			local okVec3, errVec3 = pcall(function() tr.Location.x = 99 end)
			assert(not okVec3, "mutating tr.Location.x in-place must fail")
			assert(string.find(string.lower(tostring(errVec3)), "immutable", 1, true) ~= nil,
				"vec3 error must mention immutable: " .. tostring(errVec3))

			local okVec2, errVec2 = pcall(function() vec2.new(1, 2).x = 9 end)
			assert(not okVec2, "mutating vec2.x in-place must fail")
			assert(string.find(string.lower(tostring(errVec2)), "immutable", 1, true) ~= nil,
				"vec2 error must mention immutable: " .. tostring(errVec2))

			local okVec4, errVec4 = pcall(function() vec4.new(1, 2, 3, 4).w = 9 end)
			assert(not okVec4, "mutating vec4.w in-place must fail")
			assert(string.find(string.lower(tostring(errVec4)), "immutable", 1, true) ~= nil,
				"vec4 error must mention immutable: " .. tostring(errVec4))

			local dt = 0.5
			tr.Location = tr.Location + vel.Linear * dt
		)luau", "Test1_VectorOps");

		const glm::vec3 updatedLoc = mover.GetComponent<TransformComponent>().Location;
		CHECK(NearlyEqual(updatedLoc.x, 3.0f));
		CHECK(NearlyEqual(updatedLoc.y, 1.0f));
		CHECK(NearlyEqual(updatedLoc.z, 6.0f));

		Hierarchy::UpdateWorldTransforms(scene.GetRegistry());
		const glm::vec3 worldPos = glm::vec3(mover.GetComponent<WorldTransformComponent>().Matrix[3]);
		CHECK(NearlyEqual(worldPos.x, 3.0f));
		CHECK(NearlyEqual(worldPos.y, 1.0f));
		CHECK(NearlyEqual(worldPos.z, 6.0f));

		Scene batchScene(context);
		ScriptEngine::SetActiveScene(&batchScene);

		constexpr std::size_t kEntityCount = 512;
		std::vector<Entity> batchEntities;
		batchEntities.reserve(kEntityCount);
		for (std::size_t idx = 0; idx < kEntityCount; ++idx)
		{
			Entity item = batchScene.CreateRawEntity();
			auto& itemTransform = item.AddComponent<TransformComponent>();
			itemTransform.SetLocation(glm::vec3(static_cast<float>(idx), 0.5f, -static_cast<float>(idx)));
			auto& itemVelocity = item.AddComponent<VelocityComponent>();
			itemVelocity.Linear = glm::vec3(2.0f, 3.0f, -1.5f);
			batchEntities.push_back(item);
		}

		RUN_LUA_OK(R"luau(
			local q = ecs:Query({ Comp.Transform, Comp.Velocity })
			local dt = 0.25
			local visited = 0
			local seenIds = {}
			for ent, tr, vel in q:Iter() do
				visited += 1
				local id = ent:GetID()
				assert(seenIds[id] == nil, "Query:Iter must visit each entity once")
				seenIds[id] = true
				tr.Location = tr.Location + vel.Linear * dt
			end
			assert(visited == 512, "Query:Iter must visit exactly 512 entities, got " .. tostring(visited))
		)luau", "Test1_QueryIter512");

		for (std::size_t idx = 0; idx < kEntityCount; ++idx)
		{
			const glm::vec3 actual = batchEntities[idx].GetComponent<TransformComponent>().Location;
			CHECK(NearlyEqual(actual.x, static_cast<float>(idx) + 0.5f));
			CHECK(NearlyEqual(actual.y, 0.5f + 0.75f));
			CHECK(NearlyEqual(actual.z, -static_cast<float>(idx) - 0.375f));
		}

		ScriptEngine::SetActiveScene(nullptr);
	}

	// =========================================================================
	// Test 2: ScriptScope 5x hot reload zero leak + RequireLib cascade + HotState
	// =========================================================================
	void Test2ScriptScopeHotReloadZeroLeakAndCascade()
	{
		const fs::path tempRoot = MakeTempRoot("scope");
		TempDirGuard cleanup { tempRoot };
		const fs::path libFile = tempRoot / "scripts" / "lib" / "tuning.luau";
		const fs::path sysFile = tempRoot / "scripts" / "systems" / "arena.luau";

		WriteTextFile(libFile, "return { speed = 10 }\n");
		WriteTextFile(sysFile, R"luau(
local tuning = ecs:RequireLib("tuning")
local hs = ecs:HotState("arena_hot", { reloads = 0 })
hs.reloads += 1
SCOPE_PROBE.hotReloads = hs.reloads
SCOPE_PROBE.libSpeed = tuning.speed

ecs:AddStartupSystem("ArenaStartup", function()
    SCOPE_PROBE.startupHits += 1
end)

ecs:AddSystem("ArenaFrame", function(_dt)
    SCOPE_PROBE.frameHits += 1
end, Phase.Update)

ecs:OnAdd(Comp.Velocity, function(_ent)
    SCOPE_PROBE.onAddHits += 1
end)

ecs:OnChange(Comp.Transform, function(_ent)
    SCOPE_PROBE.onChangeHits += 1
end)

ecs:OnTrigger(function(ev)
    if ev.phase == "Begin" then
        SCOPE_PROBE.onTriggerBeginHits += 1
    end
end)

events.on("ArenaPing", function()
    SCOPE_PROBE.eventHits += 1
end)

timers.every(0.1, function()
    SCOPE_PROBE.timerHits += 1
end)

ui.onDraw(function()
    SCOPE_PROBE.uiDrawHits += 1
    ui.text(10, 10, "arena_probe", 14)
end)

task.spawn(function()
    while true do
        local ok = task.waitForEvent("ArenaCoroutinePulse", 10.0)
        if ok then
            SCOPE_PROBE.taskHits += 1
        end
    end
end)
)luau");

		AssetRootGuard assetGuard(tempRoot);

		Gameplay::GameApp::Shutdown();
		Gameplay::GameAppDesc appDesc;
		appDesc.ProjectId = "script-overhaul-scope-test";
		appDesc.ContentRoot = tempRoot;
		appDesc.FixedStepHz = 60;
		Gameplay::GameApp::Create(appDesc);
		struct GameAppGuard
		{
			~GameAppGuard() { Gameplay::GameApp::Shutdown(); }
		} gameAppGuard;

		WorldContext context;
		Scene scene(context);
		ScriptEngine::SetActiveScene(&scene);
		ScriptEngine::ClearScriptErrors();

		ScriptTableRef probe = ScriptEngine::GetState().CreateTable();
		const auto resetCounters = [&]()
		{
			probe.SetField("startupHits", ScriptValue::Number(0));
			probe.SetField("frameHits", ScriptValue::Number(0));
			probe.SetField("onAddHits", ScriptValue::Number(0));
			probe.SetField("onChangeHits", ScriptValue::Number(0));
			probe.SetField("onTriggerBeginHits", ScriptValue::Number(0));
			probe.SetField("eventHits", ScriptValue::Number(0));
			probe.SetField("timerHits", ScriptValue::Number(0));
			probe.SetField("uiDrawHits", ScriptValue::Number(0));
			probe.SetField("taskHits", ScriptValue::Number(0));
		};
		resetCounters();
		probe.SetField("hotReloads", ScriptValue::Number(0));
		probe.SetField("libSpeed", ScriptValue::Number(0));
		CHECK(ScriptEngine::GetState().SetGlobal("SCOPE_PROBE", probe.ToValue()));

		Entity sensor = scene.CreateEntityShell("TriggerSensor");
		sensor.AddComponent<TransformComponent>(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f));
		auto& sensorBody = sensor.AddComponent<RigidBody2DComponent>();
		sensorBody.Type = RigidBody2DComponent::BodyType::Static;
		auto& sensorBox = sensor.AddComponent<BoxCollider2DComponent>();
		sensorBox.Size = glm::vec2(2.0f, 0.25f);
		sensorBox.IsSensor = true;

		// Created before runtime start so the scene owns the structural write and builds the body once.
		Entity probeDrop = scene.CreateEntityShell("TriggerDrop");
		probeDrop.AddComponent<TransformComponent>(glm::vec3(0.0f, 1.8f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f));
		auto& dropBody = probeDrop.AddComponent<RigidBody2DComponent>();
		dropBody.Type = RigidBody2DComponent::BodyType::Dynamic;
		auto& dropBox = probeDrop.AddComponent<BoxCollider2DComponent>();
		dropBox.Size = glm::vec2(0.25f, 0.25f);

		scene.OnRuntimeStart();
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "hotReloads")), 1.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "libSpeed")), 10.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "startupHits")), 1.0f));

		for (int reloadIdx = 0; reloadIdx < 5; ++reloadIdx)
		{
			const std::size_t count = ScriptEngine::ReloadSystemScript(scene, "scripts/systems/arena.luau");
			CHECK(count >= 2);
		}
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "hotReloads")), 6.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "startupHits")), 6.0f));

		resetCounters();

		// Structural writes on an active scene are only legal inside a committing command:
		// queue the entity creation, then flush it through the scene's structural command window.
		Entity hookSubject;
		scene.DeferStructuralChange([&hookSubject](Scene& target)
		{
			hookSubject = target.CreateEntityShell("HookSubject");
			// Schema-driven adds notify component observers (the C++ template overload does not).
			hookSubject.AddComponent(entt::type_id<TransformComponent>().hash());
			hookSubject.AddComponent(entt::type_id<VelocityComponent>().hash());
		});
		scene.FlushStructuralChanges();
		CHECK(hookSubject.IsValid());

		RUN_LUA_OK(R"luau(
			events.emit("ArenaPing")
			events.emit("ArenaCoroutinePulse")
			local fresh = ecs:FindByTag("HookSubject")
			assert(fresh ~= nil, "HookSubject must be discoverable after the structural flush")
			local tr = fresh:GetComponent(Comp.Transform)
			tr.Location = vec3.new(7, 8, 9)
		)luau", "Test2_FireSingleRound");

		scene.OnUpdateRuntime(Timestep(0.016f));
		Gameplay::GameApp::Get().Timers().Advance(0.1);

		Wui::WuiContext wui;
		Wui::WuiInputState wuiInput;
		wuiInput.ViewportSize = glm::vec2(1280.0f, 720.0f);
		wui.BeginFrame(wuiInput);
		CHECK(ScriptEngine::DrawScriptUi(scene, wui) == 0);

		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "frameHits")), 1.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "onAddHits")), 1.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "onChangeHits")), 1.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "eventHits")), 1.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "timerHits")), 1.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "uiDrawHits")), 1.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "taskHits")), 1.0f));

		for (int step = 0; step < 90; ++step)
		{
			scene.OnFixedUpdate(Timestep(1.0f / 60.0f));
			scene.OnUpdateRuntime(Timestep(1.0f / 60.0f));
			if (ReadProbeNumber(probe, "onTriggerBeginHits") > 0.0)
				break;
		}
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "onTriggerBeginHits")), 1.0f));

		WriteTextFile(libFile, "return { speed = 4200, revision = 2 }\n");
		for (int pollStep = 0; pollStep < 8; ++pollStep)
			ScriptEngine::PollSystemScriptReload(scene, 0.06);

		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "libSpeed")), 4200.0f));
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "hotReloads")), 7.0f));

		ScriptEngine::UnloadSystemScripts(scene);
		CHECK(ScriptTaskScheduler::ActiveTaskCount() == 0);
		CHECK(ScriptEngine::ReloadSystemScript(scene, "scripts/systems/arena.luau") >= 2);
		CHECK(NearlyEqual(static_cast<float>(ReadProbeNumber(probe, "hotReloads")), 1.0f));

		scene.OnRuntimeStop();
		ScriptEngine::GetState().ClearGlobal("SCOPE_PROBE");
		ScriptEngine::SetActiveScene(nullptr);
		CHECK(ScriptEngine::GetScriptErrorCount() == 0);
	}

	// =========================================================================
	// Test 3: ScriptComponentRegistry <=64B POD, Entity UUID ref, Disk Round-Trip & CopyScene
	// =========================================================================
	void Test3ScriptComponentPodRoundTripAndCopyScene()
	{
		const fs::path exampleAssets = ExampleAssetsDirectory();
		const fs::path componentsDir = exampleAssets / "scripts" / "components";
		const fs::path switchPath = componentsDir / "SwitchMechanism.luau";

		ScriptComponentDecl parsedDecl;
		std::vector<std::string> parseDiags;
		const std::string switchSource = ReadTextFile(switchPath);
		CHECK(ScriptComponentRegistry::ParseComponentDeclaration(
			switchSource, "scripts/components/SwitchMechanism.luau", &parsedDecl, &parseDiags));
		CHECK(parseDiags.empty());
		CHECK(parsedDecl.Name == "SwitchMechanism");
		CHECK(parsedDecl.QualifiedName == "Script::SwitchMechanism");
		CHECK(parsedDecl.UsedBytes <= sizeof(ScriptComponentPod));
		CHECK(parsedDecl.Fields.size() == 7);

		for (std::size_t idx = 0; idx < parsedDecl.Fields.size(); ++idx)
		{
			const ScriptComponentFieldDecl& fieldA = parsedDecl.Fields[idx];
			CHECK(fieldA.ByteSize > 0);
			CHECK(fieldA.Offset + fieldA.ByteSize <= sizeof(ScriptComponentPod));
			for (std::size_t otherIdx = idx + 1; otherIdx < parsedDecl.Fields.size(); ++otherIdx)
			{
				const ScriptComponentFieldDecl& fieldB = parsedDecl.Fields[otherIdx];
				const bool disjoint =
					(fieldA.Offset + fieldA.ByteSize <= fieldB.Offset) ||
					(fieldB.Offset + fieldB.ByteSize <= fieldA.Offset);
				CHECK(disjoint);
			}
		}

		{
			ScriptComponentDecl badDecl;
			std::vector<std::string> badDiags;
			const char* oversized = R"luau(
---@component OversizedPod Category("Test")
---@field A vec4 vec4(0,0,0,0)
---@field B vec4 vec4(0,0,0,0)
---@field C vec4 vec4(0,0,0,0)
---@field D vec4 vec4(0,0,0,0)
---@field E vec4 vec4(0,0,0,0)
return {}
)luau";
			CHECK(!ScriptComponentRegistry::ParseComponentDeclaration(oversized, "oversized.luau", &badDecl, &badDiags));
			CHECK(!badDiags.empty());
		}

		WorldContext context;
		std::vector<std::string> syncDiags;
		const std::size_t syncedCount =
			ScriptComponentRegistry::SyncProjectComponents(context, componentsDir, &syncDiags);
		CHECK(syncDiags.empty());
		CHECK(syncedCount >= 2);

		const Schema::TypeSchema* switchSchema = context.Schemas().Find("Script::SwitchMechanism");
		CHECK(switchSchema != nullptr);
		CHECK(switchSchema->Size == 64);
		CHECK(switchSchema->Storage != nullptr && switchSchema->Storage->ComponentId != 0);
		CHECK(ScriptComponentRegistry::IsScriptComponent(*switchSchema));

		const Schema::FieldSchema* targetDoorField = FindSchemaField(*switchSchema, "TargetDoor");
		CHECK(targetDoorField != nullptr);
		CHECK(ScriptComponentRegistry::IsEntityReferenceField(*targetDoorField));

		Ref<Scene> srcScene = CreateRef<Scene>(context);
		ScriptEngine::SetActiveScene(srcScene.get());
		srcScene->GetWorldSettings().LevelScript = "scripts/levels/ScriptingShowcase.luau";

		Entity door = Entity::CreateEntity(srcScene.get(), "Door");
		door.AddComponent<TransformComponent>(glm::vec3(0.0f, 1.5f, -4.0f));
		door.AddComponent<LevelEntityComponent>();

		Entity switchEnt = Entity::CreateEntity(srcScene.get(), "Switch");
		switchEnt.AddComponent<TransformComponent>(glm::vec3(-3.0f, 0.2f, 2.0f));
		switchEnt.AddComponent<LevelEntityComponent>();
		switchEnt.AddComponent(switchSchema->Storage->ComponentId);

		RUN_LUA_OK(R"luau(
			local door = ecs:FindByTag("Door")
			local sw = ecs:FindByTag("Switch")
			assert(door ~= nil and sw ~= nil, "Door and Switch must exist")
			local mech = sw:GetComponent("Script::SwitchMechanism")
			assert(mech ~= nil, "SwitchMechanism component proxy must exist")
			mech.TargetDoor = door
			mech.SwitchIndex = 3
			mech.OpenHeight = 6.25
			mech.TriggerDelay = 0.40
			mech.LiftDuration = 0.75
			mech.IsActivated = true
			mech.ActiveColor = vec3.new(0.25, 0.75, 0.95)

			local refBack = mech.TargetDoor
			assert(refBack ~= nil and refBack:IsValid(), "TargetDoor readback must be a live Entity")
			assert(refBack:GetID() == door:GetID(), "TargetDoor Entity ID must match Door")
		)luau", "Test3_BindAndReadBack");

		const fs::path tempRoot = MakeTempRoot("roundtrip");
		TempDirGuard cleanup { tempRoot };
		const fs::path wlevelPath = tempRoot / "scenes" / "RoundTripShowcase.wlevel";

		Level::LevelPackage savePkg;
		savePkg.CaptureFromScene(*srcScene, "RoundTripShowcase", 64);
		std::string saveError;
		CHECK(savePkg.Save(wlevelPath, &saveError));
		CHECK(fs::is_regular_file(wlevelPath));

		Level::LevelPackage loadPkg;
		std::string loadError;
		CHECK(loadPkg.Load(wlevelPath, &loadError));
		Ref<Scene> loadedScene = loadPkg.Instantiate(context);
		CHECK(loadedScene != nullptr);
		CHECK(loadedScene->GetWorldSettings().LevelScript == "scripts/levels/ScriptingShowcase.luau");

		ScriptEngine::SetActiveScene(loadedScene.get());
		RUN_LUA_OK(R"luau(
			local door = ecs:FindByTag("Door")
			local sw = ecs:FindByTag("Switch")
			assert(door ~= nil and sw ~= nil, "Reloaded Door and Switch must exist")
			local mech = sw:GetComponent("SwitchMechanism")
			assert(mech ~= nil, "Reloaded Switch must retain SwitchMechanism")
			assert(mech.TargetDoor ~= nil and mech.TargetDoor:IsValid(), "Reloaded TargetDoor must resolve")
			assert(mech.TargetDoor:GetID() == door:GetID(), "Reloaded TargetDoor must point to reloaded Door")
			assert(mech.TargetDoor:GetName() == "Door", "Reloaded TargetDoor name must match")
			assert(mech.SwitchIndex == 3, "SwitchIndex mismatch")
			assert(math.abs(mech.OpenHeight - 6.25) < 1e-3, "OpenHeight mismatch")
			assert(math.abs(mech.TriggerDelay - 0.40) < 1e-3, "TriggerDelay mismatch")
			assert(math.abs(mech.LiftDuration - 0.75) < 1e-3, "LiftDuration mismatch")
			assert(mech.IsActivated == true, "IsActivated mismatch")
			assert(math.abs(mech.ActiveColor.x - 0.25) < 1e-3
				and math.abs(mech.ActiveColor.y - 0.75) < 1e-3
				and math.abs(mech.ActiveColor.z - 0.95) < 1e-3, "ActiveColor mismatch")
		)luau", "Test3_ReloadVerify");

		Ref<Scene> copiedScene = CreateRef<Scene>(context);
		Scene::CopyScene(srcScene, copiedScene);
		CHECK(copiedScene->GetWorldSettings().LevelScript == "scripts/levels/ScriptingShowcase.luau");

		ScriptEngine::SetActiveScene(copiedScene.get());
		RUN_LUA_OK(R"luau(
			local door = ecs:FindByTag("Door")
			local sw = ecs:FindByTag("Switch")
			assert(door ~= nil and sw ~= nil, "Copied Door and Switch must exist")
			local mech = sw:GetComponent("Script::SwitchMechanism")
			assert(mech ~= nil, "Copied Switch must retain SwitchMechanism")
			assert(mech.TargetDoor ~= nil and mech.TargetDoor:GetID() == door:GetID(),
				"Copied TargetDoor must resolve to copied Door")
			assert(mech.SwitchIndex == 3 and mech.IsActivated == true, "Copied fields mismatch")
		)luau", "Test3_CopySceneVerify");

		ScriptEngine::SetActiveScene(nullptr);
		ScriptComponentRegistry::UnregisterAll(context);
	}

	// =========================================================================
	// Test 4: task.* coroutines, Entity:StartTask destroy cancel, multi-entity BT,
	//         and real ScriptingShowcase.wlevel end-to-end physics/geometry invariants
	// =========================================================================
	void Test4CoroutinesBehaviorTreeAndRealShowcaseLevel()
	{
		{
			WorldContext context;
			Scene scene(context);
			ScriptEngine::SetActiveScene(&scene);
			ScriptEngine::ClearScriptErrors();
			ScriptTaskScheduler::Reset();

			Entity owned = Entity::CreateEntity(&scene, "TaskOwner");
			owned.AddComponent<TransformComponent>();

			RUN_LUA_OK(R"luau(
				TASK_LOG = {
					spawnStarted = false,
					spawnFinished = false,
					deferRan = false,
					delayRan = false,
					eventOk = false,
					eventMsg = "",
					eventCode = 0,
					timeoutOk = true,
					timeoutDone = false,
					cancelledRan = false,
					ownerTicks = 0,
				}

				task.spawn(function()
					TASK_LOG.spawnStarted = true
					task.wait(0.05)
					TASK_LOG.spawnFinished = true
				end)
				assert(TASK_LOG.spawnStarted == true and TASK_LOG.spawnFinished == false,
					"task.spawn must execute immediately up to first yield")

				task.defer(function()
					TASK_LOG.deferRan = true
				end)
				assert(TASK_LOG.deferRan == false, "task.defer must wait until next scheduler tick")

				task.delay(0.08, function()
					TASK_LOG.delayRan = true
				end)

				task.spawn(function()
					local ok, msg, code = task.waitForEvent("TaskWake", 1.0)
					TASK_LOG.eventOk = ok
					TASK_LOG.eventMsg = tostring(msg)
					TASK_LOG.eventCode = tonumber(code) or 0
				end)

				task.spawn(function()
					local ok = task.waitForEvent("TaskNeverFires", 0.05)
					TASK_LOG.timeoutOk = ok
					TASK_LOG.timeoutDone = true
				end)

				local cancelledHandle = task.delay(0.04, function()
					TASK_LOG.cancelledRan = true
				end)
				assert(task.cancel(cancelledHandle) == true, "task.cancel must return true for live handle")

				local ownerEnt = ecs:FindByTag("TaskOwner")
				ownerEnt:StartTask(function(selfEnt)
					while selfEnt:IsValid() do
						TASK_LOG.ownerTicks += 1
						task.wait(0.02)
					end
				end)
			)luau", "Test4A_CoroutinesStart");

			scene.OnUpdateRuntime(Timestep(0.02f));
			RUN_LUA_OK(R"luau(
				assert(TASK_LOG.deferRan == true, "task.defer must run on first tick")
				assert(TASK_LOG.delayRan == false, "task.delay(0.08) must not fire at 0.02s")
				assert(TASK_LOG.ownerTicks >= 1, "Entity:StartTask must have started")
				events.emit("TaskWake", "woke_up", 77)
			)luau", "Test4A_AfterFirstTick");

			for (int step = 0; step < 6; ++step)
				scene.OnUpdateRuntime(Timestep(0.02f));

			RUN_LUA_OK(R"luau(
				assert(TASK_LOG.spawnFinished == true, "task.wait(0.05) must resume and finish")
				assert(TASK_LOG.delayRan == true, "task.delay(0.08) must run")
				assert(TASK_LOG.eventOk == true and TASK_LOG.eventMsg == "woke_up" and TASK_LOG.eventCode == 77,
					"task.waitForEvent must receive true + forwarded args")
				assert(TASK_LOG.timeoutDone == true and TASK_LOG.timeoutOk == false,
					"task.waitForEvent timeout must resume with false")
				assert(TASK_LOG.cancelledRan == false, "cancelled task must never run")

				TASK_LOG.ticksBeforeDestroy = TASK_LOG.ownerTicks
				ecs:DestroyEntity(ecs:FindByTag("TaskOwner"))
			)luau", "Test4A_AfterTimersAndDestroy");

			scene.FlushStructuralChanges();
			for (int step = 0; step < 5; ++step)
				scene.OnUpdateRuntime(Timestep(0.02f));

			CHECK(ScriptTaskScheduler::ActiveTaskCount() == 0);
			CHECK(ScriptEngine::GetScriptErrorCount() == 0);
			RUN_LUA_OK(R"luau(
				assert(TASK_LOG.ownerTicks == TASK_LOG.ticksBeforeDestroy,
					"Entity:StartTask must auto-cancel after owner entity destruction")
			)luau", "Test4A_OwnerTaskCancelled");

			ScriptEngine::GetState().ClearGlobal("TASK_LOG");
			ScriptEngine::SetActiveScene(nullptr);
		}

		const fs::path exampleAssets = ExampleAssetsDirectory();
		AssetRootGuard exampleRootGuard(exampleAssets);
		{
			WorldContext context;
			Scene scene(context);
			ScriptEngine::SetActiveScene(&scene);
			ScriptEngine::ClearScriptErrors();

			Gameplay::BehaviorTreeAsset btAsset;
			{
				Gameplay::BehaviorTreeNodeDesc seqNode;
				seqNode.Id = 1;
				seqNode.ParentId = 0;
				seqNode.Kind = Gameplay::BehaviorTreeNodeKind::Sequence;
				seqNode.Title = "ScriptedMoveSequence";
				btAsset.Nodes().push_back(seqNode);

				Gameplay::BehaviorTreeNodeDesc condNode;
				condNode.Id = 2;
				condNode.ParentId = 1;
				condNode.Kind = Gameplay::BehaviorTreeNodeKind::Condition;
				condNode.Title = "CheckTargetValid";
				condNode.ConditionType = "ScriptCondition";
				condNode.StringParam = "SampleCustomCondition.luau";
				btAsset.Nodes().push_back(condNode);

				Gameplay::BehaviorTreeNodeDesc actNode;
				actNode.Id = 3;
				actNode.ParentId = 1;
				actNode.Kind = Gameplay::BehaviorTreeNodeKind::Action;
				actNode.Title = "MoveAndHeal";
				actNode.ActionType = "ScriptAction";
				actNode.StringParam = "SampleCustomAction.luau";
				btAsset.Nodes().push_back(actNode);
			}

			std::shared_ptr<Gameplay::BehaviorNode> sharedTree = btAsset.InstantiateTree();
			CHECK(sharedTree != nullptr);

			Entity arenaOrigin = Entity::CreateEntity(&scene, "ArenaOrigin");
			arenaOrigin.AddComponent<TransformComponent>();

			Entity targetA = Entity::CreateEntity(&scene, "TargetA");
			targetA.AddComponent<TransformComponent>(glm::vec3(4.0f, 0.0f, 0.0f));
			auto& targetAHealth = targetA.AddComponent<HealthComponent>();
			targetAHealth.CurrentHealth = 100.0f;
			targetAHealth.MaxHealth = 100.0f;

			Entity targetB = Entity::CreateEntity(&scene, "TargetB");
			targetB.AddComponent<TransformComponent>(glm::vec3(0.0f, 0.0f, 2.0f));
			auto& targetBHealth = targetB.AddComponent<HealthComponent>();
			targetBHealth.CurrentHealth = 100.0f;
			targetBHealth.MaxHealth = 100.0f;

			Entity agentA = Entity::CreateEntity(&scene, "BtAgentA");
			agentA.AddComponent<TransformComponent>(glm::vec3(0.0f, 0.0f, 0.0f));
			auto& healthA = agentA.AddComponent<HealthComponent>();
			healthA.CurrentHealth = 60.0f;
			healthA.MaxHealth = 100.0f;
			auto& btA = agentA.AddComponent<BehaviorTreeComponent>();
			btA.TargetEntity = static_cast<uint32_t>(static_cast<entt::entity>(targetA));
			btA.BlackboardTargetPos = glm::vec3(4.0f, 0.0f, 0.0f);

			Entity agentB = Entity::CreateEntity(&scene, "BtAgentB");
			agentB.AddComponent<TransformComponent>(glm::vec3(0.0f, 0.0f, 6.0f));
			auto& healthB = agentB.AddComponent<HealthComponent>();
			healthB.CurrentHealth = 70.0f;
			healthB.MaxHealth = 100.0f;
			auto& btB = agentB.AddComponent<BehaviorTreeComponent>();
			btB.TargetEntity = static_cast<uint32_t>(static_cast<entt::entity>(targetB));
			btB.BlackboardTargetPos = glm::vec3(0.0f, 0.0f, 2.0f);

			Gameplay::Blackboard boardA;
			boardA.RegisterKey("MoveTargetPos", Gameplay::BlackboardKeyType::Vector3, glm::vec3(4.0f, 0.0f, 0.0f));
			boardA.RegisterKey("MoveSpeed", Gameplay::BlackboardKeyType::Float, 4.0f);
			boardA.RegisterKey("ArrivalTolerance", Gameplay::BlackboardKeyType::Float, 0.25f);
			boardA.RegisterKey("MaxDistance", Gameplay::BlackboardKeyType::Float, 20.0f);

			Gameplay::Blackboard boardB;
			boardB.RegisterKey("MoveTargetPos", Gameplay::BlackboardKeyType::Vector3, glm::vec3(0.0f, 0.0f, 2.0f));
			boardB.RegisterKey("MoveSpeed", Gameplay::BlackboardKeyType::Float, 4.0f);
			boardB.RegisterKey("ArrivalTolerance", Gameplay::BlackboardKeyType::Float, 0.25f);
			boardB.RegisterKey("MaxDistance", Gameplay::BlackboardKeyType::Float, 20.0f);

			float prevDistA = glm::distance(agentA.GetComponent<TransformComponent>().Location, glm::vec3(4.0f, 0.0f, 0.0f));
			float prevDistB = glm::distance(agentB.GetComponent<TransformComponent>().Location, glm::vec3(0.0f, 0.0f, 2.0f));
			bool doneA = false;
			bool doneB = false;

			for (int tickIdx = 0; tickIdx < 90 && (!doneA || !doneB); ++tickIdx)
			{
				constexpr float kDt = 1.0f / 60.0f;
				if (!doneA)
				{
					Gameplay::BehaviorContext ctxA(scene, agentA, btA, boardA, kDt);
					const Gameplay::NodeStatus stA = sharedTree->Tick(ctxA);
					CHECK(stA != Gameplay::NodeStatus::Failure);
					const float distA = glm::distance(agentA.GetComponent<TransformComponent>().Location, glm::vec3(4.0f, 0.0f, 0.0f));
					CHECK(distA <= prevDistA + 1e-4f);
					if (stA == Gameplay::NodeStatus::Running)
						CHECK(distA < prevDistA);
					prevDistA = distA;
					if (stA == Gameplay::NodeStatus::Success)
						doneA = true;
				}
				if (!doneB)
				{
					Gameplay::BehaviorContext ctxB(scene, agentB, btB, boardB, kDt);
					const Gameplay::NodeStatus stB = sharedTree->Tick(ctxB);
					CHECK(stB != Gameplay::NodeStatus::Failure);
					const float distB = glm::distance(agentB.GetComponent<TransformComponent>().Location, glm::vec3(0.0f, 0.0f, 2.0f));
					CHECK(distB <= prevDistB + 1e-4f);
					if (stB == Gameplay::NodeStatus::Running)
						CHECK(distB < prevDistB);
					prevDistB = distB;
					if (stB == Gameplay::NodeStatus::Success)
						doneB = true;
				}
			}

			CHECK(doneA && doneB);
			CHECK(prevDistA <= 0.25f + 1e-3f);
			CHECK(prevDistB <= 0.25f + 1e-3f);
			CHECK(agentA.GetComponent<HealthComponent>().CurrentHealth > 60.0f);
			CHECK(agentB.GetComponent<HealthComponent>().CurrentHealth > 70.0f);
			CHECK(btA.StateMachineState == 0 && btB.StateMachineState == 0);
			CHECK(ScriptEngine::GetScriptErrorCount() == 0);

			Gameplay::BehaviorContext shutA(scene, agentA, btA, boardA, 0.0f);
			Gameplay::BehaviorContext shutB(scene, agentB, btB, boardB, 0.0f);
			sharedTree->Shutdown(shutA);
			sharedTree->Shutdown(shutB);
			ScriptEngine::SetActiveScene(nullptr);
		}

		{
			WorldContext context;
			std::vector<std::string> compDiags;
			const std::size_t compCount = ScriptComponentRegistry::SyncProjectComponents(
				context, exampleAssets / "scripts" / "components", &compDiags);
			CHECK(compDiags.empty());
			CHECK(compCount >= 2);

			const fs::path showcaseWlevel = exampleAssets / "scenes" / "ScriptingShowcase.wlevel";
			CHECK(fs::is_regular_file(showcaseWlevel));

			Level::LevelPackage pkg;
			std::string loadErr;
			CHECK(pkg.Load(showcaseWlevel, &loadErr));
			Ref<Scene> showcaseScene = pkg.Instantiate(context);
			CHECK(showcaseScene != nullptr);
			CHECK(showcaseScene->GetWorldSettings().LevelScript == "scripts/levels/ScriptingShowcase.luau");

			Entity doorGate = showcaseScene->GetEntityByUUID(995000000000000004ull);
			Entity encounterDirector = showcaseScene->GetEntityByUUID(995000000000000007ull);
			Entity guardianAlpha = showcaseScene->GetEntityByUUID(995000000000000010ull);
			Entity guardianBeta = showcaseScene->GetEntityByUUID(995000000000000011ull);
			CHECK(doorGate.IsValid() && encounterDirector.IsValid() && guardianAlpha.IsValid() && guardianBeta.IsValid());

			const float initialGateY = doorGate.GetComponent<TransformComponent>().Location.y;
			CHECK(NearlyEqual(initialGateY, 1.5f, 0.01f));

			const glm::vec3 initialAlphaPos = guardianAlpha.GetComponent<TransformComponent>().Location;
			const glm::vec3 initialBetaPos = guardianBeta.GetComponent<TransformComponent>().Location;

			ScriptEngine::ClearScriptErrors();
			showcaseScene->OnRuntimeStart();

			RUN_LUA_OK(R"luau(
				events.emit("ShowcaseActivateSwitch", 1)
				events.emit("ShowcaseActivateSwitch", 2)
			)luau", "Test4C_TriggerBothSwitches");

			float previousY = initialGateY;
			bool observedIntermediateLift = false;
			constexpr float kStepDt = 1.0f / 60.0f;
			for (int frame = 0; frame < 90; ++frame)
			{
				showcaseScene->OnUpdateRuntime(Timestep(kStepDt));
				const float currentY = doorGate.GetComponent<TransformComponent>().Location.y;
				CHECK(currentY >= previousY - 1e-4f);
				if (currentY > initialGateY + 0.1f && currentY < (initialGateY + 4.2f) - 0.1f)
					observedIntermediateLift = true;
				previousY = currentY;
			}

			const float finalGateY = doorGate.GetComponent<TransformComponent>().Location.y;
			CHECK(observedIntermediateLift);
			CHECK(std::fabs(finalGateY - (1.5f + 4.2f)) < 0.01f);

			const Schema::TypeSchema* spawnerSchema = context.Schemas().Find("Script::EncounterSpawner");
			CHECK(spawnerSchema != nullptr && spawnerSchema->Storage != nullptr);
			CHECK(encounterDirector.HasComponent(spawnerSchema->Storage->ComponentId));
			const Schema::FieldSchema* activeField = FindSchemaField(*spawnerSchema, "EncounterActive");
			CHECK(activeField != nullptr);
			const Schema::Value activeVal = Schema::ReadSchemaField(
				*activeField, encounterDirector.GetComponent(spawnerSchema->Storage->ComponentId));
			const bool* activeFlag = std::get_if<bool>(&activeVal);
			CHECK(activeFlag != nullptr && *activeFlag == true);

			for (int frame = 0; frame < 15; ++frame)
				showcaseScene->OnUpdateRuntime(Timestep(kStepDt));
			const float movedAlpha = glm::distance(guardianAlpha.GetComponent<TransformComponent>().Location, initialAlphaPos);
			const float movedBeta = glm::distance(guardianBeta.GetComponent<TransformComponent>().Location, initialBetaPos);
			CHECK(movedAlpha > 0.05f);
			CHECK(movedBeta > 0.05f);

			CHECK(ScriptEngine::GetScriptErrorCount() == 0);

			showcaseScene->OnRuntimeStop();
			ScriptEngine::SetActiveScene(nullptr);
			ScriptComponentRegistry::UnregisterAll(context);
		}
	}
}

int main()
{
	try
	{
		World::Log::Init();
		World::ScriptEngine::Init();

		const std::pair<const char*, void(*)()> suite[] = {
			{ "Test 1: Native LUA_TVECTOR immutability & Query:Iter(512)", Test1NativeVectorImmutabilityAndQueryIter },
			{ "Test 2: ScriptScope 5x hot reload zero leak & RequireLib cascade", Test2ScriptScopeHotReloadZeroLeakAndCascade },
			{ "Test 3: ScriptComponentRegistry <=64B POD, Entity UUID round-trip & CopyScene", Test3ScriptComponentPodRoundTripAndCopyScene },
			{ "Test 4: task.* coroutines, multi-entity BT & real ScriptingShowcase.wlevel", Test4CoroutinesBehaviorTreeAndRealShowcaseLevel },
		};

		int failures = 0;
		for (const auto& [name, fn] : suite)
		{
			try
			{
				fn();
				std::printf("[PASS] %s\n", name);
			}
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

		World::ScriptEngine::Shutdown();
		if (failures == 0)
		{
			std::printf("World.ScriptOverhaul: all 4 test groups passed\n");
			return 0;
		}
		std::fprintf(stderr, "World.ScriptOverhaul: %d test group(s) failed\n", failures);
		return 1;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.ScriptOverhaul setup failed: %s\n", error.what());
		if (World::ScriptEngine::IsInitialized())
			World::ScriptEngine::Shutdown();
		return 1;
	}
	catch (...)
	{
		std::fprintf(stderr, "World.ScriptOverhaul setup failed: unknown exception\n");
		if (World::ScriptEngine::IsInitialized())
			World::ScriptEngine::Shutdown();
		return 1;
	}
}
