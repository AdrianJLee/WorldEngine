#include "EditorLayer_Internal.h"
#include "World/Core/StringPool.h"

namespace World
{

using namespace EditorLayerDetail;


	//
void EditorLayer::OpenPrefab(const std::string& logicalPath){
		if (logicalPath.empty())
			return;
		RequestAction([this, logicalPath]() { DoOpenPrefab(logicalPath); });
	}


void EditorLayer::OpenPrefabWindow(const std::string& logicalPath){
		if (logicalPath.empty())
			return;
		std::string message;
		if (!m_Shell.OpenPrefabWindowChecked(logicalPath, &message))
			WLD_CORE_WARN("[prefab] window opened for unreadable asset '{0}': {1}", logicalPath, message);
	}


void EditorLayer::DoOpenPrefab(const std::string& logicalPath){
		const std::filesystem::path absolute = World::Paths::AssetRoot() / logicalPath;
		if (!IsEditingPrefab())
		{
			m_SceneBeforePrefab = m_Document.GetPath();
			m_HadSceneBeforePrefab = m_Document.HasPath();
		}
		if (!m_Document.LoadFromFile(absolute))
		{
			ShowError(m_Document.GetLastError());
			return;
		}
		m_PrefabEditLogical = logicalPath;
		SetSceneState(SceneState::Edit);
		UpdateSceneContext(m_Document.GetScene());
		RebaselineExternalSceneWatch();
		WLD_CORE_INFO("[prefab] editing '{0}' (save writes back to the asset)", logicalPath);
	}


bool EditorLayer::SavePrefab(){
		if (!IsEditingPrefab())
			return false;
		const std::filesystem::path absolute = World::Paths::AssetRoot() / m_PrefabEditLogical;
		if (!m_Document.SaveTo(absolute))
		{
			ShowError(m_Document.GetLastError());
			WLD_CORE_WARN("[prefab] save failed: {0}", m_Document.GetLastError());
			return false;
		}
		WLD_CORE_INFO("[prefab] saved '{0}'", m_PrefabEditLogical);
		return true;
	}


void EditorLayer::ClosePrefab(){
		if (!IsEditingPrefab())
			return;
		const std::string logical = m_PrefabEditLogical;
		const std::filesystem::path previous = m_SceneBeforePrefab;
		const bool hadPrevious = m_HadSceneBeforePrefab;
		m_PrefabEditLogical.clear();
		m_SceneBeforePrefab.clear();
		m_HadSceneBeforePrefab = false;
		WLD_CORE_INFO("[prefab] leaving prefab edit session '{0}'", logical);
		if (hadPrevious && !previous.empty())
			DoOpenScene(previous);
		else
			DoNewScene();
	}


bool EditorLayer::InstantiatePrefabAsset(const std::string& logicalPath, std::string* message){
		if (!m_ActiveScene || logicalPath.empty())
		{
			if (message) *message = "no active scene";
			return false;
		}
		if (m_SceneState != SceneState::Edit)
		{
			if (message)
				*message = "预制体只能在编辑态实例化(Play/Simulate 下请先退出)";
			return false;
		}
		const std::filesystem::path absolute = World::Paths::AssetRoot() / logicalPath;
		const Gameplay::PrefabInstanceResult result =
			Gameplay::InstantiateFromFile(absolute, *m_ActiveScene, entt::null);
		if (!result.IsValid())
		{
			if (message) *message = "prefab instantiate failed: " + logicalPath;
			return false;
		}
		m_ActiveScene->AddPrefabInstance(logicalPath, static_cast<entt::entity>(result.Root));
		m_SelectedEntity = result.Root;
		MarkDocumentDirty();
		if (message)
			*message = "已实例化 " + std::to_string(result.EntityCount) + " 个实体: " + logicalPath;
		return true;
	}

namespace EditorLayerDetail
{
uint32_t CountPrefabSubtreeEntities(const Scene& scene, entt::entity root){
			const entt::registry& registry = scene.GetRegistry();
			if (!registry.valid(root))
				return 0;
			std::vector<entt::entity> pending { root };
			std::unordered_set<uint32_t> seen;
			uint32_t count = 0;
			constexpr uint32_t kMaxEntities = 200000;
			while (!pending.empty() && count < kMaxEntities)
			{
				const entt::entity current = pending.back();
				pending.pop_back();
				if (!registry.valid(current) || !seen.insert(static_cast<uint32_t>(current)).second)
					continue;
				++count;
				for (const entt::entity child : Hierarchy::ChildrenOf(registry, current))
					pending.push_back(child);
			}
			return count;
		}


entt::entity OwningPrefabInstanceRoot(const Scene& scene, entt::entity entity){
			constexpr int kMaxAncestorDepth = 64;
			entt::entity current = entity;
			for (int depth = 0; depth < kMaxAncestorDepth && current != entt::null; ++depth)
			{
				if (scene.FindPrefabInstance(current))
					return current;
				const entt::registry& registry = scene.GetRegistry();
				if (!registry.valid(current))
					break;
				const auto* hierarchy = registry.try_get<HierarchyComponent>(current);
				if (!hierarchy || hierarchy->Parent == entt::null || !registry.valid(hierarchy->Parent))
					break;
				current = hierarchy->Parent;
			}
			return entt::null;
		}

}

