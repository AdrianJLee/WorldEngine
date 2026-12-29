#include "wldpch.h"
#include "World/Gameplay/Framework/BehaviorTreeSystem.h"
#include "World/Gameplay/Framework/BehaviorTreeAsset.h"
#include "World/Gameplay/Framework/Blackboard.h"
#include "World/Gameplay/Framework/SmartObjectSystem.h"
#include "World/Gameplay/Framework/DamageSystem.h"
#include "World/Scene/Scene.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Components.h"
#include "World/Utils/Paths.h"
#include "World/Core/Log.h"
#include <atomic>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <cmath>

namespace World::Gameplay
{
	namespace
	{
		std::mutex s_TreeRegistryMutex;
		std::unordered_map<uint32_t, std::shared_ptr<BehaviorNode>> s_TreeRegistry;
		std::unordered_map<std::string, std::shared_ptr<BehaviorNode>> s_PathTreeRegistry;

		struct EntityRunnerRecord
		{
			uint32_t TreeAssetId = 0;
			bool AwaitingRegistration = false;
			PathId TreePath;
			PathId BlackboardPath;
			std::shared_ptr<BehaviorTreeRunner> Runner;
			std::shared_ptr<Blackboard> Board;
			BehaviorTreeSystem::ExecutionInfo Info;
		};
		// Runtime state belongs to a scene, including generation-bearing entity handles.
		struct SceneTrees
		{
			uint64_t Generation = 0;
			std::unordered_map<entt::entity, EntityRunnerRecord> Records;
		};
		std::atomic<uint64_t> s_Generation { 1 };

		std::filesystem::path ResolveTreeAsset(std::string logical)
		{
			if (logical.rfind("assets/", 0) == 0) logical.erase(0, 7);
			const bool engine = logical.rfind("engine/", 0) == 0;
			if (engine) logical.erase(0, 7);
			const auto rel = std::filesystem::u8path(logical).lexically_normal();
			if (rel.empty() || rel.has_root_path() || *rel.begin() == "..") return {};
			return (engine ? Paths::EngineContentRoot() : Paths::AssetRoot()) / rel;
		}

		std::shared_ptr<BehaviorNode> BuildDefaultDemoTree()
		{
			BehaviorTreeAsset asset;
			asset.SetDefaultTemplate();
			return asset.InstantiateTree();
		}
	}

	void BehaviorTreeSystem::RegisterTree(uint32_t assetId, std::shared_ptr<BehaviorNode> root)
	{
		std::lock_guard<std::mutex> lock(s_TreeRegistryMutex);
		s_TreeRegistry[assetId] = std::move(root);
	}

	void BehaviorTreeSystem::UnregisterTree(uint32_t assetId)
	{
		std::lock_guard<std::mutex> lock(s_TreeRegistryMutex);
		s_TreeRegistry.erase(assetId);
	}

	std::shared_ptr<BehaviorNode> BehaviorTreeSystem::GetTree(uint32_t assetId)
	{
		std::lock_guard<std::mutex> lock(s_TreeRegistryMutex);
		auto it = s_TreeRegistry.find(assetId);
		if (it != s_TreeRegistry.end())
			return it->second;

		if (assetId == 1)
		{
			auto tree = BuildDefaultDemoTree();
			s_TreeRegistry[1] = tree;
			return tree;
		}

		return nullptr;
	}

	void BehaviorTreeSystem::ClearTrees()
	{
		std::lock_guard<std::mutex> lock(s_TreeRegistryMutex);
		s_TreeRegistry.clear();
		s_PathTreeRegistry.clear();
		++s_Generation;
		BlackboardRegistry::Get().Clear();
	}

	void BehaviorTreeSystem::ClearEntityRunners()
	{
		std::lock_guard<std::mutex> lock(s_TreeRegistryMutex);
		++s_Generation;
		BlackboardRegistry::Get().Clear();
	}

	std::shared_ptr<BehaviorNode> BehaviorTreeSystem::GetOrCreateTree(const std::string& assetPath)
	{
		if (assetPath.empty())
			return nullptr;

		std::lock_guard<std::mutex> lock(s_TreeRegistryMutex);
		auto it = s_PathTreeRegistry.find(assetPath);
		if (it != s_PathTreeRegistry.end())
			return it->second;

		if (assetPath == "1" || assetPath == "default")
		{
			auto itId = s_TreeRegistry.find(1);
			if (itId != s_TreeRegistry.end())
			{
				s_PathTreeRegistry[assetPath] = itId->second;
				return itId->second;
			}
			auto tree = BuildDefaultDemoTree();
			s_TreeRegistry[1] = tree;
			s_PathTreeRegistry[assetPath] = tree;
			return tree;
		}

		BehaviorTreeAsset asset;
		std::string error;
		if (asset.LoadFromFile(assetPath, &error))
		{
			auto tree = asset.InstantiateTree();
			if (tree)
			{
				s_PathTreeRegistry[assetPath] = tree;
				uint32_t hashId = static_cast<uint32_t>(std::hash<std::string>{}(assetPath));
				if (hashId == 0) hashId = 1;
				s_TreeRegistry[hashId] = tree;
				return tree;
			}
		}

		return nullptr;
	}

