#include "EditorLayer_Internal.h"
#include "World/Core/StringPool.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Scene/SceneSerializer.h"
#include "WUI/Panels/PrefabPanel.h"

namespace World
{

using namespace EditorLayerDetail;


namespace
{
	class AssignMaterialCommand final : public IEditorCommand
	{
	public:
		AssignMaterialCommand(Scene& scene, UUID id, bool skinned, AssetRef before, AssetRef after)
			: m_Scene(scene), m_Id(id), m_Skinned(skinned), m_Before(before), m_After(after)
		{
			auto entity = scene.GetEntityByUUID(id);
			if (auto* instance = scene.FindPrefabInstance(OwningPrefabInstanceRoot(scene, entity)))
			{
				const auto found = instance->Overrides.find(static_cast<uint32_t>(entity));
				m_WasOverride = found != instance->Overrides.end()
					&& std::find(found->second.begin(), found->second.end(), Field()) != found->second.end();
			}
		}
		std::string_view GetName() const override { return "Assign material"; }
		void Execute() override { Apply(m_After, true); }
		void Undo() override { Apply(m_Before, m_WasOverride); }
	private:
		const char* Field() const { return m_Skinned ? "SkinnedMeshRendererComponent.Material" : "MeshRendererComponent.Material"; }
		void Apply(AssetRef value, bool overridden)
		{
			auto entity = m_Scene.GetEntityByUUID(m_Id);
			if (!entity.IsValid()) return;
			if (m_Skinned && entity.HasComponent<SkinnedMeshRendererComponent>())
				entity.GetComponent<SkinnedMeshRendererComponent>().Material = value;
			else if (!m_Skinned && entity.HasComponent<MeshRendererComponent>())
				entity.GetComponent<MeshRendererComponent>().Material = value;
			else return;
			if (auto* instance = m_Scene.FindPrefabInstance(OwningPrefabInstanceRoot(m_Scene, entity)))
			{
				if (overridden) Gameplay::MarkOverride(*instance, entity, Field());
				else
				{
					const auto key = static_cast<uint32_t>(entity);
					auto& fields = instance->Overrides[key];
					fields.erase(std::remove(fields.begin(), fields.end(), Field()), fields.end());
					if (fields.empty()) instance->Overrides.erase(key);
				}
			}
		}
		Scene& m_Scene;
		UUID m_Id;
		bool m_Skinned;
		bool m_WasOverride = false;
		AssetRef m_Before, m_After;
	};
	// Redo the exact placed version, even when its source asset has since changed.
	class PlacePrefabCommand final : public IEditorCommand
	{
	public:
		PlacePrefabCommand(Scene& scene, entt::entity root) : m_Scene(&scene)
		{
			const auto& registry = scene.GetRegistry();
			if (const auto* link = registry.try_get<HierarchyComponent>(root); link && registry.valid(link->Parent))
				m_Parent = static_cast<uint64_t>(registry.get<UUIDComponent>(link->Parent).ID);
			std::vector<entt::entity> order;
			Gameplay::FlattenInstanceSubtree(scene.GetRegistry(), root, order);
			std::unordered_map<entt::entity, size_t> indices;
			for (const auto handle : order)
			{
				const auto* relation = scene.GetRegistry().try_get<HierarchyComponent>(handle);
				const auto parent = relation ? indices.find(relation->Parent) : indices.end();
				m_Parents.push_back(parent == indices.end() ? order.size() : parent->second);
				indices.emplace(handle, indices.size());
				const auto& id = scene.GetRegistry().get<UUIDComponent>(handle).ID;
				m_Ids.insert(static_cast<uint64_t>(id));
				std::string yaml;
				if (!SceneSerializer::SerializeEntityDocumentToYaml(Entity(&scene, handle), &yaml))
					throw std::runtime_error("Cannot record placement for undo.");
				m_Documents.push_back(std::move(yaml));
			}
		}

