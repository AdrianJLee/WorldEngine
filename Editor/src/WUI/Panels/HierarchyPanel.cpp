#include "wldpch.h"
#include "World/Core/StringPool.h"
#include "WUI/Panels/HierarchyPanel.h"
#include "WUI/Common/EditorAssetCatalog.h"

#include "World/Core/KeyCodes.h"
#include "World/Command/CommandHistory.h"
#include "World/Scene/SelectionFilter.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
#include "World/Asset/ProjectManifest.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiWidget.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/Widgets/WuiModal.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <functional>
#include <unordered_set>

namespace World
{
	namespace
	{
		constexpr float kPrefabMarkerSlot = 20.0f;

		void RegisterAccessNode(Wui::WuiId id, const char* kind, const Wui::WuiRect& rect,
			const std::string& label, const std::string& value, bool enabled = true,
			const std::string& tooltip = std::string(), bool interactive = false)
		{
			if (id == 0)
				return;
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Tooltip = tooltip;
			node.Rect = rect;
			node.Enabled = enabled;
			node.Interactive = interactive;
			Wui::WuiAccessibility::Get().Register(node);
		}

		std::string PrefabRowTooltip(const Gameplay::PrefabInstanceRecord& record, bool isRoot)
		{
			const std::string count = std::to_string(Gameplay::GetOverrideCount(record));
			return std::string(isRoot
					? Wui::Tr("panel.hierarchy.prefab.tooltip", "Prefab instance: ")
					: Wui::Tr("panel.hierarchy.prefab.member.tooltip", "Prefab instance subtree: "))
				+ record.PrefabPath
				+ " (" + count + ") "
				+ Wui::Tr("panel.hierarchy.prefab.overrides", "override(s)");
		}

		bool ModalActionButton(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect,
			const std::string& label, const std::string& tooltip, bool enabled, bool primary,
			const Wui::WuiTheme& theme)
		{
			const bool hovered = ctx.IsHovered(rect);
			const Wui::WuiColor fill = !enabled ? theme.PanelBg
				: (primary ? theme.Accent : (hovered ? theme.ButtonHover : theme.ButtonBg));
			Wui::PanelBackground(ctx, rect, fill, 3.0f);
			Wui::HighlightOutline(ctx, rect,
				enabled ? (hovered ? theme.Accent : theme.Border) : theme.Border, 3.0f, 1.0f);
			const Wui::WuiColor textColor = !enabled ? theme.TextDisabled
				: (primary ? theme.WindowBg : theme.Text);
			Wui::Label(ctx, { rect.X + 9.0f, rect.Y + (rect.H - 15.0f) * 0.5f }, label, textColor,
				15.0f);
			RegisterAccessNode(id, "button", rect, label, tooltip, enabled, tooltip, true);
			Wui::DrawFocusRing(ctx, rect, id, theme);
			ctx.RegisterFocusable(id, rect);
			if (hovered)
			{
				if (enabled)
					ctx.SetCursor(Wui::WuiCursor::Hand);
				if (!tooltip.empty())
					ctx.SetTooltip(tooltip);
			}
			return enabled && ctx.IsClicked(rect);
		}

		const Gameplay::PrefabInstanceRecord* OwningRecord(const Scene& scene, entt::entity entity)
		{
			constexpr int kMaxAncestorDepth = 64;
			entt::entity current = entity;
			for (int depth = 0; depth < kMaxAncestorDepth && current != entt::null; ++depth)
			{
				if (const auto* record = scene.FindPrefabInstance(current))
					return record;
				const entt::registry& registry = scene.GetRegistry();
				if (!registry.valid(current))
					break;
				const auto* hierarchy = registry.try_get<HierarchyComponent>(current);
				if (!hierarchy || hierarchy->Parent == entt::null || !registry.valid(hierarchy->Parent))
					break;
				current = hierarchy->Parent;
			}
			return nullptr;
		}
	}

	void HierarchyPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Ref<Scene> scene = host.GetActiveScene();
		if (!scene)
		{
			Label(ctx, { rect.X + 8, rect.Y + 8 }, "(no scene)", theme.TextMuted, 14.0f);
			return;
		}

		std::vector<Entity> entities;
		std::vector<uint32_t> depths;
		std::vector<uint8_t> prefabRoles;
		std::vector<std::string> prefabTips;
		const entt::registry& registry = static_cast<const Scene*>(scene.get())->GetRegistry();

		const auto labelOf = [&registry](entt::entity handle) -> std::string
		{
			std::string name = "Empty Entity";
			if (const auto* tag = registry.try_get<TagComponent>(handle))
			{
				const std::string& n = StringPool::Get().NameOf(tag->Tag);
				if (!n.empty())
					name = n;
			}
			if (registry.all_of<EditorOnlyComponent>(handle))
				name += " [EditorOnly]";
			return name;
		};
		std::vector<entt::entity> roots;
		for (auto handle : registry.view<UUIDComponent>())
		{
			const auto* hierarchy = registry.try_get<HierarchyComponent>(handle);
			if (!hierarchy || hierarchy->Parent == entt::null || !registry.valid(hierarchy->Parent))
				roots.push_back(handle);
		}
		auto byLabel = [&labelOf](entt::entity a, entt::entity b) { return labelOf(a) < labelOf(b); };
		std::sort(roots.begin(), roots.end(), byLabel);

		std::unordered_set<uint32_t> visited;
		std::function<void(entt::entity, uint32_t, const Gameplay::PrefabInstanceRecord*)> visit =
			[&](entt::entity handle, uint32_t depth, const Gameplay::PrefabInstanceRecord* enclosingRecord)
		{
			constexpr uint32_t kMaxDisplayDepth = 64;
			if (depth > kMaxDisplayDepth || !visited.insert(static_cast<uint32_t>(handle)).second)
				return;
			entities.push_back(Entity(scene.get(), handle));
			depths.push_back(depth);
			const Gameplay::PrefabInstanceRecord* ownRecord = scene->FindPrefabInstance(handle);
			const Gameplay::PrefabInstanceRecord* activeRecord = ownRecord ? ownRecord : enclosingRecord;
			prefabRoles.push_back(activeRecord ? (ownRecord ? 1 : 2) : 0);
			prefabTips.push_back(activeRecord ? PrefabRowTooltip(*activeRecord, ownRecord != nullptr)
				: std::string());

			if (!registry.any_of<HierarchyComponent>(handle))
				return;
			if (m_Collapsed.find(static_cast<uint32_t>(handle)) != m_Collapsed.end())
				return;
			for (const entt::entity child : Hierarchy::ChildrenOf(registry, handle))
				if (registry.valid(child))
					visit(child, depth + 1, activeRecord);
		};
		for (const entt::entity root : roots)
			visit(root, 0, nullptr);
		for (auto handle : registry.view<UUIDComponent>())
			if (visited.find(static_cast<uint32_t>(handle)) == visited.end())
			{
				entities.push_back(Entity(scene.get(), handle));
				depths.push_back(0);
				const Gameplay::PrefabInstanceRecord* record = scene->FindPrefabInstance(handle);
				prefabRoles.push_back(record ? 1 : 0);
				prefabTips.push_back(record ? PrefabRowTooltip(*record, true) : std::string());
			}

		std::string orderKey;
		for (size_t i = 0; i < entities.size(); ++i)
		{
			orderKey += std::to_string(depths[i]) + ":" + std::to_string(prefabRoles[i]) + ":"
				+ labelOf(entities[i]) + '\n';
		}

		if (!m_Root)
		{
			m_Root = std::make_shared<Wui::WuiBox>();
			m_Root->Direction = Wui::WuiDirection::Column;
			m_Scroll = std::make_shared<Wui::WuiScrollArea>();
			m_Root->Add(m_Scroll, { 0, 1e30f, 0, 1e30f, 1 });
		}

		bool rowsMatch = m_RowEntities.size() == entities.size();
		if (rowsMatch)
		{
			for (size_t i = 0; i < entities.size(); ++i)
				if (m_RowEntities[i] != entities[i])
				{
					rowsMatch = false;
					break;
				}
		}
		if (!rowsMatch || orderKey != m_LastOrderKey)
		{
			m_LastOrderKey = std::move(orderKey);
			m_Rows.clear();
			m_RowEntities = entities;
			auto content = std::make_shared<Wui::WuiBox>();
			for (Entity entity : entities)
			{
				auto row = std::make_shared<Wui::WuiListRow>();
				const size_t index = m_Rows.size();
				const uint32_t depth = index < depths.size() ? depths[index] : 0;
				const bool prefabRow = index < prefabRoles.size() && prefabRoles[index] != 0;
				row->Indent = static_cast<float>(depth) * 14.0f + (prefabRow ? kPrefabMarkerSlot : 0.0f);
				const bool hasChildren = !Hierarchy::ChildrenOf(registry, entity).empty();
				const bool collapsed = m_Collapsed.find(static_cast<uint32_t>(static_cast<entt::entity>(entity)))
					!= m_Collapsed.end();
				const uint32_t entLayer = SelectionFilter::ClassifyEntityLayer(entity, *scene);
				const bool isEntLocked = host.GetSelectionFilter().IsLayerLocked(entLayer);
				row->Text = std::string(hasChildren ? (collapsed ? "+ " : "- ") : "  ") + labelOf(entity) + (isEntLocked ? " [L]" : "");
				row->SetId(Wui::HashId(("hierarchy.row." + std::to_string(
					static_cast<uint32_t>(static_cast<entt::entity>(entity)))).c_str()));
				row->AccessValue = std::to_string(static_cast<uint32_t>(static_cast<entt::entity>(entity)));
				const std::string selectionHint = Wui::Tr("panel.hierarchy.row.tooltip",
					"Click to select this entity (shows in the Properties panel)");
				row->AccessTooltip = prefabRow && index < prefabTips.size() && !prefabTips[index].empty()
					? prefabTips[index] + " — " + selectionHint : selectionHint;
				if (isEntLocked)
					row->AccessTooltip = "[Locked] " + row->AccessTooltip;
				row->OnClick = [&host, entity]
				{
					if (std::getenv("WLD_TRACE_UI"))
					{
						const void* rowScene = entity.IsValid()
							? static_cast<const void*>(entity.GetScene()) : nullptr;
						WLD_CORE_INFO("[ui] hierarchy row clicked: handle={0} rowScene={1} activeScene={2}",
							static_cast<uint32_t>(static_cast<entt::entity>(entity)),
							rowScene,
							static_cast<const void*>(host.GetActiveScene().get()));
					}
					host.SetSelectedEntity(entity);
				};
				content->Add(row, { 0, 1e30f, 0, 22, 0 });
				m_Rows.push_back(row);
			}
			m_Scroll->Child = content;
			m_Root->Invalidate();
		}
		else
		{
			for (size_t i = 0; i < m_Rows.size(); ++i)
				m_Rows[i]->Selected = host.GetSelectedEntity() == m_RowEntities[i];
		}
		for (size_t i = 0; i < m_Rows.size() && i < prefabTips.size(); ++i)
			if (!prefabTips[i].empty())
				m_Rows[i]->AccessTooltip = prefabTips[i] + " — " + Wui::Tr("panel.hierarchy.row.tooltip",
					"Click to select this entity (shows in the Properties panel)");
		m_Scroll->ContentHeight = entities.size() * 22.0f + 8.0f;