	//
bool EditorLayer::CreatePrefabFromSelection(Entity root, const std::string& logicalPath, bool overwrite, std::string* message, PrefabCreateResult* result){
		if (message) message->clear();
		if (m_SceneState != SceneState::Edit)
		{
			if (message) *message = "预制体只能在编辑态创建(Play/Simulate 下请先退出)";
			return false;
		}
		if (!m_ActiveScene || !root.IsValid() || root.GetScene() != m_ActiveScene.get())
		{
			if (message) *message = "没有可导出的实体(先在层级面板里选中一个实体)";
			return false;
		}

		std::string logical = logicalPath;
		std::replace(logical.begin(), logical.end(), '\\', '/');
		while (!logical.empty() && logical.front() == '/')
			logical.erase(logical.begin());
		if (logical.empty())
		{
			if (message) *message = "缺少目标路径(如 prefabs/MyCube.wprefab)";
			return false;
		}
		auto lowered = [](std::string text)
		{
			std::transform(text.begin(), text.end(), text.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return text;
		};
		constexpr size_t kPrefabSuffixLength = 8;   // ".wprefab"
		const std::string loweredLogical = lowered(logical);
		if (loweredLogical.size() < kPrefabSuffixLength
			|| loweredLogical.compare(loweredLogical.size() - kPrefabSuffixLength, kPrefabSuffixLength, ".wprefab") != 0)
			logical += ".wprefab";

		for (size_t start = 0; start <= logical.size();)
		{
			const size_t slash = logical.find('/', start);
			const std::string part = logical.substr(start,
				slash == std::string::npos ? std::string::npos : slash - start);
			if (part.empty() || part == "." || part == "..")
			{
				if (message) *message = "非法路径: " + logicalPath + "(不许空目录段 / \"..\")";
				return false;
			}
			if (slash == std::string::npos)
				break;
			start = slash + 1;
		}
		for (const char ch : logical)
		{
			if (ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|')
			{
				if (message) *message = "非法路径: 不能包含 : * ? \" < > | — " + logicalPath;
				return false;
			}
		}

		const std::filesystem::path absolute = World::Paths::AssetRoot() / std::filesystem::path(logical);
		std::error_code existsError;
		const bool exists = std::filesystem::exists(absolute, existsError);
		if (exists && !overwrite)
		{
			if (message) *message = "目标已存在: " + logical + "(未覆盖;需要覆盖请显式确认)";
			return false;
		}
		if (!absolute.parent_path().empty())
		{
			std::error_code dirError;
			std::filesystem::create_directories(absolute.parent_path(), dirError);
			if (!std::filesystem::is_directory(absolute.parent_path()))
			{
				if (message) *message = "目录创建失败: " + absolute.parent_path().generic_string()
					+ (dirError ? (" (" + dirError.message() + ")") : std::string());
				return false;
			}
		}

		std::string saveError;
		if (!Gameplay::SaveFromScene(*m_ActiveScene, root, absolute, &saveError))
		{
			if (message) *message = saveError.empty() ? ("写盘失败: " + logical) : saveError;
			WLD_CORE_WARN("[prefab] create failed: {0} ({1})", logical, saveError);
			return false;
		}
		const uint32_t entityCount = CountPrefabSubtreeEntities(*m_ActiveScene, static_cast<entt::entity>(root));
		WLD_CORE_INFO("[prefab] created {0} ({1} entities)", logical, entityCount);
		m_WuiContext.RecordOp("prefab", exists ? "overwrite" : "create", logical,
			std::to_string(entityCount));

		m_Shell.SelectContentAsset(logical, "create-prefab");
		std::string openMessage;
		if (!m_Shell.OpenPrefabWindowChecked(logical, &openMessage))
			WLD_CORE_WARN("[prefab] created '{0}' but its asset window could not read it back: {1}",
				logical, openMessage);
		if (result)
		{
			result->LogicalPath = logical;
			result->EntityCount = entityCount;
			result->Overwrote = exists;
		}
		if (message)
			*message = "已创建 " + logical + " (" + std::to_string(entityCount) + " entities)";
		return true;
	}


	//
bool EditorLayer::AssignMaterialToEntity(Entity entity, const std::string& logicalPath, std::string* message, std::string* outPreviousPath){
		if (message)
			message->clear();
		if (m_SceneState != SceneState::Edit)
		{
			if (message) *message = "材质只能在编辑态赋值(Play/Simulate 下场景只读)";
			return false;
		}
		if (!m_ActiveScene || !entity.IsValid() || entity.GetScene() != m_ActiveScene.get())
		{
			if (message) *message = "没有选中实体(先在层级面板里选中一个实体)";
			return false;
		}
		const entt::entity handle = static_cast<entt::entity>(entity);
		auto& registry = m_ActiveScene->GetRegistry();
		auto* mesh = registry.try_get<MeshRendererComponent>(handle);
		if (!mesh)
		{
			if (message) *message = "选中实体没有 MeshRenderer(材质只能赋给会渲染的实体)";
			return false;
		}
		const std::string normalized = MaterialLibrary::NormalizePath(logicalPath);
		const std::string previous = StringPool::Get().PathOf(mesh->Material.Path);
		const bool changed = previous != normalized;
		if (changed)
			MarkDocumentDirty();
		const auto* tag = registry.try_get<TagComponent>(handle);
		const std::string name = tag ? StringPool::Get().NameOf(tag->Tag) : std::string("(unnamed)");
		WLD_CORE_INFO("[material-ui] assign '{0}' -> entity {1} ('{2}'){3}", normalized,
			static_cast<uint32_t>(handle), name, changed ? "" : " (unchanged)");
		m_WuiContext.RecordOp("material", "assign", normalized, "entity=" + std::to_string(static_cast<uint32_t>(handle)));
		if (outPreviousPath)
			*outPreviousPath = previous;
		if (message)
			*message = (changed ? "已把 " : "已是 ")
				+ (normalized.empty() ? std::string("(none)") : normalized) + " → " + name;
		return true;
	}


bool EditorLayer::AssignMaterialToSelection(const std::string& logicalPath, Entity* outEntity, std::string* outPreviousPath, std::string* message){
		if (outEntity)
			*outEntity = Entity {};
		const Entity target = m_SelectedEntity;
		std::string previous;
		if (!AssignMaterialToEntity(target, logicalPath, message, &previous))
			return false;
		if (outEntity)
			*outEntity = target;
		if (outPreviousPath)
			*outPreviousPath = previous;
		return true;
	}


bool EditorLayer::PrefabInstanceInfo(Entity entity, std::string* sourcePath, size_t* overrideCount, Entity* root){
		if (!m_ActiveScene || !entity.IsValid() || entity.GetScene() != m_ActiveScene.get())
			return false;
		const entt::entity rootHandle = OwningPrefabInstanceRoot(
			*m_ActiveScene, static_cast<entt::entity>(entity));
		if (rootHandle == entt::null)
			return false;
		const Gameplay::PrefabInstanceRecord* record = m_ActiveScene->FindPrefabInstance(rootHandle);
		if (!record)
			return false;
		if (sourcePath)
			*sourcePath = record->PrefabPath;
		if (overrideCount)
			*overrideCount = Gameplay::GetOverrideCount(*record);
		if (root)
			*root = Entity(m_ActiveScene.get(), rootHandle);
		return true;
	}


bool EditorLayer::PrefabInstanceRevert(Entity root, std::string* message){
		if (m_SceneState != SceneState::Edit)
		{
			if (message) *message = "Play/Simulate 运行中:实例动作只读";
			return false;
		}
		Gameplay::PrefabInstanceRecord* record = m_ActiveScene && root.IsValid()
			? m_ActiveScene->FindPrefabInstance(static_cast<entt::entity>(root)) : nullptr;
		if (!record)
		{
			if (message) *message = "该实体不是 prefab 实例";
			return false;
		}
		if (!Gameplay::RevertInstance(*record, *m_ActiveScene))
		{
			if (message) *message = "回滚失败:来源资产读不到或结构已不匹配";
			return false;
		}
		MarkDocumentDirty();
		if (message) *message = "已回滚到资产";
		return true;
	}


bool EditorLayer::PrefabInstanceApply(Entity root, std::string* message){
		if (m_SceneState != SceneState::Edit)
		{
			if (message) *message = "Play/Simulate 运行中:实例动作只读";
			return false;
		}
		Gameplay::PrefabInstanceRecord* record = m_ActiveScene && root.IsValid()
			? m_ActiveScene->FindPrefabInstance(static_cast<entt::entity>(root)) : nullptr;
		if (!record)
		{
			if (message) *message = "该实体不是 prefab 实例";
			return false;
		}
		if (record->PrefabPath.empty())
		{
			if (message) *message = "来源资产路径为空,无法写回";
			return false;
		}
		const std::string sourcePath = record->PrefabPath;
		std::string error;
		if (!Gameplay::SaveFromScene(*m_ActiveScene, root, sourcePath, &error))
		{
			if (message) *message = "写回资产失败: " + error;
			return false;
		}
		Gameplay::ClearOverrides(*record);
		MarkDocumentDirty();
		if (message) *message = "已写回资产: " + sourcePath;
		return true;
	}


bool EditorLayer::PrefabInstanceUnpack(Entity root, std::string* message){
		if (m_SceneState != SceneState::Edit)
		{
			if (message) *message = "Play/Simulate 运行中:实例动作只读";
			return false;
		}
		const entt::entity handle = root.IsValid()
			? static_cast<entt::entity>(root) : entt::null;
		Gameplay::PrefabInstanceRecord* record = m_ActiveScene && handle != entt::null
			? m_ActiveScene->FindPrefabInstance(handle) : nullptr;
		if (!record)
		{
			if (message) *message = "该实体不是 prefab 实例";
			return false;
		}
		const std::string source = record->PrefabPath;
		if (!Gameplay::UnpackInstance(*record))
		{
			if (message) *message = "断开链接失败";
			return false;
		}
		m_ActiveScene->RemovePrefabInstance(handle);
		MarkDocumentDirty();
		if (message) *message = "已断开链接: " + source;
		return true;
	}

void EditorLayer::StartCookingAction(){
		const std::string target =
			World::FileDialogs::SelectFolder("Select the output folder for the game package");
		if (!target.empty())
			StartCooking(target);
	}


void EditorLayer::GenerateLuaStubsAction(){
		if (!IsCppModuleLoaded())
		{
			const std::string reason = Wui::Tr("notice.cppmodule.stub_blocked",
				"Lua stub generation is disabled while the C++ module (Game.dll) is not loaded; "
				"reload the module first, then generate the stubs");
			WLD_CORE_WARN("[Lua] {0}", reason);
			m_Shell.Notify(reason);
			return;
		}
		if (!ScriptEngine::GenerateLuaStubs())
			WLD_CORE_ERROR("Lua API stub generation failed; keeping the last valid declarations.");
	}

}