		std::string_view GetName() const override { return "Place prefab"; }
		void Execute() override
		{
			entt::entity parent = entt::null;
			if (m_Parent)
			{
				const auto target = m_Scene->GetEntityByUUID(m_Parent);
				if (!target.IsValid()) return;
				parent = target;
			}
			std::string error;
			std::vector<Entity> restored;
			const auto count = SceneSerializer::AppendEntityDocuments(*m_Scene, m_Documents, nullptr, &restored, &error);
			if (count != m_Documents.size())
			{
				for (auto entity : restored) Entity::DestroyEntity(m_Scene, entity);
				m_Scene->FlushStructuralChanges();
				WLD_CORE_ERROR("[prefab] Could not redo placement: {0}", error);
				return;
			}
			// EnTT handles can be recycled between undo and redo.
			for (size_t i = 0; i < restored.size(); ++i)
				if (restored[i].HasComponent<HierarchyComponent>())
					restored[i].GetComponent<HierarchyComponent>().Parent = m_Parents[i] < i
						? static_cast<entt::entity>(restored[m_Parents[i]]) : parent;
			SceneSerializer::FinalizeEntityImport(*m_Scene);
		}
		void Undo() override
		{
			auto& registry = m_Scene->GetRegistry();
			std::vector<entt::entity> placed;
			for (const auto handle : registry.view<UUIDComponent>())
				if (m_Ids.count(static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID)))
					placed.push_back(handle);
			for (const auto handle : placed)
			{
				m_Scene->RemovePrefabInstance(handle);
				Entity::DestroyEntity(m_Scene, Entity(m_Scene, handle));
			}
			m_Scene->FlushStructuralChanges();
		}
	private:
		Scene* m_Scene;
		uint64_t m_Parent = 0;
		std::unordered_set<uint64_t> m_Ids;
		std::vector<std::string> m_Documents;
		std::vector<size_t> m_Parents;
	};
}

void EditorLayer::OpenPrefab(const std::string& logicalPath){
		if (logicalPath.empty() || m_SceneState != SceneState::Edit || IsLoadingScene()) return;
		auto open = [this, logicalPath]() { DoOpenPrefab(logicalPath); };
		if (!ConfirmPendingFields(EditorShell::SceneEditKey(m_Document.GetScene().get()), false, open))
			open();
	}


void EditorLayer::OpenPrefabWindow(const std::string& logicalPath){
		if (logicalPath.empty())
			return;
		std::string message;
		if (!m_Shell.OpenPrefabWindowChecked(logicalPath, &message))
			WLD_CORE_WARN("[prefab] window opened for unreadable asset '{0}': {1}", logicalPath, message);
	}


void EditorLayer::DoOpenPrefab(const std::string& logicalPath){
		std::string logical = logicalPath;
		std::replace(logical.begin(), logical.end(), '\\', '/');
		if (IsEditingPrefab() && logical == m_PrefabEditLogical) return;
		if (Gameplay::ResolvePrefabPath(logical).empty() || m_SceneState != SceneState::Edit || IsLoadingScene()) return;
		const std::string panelId = "prefab:" + logical;
		m_Shell.EnsurePrefabPanelFromId(panelId);
		auto* target = m_Shell.PrefabPanelById(panelId);
		std::string error;
		if (!target || !target->ReloadNow(m_ActiveScene.get(), &error))
		{
			ShowError(error.empty() ? "Cannot open prefab: " + logical : error);
			return;
		}
		// Keep live Scene objects with the commands that hold their entity handles.
		if (IsEditingPrefab())
		{
			auto* current = m_Shell.PrefabPanelById("prefab:" + m_PrefabEditLogical);
			if (!current) return;
			current->EndFullEdit();
		}
		else
		{
			m_SuspendedSceneDocument = std::make_unique<EditorDocument>(std::move(m_Document));
			m_SuspendedSceneHistory = std::move(m_CommandHistory);
			m_SuspendedSceneSelection = m_SelectedEntity;
		}
		target->BeginFullEdit(m_Document, m_CommandHistory, m_SelectedEntity);
		m_PrefabEditLogical = logical;
		UpdateSceneContext(m_Document.GetScene());
		RebaselineExternalSceneWatch();
		// An attached asset window otherwise continues to cover the full editor.
		m_Shell.ActivatePanel("view");
		WLD_CORE_INFO("[prefab] Editing '{0}'", logical);
	}


bool EditorLayer::SavePrefab(){
		if (!IsEditingPrefab() || m_SceneState != SceneState::Edit) return false;
		if (m_Document.DiskChanged())
		{
			ReopenExternalScene();
			return false;
		}
		auto* panel = m_Shell.PrefabPanelById("prefab:" + m_PrefabEditLogical);
		std::string error;
		if (!panel || !panel->SaveToDisk(&error))
		{
			ShowError(error.empty() ? "Cannot save prefab: " + m_PrefabEditLogical : error);
			return false;
		}
		RebaselineExternalSceneWatch();
		return true;
	}