		Wui::LayoutWidgetTree(m_Root, { rect.X + 4, rect.Y + 4, rect.W - 8, rect.H - 8 });
		Wui::WuiPaintContext paint(ctx);
		m_Root->Paint(paint);

		for (size_t i = 0; i < m_Rows.size() && i < prefabRoles.size(); ++i)
		{
			if (prefabRoles[i] == 0 || !m_Rows[i])
				continue;
			const Wui::WuiRect rowRect = m_Rows[i]->Rect();
			const float slotX = rowRect.X + 6.0f + (m_Rows[i]->Indent - kPrefabMarkerSlot);
			const std::string tip = i < prefabTips.size() ? prefabTips[i] : std::string();
			const uint32_t handle = static_cast<uint32_t>(static_cast<entt::entity>(m_RowEntities[i]));
			if (prefabRoles[i] == 1)
			{
				const Wui::WuiRect badge { slotX, rowRect.Y + 2.0f, 16.0f, 16.0f };
				Wui::Badge(ctx, badge, Wui::Tr("panel.hierarchy.prefab.badge", "PF"), theme.Accent,
					theme.TextBright, theme, 11.0f, true, badge.H * 0.5f);
				RegisterAccessNode(Wui::HashId(("hierarchy.prefab.badge." + std::to_string(handle)).c_str()),
					"prefab-badge", badge,
					Wui::Tr("panel.hierarchy.prefab.badge.label", "Prefab instance"), tip, true, tip, false);
			}
			else
			{
				const Wui::WuiRect dot { slotX + 5.5f, rowRect.Y + rowRect.H * 0.5f - 2.5f, 5.0f, 5.0f };
				Wui::PanelBackground(ctx, dot,
					Wui::WuiColor { theme.TextMuted.R, theme.TextMuted.G, theme.TextMuted.B, 0.55f },
					dot.H * 0.5f);
			}
			if (!tip.empty())
				Wui::Tooltip(ctx, rowRect, tip);
		}

		const bool hoveredPanel = ctx.IsHovered(rect);
		if (!Wui::WuiTextFocus::Get().Active() && hoveredPanel && ctx.WasKeyPressed(KeyCodes::Delete))
		{
			Entity selected = host.GetSelectedEntity();
			if (selected.IsValid() && selected.GetScene() == scene.get())
			{
				host.GetCommandHistory().PushAndExecute(
					std::make_unique<EntityDestroyCommand>(selected, "Destroy Entity"));
				host.SetSelectedEntity({});
				host.MarkDocumentDirty();
			}
		}