	BehaviorTreeSystem::ExecutionInfo BehaviorTreeSystem::Inspect(const Scene& scene, entt::entity entity)
	{
		const auto* trees = scene.GetRegistry().ctx().find<SceneTrees>();
		if (!trees || trees->Generation != s_Generation.load()) return {};
		const auto it = trees->Records.find(entity);
		if (it == trees->Records.end() || !scene.GetRegistry().valid(entity)) return {};
		const auto* bt = scene.GetRegistry().try_get<BehaviorTreeComponent>(entity);
		if (!bt || !bt->Enabled) return {};
		auto info = it->second.Info;
		if (bt->AbortRequested)
		{
			info.Status = BehaviorStatus::Inactive;
			info.RunningNode = 0;
		}
		return info;
	}

	void BehaviorTreeSystem::Stop(Scene& scene)
	{
		auto& registry = const_cast<entt::registry&>(std::as_const(scene).GetRegistry());
		auto* trees = registry.ctx().find<SceneTrees>();
		if (!trees) return;
		for (auto& [handle, record] : trees->Records)
		{
			if (registry.valid(handle) && registry.all_of<BehaviorTreeComponent>(handle) && record.Runner && record.Board)
			{
				auto& bt = registry.get<BehaviorTreeComponent>(handle);
				BehaviorContext ctx{ scene, Entity(&scene, handle), bt, *record.Board };
				record.Runner->Shutdown(ctx);
				bt.Status = BehaviorStatus::Inactive;
				bt.ClearPath();
			}
			const auto raw = static_cast<uint32_t>(handle);
			BlackboardRegistry::Get().RemoveBlackboard(scene, raw);
		}
		registry.ctx().erase<SceneTrees>();
	}