void EditorLayer::ClosePrefab(){
		if (!IsEditingPrefab() || !m_SuspendedSceneDocument || m_SceneState != SceneState::Edit) return;
		if (ConfirmPendingFields(EditorShell::SceneEditKey(m_Document.GetScene().get()), false,
			[this] { ClosePrefab(); })) return;
		auto* panel = m_Shell.PrefabPanelById("prefab:" + m_PrefabEditLogical);
		if (!panel) return;
		panel->EndFullEdit();
		m_Document = std::move(*m_SuspendedSceneDocument);
		m_SuspendedSceneDocument.reset();
		m_CommandHistory = std::move(m_SuspendedSceneHistory);
		m_SelectedEntity = m_SuspendedSceneSelection;
		m_SuspendedSceneSelection = {};
		m_PrefabEditLogical.clear();
		UpdateSceneContext(m_Document.GetScene());
		RebaselineExternalSceneWatch();
		m_ExternalSceneChanged = m_Document.DiskChanged();
	}


bool EditorLayer::InstantiatePrefabAsset(const std::string& logicalPath, std::string* message, uint64_t parentId){
		if (!m_ActiveScene || logicalPath.empty())
		{
			if (message) *message = "no active scene";
			return false;
		}
		if (m_SceneState != SceneState::Edit || IsLoadingScene())
		{
			if (message)
				*message = "Prefabs can only be instantiated in edit mode (exit Play/Simulate first)";
			return false;
		}
		const auto absolute = Gameplay::ResolvePrefabPath(logicalPath);
		std::error_code pathError;
		if (absolute.empty() || (IsEditingPrefab() && (std::filesystem::equivalent(
			absolute, Gameplay::ResolvePrefabPath(m_PrefabEditLogical), pathError) || pathError)))
		{
			if (message) *message = "Invalid or recursive prefab placement: " + logicalPath;
			return false;
		}
		entt::entity parent = entt::null;
		if (parentId)
		{
			const auto target = m_ActiveScene->GetEntityByUUID(parentId);
			if (!target.IsValid())
			{
				if (message) *message = "The placement target no longer exists.";
				return false;
			}
			parent = target;
		}
		Gameplay::PrefabInstanceResult result;
		try { result = Gameplay::InstantiateFromFile(absolute, *m_ActiveScene, parent); }
		catch (const std::exception& e) { if (message) *message = e.what(); return false; }
		if (!result.IsValid())
		{
			if (message) *message = "prefab instantiate failed: " + logicalPath;
			return false;
		}
		m_ActiveScene->AddPrefabInstance(logicalPath, static_cast<entt::entity>(result.Root));
		try
		{
			m_CommandHistory.Push(std::make_unique<PlacePrefabCommand>(*m_ActiveScene, static_cast<entt::entity>(result.Root)));
		}
		catch (const std::exception& e)
		{
			std::vector<entt::entity> subtree;
			Gameplay::FlattenInstanceSubtree(m_ActiveScene->GetRegistry(), static_cast<entt::entity>(result.Root), subtree);
			m_ActiveScene->RemovePrefabInstance(static_cast<entt::entity>(result.Root));
			for (auto handle : subtree) Entity::DestroyEntity(m_ActiveScene.get(), Entity(m_ActiveScene.get(), handle));
			m_ActiveScene->FlushStructuralChanges();
			if (message) *message = e.what();
			return false;
		}
		m_SelectedEntity = result.Root;
		MarkDocumentDirty();
		if (message)
			*message = "Instantiated " + std::to_string(result.EntityCount) + " entities: " + logicalPath;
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
			if (message) *message = "Prefabs can only be created in edit mode (exit Play/Simulate first)";
			return false;
		}
		if (!m_ActiveScene || !root.IsValid() || root.GetScene() != m_ActiveScene.get())
		{
			if (message) *message = "No entity to export (select an entity in the Hierarchy first)";
			return false;
		}

		std::string logical = logicalPath;
		std::replace(logical.begin(), logical.end(), '\\', '/');
		while (!logical.empty() && logical.front() == '/')
			logical.erase(logical.begin());
		if (logical.empty())
		{
			if (message) *message = "Missing target path (e.g. prefabs/MyCube.wprefab)";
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
				if (message) *message = "Invalid path: " + logicalPath + "(empty segments and \"..\" are not allowed)";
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
				if (message) *message = "Invalid path: cannot contain : * ? \" < > | - " + logicalPath;
				return false;
			}
		}

		const auto absolute = Gameplay::ResolvePrefabPath(logical);
		if (absolute.empty() || m_Shell.HasAssetDraft(logical) || (IsEditingPrefab() && logical == m_PrefabEditLogical))
		{
			if (message) *message = Wui::GetLanguage().rfind("zh", 0) == 0
				? "目标不可写或有未处理的预制体草稿，请另存或先处理草稿。" : "Invalid target or open prefab draft. Resolve the draft or choose another name.";
			return false;
		}
		const auto version = Level::LevelPackage::DiskVersion(absolute);
		std::error_code existsError;
		const bool exists = std::filesystem::exists(absolute, existsError);
		if (existsError || version == "unreadable" || exists != (version != "missing"))
		{
			if (message) *message = "Cannot verify prefab path: " + logical;
			return false;
		}
		if (exists && !overwrite)
		{
			if (message) *message = "Target already exists: " + logical + "(not overwritten; confirm explicitly to overwrite)";
			return false;
		}
		if (!absolute.parent_path().empty())
		{
			std::error_code dirError;
			std::filesystem::create_directories(absolute.parent_path(), dirError);
			if (!std::filesystem::is_directory(absolute.parent_path()))
			{
				if (message) *message = "Failed to create directory: " + absolute.parent_path().generic_string()
					+ (dirError ? (" (" + dirError.message() + ")") : std::string());
				return false;
			}
		}

		std::string saveError;
		if (!Gameplay::SaveFromScene(*m_ActiveScene, root, absolute, &saveError, version))
		{
			if (message) *message = saveError.empty() ? ("Write failed: " + logical) : saveError;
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
			*message = "Created " + logical + " (" + std::to_string(entityCount) + " entities)";
		return true;
	}


	//
