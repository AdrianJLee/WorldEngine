#include "World/Gameplay/Framework/SmartObjectSystem.h"
#include "World/Gameplay/Framework/BehaviorTree.h"
#include "World/Gameplay/Framework/BehaviorTreeSystem.h"
#include "World/Gameplay/Framework/DamageSystem.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Core/Log.h"
#include "World/Core/WorldContext.h"

#include <cassert>
#include <iostream>
#include <memory>

using namespace World;
using namespace World::Gameplay;

static void TestSmartObjectClaimUseRelease()
{
	WorldContext context;
	Scene scene(context);

	Entity bench = Entity::CreateEntity(&scene, "ParkBench");
	auto& so = bench.AddComponent<SmartObjectComponent>();
	so.SlotOffset = glm::vec3(0.0f, 0.5f, 0.0f);
	so.CooldownDuration = 2.0f;

	Entity npc1 = Entity::CreateEntity(&scene, "NPC1");
	Entity npc2 = Entity::CreateEntity(&scene, "NPC2");

	bool claimed1 = SmartObjectSystem::ClaimSlot(scene, (entt::entity)bench, (entt::entity)npc1);
	assert(claimed1);
	assert(so.SlotState == SmartObjectSlotState::Claimed);
	assert(so.ClaimedByEntity == (uint32_t)(entt::entity)npc1);

	bool claimed2 = SmartObjectSystem::ClaimSlot(scene, (entt::entity)bench, (entt::entity)npc2);
	assert(!claimed2);

	bool used1 = SmartObjectSystem::UseSlot(scene, (entt::entity)bench, (entt::entity)npc1);
	assert(used1);
	assert(so.SlotState == SmartObjectSlotState::InUse);

	bool released = SmartObjectSystem::ReleaseSlot(scene, (entt::entity)bench);
	assert(released);
	assert(so.SlotState == SmartObjectSlotState::Cooldown);
	assert(so.CooldownTimer == 2.0f);

	SmartObjectSystem::Update(scene, 2.1f);
	assert(so.SlotState == SmartObjectSlotState::Available);
	assert(so.CooldownTimer == 0.0f);

	std::cout << "[PASS] TestSmartObjectClaimUseRelease\n";
}