	void BehaviorTreeSystem::Update(Scene& scene, float dt)
	{
		auto& registry = const_cast<entt::registry&>(std::as_const(scene).GetRegistry());
		auto* trees = registry.ctx().find<SceneTrees>();
		const auto generation = s_Generation.load();
		if (trees && trees->Generation != generation) { Stop(scene); trees = nullptr; }
		if (!trees)
		{
			trees = &registry.ctx().emplace<SceneTrees>();
			trees->Generation = generation;
		}
		auto& records = trees->Records;
		for (auto it = records.begin(); it != records.end();)
		{
			if (registry.valid(it->first) && registry.all_of<BehaviorTreeComponent, TransformComponent>(it->first))
			{
				++it;
				continue;
			}
			const auto raw = static_cast<uint32_t>(it->first);
			BlackboardRegistry::Get().RemoveBlackboard(scene, raw);
			it = records.erase(it);
		}
		auto view = registry.view<TransformComponent, BehaviorTreeComponent>();
		for (auto entityHandle : view)
		{
			auto& bt = view.get<BehaviorTreeComponent>(entityHandle);
			Entity entity(&scene, entityHandle);
			const uint32_t entityRaw = static_cast<uint32_t>(entityHandle);
			const auto* binding = registry.try_get<BehaviorTreeBindingComponent>(entityHandle);
			const PathId path = binding ? binding->Tree.Path : PathId{};
			const PathId boardPath = binding ? binding->Blackboard.Path : PathId{};
			auto it = records.find(entityHandle);
			if (it != records.end() && (!bt.Enabled || it->second.TreePath != path ||
				it->second.BlackboardPath != boardPath || it->second.TreeAssetId != bt.TreeAssetId ||
				(it->second.AwaitingRegistration && GetTree(bt.TreeAssetId))))
			{
				auto& old = it->second;
				if (old.Runner && old.Board)
				{
					BehaviorContext oldCtx{ scene, entity, bt, *old.Board, dt };
					old.Runner->Shutdown(oldCtx);
				}
				BlackboardRegistry::Get().RemoveBlackboard(scene, entityRaw);
				records.erase(it);
				it = records.end();
				bt.ClearPath();
				bt.Status = BehaviorStatus::Inactive;
			}
			if (!bt.Enabled) continue;

			if (it == records.end())
			{
				auto& entry = records[entityHandle];
				entry.TreeAssetId = bt.TreeAssetId;
				entry.TreePath = path;
				entry.BlackboardPath = boardPath;
				auto& info = entry.Info;
				std::shared_ptr<BehaviorNode> root;
				BehaviorTreeAsset asset;
				if (path.IsValid())
				{
					info.TreePath = StringPool::Get().PathOf(path);
					const auto file = ResolveTreeAsset(info.TreePath);
					if (file.empty() || !asset.LoadFromFile(file.string(), &info.Error))
						info.Error = info.TreePath + " · " + info.Error;
					else
					{
						root = asset.InstantiateTree();
						if (!root) info.Error = "Invalid tree: " + info.TreePath;
					}
				}
				else
				{
					root = bt.TreeAssetId == 1 ? BuildDefaultDemoTree() : GetTree(bt.TreeAssetId);
					entry.AwaitingRegistration = !root;
					if (!root) info.Error = "Unregistered tree #" + std::to_string(bt.TreeAssetId);
				}

				if (root && (path.IsValid() || boardPath.IsValid()))
				{
					const auto external = boardPath.IsValid() ? StringPool::Get().PathOf(boardPath) : asset.GetBlackboardAssetPath();
					if (!external.empty())
					{
						BlackboardAsset definition;
						const auto file = ResolveTreeAsset(external);
						if (file.empty() || !definition.LoadFromFile(file.string(), &info.Error))
							info.Error = external + " · " + info.Error;
						else entry.Board = definition.Instantiate();
					}
					else entry.Board = asset.InstantiateBlackboard();
					if (!entry.Board && info.Error.empty()) info.Error = "Invalid blackboard: " + info.TreePath;
				}
				if (root && info.Error.empty())
					entry.Board = BlackboardRegistry::Get().BindBlackboard(scene, entityRaw, entry.Board);
				if (!root || !entry.Board)
				{
					bt.Status = BehaviorStatus::Inactive;
					bt.ClearPath();
					if (Log::GetCoreLogger()) WLD_CORE_WARN("[behavior-tree] {}", info.Error);
					continue;
				}
				auto& initial = *entry.Board;
				initial.RegisterKey("TargetPos", BlackboardKeyType::Vector3, bt.BlackboardTargetPos);
				initial.RegisterKey("TargetEntity", BlackboardKeyType::Entity, bt.TargetEntity);
				initial.RegisterKey("Value", BlackboardKeyType::Float, bt.BlackboardValue);
				initial.RegisterKey("Tag", BlackboardKeyType::Int32, static_cast<int32_t>(bt.BlackboardTag));
				if (path.IsValid() || boardPath.IsValid())
				{
					bt.BlackboardTargetPos = initial.Get<glm::vec3>("TargetPos", bt.BlackboardTargetPos);
					bt.TargetEntity = initial.Get<uint32_t>("TargetEntity", bt.TargetEntity);
					bt.BlackboardValue = initial.Get<float>("Value", bt.BlackboardValue);
					bt.BlackboardTag = static_cast<uint32_t>(initial.Get<int32_t>("Tag", static_cast<int32_t>(bt.BlackboardTag)));
				}
				entry.Runner = std::make_shared<BehaviorTreeRunner>(std::move(root));
				BehaviorContext initCtx{ scene, entity, bt, initial, dt };
				entry.Runner->Init(initCtx);
				info.Loaded = true;
				it = records.find(entityHandle);
			}
			auto& record = it->second;
			auto& runner = record.Runner;
			auto& board = record.Board;
			if (!runner || !board) continue;
			float prevVal = bt.BlackboardValue;
			glm::vec3 prevPos = bt.BlackboardTargetPos;
			uint32_t prevTag = bt.BlackboardTag;

			BehaviorContext ctx{ scene, entity, bt, *board, dt, 0 };
			record.Info.RunningNode = 0;
			ctx.RunningNode = &record.Info.RunningNode;
			const auto result = runner->Tick(ctx);
			// Gameplay systems may also write Component.Status later this frame.
			// The debugger describes this runner's last completed evaluation.
			record.Info.Status = result == NodeStatus::Running ? BehaviorStatus::Running :
				result == NodeStatus::Success ? BehaviorStatus::Success : BehaviorStatus::Failure;
			if (result != NodeStatus::Running) record.Info.RunningNode = 0;

			if (bt.BlackboardValue != prevVal)
				board->Set("Value", bt.BlackboardValue);
			else if (board->HasKey("Value"))
				bt.BlackboardValue = board->Get<float>("Value", bt.BlackboardValue);

			if (bt.BlackboardTargetPos != prevPos)
				board->Set("TargetPos", bt.BlackboardTargetPos);
			else if (board->HasKey("TargetPos"))
				bt.BlackboardTargetPos = board->Get<glm::vec3>("TargetPos", bt.BlackboardTargetPos);

			if (bt.BlackboardTag != prevTag)
				board->Set("Tag", static_cast<int32_t>(bt.BlackboardTag));
			else if (board->HasKey("Tag"))
				bt.BlackboardTag = static_cast<uint32_t>(board->Get<int32_t>("Tag", static_cast<int32_t>(bt.BlackboardTag)));

			if (board->HasKey("TargetEntity"))
				bt.TargetEntity = board->Get<uint32_t>("TargetEntity", bt.TargetEntity);
		}
	}
}