bool EditorLayer::AssignMaterialToEntity(Entity entity, const std::string& logicalPath, std::string* message, std::string* outPreviousPath){
		if (message)
			message->clear();
		if (m_SceneState != SceneState::Edit)
		{
			if (message) *message = "Materials can only be assigned in edit mode (scene is read-only during Play/Simulate)";
			return false;
		}
		if (!m_ActiveScene || !entity.IsValid() || entity.GetScene() != m_ActiveScene.get())
		{
			if (message) *message = "No entity selected (select an entity in the Hierarchy first)";
			return false;
		}
		const entt::entity handle = static_cast<entt::entity>(entity);
		auto& registry = m_ActiveScene->GetRegistry();
		auto* mesh = registry.try_get<MeshRendererComponent>(handle);
		auto* skin = registry.try_get<SkinnedMeshRendererComponent>(handle);
		const auto* uuid = registry.try_get<UUIDComponent>(handle);
		if ((!mesh && !skin) || !uuid || (mesh && skin))
		{
			if (message) *message = mesh && skin
				? Wui::Tr("material.assign.choose_renderer", "Choose the target renderer in Properties.")
				: Wui::Tr("material.assign.no_renderer", "Select an object with a mesh renderer.");
			return false;
		}
		const std::string normalized = MaterialLibrary::NormalizePath(logicalPath);
		auto& current = mesh ? mesh->Material : skin->Material;
		const std::string previous = StringPool::Get().PathOf(current.Path);
		AssetRef next {};
		if (!logicalPath.empty())
		{
			if (normalized.empty())
			{
				if (message) *message = Wui::Tr("material.assign.invalid", "Invalid material path.");
				return false;
			}
			auto saved = MaterialLibrary::Get().LoadIndependent(normalized, message);
			if (!saved) return false;
			next = AssetRef::FromPath(normalized);
			next.Identity = saved->Identity();
		}
		const bool changed = previous != normalized || (current.Identity.IsValid() && current.Identity != next.Identity);
		if (changed)
		{
			auto command = std::make_unique<AssignMaterialCommand>(*m_ActiveScene, uuid->ID, skin != nullptr, current, next);
			command->Execute();
			if (StringPool::Get().PathOf(current.Path) != normalized || current.Identity != next.Identity)
			{
				if (message) *message = Wui::Tr("material.local.failed", "Material slot changed. Check the binding.");
				return false;
			}
			m_CommandHistory.Push(std::move(command));
			MarkDocumentDirty();
		}
		const auto* tag = registry.try_get<TagComponent>(handle);
		const std::string name = tag ? StringPool::Get().NameOf(tag->Tag) : std::string("(unnamed)");
		WLD_CORE_INFO("[material-ui] assign '{0}' -> entity {1} ('{2}'){3}", normalized,
			static_cast<uint32_t>(handle), name, changed ? "" : " (unchanged)");
		m_WuiContext.RecordOp("material", "assign", normalized, "entity=" + std::to_string(static_cast<uint32_t>(handle)));
		if (outPreviousPath)
			*outPreviousPath = previous;
		if (message)
			*message = (changed ? "Assigned " : "Already ")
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
			if (message) *message = "Play/Simulate :";
			return false;
		}
		Gameplay::PrefabInstanceRecord* record = m_ActiveScene && root.IsValid() && root.GetScene() == m_ActiveScene.get()
			? m_ActiveScene->FindPrefabInstance(static_cast<entt::entity>(root)) : nullptr;
		if (!record)
		{
			if (message) *message = "prefab";
			return false;
		}
		if (!Gameplay::RevertInstance(*record, *m_ActiveScene))
		{
			if (message) *message = "Rollback failed: source asset unreadable or structure no longer matches";
			return false;
		}
		MarkDocumentDirty();
		if (message) *message = "Rolled back to the asset";
		return true;
	}