static void TestSmartObjectWithBehaviorTreeAndFSM()
{
	WorldContext context;
	Scene scene(context);

	Entity agent = Entity::CreateEntity(&scene, "NpcDoctor");
	auto& agentTr = agent.AddComponent<TransformComponent>();
	agentTr.Location = glm::vec3(0.0f, 0.0f, 0.0f);
	auto& agentHealth = agent.AddComponent<HealthComponent>();
	agentHealth.CurrentHealth = 100.0f;
	agentHealth.MaxHealth = 100.0f;
	agentHealth.InvulnerableDuration = 0.0f;

	auto& agentBt = agent.AddComponent<BehaviorTreeComponent>();
	agentBt.TreeAssetId = 1;
	agentBt.Enabled = 1;
	agentBt.StateMachineState = 0; // 0 = Patrol
	agentBt.TargetEntity = 0;

	Entity station = Entity::CreateEntity(&scene, "HealthStation");
	auto& stationTr = station.AddComponent<TransformComponent>();
	stationTr.Location = glm::vec3(10.0f, 0.0f, 0.0f);
	auto& stationSo = station.AddComponent<SmartObjectComponent>();
	stationSo.SlotOffset = glm::vec3(0.0f, 0.0f, 1.0f);
	stationSo.CooldownDuration = 2.0f;
	stationSo.ActivityTag = 1; // 1 = Medical/Healing

	//           [Selector (Root)]
	//              /        \
	//   [Sequence (Emergency)]  [Action (Patrol)]
	//     /       |       \
	// [Cond]   [Action]  [Action]
	// (HP<50) (Claim)   (Use&Heal)

	auto rootSelector = std::make_shared<SelectorNode>();

	auto healSequence = std::make_shared<SequenceNode>();
	healSequence->AddChild(std::make_shared<ConditionNode>([](BehaviorContext& ctx) {
		return ctx.Self.GetComponent<HealthComponent>().CurrentHealth < 50.0f;
	}));
	healSequence->AddChild(std::make_shared<ActionNode>([](BehaviorContext& ctx) {
		auto& tr = ctx.Self.GetComponent<TransformComponent>();
		entt::entity targetSo = SmartObjectSystem::FindNearestAvailableSlot(ctx.CurrentScene, tr.Location, 1, 50.0f);
		if (targetSo == entt::null)
			return NodeStatus::Failure;

		bool claimed = SmartObjectSystem::ClaimSlot(ctx.CurrentScene, targetSo, (entt::entity)ctx.Self);
		if (claimed)
		{
			ctx.Component.StateMachineState = 1; // 1 = Seek
			ctx.Component.TargetEntity = static_cast<uint32_t>(targetSo);
			ctx.Component.BlackboardTargetPos = SmartObjectSystem::GetSlotWorldPosition(ctx.CurrentScene, targetSo);
			return NodeStatus::Success;
		}
		return NodeStatus::Failure;
	}));
	healSequence->AddChild(std::make_shared<ActionNode>([](BehaviorContext& ctx) {
		if (ctx.Component.TargetEntity == 0)
			return NodeStatus::Failure;

		entt::entity targetSo = static_cast<entt::entity>(ctx.Component.TargetEntity);
		auto& tr = ctx.Self.GetComponent<TransformComponent>();
		auto& health = ctx.Self.GetComponent<HealthComponent>();

		tr.Location = ctx.Component.BlackboardTargetPos;

		bool used = SmartObjectSystem::UseSlot(ctx.CurrentScene, targetSo, (entt::entity)ctx.Self);
		if (used)
		{
			ctx.Component.StateMachineState = 2; // 2 = Use
			DamageSystem::Heal(health, 60.0f);
			ctx.Component.BlackboardValue += 1.0f;

			SmartObjectSystem::ReleaseSlot(ctx.CurrentScene, targetSo);
			ctx.Component.StateMachineState = 3; // 3 = CooldownExit
			ctx.Component.TargetEntity = 0;
			return NodeStatus::Success;
		}
		return NodeStatus::Failure;
	}));

	auto patrolAction = std::make_shared<ActionNode>([](BehaviorContext& ctx) {
		ctx.Component.StateMachineState = 0; // 0 = Patrol
		auto& tr = ctx.Self.GetComponent<TransformComponent>();
		tr.Location += glm::vec3(0.5f, 0.0f, 0.0f);
		return NodeStatus::Success;
	});

	rootSelector->AddChild(healSequence);
	rootSelector->AddChild(patrolAction);

	BehaviorTreeRunner aiRunner(rootSelector);
	BehaviorContext ctx{ scene, agent, agent.GetComponent<BehaviorTreeComponent>(), 0.016f };

	aiRunner.Tick(ctx);
	assert(agent.GetComponent<BehaviorTreeComponent>().StateMachineState == 0); // 0 = Patrol
	assert(agent.GetComponent<BehaviorTreeComponent>().Status == BehaviorStatus::Success);
	assert(stationSo.SlotState == SmartObjectSlotState::Available);
	assert(agentTr.Location.x == 0.5f);

	DamageEvent dmg;
	dmg.Target = (entt::entity)agent;
	dmg.Amount = 70.0f;
	dmg.Flags = DamageFlags::IgnoreArmor;
	DamageSystem::ApplyDamage(scene, dmg);
	assert(agentHealth.CurrentHealth == 30.0f);

	aiRunner.Tick(ctx);
	assert(agentHealth.CurrentHealth == 90.0f);
	assert(agentTr.Location.x == 10.0f && agentTr.Location.z == 1.0f);
	assert(stationSo.SlotState == SmartObjectSlotState::Cooldown);
	assert(agent.GetComponent<BehaviorTreeComponent>().StateMachineState == 3); // 3 = CooldownExit
	assert(agent.GetComponent<BehaviorTreeComponent>().TargetEntity == 0);
	assert(agent.GetComponent<BehaviorTreeComponent>().Status == BehaviorStatus::Success);
	assert(agent.GetComponent<BehaviorTreeComponent>().BlackboardValue == 1.0f);

	aiRunner.Tick(ctx);
	assert(agent.GetComponent<BehaviorTreeComponent>().StateMachineState == 0); // 0 = Patrol
	assert(agentTr.Location.x == 10.5f);
	assert(agent.GetComponent<BehaviorTreeComponent>().Status == BehaviorStatus::Success);

	Entity anotherNpc = Entity::CreateEntity(&scene, "AnotherNpc");
	bool claimWhileCooldown = SmartObjectSystem::ClaimSlot(scene, (entt::entity)station, (entt::entity)anotherNpc);
	assert(!claimWhileCooldown);

	SmartObjectSystem::Update(scene, 2.1f);
	assert(stationSo.SlotState == SmartObjectSlotState::Available);

	std::cout << "[PASS] TestSmartObjectWithBehaviorTreeAndFSM\n";
}