		if (entities.empty())
		{
			const Wui::WuiRect emptyRect { rect.X + 8.0f, rect.Y + 8.0f,
				std::max(0.0f, rect.W - 16.0f), std::max(0.0f, rect.H - 16.0f) };
			const bool createRequested = Wui::EmptyState(ctx, emptyRect, std::string(),
				Wui::Tr("panel.hierarchy.empty.title", "No entities in this scene"),
				Wui::Tr("panel.hierarchy.empty.hint",
					"Drag a model in from the Content Browser, or create an entity here."),
				Wui::Tr("panel.hierarchy.empty.action", "Create Empty Entity"),
				Wui::HashId("hierarchy.empty.create"), theme);
			if (createRequested)
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& s)
					{ created = Entity::CreateEntity(&s, "Empty Entity"); }) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Entity"));
					host.MarkDocumentDirty();
				}
			}
		}

		std::string dragPayload;
		const bool dragging = ctx.IsDragActive(&dragPayload);
		for (size_t i = 0; i < m_Rows.size(); ++i)
		{
			const Wui::WuiRect rowRect = m_Rows[i]->Rect();
			const bool hovered = ctx.IsHovered(rowRect);
			if (ctx.Input().MouseDown[0] && hovered)
			{
				const uint32_t handle = static_cast<uint32_t>(static_cast<entt::entity>(m_RowEntities[i]));
				ctx.BeginDrag(Wui::HashId(("hierarchy.drag." + std::to_string(handle)).c_str()),
					"entity:" + std::to_string(handle));
				ctx.SetCursor(Wui::WuiCursor::Hand);
			}
			if (dragging && hovered && dragPayload.rfind("entity:", 0) == 0)
			{
				const uint32_t source = static_cast<uint32_t>(std::stoul(dragPayload.substr(7)));
				const uint32_t target = static_cast<uint32_t>(static_cast<entt::entity>(m_RowEntities[i]));
				if (source != target)
				{
					ctx.DropTarget(rowRect, "entity:");
					m_PendingDropHandle = m_RowEntities[i];
					m_PendingDropSource = source;
					const float local = (ctx.Input().MousePos.y - rowRect.Y) / std::max(1.0f, rowRect.H);
					m_PendingDropZone = local < 0.25f ? 0 : (local > 0.75f ? 2 : 1);
					if (m_PendingDropZone == 1)
					{
						Wui::HighlightOutline(ctx, rowRect, theme.Accent, 2.0f, 2.0f);
					}
					else
					{
						const float lineY = m_PendingDropZone == 0 ? rowRect.Y : rowRect.Y + rowRect.H - 2.0f;
						Wui::PanelBackground(ctx, { rowRect.X, lineY, rowRect.W, 2.0f }, theme.Accent, 0.0f);
					}
				}
			}
			if (dragging && hovered && dragPayload.rfind("file:", 0) == 0)
			{
				const std::string file = dragPayload.substr(5);
				if (file.size() > 8 && file.compare(file.size() - 8, 8, ".wprefab") == 0)
				{
					ctx.DropTarget(rowRect, "file:");
					m_PendingPrefabFile = file;
					m_PendingDropHandle = m_RowEntities[i];
					Wui::HighlightOutline(ctx, rowRect, theme.Accent, 2.0f, 2.0f);
				}
			}
		}
		if (dragging && ctx.IsHovered(rect) && dragPayload.rfind("file:", 0) == 0 &&
			dragPayload.size() > 13 && dragPayload.compare(dragPayload.size() - 8, 8, ".wprefab") == 0)
		{
			ctx.DropTarget(rect, "file:");
			m_PendingPrefabFile = dragPayload.substr(5);
		}
		std::string acceptedPayload;
		if (ctx.AcceptDrop(&acceptedPayload, "file:"))
		{
			WLD_CORE_INFO("[drop] hierarchy accepted payload '{0}'", acceptedPayload);
			if (acceptedPayload.size() > 13 &&
				acceptedPayload.compare(acceptedPayload.size() - 8, 8, ".wprefab") == 0)
				m_PendingPrefabFile = acceptedPayload.substr(5);
		}
		if (dragging && dragPayload.rfind("file:", 0) == 0)
		{
			static uint64_t s_LastLoggedHash = 0;
			const uint64_t hash = std::hash<std::string> {}(dragPayload);
			if (hash != s_LastLoggedHash)
			{
				s_LastLoggedHash = hash;
				WLD_CORE_INFO("[drop] hierarchy sees drag payload '{0}' (hovering panel={1})",
					dragPayload, static_cast<int>(ctx.IsHovered(rect)));
			}
		}
		if (!dragging && !m_PendingPrefabFile.empty())
		{
			std::filesystem::path prefabPath = m_PendingPrefabFile;
			if (!std::filesystem::exists(prefabPath))
			{
				bool resolved = false;
				std::filesystem::path manifestPath;
				if (World::Asset::ProjectManifest::Locate(std::filesystem::current_path(), &manifestPath))
				{
					std::string manifestError;
					World::Asset::ProjectManifest manifest;
					if (World::Asset::ProjectManifest::Load(manifestPath, &manifest, &manifestError))
					{
						const std::filesystem::path candidate =
							manifest.ResolveContentRoot(manifestPath) / m_PendingPrefabFile;
						if (std::filesystem::exists(candidate))
						{
							prefabPath = candidate;
							resolved = true;
						}
					}
				}
				if (!resolved)
					WLD_CORE_WARN("[drop] prefab path not resolved on disk, falling back to engine lookup: {0}",
						m_PendingPrefabFile);
			}

			const entt::entity parent = m_PendingDropHandle.IsValid()
				? static_cast<entt::entity>(m_PendingDropHandle) : entt::null;
			const Gameplay::PrefabInstanceResult instance =
				Gameplay::InstantiateFromFile(prefabPath, *scene, parent);
			if (instance.IsValid())
			{
				scene->AddPrefabInstance(m_PendingPrefabFile, static_cast<entt::entity>(instance.Root));
				host.SetSelectedEntity(instance.Root);
				host.MarkDocumentDirty();
				WLD_CORE_INFO("Prefab '{0}' instantiated from hierarchy drop ({1} entities)",
					m_PendingPrefabFile, instance.EntityCount);
			}
			else
			{
				WLD_CORE_WARN("Prefab drop rejected: '{0}'", prefabPath.generic_string());
			}
			m_PendingPrefabFile.clear();
			m_PendingDropHandle = Entity();
		}
		if (!dragging && m_PendingDropHandle.IsValid() && m_PendingDropSource != 0)
		{
			const entt::entity child = static_cast<entt::entity>(m_PendingDropSource);
			const entt::entity parent = m_PendingDropHandle;
			const uint32_t zone = m_PendingDropZone;
			if (scene->DeferStructuralChange([child, parent, zone](Scene& s)
				{
					auto& registry = s.GetRegistry();
					if (zone == 1)
					{
						if (!Hierarchy::SetParent(registry, child, parent))
							WLD_CORE_WARN("Hierarchy: drag-drop rejected (cycle or invalid target)");
						return;
					}
					const auto* targetHierarchy = registry.try_get<HierarchyComponent>(parent);
					const entt::entity newParent = targetHierarchy ? targetHierarchy->Parent : entt::null;
					const int32_t targetIndex = Hierarchy::GetChildIndex(registry, parent);
					const size_t insertIndex = targetIndex < 0 ? 0u
						: static_cast<size_t>(targetIndex + (zone == 2 ? 1 : 0));
					if (!Hierarchy::InsertChild(registry, child, newParent, insertIndex))
						WLD_CORE_WARN("Hierarchy: reorder rejected (cycle or invalid target)");
				}))
				host.MarkDocumentDirty();
			m_PendingDropHandle = Entity();
			m_PendingDropSource = 0;
			m_PendingDropZone = 1;
		}

		for (size_t i = 0; i < m_Rows.size(); ++i)
		{
			const Entity entity = m_RowEntities[i];
			if (Hierarchy::ChildrenOf(registry, entity).empty())
				continue;
			const Wui::WuiRect rowRect = m_Rows[i]->Rect();
			const Wui::WuiRect toggle { rowRect.X + m_Rows[i]->Indent, rowRect.Y, 16.0f, rowRect.H };
			if (ctx.IsClicked(toggle))
			{
				const uint32_t handle = static_cast<uint32_t>(static_cast<entt::entity>(entity));
				if (m_Collapsed.find(handle) != m_Collapsed.end())
					m_Collapsed.erase(handle);
				else
					m_Collapsed.insert(handle);
				m_LastOrderKey.clear();
			}
		}

		bool itemRightClicked = false;
		for (size_t i = 0; i < m_Rows.size(); ++i)
		{
			if (ctx.Input().MouseClicked[1] && ctx.IsHovered(m_Rows[i]->Rect()))
			{
				itemRightClicked = true;
				host.SetSelectedEntity(m_RowEntities[i]);
				m_Context = m_RowEntities[i];
				m_MenuPos = ctx.Input().MousePos;
				ctx.OpenPopup(Wui::HashId("hierarchy.context"));
			}
		}

		const Wui::WuiId popup = Wui::HashId("hierarchy.context");
		if (ctx.IsPopupOpen(popup) && m_Context.IsValid())
		{
			const entt::entity contextHandle = static_cast<entt::entity>(m_Context);
			const Gameplay::PrefabInstanceRecord* contextRecord = OwningRecord(*scene, contextHandle);
			const size_t itemCount = 32u + (contextRecord ? 4u : 0u);
			Wui::WuiRect panel;
			if (Wui::BeginContextMenu(ctx, popup, m_MenuPos, 260.0f, itemCount, &panel, theme))
			{
				float itemY = panel.Y + 4.0f;
				const auto nextItem = [&itemY, &panel]()
				{
					const Wui::WuiRect item { panel.X + 4.0f, itemY, panel.W - 8.0f, 22.0f };
					itemY += 22.0f;
					return item;
				};
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.duplicate"),
					nextItem(), "Duplicate", theme))
				{
					host.DuplicateSelectedEntity();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.delete"),
					nextItem(), "Delete", theme))
				{
					Entity toDelete = m_Context;
					if (toDelete.IsValid() && toDelete.GetScene() == scene.get())
					{
						host.GetCommandHistory().PushAndExecute(
							std::make_unique<EntityDestroyCommand>(toDelete, "Destroy Entity"));
						if (host.GetSelectedEntity() == toDelete)
							host.SetSelectedEntity({});
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				const bool isEditorOnly = m_Context.HasComponent<EditorOnlyComponent>();
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.toggle_editor_only"),
					nextItem(), isEditorOnly ? "Unmark Editor-Only " : "Mark as Editor-Only ", theme))
				{
					if (isEditorOnly)
						m_Context.RemoveComponent<EditorOnlyComponent>();
					else
						m_Context.AddComponent<EditorOnlyComponent>();
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				const Entity selected = host.GetSelectedEntity();
				const bool canParent = selected.IsValid() && selected.GetScene() == scene.get() &&
					static_cast<entt::entity>(selected) != static_cast<entt::entity>(m_Context);
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.setparent"),
					nextItem(),
					canParent ? "Set Parent (Selected)" : "Set Parent (select another first)", theme))
				{
					if (canParent)
					{
						const entt::entity child = m_Context;
						const entt::entity parent = selected;
						scene->DeferStructuralChange([child, parent](Scene& s)
							{
								if (Hierarchy::SetParent(s.GetRegistry(), child, parent))
									WLD_CORE_INFO("Hierarchy: '{0}' is now a child of '{1}'",
										static_cast<uint32_t>(child), static_cast<uint32_t>(parent));
							});
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.unparent"),
					nextItem(), "Unparent", theme))
				{
					const entt::entity child = m_Context;
					scene->DeferStructuralChange([child](Scene& s) { Hierarchy::ClearParent(s.GetRegistry(), child); });
					host.MarkDocumentDirty();
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createterrain_ent"),
					nextItem(), "Create 3D Landscape ", theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& s)
						{
							created = Entity::CreateEntity(&s, "Landscape");
							created.AddComponent<TransformComponent>();
							auto& comp = created.AddComponent<TerrainComponent>();
							comp.CellSize = 1.0f;
							comp.HeightScale = 50.0f;
							comp.ChunkResolution = 64;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Landscape"));
						host.SetEditorToolMode(EditorToolMode::Landscape);
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createdecal_ent"),
					nextItem(), "Create Decal Projector ", theme))
				{
					const auto gizmoCam = host.GetGizmoCamera();
					const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
					const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
					Entity created;
					if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
						{
							created = Entity::CreateEntity(&s, "Decal Projector");
							auto& xf = created.AddComponent<TransformComponent>();
							xf.SetLocation(spawnPos);
							auto& decal = created.AddComponent<DecalComponent>();
							decal.Extents = { 0.5f, 0.25f, 0.5f };
							decal.FadeFactor = 1.0f;
							decal.NormalAngleCutoff = 60.0f;
							decal.AffectTerrain = 1;
							decal.AffectMeshes = 1;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Decal Projector"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createconvex_ent"),
					nextItem(), "Create Convex Collider 3D ", theme))
				{
					const auto gizmoCam = host.GetGizmoCamera();
					const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
					const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
					Entity created;
					if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
						{
							created = Entity::CreateEntity(&s, "Convex Collider 3D");
							auto& xf = created.AddComponent<TransformComponent>();
							xf.SetLocation(spawnPos);
							auto& convex = created.AddComponent<ConvexCollider3DComponent>();
							convex.HullCount = 1;
							convex.MaxVerticesPerHull = 32;
							convex.ConcavityThreshold = 0.05f;
							convex.IsTrigger = 0;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Convex Collider 3D"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				auto createWhiteboxEnt = [&](WhiteboxComponent::ShapeType shape, const std::string& name, const glm::vec3& dim, uint8_t steps = 8, uint8_t subdivs = 16)
				{
					const auto gizmoCam = host.GetGizmoCamera();
					const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
					const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
					Entity created;
					if (scene->DeferStructuralChange([&created, spawnPos, shape, name, dim, steps, subdivs](Scene& s)
						{
							created = Entity::CreateEntity(&s, name);
							auto& xf = created.AddComponent<TransformComponent>();
							xf.SetLocation(spawnPos);
							auto& wb = created.AddComponent<WhiteboxComponent>();
							wb.Shape = static_cast<uint8_t>(shape);
							wb.Dimensions = dim;
							wb.Steps = steps;
							wb.Subdivisions = subdivs;
							wb.GenerateCollision = 1;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create " + name));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				};
				auto createSplineRoadEnt = [&]()
				{
					const auto gizmoCam = host.GetGizmoCamera();
					const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
					const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
					Entity created;
					if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
						{
							created = Entity::CreateEntity(&s, "Spline Road");
							auto& xf = created.AddComponent<TransformComponent>();
							xf.SetLocation(spawnPos);
							auto& sp = created.AddComponent<SplineComponent>();
							sp.MeshSpacing = 2.0f;
							sp.RoadWidth = 4.0f;
							sp.ClosedLoop = 0;
							sp.ExtrudeRoad = 1;
							sp.GenerateCollision = 1;

							const glm::vec3 knotOffsets[4] = {
								{  0.0f, 0.0f,  0.0f },
								{ 10.0f, 0.0f,  5.0f },
								{ 20.0f, 0.0f, 15.0f },
								{ 30.0f, 0.0f, 10.0f }
							};
							for (int i = 0; i < 4; ++i)
							{
								Entity knot = Entity::CreateEntity(&s, "Knot_" + std::to_string(i));
								auto& kxf = knot.AddComponent<TransformComponent>();
								kxf.SetLocation(knotOffsets[i]);
								Hierarchy::SetParent(s.GetRegistry(), static_cast<entt::entity>(knot), static_cast<entt::entity>(created));
							}
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create 3D Spline Road"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				};
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createwb_cube_ent"), nextItem(), "Create Whitebox > Cube ", theme))
					createWhiteboxEnt(WhiteboxComponent::ShapeType::Box, "Whitebox Cube", glm::vec3(2.0f));
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createwb_cyl_ent"), nextItem(), "Create Whitebox > Cylinder ", theme))
					createWhiteboxEnt(WhiteboxComponent::ShapeType::Cylinder, "Whitebox Cylinder", glm::vec3(2.0f), 8, 16);
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createwb_sph_ent"), nextItem(), "Create Whitebox > Sphere ", theme))
					createWhiteboxEnt(WhiteboxComponent::ShapeType::Arch, "Whitebox Sphere", glm::vec3(2.0f), 8, 16);
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createwb_stairs_ent"), nextItem(), "Create Whitebox > Stairs ", theme))
					createWhiteboxEnt(WhiteboxComponent::ShapeType::Stairs, "Whitebox Stairs", glm::vec3(2.0f, 2.0f, 3.0f), 8);
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createwb_wedge_ent"), nextItem(), "Create Whitebox > Wedge ", theme))
					createWhiteboxEnt(WhiteboxComponent::ShapeType::Wedge, "Whitebox Wedge", glm::vec3(2.0f, 2.0f, 4.0f));
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createspline_ent"), nextItem(), "Create 3D Spline Road ", theme))
					createSplineRoadEnt();
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createwater_ent"), nextItem(), Wui::Tr("panel.hierarchy.create_ocean_water", "Create Environment > Ocean Water Surface ").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& s)
						{
							created = Entity::CreateEntity(&s, "Ocean Water");
							auto& xf = created.AddComponent<TransformComponent>();
							xf.SetLocation({ 0.0f, 0.0f, 0.0f });
							xf.SetScale({ 100.0f, 1.0f, 100.0f });
							auto& water = created.AddComponent<WaterBodyComponent>();
							water.Type = WaterBodyComponent::WaterType::Ocean;
							water.WaveSteepness = 0.5f;
							water.WaveLength = 25.0f;
							water.WaveSpeed = 3.0f;
							water.WaterColor = glm::vec3(0.1f, 0.35f, 0.65f);
							water.EnableBuoyancy = 1;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Ocean Water"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createweather_ent"), nextItem(), Wui::Tr("panel.hierarchy.create_weather", "Create Environment > Weather Controller ").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& s)
						{
							created = Entity::CreateEntity(&s, "Weather Controller");
							created.AddComponent<TransformComponent>();
							auto& weather = created.AddComponent<WeatherSystemComponent>();
							weather.CurrentWeather = WeatherSystemComponent::WeatherType::Clear;
							weather.WindSpeed = 8.0f;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Weather Controller"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createweathervol_ent"), nextItem(), Wui::Tr("panel.hierarchy.create_weather_volume", "Create Environment > Weather Volume ").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& s)
						{
							created = Entity::CreateEntity(&s, "Weather Volume (Rain)");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.Location = glm::vec3(0.0f, 10.0f, 0.0f);
							auto& vol = created.AddComponent<WeatherVolumeComponent>();
							vol.Extents = glm::vec3(120.0f, 60.0f, 120.0f);
							vol.BlendDistance = 30.0f;
							vol.TargetWeather = WeatherSystemComponent::WeatherType::Rain;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Weather Volume"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.creategiprobe_ent"), nextItem(), Wui::Tr("panel.hierarchy.create_gi_probe_volume", "Create Lighting > GI Probe Volume ").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "GI Probe Volume");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.Location = glm::vec3(0.0f, 5.0f, 0.0f);
							auto& probe = created.AddComponent<GIProbeVolumeComponent>();
							probe.Extents = glm::vec3(20.0f, 10.0f, 20.0f);
							probe.BlendDistance = 4.0f;
							probe.BounceIntensity = 1.2f;
							probe.GridCountX = 4;
							probe.GridCountY = 2;
							probe.GridCountZ = 4;
							probe.Flags = 7;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create GI Probe Volume"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createlightingsettings_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_lighting_settings", "Create Lighting > Lighting & Post-Process Volume ").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Lighting Settings");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.Location = glm::vec3(0.0f, 0.0f, 0.0f);
							created.AddComponent<LightingSettingsComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Lighting Settings"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createreflectionprobe_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_reflection_probe", "Create Lighting > Reflection Probe").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Reflection Probe");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.Location = glm::vec3(0.0f, 2.0f, 0.0f);
							created.AddComponent<ReflectionProbeComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Reflection Probe"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createarealight_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_area_light", "Create Lighting > Area Light").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Area Light");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.SetLocation(glm::vec3(0.0f, 3.5f, 0.0f));
							tc.SetRotation(glm::vec3(glm::radians(-35.0f), 0.0f, 0.0f));
							created.AddComponent<AreaLightComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Area Light"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createspotlight_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_spot_light", "Create Lighting > Spot Light 3D").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Spot Light 3D");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.SetLocation(glm::vec3(0.0f, 3.5f, 0.0f));
							tc.SetRotation(glm::vec3(glm::radians(-45.0f), 0.0f, 0.0f));
							auto& spot = created.AddComponent<SpotLight3DComponent>();
							spot.Range = 25.0f;
							spot.InnerConeAngle = 25.0f;
							spot.OuterConeAngle = 40.0f;
							spot.Intensity = 2.0f;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Spot Light 3D"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createvolumetricfog_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_volumetric_fog", "Create Lighting > Volumetric Fog").c_str(), theme))
				{
					Entity created;
					if (scene->DeferStructuralChange([&created](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Volumetric Fog");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.SetLocation(glm::vec3(0.0f, 0.0f, 0.0f));
							created.AddComponent<VolumetricFogComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Volumetric Fog"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				const auto computePhysicsSpawnPos = [&host]()
				{
					const auto cam = host.GetGizmoCamera();
					const float d = (cam.Distance > 0.1f && cam.Distance < 50.0f) ? cam.Distance * 0.5f : 3.0f;
					return cam.Position + cam.Forward * d;
				};
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.create_physics_vehicle_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_physics_vehicle", "Create Physics > Physics Vehicle").c_str(), theme))
				{
					const glm::vec3 physSpawnPos = computePhysicsSpawnPos();
					Entity created;
					if (scene->DeferStructuralChange([&created, physSpawnPos](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Physics Vehicle");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.SetLocation(physSpawnPos);
							auto& rb = created.AddComponent<RigidBody3DComponent>();
							rb.Type = RigidBody3DComponent::MotionType::Dynamic;
							rb.Mass = 1200.0f;
							auto& box = created.AddComponent<BoxCollider3DComponent>();
							tc.Scale = glm::vec3(1.8f, 0.9f, 4.2f);
							box.HalfExtents = glm::vec3(0.5f, 0.5f, 0.5f);
							auto& mr = created.AddComponent<MeshRendererComponent>();
							mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
							mr.Color = glm::vec4(0.22f, 0.55f, 0.85f, 1.0f);
							created.AddComponent<VehicleComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Physics Vehicle"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.create_physics_ragdoll_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_physics_ragdoll", "Create Physics > Physics Ragdoll").c_str(), theme))
				{
					const glm::vec3 physSpawnPos = computePhysicsSpawnPos();
					Entity created;
					if (scene->DeferStructuralChange([&created, physSpawnPos](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Physics Ragdoll");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.SetLocation(physSpawnPos);
							created.AddComponent<RagdollComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Physics Ragdoll"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.create_buoyant_body_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_buoyant_body", "Create Physics > Buoyant RigidBody").c_str(), theme))
				{
					const glm::vec3 physSpawnPos = computePhysicsSpawnPos();
					Entity created;
					if (scene->DeferStructuralChange([&created, physSpawnPos](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Buoyant RigidBody");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.SetLocation(physSpawnPos);
							auto& rb = created.AddComponent<RigidBody3DComponent>();
							rb.Type = RigidBody3DComponent::MotionType::Dynamic;
							rb.Mass = 25.0f;
							created.AddComponent<BoxCollider3DComponent>();
							auto& mr = created.AddComponent<MeshRendererComponent>();
							mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
							mr.Color = glm::vec4(0.18f, 0.75f, 0.85f, 1.0f);
							created.AddComponent<BuoyancyComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Buoyant RigidBody"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.create_soft_body_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_soft_body", "Create Physics > XPBD Soft Body").c_str(), theme))
				{
					const glm::vec3 physSpawnPos = computePhysicsSpawnPos();
					Entity created;
					if (scene->DeferStructuralChange([&created, physSpawnPos](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "XPBD Soft Body");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.SetLocation(physSpawnPos);
							created.AddComponent<SoftBodyComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create XPBD Soft Body"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.create_destructible_body_ent"), nextItem(),
					Wui::Tr("panel.hierarchy.create_destructible_body", "Create Physics > Destructible Body").c_str(), theme))
				{
					const glm::vec3 physSpawnPos = computePhysicsSpawnPos();
					Entity created;
					if (scene->DeferStructuralChange([&created, physSpawnPos](Scene& targetScene)
						{
							created = Entity::CreateEntity(&targetScene, "Destructible Body");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.SetLocation(physSpawnPos);
							auto& rb = created.AddComponent<RigidBody3DComponent>();
							rb.Type = RigidBody3DComponent::MotionType::Dynamic;
							rb.Mass = 15.0f;
							created.AddComponent<BoxCollider3DComponent>();
							auto& mr = created.AddComponent<MeshRendererComponent>();
							mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
							mr.Color = glm::vec4(0.85f, 0.35f, 0.25f, 1.0f);
							created.AddComponent<DestructibleComponent>();
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Destructible Body"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createpcg_ent"), nextItem(), "Create PCG Biome Entity ", theme))
				{
					const auto gizmoCam = host.GetGizmoCamera();
					const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
					const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
					Entity created;
					if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
						{
							created = Entity::CreateEntity(&s, "PCG Biome Generator");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.Location = spawnPos;
							auto& pcg = created.AddComponent<BiomePCGComponent>();
							pcg.BoundsRadius = 50.0f;
							pcg.BoundsHeight = 40.0f;
							pcg.DensityMultiplier = 1.0f;
							pcg.ClearanceMargin = 0.0f;
							pcg.Seed = 1337;
							pcg.GenerateOnPlay = 1;
							pcg.AutoDeformTerrain = 0;
							pcg.LivePreview = 1;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create PCG Biome Entity"));
						host.OpenPcgEditorForEntity(created);
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}

				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.create_ai_agent"), nextItem(), "Create AI Agent ", theme))
				{
					const auto gizmoCam = host.GetGizmoCamera();
					const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
					const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
					Entity created;
					if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
						{
							created = Entity::CreateEntity(&s, "AI Agent (BT Controller)");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.Location = spawnPos;
							auto& nav = created.AddComponent<NavMeshAgentComponent>();
							nav.Speed = 3.5f;
							nav.AgentRadius = 0.35f;
							nav.AgentHeight = 1.8f;
							auto& bt = created.AddComponent<BehaviorTreeComponent>();
							bt.TreeAssetId = 1;
							bt.Enabled = 1;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create AI Agent"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.createfoliage_ent"), nextItem(), "Create Foliage Interaction Entity ", theme))
				{
					const auto gizmoCam = host.GetGizmoCamera();
					const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
					const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
					Entity created;
					if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
						{
							created = Entity::CreateEntity(&s, "Foliage Interaction Entity");
							auto& tc = created.AddComponent<TransformComponent>();
							tc.Location = spawnPos;
							auto& fol = created.AddComponent<FoliageInteractionComponent>();
							fol.PushRadius = 1.5f;
							fol.PushStrength = 1.0f;
							fol.RecoverySpeed = 3.0f;
							fol.LeaveTracks = 1;
						}) && created.IsValid())
					{
						host.SetSelectedEntity(created);
						host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Foliage Interaction Entity"));
						host.MarkDocumentDirty();
					}
					ctx.CloseAllPopups();
				}
				const Wui::WuiRect exportItem = nextItem();
				const bool canCreatePrefab = !host.IsReadOnlyMode();
				if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.exportprefab"), exportItem,
					Wui::Tr("panel.hierarchy.create_prefab.menu", "Create Prefab from Selection…"),
					theme, canCreatePrefab))
				{
					OpenCreatePrefabModal(ctx, host, m_Context);
					ctx.CloseAllPopups();
				}
				else if (!canCreatePrefab && ctx.IsHovered(exportItem))
					ctx.SetTooltip(Wui::Tr("panel.hierarchy.create_prefab.blocked",
						"Unavailable while Play/Simulate is running"));
				if (contextRecord)
				{
					const Wui::WuiRect infoItem = nextItem();
					const std::string source = std::filesystem::path(contextRecord->PrefabPath).filename().string();
					const std::string infoText = Wui::Tr("panel.hierarchy.prefab.menu.source", "Prefab instance: ")
						+ (source.empty() ? Wui::Tr("panel.hierarchy.prefab.menu.nosource", "(no source)") : source)
						+ " · " + std::to_string(Gameplay::GetOverrideCount(*contextRecord)) + " "
						+ Wui::Tr("panel.hierarchy.prefab.overrides", "override(s)");
					Wui::Label(ctx, { infoItem.X + 8.0f, infoItem.Y + 3.0f },
						infoText, theme.TextMuted, 12.0f);
					RegisterAccessNode(Wui::HashId("hierarchy.prefab.menu.source"), "text", infoItem,
						infoText, std::string(), false, infoText, false);

					const Entity instanceRoot(scene.get(), contextRecord->Root);
					const bool sourceMissing = contextRecord->PrefabPath.empty();
					const bool canRevert = !sourceMissing && Gameplay::CanRevert(*contextRecord, *scene);
					const std::string revertHint = canRevert
						? Wui::Tr("panel.hierarchy.prefab.revert.tooltip",
							"Discard overrides and restore this subtree from the prefab asset")
						: Wui::Tr("panel.hierarchy.prefab.revert.blocked",
							"Unavailable: the source asset path is missing or the instance root is gone");
					const Wui::WuiRect revertItem = nextItem();
					if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.prefabrevert"), revertItem,
						canRevert ? Wui::Tr("panel.hierarchy.prefab.revert", "Revert to Asset")
							: Wui::Tr("panel.hierarchy.prefab.revert", "Revert to Asset") + " — "
								+ Wui::Tr("panel.hierarchy.prefab.blocked_short", "unavailable"),
						theme, canRevert))
					{
						std::string message;
						if (!host.PrefabInstanceRevert(instanceRoot, &message))
							host.Notify(message);
						ctx.CloseAllPopups();
					}
					else if (!canRevert && ctx.IsHovered(revertItem))
						ctx.SetTooltip(revertHint);

					const std::string applyHint = sourceMissing
						? Wui::Tr("panel.hierarchy.prefab.apply.blocked",
							"Unavailable: the instance has no source asset path")
						: Wui::Tr("panel.hierarchy.prefab.apply.tooltip",
							"Write this subtree back to the prefab asset (overwrites the asset)");
					const Wui::WuiRect applyItem = nextItem();
					if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.prefabapply"), applyItem,
						Wui::Tr("panel.hierarchy.prefab.apply", "Apply to Asset"), theme, !sourceMissing))
					{
						OpenPrefabConfirm(ctx, host, PrefabConfirmAction::Apply, instanceRoot,
							contextRecord->PrefabPath);
						ctx.CloseAllPopups();
					}
					else if (sourceMissing && ctx.IsHovered(applyItem))
						ctx.SetTooltip(applyHint);

					const Wui::WuiRect unpackItem = nextItem();
					if (Wui::ContextMenuItem(ctx, Wui::HashId("hierarchy.prefabunpack"), unpackItem,
						Wui::Tr("panel.hierarchy.prefab.unpack", "Unpack (break link)"), theme))
					{
						OpenPrefabConfirm(ctx, host, PrefabConfirmAction::Unpack, instanceRoot,
							contextRecord->PrefabPath);
						ctx.CloseAllPopups();
					}
					else if (ctx.IsHovered(unpackItem))
						ctx.SetTooltip(Wui::Tr("panel.hierarchy.prefab.unpack.tooltip",
							"Turn this subtree into plain entities: it no longer follows the asset "
							"(existing values stay)"));
				}
				if (ctx.IsKeyPressed(KeyCodes::Escape))
					ctx.ClosePopup(popup);
				Wui::EndContextMenu(ctx, popup, panel, theme);
			}
		}
		else
		{
			m_Context = Entity();
			if (ctx.IsPopupOpen(popup))
				ctx.ClosePopup(popup);
		}

		if (ctx.Input().MouseClicked[1] && ctx.IsHovered(rect) && !itemRightClicked)
		{
			m_BlankMenuPos = ctx.Input().MousePos;
			ctx.OpenPopup(Wui::HashId("hierarchy.blankcontext"));
		}
		const Wui::WuiId blankPopup = Wui::HashId("hierarchy.blankcontext");
		if (ctx.IsPopupOpen(blankPopup))
		{
			Wui::WuiRect panel;
			if (Wui::BeginContextMenu(ctx, blankPopup, m_BlankMenuPos, 260.0f, 31u, &panel, theme))
			{
			float itemY = panel.Y + 4.0f;
			const auto nextBlankItem = [&itemY, &panel]()
			{
				const Wui::WuiRect item { panel.X + 4.0f, itemY, panel.W - 8.0f, 22.0f };
				itemY += 22.0f;
				return item;
			};
			const bool hasSelection = host.GetSelectedEntity().IsValid() && host.GetSelectedEntity().GetScene() == scene.get();
			const auto gizmoCam = host.GetGizmoCamera();
			const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
			const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;

			if (MenuItem(ctx, Wui::HashId("hierarchy.create"), nextBlankItem(), "Create Empty Entity", true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& s) { created = Entity::CreateEntity(&s, "Empty Entity"); }) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Entity"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createcamera"), nextBlankItem(), "Create Camera", true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Camera");
						created.AddComponent<TransformComponent>();
						auto& camera = created.AddComponent<CameraComponent>();
						camera.Primary = true;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Camera"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createvfx"), nextBlankItem(), "Create VFX Entity", true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& s)
					{
						created = Entity::CreateEntity(&s, "VFX Entity");
						created.AddComponent<TransformComponent>();
						created.AddComponent<VfxComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create VFX Entity"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createterrain"), nextBlankItem(), "Create 3D Landscape ", true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Landscape");
						created.AddComponent<TransformComponent>();
						auto& comp = created.AddComponent<TerrainComponent>();
						comp.CellSize = 1.0f;
							comp.HeightScale = 50.0f;
						comp.ChunkResolution = 64;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Landscape"));
					host.SetEditorToolMode(EditorToolMode::Landscape);
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createdecal"), nextBlankItem(), "Create Decal Projector ", true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Decal Projector");
						auto& xf = created.AddComponent<TransformComponent>();
						xf.SetLocation(spawnPos);
						auto& decal = created.AddComponent<DecalComponent>();
						decal.Extents = { 0.5f, 0.25f, 0.5f };
						decal.FadeFactor = 1.0f;
						decal.NormalAngleCutoff = 60.0f;
						decal.AffectTerrain = 1;
						decal.AffectMeshes = 1;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Decal Projector"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createconvex"), nextBlankItem(), "Create Convex Collider 3D ", true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Convex Collider 3D");
						auto& xf = created.AddComponent<TransformComponent>();
						xf.SetLocation(spawnPos);
						auto& convex = created.AddComponent<ConvexCollider3DComponent>();
						convex.HullCount = 1;
						convex.MaxVerticesPerHull = 32;
						convex.ConcavityThreshold = 0.05f;
						convex.IsTrigger = 0;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Convex Collider 3D"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			auto createWhiteboxBlank = [&](WhiteboxComponent::ShapeType shape, const std::string& name, const glm::vec3& dim, uint8_t steps = 8, uint8_t subdivs = 16)
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos, shape, name, dim, steps, subdivs](Scene& s)
					{
						created = Entity::CreateEntity(&s, name);
						auto& xf = created.AddComponent<TransformComponent>();
						xf.SetLocation(spawnPos);
						auto& wb = created.AddComponent<WhiteboxComponent>();
						wb.Shape = static_cast<uint8_t>(shape);
						wb.Dimensions = dim;
						wb.Steps = steps;
						wb.Subdivisions = subdivs;
						wb.GenerateCollision = 1;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create " + name));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			};
			auto createSplineRoadBlank = [&]()
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Spline Road");
						auto& xf = created.AddComponent<TransformComponent>();
						xf.SetLocation(spawnPos);
						auto& sp = created.AddComponent<SplineComponent>();
						sp.MeshSpacing = 2.0f;
						sp.RoadWidth = 4.0f;
						sp.ClosedLoop = 0;
						sp.ExtrudeRoad = 1;
						sp.GenerateCollision = 1;

						const glm::vec3 knotOffsets[4] = {
							{  0.0f, 0.0f,  0.0f },
							{ 10.0f, 0.0f,  5.0f },
							{ 20.0f, 0.0f, 15.0f },
							{ 30.0f, 0.0f, 10.0f }
						};
						for (int i = 0; i < 4; ++i)
						{
							Entity knot = Entity::CreateEntity(&s, "Knot_" + std::to_string(i));
							auto& kxf = knot.AddComponent<TransformComponent>();
							kxf.SetLocation(knotOffsets[i]);
							Hierarchy::SetParent(s.GetRegistry(), static_cast<entt::entity>(knot), static_cast<entt::entity>(created));
						}
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create 3D Spline Road"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			};
			if (MenuItem(ctx, Wui::HashId("hierarchy.createwb_cube"), nextBlankItem(), "Create Whitebox > Cube ", true, theme))
				createWhiteboxBlank(WhiteboxComponent::ShapeType::Box, "Whitebox Cube", glm::vec3(2.0f));
			if (MenuItem(ctx, Wui::HashId("hierarchy.createwb_cyl"), nextBlankItem(), "Create Whitebox > Cylinder ", true, theme))
				createWhiteboxBlank(WhiteboxComponent::ShapeType::Cylinder, "Whitebox Cylinder", glm::vec3(2.0f), 8, 16);
			if (MenuItem(ctx, Wui::HashId("hierarchy.createwb_sph"), nextBlankItem(), "Create Whitebox > Sphere ", true, theme))
				createWhiteboxBlank(WhiteboxComponent::ShapeType::Arch, "Whitebox Sphere", glm::vec3(2.0f), 8, 16);
			if (MenuItem(ctx, Wui::HashId("hierarchy.createwb_stairs"), nextBlankItem(), "Create Whitebox > Stairs ", true, theme))
				createWhiteboxBlank(WhiteboxComponent::ShapeType::Stairs, "Whitebox Stairs", glm::vec3(2.0f, 2.0f, 3.0f), 8);
			if (MenuItem(ctx, Wui::HashId("hierarchy.createwb_wedge"), nextBlankItem(), "Create Whitebox > Wedge ", true, theme))
				createWhiteboxBlank(WhiteboxComponent::ShapeType::Wedge, "Whitebox Wedge", glm::vec3(2.0f, 2.0f, 4.0f));
			if (MenuItem(ctx, Wui::HashId("hierarchy.createspline"), nextBlankItem(), "Create 3D Spline Road ", true, theme))
				createSplineRoadBlank();
			if (MenuItem(ctx, Wui::HashId("hierarchy.createwater"), nextBlankItem(), Wui::Tr("panel.hierarchy.create_ocean_water", "Create Environment > Ocean Water Surface ").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Ocean Water");
						auto& xf = created.AddComponent<TransformComponent>();
						xf.SetLocation({ 0.0f, 0.0f, 0.0f });
						xf.SetScale({ 100.0f, 1.0f, 100.0f });
						auto& water = created.AddComponent<WaterBodyComponent>();
						water.Type = WaterBodyComponent::WaterType::Ocean;
						water.WaveSteepness = 0.5f;
						water.WaveLength = 25.0f;
						water.WaveSpeed = 3.0f;
						water.WaterColor = glm::vec3(0.1f, 0.35f, 0.65f);
						water.EnableBuoyancy = 1;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Ocean Water"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createweather"), nextBlankItem(), Wui::Tr("panel.hierarchy.create_weather", "Create Environment > Weather Controller ").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Weather Controller");
						created.AddComponent<TransformComponent>();
						auto& weather = created.AddComponent<WeatherSystemComponent>();
						weather.CurrentWeather = WeatherSystemComponent::WeatherType::Clear;
						weather.WindSpeed = 8.0f;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Weather Controller"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createweathervol"), nextBlankItem(), Wui::Tr("panel.hierarchy.create_weather_volume", "Create Environment > Weather Volume ").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Weather Volume (Rain)");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.Location = glm::vec3(0.0f, 10.0f, 0.0f);
						auto& vol = created.AddComponent<WeatherVolumeComponent>();
						vol.Extents = glm::vec3(120.0f, 60.0f, 120.0f);
						vol.BlendDistance = 30.0f;
						vol.TargetWeather = WeatherSystemComponent::WeatherType::Rain;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Weather Volume"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.creategiprobe_child"), nextBlankItem(), Wui::Tr("panel.hierarchy.create_gi_probe_volume", "Create Lighting > GI Probe Volume ").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "GI Probe Volume");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.Location = glm::vec3(0.0f, 5.0f, 0.0f);
						auto& probe = created.AddComponent<GIProbeVolumeComponent>();
						probe.Extents = glm::vec3(20.0f, 10.0f, 20.0f);
						probe.BlendDistance = 4.0f;
						probe.BounceIntensity = 1.2f;
						probe.GridCountX = 4;
						probe.GridCountY = 2;
						probe.GridCountZ = 4;
						probe.Flags = 7;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create GI Probe Volume"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createlightingsettings_child"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_lighting_settings", "Create Lighting > Lighting & Post-Process Volume ").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Lighting Settings");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.Location = glm::vec3(0.0f, 0.0f, 0.0f);
						created.AddComponent<LightingSettingsComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Lighting Settings"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createreflectionprobe_child"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_reflection_probe", "Create Lighting > Reflection Probe").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Reflection Probe");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.Location = glm::vec3(0.0f, 2.0f, 0.0f);
						created.AddComponent<ReflectionProbeComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Reflection Probe"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createarealight_child"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_area_light", "Create Lighting > Area Light").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Area Light");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.SetLocation(glm::vec3(0.0f, 3.5f, 0.0f));
						tc.SetRotation(glm::vec3(glm::radians(-35.0f), 0.0f, 0.0f));
						created.AddComponent<AreaLightComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Area Light"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createspotlight_child"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_spot_light", "Create Lighting > Spot Light 3D").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Spot Light 3D");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.SetLocation(glm::vec3(0.0f, 3.5f, 0.0f));
						tc.SetRotation(glm::vec3(glm::radians(-45.0f), 0.0f, 0.0f));
						auto& spot = created.AddComponent<SpotLight3DComponent>();
						spot.Range = 25.0f;
						spot.InnerConeAngle = 25.0f;
						spot.OuterConeAngle = 40.0f;
						spot.Intensity = 2.0f;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Spot Light 3D"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createvolumetricfog_child"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_volumetric_fog", "Create Lighting > Volumetric Fog").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Volumetric Fog");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.SetLocation(glm::vec3(0.0f, 0.0f, 0.0f));
						created.AddComponent<VolumetricFogComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Volumetric Fog"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.create_physics_vehicle"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_physics_vehicle", "Create Physics > Physics Vehicle").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Physics Vehicle");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.SetLocation(spawnPos);
						auto& rb = created.AddComponent<RigidBody3DComponent>();
						rb.Type = RigidBody3DComponent::MotionType::Dynamic;
						rb.Mass = 1200.0f;
						auto& box = created.AddComponent<BoxCollider3DComponent>();
						tc.Scale = glm::vec3(1.8f, 0.9f, 4.2f);
						box.HalfExtents = glm::vec3(0.5f, 0.5f, 0.5f);
						auto& mr = created.AddComponent<MeshRendererComponent>();
						mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
						mr.Color = glm::vec4(0.22f, 0.55f, 0.85f, 1.0f);
						created.AddComponent<VehicleComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Physics Vehicle"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.create_physics_ragdoll"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_physics_ragdoll", "Create Physics > Physics Ragdoll").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Physics Ragdoll");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.SetLocation(spawnPos);
						created.AddComponent<RagdollComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Physics Ragdoll"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.create_buoyant_body"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_buoyant_body", "Create Physics > Buoyant RigidBody").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Buoyant RigidBody");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.SetLocation(spawnPos);
						auto& rb = created.AddComponent<RigidBody3DComponent>();
						rb.Type = RigidBody3DComponent::MotionType::Dynamic;
						rb.Mass = 25.0f;
						created.AddComponent<BoxCollider3DComponent>();
						auto& mr = created.AddComponent<MeshRendererComponent>();
						mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
						mr.Color = glm::vec4(0.18f, 0.75f, 0.85f, 1.0f);
						created.AddComponent<BuoyancyComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Buoyant RigidBody"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.create_soft_body"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_soft_body", "Create Physics > XPBD Soft Body").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "XPBD Soft Body");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.SetLocation(spawnPos);
						created.AddComponent<SoftBodyComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create XPBD Soft Body"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.create_destructible_body"), nextBlankItem(),
				Wui::Tr("panel.hierarchy.create_destructible_body", "Create Physics > Destructible Body").c_str(), true, theme))
			{
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
					{
						created = Entity::CreateEntity(&targetScene, "Destructible Body");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.SetLocation(spawnPos);
						auto& rb = created.AddComponent<RigidBody3DComponent>();
						rb.Type = RigidBody3DComponent::MotionType::Dynamic;
						rb.Mass = 15.0f;
						created.AddComponent<BoxCollider3DComponent>();
						auto& mr = created.AddComponent<MeshRendererComponent>();
						mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
						mr.Color = glm::vec4(0.85f, 0.35f, 0.25f, 1.0f);
						created.AddComponent<DestructibleComponent>();
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Destructible Body"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createpcg"), nextBlankItem(), "Create PCG Biome Entity ", true, theme))
			{
				const auto gizmoCam = host.GetGizmoCamera();
				const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
				const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
					{
						created = Entity::CreateEntity(&s, "PCG Biome Generator");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.Location = spawnPos;
						auto& pcg = created.AddComponent<BiomePCGComponent>();
						pcg.BoundsRadius = 50.0f;
						pcg.BoundsHeight = 40.0f;
						pcg.DensityMultiplier = 1.0f;
						pcg.ClearanceMargin = 0.0f;
						pcg.Seed = 1337;
						pcg.GenerateOnPlay = 1;
						pcg.AutoDeformTerrain = 0;
						pcg.LivePreview = 1;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create PCG Biome Entity"));
					host.OpenPcgEditor();
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}

			if (MenuItem(ctx, Wui::HashId("hierarchy.create_ai_agent_blank"), nextBlankItem(), "Create AI Agent ", true, theme))
			{
				const auto gizmoCam = host.GetGizmoCamera();
				const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
				const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
					{
						created = Entity::CreateEntity(&s, "AI Agent (BT Controller)");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.Location = spawnPos;
						auto& nav = created.AddComponent<NavMeshAgentComponent>();
						nav.Speed = 3.5f;
						nav.AgentRadius = 0.35f;
						nav.AgentHeight = 1.8f;
						auto& bt = created.AddComponent<BehaviorTreeComponent>();
						bt.TreeAssetId = 1;
						bt.Enabled = 1;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create AI Agent"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.createfoliage"), nextBlankItem(), "Create Foliage Interaction Entity ", true, theme))
			{
				const auto gizmoCam = host.GetGizmoCamera();
				const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
				const glm::vec3 spawnPos = gizmoCam.Position + gizmoCam.Forward * dist;
				Entity created;
				if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
					{
						created = Entity::CreateEntity(&s, "Foliage Interaction Entity");
						auto& tc = created.AddComponent<TransformComponent>();
						tc.Location = spawnPos;
						auto& fol = created.AddComponent<FoliageInteractionComponent>();
						fol.PushRadius = 1.5f;
						fol.PushStrength = 1.0f;
						fol.RecoverySpeed = 3.0f;
						fol.LeaveTracks = 1;
					}) && created.IsValid())
				{
					host.SetSelectedEntity(created);
					host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Foliage Interaction Entity"));
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.duplicatesel"), nextBlankItem(), "Duplicate Selected", hasSelection, theme))
			{
				if (hasSelection)
				{
					host.DuplicateSelectedEntity();
					host.MarkDocumentDirty();
				}
				ctx.CloseAllPopups();
			}
			if (MenuItem(ctx, Wui::HashId("hierarchy.deletesel"), nextBlankItem(), "Delete Selected", hasSelection, theme))
			{
				if (hasSelection)
				{
					Entity toDelete = host.GetSelectedEntity();
					if (toDelete.IsValid() && toDelete.GetScene() == scene.get())
					{
						host.GetCommandHistory().PushAndExecute(
							std::make_unique<EntityDestroyCommand>(toDelete, "Destroy Entity"));
						host.SetSelectedEntity({});
						host.MarkDocumentDirty();
					}
				}
				ctx.CloseAllPopups();
			}
			if (ctx.IsKeyPressed(KeyCodes::Escape))
				ctx.ClosePopup(blankPopup);
			Wui::EndContextMenu(ctx, blankPopup, panel, theme);
			}
		}

		if (m_PrefabConfirm != PrefabConfirmAction::None)
			DrawPrefabConfirm(ctx, host);

		if (m_CreateOpen)
			DrawCreatePrefabModal(ctx, host);
	}

	void HierarchyPanel::OpenPrefabConfirm(Wui::WuiContext& ctx, PanelHost& host,
		PrefabConfirmAction action, Entity root, const std::string& source)
	{
		m_PrefabConfirm = action;
		m_PrefabConfirmRoot = root;
		m_PrefabConfirmSource = source;
		m_PrefabConfirmModal = Wui::HashId(action == PrefabConfirmAction::Apply
			? "hierarchy.prefab.apply.modal" : "hierarchy.prefab.unpack.modal");
		ctx.SetModal(m_PrefabConfirmModal);
		host.SetPanelModalOwner(Id());
		ctx.RecordOp("hierarchy", action == PrefabConfirmAction::Apply
			? "prefab-apply-ask" : "prefab-unpack-ask", source, std::string());
	}

	void HierarchyPanel::ClosePrefabConfirm(Wui::WuiContext& ctx, PanelHost& host)
	{
		m_PrefabConfirm = PrefabConfirmAction::None;
		m_PrefabConfirmRoot = Entity();
		m_PrefabConfirmSource.clear();
		m_PrefabConfirmModal = 0;
		ctx.ClearModal();
		host.SetPanelModalOwner(std::string());
	}

	void HierarchyPanel::DrawPrefabConfirm(Wui::WuiContext& ctx, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		const bool apply = m_PrefabConfirm == PrefabConfirmAction::Apply;
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = m_PrefabConfirmModal;
		frameDesc.Title = apply
			? Wui::Tr("panel.hierarchy.prefab.apply.confirm_title", "Apply to Prefab Asset")
			: Wui::Tr("panel.hierarchy.prefab.unpack.confirm_title", "Unpack (Break Prefab Link)");
		frameDesc.Size = { 470.0f, 180.0f };
		Wui::WuiRect frame;
		bool escapePressed = false;
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, theme))
			return;

		const std::array<std::string, 3> bodyLines = apply
			? std::array<std::string, 3> {
				Wui::Tr("panel.hierarchy.prefab.apply.confirm_body",
					"Write this instance back to the prefab asset?"),
				Wui::Tr("panel.hierarchy.prefab.apply.confirm_body2",
					"The asset file will be overwritten, and its other instances"),
				Wui::Tr("panel.hierarchy.prefab.apply.confirm_body3",
					"will follow the new values.") }
			: std::array<std::string, 3> {
				Wui::Tr("panel.hierarchy.prefab.unpack.confirm_body",
					"Break the link to the prefab asset?"),
				Wui::Tr("panel.hierarchy.prefab.unpack.confirm_body2",
					"These entities stay as they are now, but they"),
				Wui::Tr("panel.hierarchy.prefab.unpack.confirm_body3",
					"stop following the asset (revert/apply go away).") };
		for (int line = 0; line < 3; ++line)
			Wui::Label(ctx, { frame.X + 16.0f, frame.Y + 50.0f + 18.0f * static_cast<float>(line) },
				bodyLines[line], theme.Text, 13.0f);
		Wui::LabelWithTerm(ctx, { frame.X + 16.0f, frame.Y + 108.0f },
			std::filesystem::path(m_PrefabConfirmSource).filename().string(), std::string(),
			theme.Warning, 13.0f, theme, frame.W - 32.0f);

		const Wui::ModalButtonDesc buttons[2] = {
			{ Wui::Tr("panel.hierarchy.prefab.confirm_cancel", "Cancel"),
				Wui::HashId("hierarchy.prefab.confirm.cancel"), true },
			{ apply ? Wui::Tr("panel.hierarchy.prefab.apply.confirm", "Apply to Asset")
				: Wui::Tr("panel.hierarchy.prefab.unpack.confirm", "Unpack"),
				Wui::HashId("hierarchy.prefab.confirm.ok"), true },
		};
		const int clicked = Wui::ModalButtons(ctx, frame, buttons, 2, theme);
		bool closeRequested = false;
		if (clicked == 1)
		{
			std::string message;
			const bool ok = apply
				? host.PrefabInstanceApply(m_PrefabConfirmRoot, &message)
				: host.PrefabInstanceUnpack(m_PrefabConfirmRoot, &message);
			if (!message.empty())
				host.Notify(message);
			if (ok)
				ctx.RecordOp("hierarchy", apply ? "prefab-apply" : "prefab-unpack",
					m_PrefabConfirmSource, message);
			else
				WLD_CORE_WARN("Prefab {0} failed: {1}", apply ? "apply" : "unpack", message);
			closeRequested = true;
		}
		else if (clicked == 0 || escapePressed)
			closeRequested = true;
		Wui::EndModalFrame(ctx);
		if (closeRequested && ctx.Modal() == frameDesc.Id)
			ClosePrefabConfirm(ctx, host);
	}

	//
	void HierarchyPanel::OpenCreatePrefabModal(Wui::WuiContext& ctx, PanelHost& host, Entity root)
	{
		if (!root.IsValid())
			return;
		m_CreateRoot = root;
		m_CreateOpen = true;
		m_CreateOpenedFrame = ctx.Frame();
		m_CreateFailure.clear();
		m_CreateFailureFor.clear();
		std::string name = root.HasComponent<TagComponent>()
			? StringPool::Get().NameOf(root.GetComponent<TagComponent>().Tag) : std::string();
		if (name.empty())
			name = "Prefab";
		m_CreateName = name;
		m_CreateFolders = Editor::AssetCatalog::Dirs();
		const std::string defaultFolder = "prefabs";
		if (std::find(m_CreateFolders.begin(), m_CreateFolders.end(), defaultFolder) == m_CreateFolders.end())
		{
			m_CreateFolders.push_back(defaultFolder);
			std::sort(m_CreateFolders.begin(), m_CreateFolders.end());
		}
		const auto found = std::find(m_CreateFolders.begin(), m_CreateFolders.end(), defaultFolder);
		m_CreateFolderIndex = found == m_CreateFolders.end()
			? 0 : static_cast<int>(found - m_CreateFolders.begin());
		ctx.SetModal(Wui::HashId("prefab.create.modal"));
		host.SetPanelModalOwner(Id());
		ctx.SetFocus(Wui::HashId("prefab.create.name"));
		ctx.RecordOp("hierarchy", "create-prefab-ask", name, defaultFolder);
	}

	void HierarchyPanel::CloseCreatePrefabModal(Wui::WuiContext& ctx, PanelHost& host)
	{
		m_CreateOpen = false;
		m_CreateRoot = Entity();
		m_CreateFailure.clear();
		m_CreateFailureFor.clear();
		m_CreateFolders.clear();
		m_CreateFolderIndex = 0;
		if (ctx.Modal() == Wui::HashId("prefab.create.modal"))
			ctx.ClearModal();
		ctx.ClosePopup(Wui::HashId("prefab.create.folder"));
		host.SetPanelModalOwner(std::string());
	}

	std::string HierarchyPanel::CreatePrefabBaseName() const
	{
		std::string name = m_CreateName;
		const auto notSpace = [](unsigned char ch) { return std::isspace(ch) == 0; };
		name.erase(name.begin(), std::find_if(name.begin(), name.end(), notSpace));
		name.erase(std::find_if(name.rbegin(), name.rend(), notSpace).base(), name.end());
		constexpr size_t kSuffixLength = 8;   // ".wprefab"
		if (name.size() > kSuffixLength)
		{
			std::string suffix = name.substr(name.size() - kSuffixLength);
			std::transform(suffix.begin(), suffix.end(), suffix.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (suffix == ".wprefab")
				name = name.substr(0, name.size() - kSuffixLength);
		}
		return name;
	}

	std::string HierarchyPanel::CreatePrefabTarget() const
	{
		const std::string name = CreatePrefabBaseName();
		std::string folder;
		if (m_CreateFolderIndex >= 0 && m_CreateFolderIndex < static_cast<int>(m_CreateFolders.size()))
			folder = m_CreateFolders[static_cast<size_t>(m_CreateFolderIndex)];
		std::string target = folder.empty() ? std::string() : (folder + "/");
		target += name.empty() ? std::string("(name)") : name;
		target += ".wprefab";
		return target;
	}

	std::string HierarchyPanel::CreatePrefabNameError() const
	{
		const std::string name = CreatePrefabBaseName();
		if (name.empty())
			return Wui::Tr("panel.hierarchy.create_prefab.name.empty", "Name cannot be empty");
		if (name == "." || name == "..")
			return Wui::Tr("panel.hierarchy.create_prefab.name.dot", "Name cannot be '.' or '..'");
		for (const char ch : name)
			if (ch == '\\' || ch == '/' || ch == ':' || ch == '*' || ch == '?'
				|| ch == '"' || ch == '<' || ch == '>' || ch == '|')
				return Wui::Tr("panel.hierarchy.create_prefab.name.illegal",
					"Name cannot contain \\ / : * ? \" < > |");
		if (name.back() == '.' || name.back() == ' ')
			return Wui::Tr("panel.hierarchy.create_prefab.name.trailing",
				"Name cannot end with a dot or a space");
		return {};
	}

	void HierarchyPanel::DrawCreatePrefabModal(Wui::WuiContext& ctx, PanelHost& host)
	{
		const Wui::WuiId modalId = Wui::HashId("prefab.create.modal");
		if (!m_CreateRoot.IsValid())
		{
			CloseCreatePrefabModal(ctx, host);
			return;
		}
		const Wui::WuiTheme& theme = host.Theme();
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId;
		frameDesc.Title = Wui::Tr("panel.hierarchy.create_prefab.title", "Create Prefab from Selection");
		frameDesc.Size = { 560.0f, 330.0f };
		Wui::WuiRect frame;
		bool escapePressed = false;
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, theme))
		{
			CloseCreatePrefabModal(ctx, host);
			return;
		}
		const Wui::WuiId nameId = Wui::HashId("prefab.create.name");
		const Wui::WuiId folderId = Wui::HashId("prefab.create.folder");
		const bool folderPopupWasOpen = ctx.IsPopupOpen(folderId);
		const bool justOpened = ctx.Frame() == m_CreateOpenedFrame;
		const float labelX = frame.X + 16.0f;
		const float fieldX = frame.X + 110.0f;
		const float fieldW = frame.W - 126.0f - 72.0f;

		Wui::Label(ctx, { labelX, frame.Y + 49.0f },
			Wui::Tr("panel.hierarchy.create_prefab.name", "Name"), theme.TextMuted, 13.0f);
		const Wui::WuiRect nameRect { fieldX, frame.Y + 44.0f, fieldW, 24.0f };
		const bool nameFocused = ctx.Focus() == nameId;
		Wui::TextFieldA11y nameA11y;
		nameA11y.Label = Wui::Tr("panel.hierarchy.create_prefab.name", "Name");
		nameA11y.Placeholder = Wui::Tr("panel.hierarchy.create_prefab.name.placeholder", "Prefab name");
		Wui::TextField(ctx, nameId, nameRect, m_CreateName, theme, nullptr, &nameA11y);
		const bool nameSubmitted = nameFocused && ctx.IsKeyPressed(KeyCodes::Enter);
		Wui::Label(ctx, { nameRect.X + nameRect.W + 8.0f, frame.Y + 50.0f }, ".wprefab",
			theme.TextMuted, 13.0f);
		RegisterAccessNode(nameId, "text-field", nameRect,
			Wui::Tr("panel.hierarchy.create_prefab.name", "Name"),
			m_CreateName.empty() ? nameA11y.Placeholder : m_CreateName, true,
			Wui::Tr("panel.hierarchy.create_prefab.name.tooltip",
				"Asset file name; the .wprefab suffix is added automatically (Enter = create)"), true);
		const std::string nameError = CreatePrefabNameError();
		if (!nameError.empty())
			Wui::Label(ctx, { fieldX, frame.Y + 71.0f }, nameError, theme.Danger, 12.0f);

		const std::string folderLabel = Wui::Tr("panel.hierarchy.create_prefab.folder", "Folder");
		Wui::Label(ctx, { labelX, frame.Y + 97.0f }, folderLabel, theme.TextMuted, 13.0f);
		const Wui::WuiRect folderRect { fieldX, frame.Y + 92.0f, fieldW, 24.0f };
		Wui::SearchableCombo(ctx, folderId, folderRect, folderLabel, m_CreateFolders,
			m_CreateFolderIndex, theme);
		const std::string folderText =
			(m_CreateFolderIndex >= 0 && m_CreateFolderIndex < static_cast<int>(m_CreateFolders.size()))
				? m_CreateFolders[static_cast<size_t>(m_CreateFolderIndex)] : std::string();
		RegisterAccessNode(folderId, "search-combo", folderRect, folderLabel, folderText, true,
			Wui::Tr("panel.hierarchy.create_prefab.folder.tooltip",
				"Folder under the content root (searchable); a missing folder is created on confirm"), true);
		const std::filesystem::path folderAbsolute =
			World::Paths::AssetRoot() / std::filesystem::path(folderText);
		if (!folderText.empty() && !std::filesystem::is_directory(folderAbsolute))
		{
			const std::string note = Wui::Tr("panel.hierarchy.create_prefab.folder.note",
				"Folder does not exist yet — it will be created");
			Wui::Label(ctx, { fieldX, frame.Y + 119.0f }, note, theme.Warning, 12.0f);
			RegisterAccessNode(Wui::HashId("prefab.create.folder.note"), "text",
				{ fieldX, frame.Y + 115.0f, fieldW, 16.0f }, note, note, true, note, false);
		}

		const std::string target = CreatePrefabTarget();
		if (!m_CreateFailure.empty() && m_CreateFailureFor != target)
		{
			m_CreateFailure.clear();
			m_CreateFailureFor.clear();
		}
		const std::string previewLabel = Wui::Tr("panel.hierarchy.create_prefab.preview.label", "Will create");
		Wui::Label(ctx, { labelX, frame.Y + 150.0f }, previewLabel, theme.TextMuted, 12.0f);
		Wui::Label(ctx, { fieldX, frame.Y + 148.0f }, target, theme.Text, 13.0f);
		RegisterAccessNode(Wui::HashId("prefab.create.preview"), "text",
			{ fieldX, frame.Y + 144.0f, fieldW, 20.0f }, previewLabel, target, true,
			Wui::Tr("panel.hierarchy.create_prefab.preview.tooltip",
				"Logical path of the file that will be written (folder + name + .wprefab)"), false);

		std::error_code existsError;
		const bool targetExists = nameError.empty() && std::filesystem::exists(
			World::Paths::AssetRoot() / std::filesystem::path(target), existsError);
		std::string warningText;
		if (!m_CreateFailure.empty())
			warningText = m_CreateFailure;
		else if (targetExists)
			warningText = Wui::Tr("panel.hierarchy.create_prefab.exists",
				"Already exists — continuing will overwrite ") + target;
		if (!warningText.empty())
			Wui::Label(ctx, { fieldX, frame.Y + 174.0f }, warningText, theme.Danger, 12.0f);
		RegisterAccessNode(Wui::HashId("prefab.create.warning"), "text",
			{ fieldX, frame.Y + 170.0f, fieldW, 18.0f },
			Wui::Tr("panel.hierarchy.create_prefab.warning.label", "Warning"), warningText, true,
			Wui::Tr("panel.hierarchy.create_prefab.warning.tooltip",
				"Red line = the target exists and would be overwritten; empty = no conflict"), false);

		const bool canCreate = nameError.empty();
		const float footerY = frame.Y + frame.H - Wui::ModalFooterPadding - Wui::ModalFooterHeight;
		const Wui::WuiRect okRect { frame.X + frame.W - 16.0f - 150.0f, footerY, 150.0f,
			Wui::ModalFooterHeight };
		const Wui::WuiRect cancelRect { okRect.X - 8.0f - 96.0f, footerY, 96.0f,
			Wui::ModalFooterHeight };
		const std::string okLabel = targetExists
			? Wui::Tr("panel.hierarchy.create_prefab.overwrite", "Overwrite")
			: Wui::Tr("panel.hierarchy.create_prefab.create", "Create Prefab");
		const std::string okTooltip = !canCreate
			? (nameError + " — " + Wui::Tr("panel.hierarchy.create_prefab.ok.disabled",
				"fix the name to enable this button"))
			: (targetExists
				? Wui::Tr("panel.hierarchy.create_prefab.overwrite.tooltip",
					"The file exists: overwrite it with the current subtree")
				: Wui::Tr("panel.hierarchy.create_prefab.create.tooltip",
					"Write the subtree as a .wprefab asset, then select it in the Content Browser"));
		const bool okClicked = ModalActionButton(ctx, Wui::HashId("prefab.create.ok"), okRect, okLabel,
			okTooltip, canCreate, true, theme);
		const bool cancelClicked = ModalActionButton(ctx, Wui::HashId("prefab.create.cancel"), cancelRect,
			Wui::Tr("panel.hierarchy.create_prefab.cancel", "Cancel"),
			Wui::Tr("panel.hierarchy.create_prefab.cancel.tooltip",
				"Close without writing anything (Esc)"), true, false, theme);

		bool closeRequested = false;
		if ((okClicked || (nameSubmitted && !justOpened)) && canCreate)
		{
			std::string message;
			if (host.CreatePrefabFromSelection(m_CreateRoot, target, targetExists, &message))
			{
				ctx.RecordOp("hierarchy", targetExists ? "prefab-overwrite" : "prefab-create",
					target, message);
				closeRequested = true;
			}
			else
			{
				m_CreateFailure = message.empty() ? std::string("create prefab failed") : message;
				m_CreateFailureFor = target;
				host.Notify(m_CreateFailure);
				WLD_CORE_WARN("Create prefab failed: {0}", m_CreateFailure);
			}
		}
		else if (cancelClicked)
			closeRequested = true;
		else if (escapePressed)
		{
			if (folderPopupWasOpen)
				ctx.ClosePopup(folderId);
			else
				closeRequested = true;
		}
		Wui::EndModalFrame(ctx);
		if (closeRequested && ctx.Modal() == modalId)
			CloseCreatePrefabModal(ctx, host);
	}

	bool HierarchyPanel::DebugInvokeRowClick(size_t index)
	{
		if (index >= m_Rows.size() || !m_Rows[index] || !m_Rows[index]->OnClick)
			return false;
		m_Rows[index]->OnClick();
		return true;
	}
}