bool EditorLayer::PrefabInstanceApply(Entity root, std::string* message){
		if (m_SceneState != SceneState::Edit)
		{
			if (message) *message = "Play/Simulate :";
			return false;
		}
		Gameplay::PrefabInstanceRecord* record = m_ActiveScene && root.IsValid() && root.GetScene() == m_ActiveScene.get()
			? m_ActiveScene->FindPrefabInstance(static_cast<entt::entity>(root)) : nullptr;
		if (!record)
		{
			if (message) *message = "prefab";
			return false;
		}
		if (record->PrefabPath.empty())
		{
			if (message) *message = "Source asset path is empty; cannot write back";
			return false;
		}
		const std::string sourcePath = record->PrefabPath;
		std::string error;
		const auto absolute = Gameplay::ResolvePrefabPath(sourcePath);
		if (absolute.empty() || m_Shell.HasAssetDraft(sourcePath) || (IsEditingPrefab() && sourcePath == m_PrefabEditLogical))
		{
			if (message) *message = Wui::GetLanguage().rfind("zh", 0) == 0
				? "预制体目标无效或有未保存的草稿，请先保存或放弃草稿。" : "Invalid prefab target or unsaved draft. Save or discard the draft first.";
			return false;
		}
		const auto expected = Level::LevelPackage::DiskVersion(absolute);
		if (!Gameplay::SaveFromScene(*m_ActiveScene, root, absolute, &error, expected, true))
		{
			if (message) *message = "Failed to write back asset: " + error;
			return false;
		}
		Gameplay::ClearOverrides(*record);
		record->PropertyOverrides.clear();
		if (auto* panel = m_Shell.PrefabPanelById("prefab:" + sourcePath))
			panel->ReloadNow(m_ActiveScene.get());
		MarkDocumentDirty();
		if (message) *message = "Wrote back asset: " + sourcePath;
		return true;
	}


bool EditorLayer::PrefabInstanceUnpack(Entity root, std::string* message){
		if (m_SceneState != SceneState::Edit)
		{
			if (message) *message = "Play/Simulate :";
			return false;
		}
		const entt::entity handle = root.IsValid()
			? static_cast<entt::entity>(root) : entt::null;
		Gameplay::PrefabInstanceRecord* record = m_ActiveScene && handle != entt::null
			? m_ActiveScene->FindPrefabInstance(handle) : nullptr;
		if (!record)
		{
			if (message) *message = "prefab";
			return false;
		}
		const std::string source = record->PrefabPath;
		if (!Gameplay::UnpackInstance(*record))
		{
			if (message) *message = "Failed to unlink";
			return false;
		}
		m_ActiveScene->RemovePrefabInstance(handle);
		MarkDocumentDirty();
		if (message) *message = "Unlinked: " + source;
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