static void TestSmartObjectDefaultBehaviorTreeAndFrameSystem()
{
	WorldContext context;
	Scene scene(context);

	auto tree = BehaviorTreeSystem::GetTree(1);
	assert(tree != nullptr);

	Entity station = Entity::CreateEntity(&scene, "HealthStation");
	auto& stationTr = station.AddComponent<TransformComponent>();
	stationTr.Location = glm::vec3(0.0f, 0.0f, 0.0f);
	auto& stationSo = station.AddComponent<SmartObjectComponent>();
	stationSo.SlotOffset = glm::vec3(0.0f, 0.0f, 0.0f);
	stationSo.CooldownDuration = 2.0f;
	stationSo.ActivityTag = 1;

	Entity agent = Entity::CreateEntity(&scene, "AIAgent");
	auto& agentTr = agent.AddComponent<TransformComponent>();
	agentTr.Location = glm::vec3(0.0f, 0.0f, 0.0f);
	auto& agentHealth = agent.AddComponent<HealthComponent>();
	agentHealth.CurrentHealth = 30.0f;
	agentHealth.MaxHealth = 100.0f;

	auto& agentBt = agent.AddComponent<BehaviorTreeComponent>();
	agentBt.TreeAssetId = 1;
	agentBt.Enabled = 1;
	agentBt.StateMachineState = 0;

	BehaviorTreeSystem::Update(scene, 0.016f);

	
assert(agentBt.StateMachineState >= 1);

	assert(stationSo.SlotState == SmartObjectSlotState::Claimed || stationSo.SlotState == SmartObjectSlotState::InUse);

	for (int i = 0; i < 70; ++i)
	{
		BehaviorTreeSystem::Update(scene, 0.016f);
	}

	assert(agentHealth.CurrentHealth >= 90.0f);
	assert(stationSo.SlotState == SmartObjectSlotState::Cooldown);

	scene.EnsureDefaultFrameSystems();
	scene.OnFixedUpdate(2.1f);
	assert(stationSo.SlotState == SmartObjectSlotState::Available);

	std::cout << "[PASS] TestSmartObjectDefaultBehaviorTreeAndFrameSystem\n";
}

int main()
{
	Log::Init();
	std::cout << "Running WorldSmartObjectTests...\n";

	std::cout << "--- Running SO 1 ---" << std::endl; TestSmartObjectClaimUseRelease();
	std::cout << "--- Running SO 2 ---" << std::endl; TestSmartObjectWithBehaviorTreeAndFSM();
	std::cout << "--- Running SO 3 ---" << std::endl; TestSmartObjectDefaultBehaviorTreeAndFrameSystem();
	std::cout << "All SO passed!" << std::endl;
	return 0;
}