#include "wldpch.h"
#include "World/Core/StringPool.h"
#include "WUI/Panels/HierarchyPanel.h"
#include "WUI/Panels/PropertiesPanel.h"
#include "WUI/Panels/ClothAuthoring.h"
#include "WUI/Panels/DeformableInspector.inl"
#include "WUI/Common/EditorAssetCatalog.h"
#include "WUI/Common/EntityDrop.h"
#include "WUI/Common/PanelTargets.h"

#include "World/Core/KeyCodes.h"
#include "World/Command/CommandHistory.h"
#include "World/Scene/SelectionFilter.h"
#include "World/Scene/Components.h"
#include "World/Scene/Hierarchy.h"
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
		constexpr uint32_t kNoDrop = static_cast<uint32_t>(static_cast<entt::entity>(entt::null));

		// Persist UUIDs across destroy/undo; EnTT handles can change on recreation.
		class MoveHierarchyItem final : public IEditorCommand
		{
		public:
			struct Position { uint64_t Parent; size_t Index; };
			MoveHierarchyItem(const Ref<Scene>& scene, uint64_t child, Position before, Position after)
				: m_Scene(scene), m_Child(child), m_Before(before), m_After(after) {}
			void Execute() override { Apply(m_After); }
			void Undo() override { Apply(m_Before); }
			std::string_view GetName() const override { return "Move hierarchy item"; }
			bool Apply(Position where)
			{
				auto scene = m_Scene.lock();
				if (!scene || scene->IsActive()) return false;
				const Entity child = scene->GetEntityByUUID(m_Child);
				if (!child.IsValid()) return false;
				entt::entity parent = entt::null;
				if (where.Parent)
				{
					const Entity target = scene->GetEntityByUUID(where.Parent);
					if (!target.IsValid()) return false;
					parent = target;
				}
				return Hierarchy::InsertChild(scene->GetRegistry(), child, parent, where.Index);
			}
		private:
			std::weak_ptr<Scene> m_Scene;
			uint64_t m_Child;
			Position m_Before, m_After;
		};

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
			return ctx.RouteActionTarget(id, rect, "button", enabled).Activated;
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
		const auto menuId = [&](const char* key) {
			return ctx.PanelId().empty() || ctx.PanelId() == Id() ? Wui::HashId(key)
				: Wui::HashId((ctx.PanelId() + "/" + key).c_str());
		};
		const auto popup = menuId("hierarchy.context");
		const auto blankPopup = menuId("hierarchy.blankcontext");
		if (m_LastTreeScene.lock() != scene || (!scene && m_Root))
		{
			if (m_CreateOpen) CloseCreatePrefabModal(ctx, host);
			if (m_PrefabConfirm != PrefabConfirmAction::None) ClosePrefabConfirm(ctx, host);
			if (ctx.IsPopupOpen(popup)) ctx.ClosePopup(popup);
			if (ctx.IsPopupOpen(blankPopup)) ctx.ClosePopup(blankPopup);
			m_Context = {};
			if (!m_DragPayload.empty())
			{
				std::string payload;
				if (ctx.IsDragActive(&payload) && payload == m_DragPayload) ctx.EndDrag();
				m_DragPayload.clear();
				m_DragOwner = {};
			}
			m_Root.reset();
			m_Scroll.reset();
			m_Rows.clear();
			m_RowEntities.clear();
			m_LastOrderKey.clear();
			m_LastTreeScene = scene;
			m_Collapsed.clear();
			m_PrefabDropTarget.clear();
			m_PendingDropSource = kNoDrop;
			m_PendingDropHandle = {};
		}
		if (!scene)
		{
			Label(ctx, { rect.X + 8, rect.Y + 8 }, Wui::Tr("panel.workspace_tools.no_scene", "No scene open"),
				theme.TextMuted, theme.FontSizeBody);
			return;
		}

		const entt::registry& registry = static_cast<const Scene*>(scene.get())->GetRegistry();
		Wui::TextFieldA11y search;
		search.Label = search.Placeholder = Wui::Tr("panel.workspace_tools.search_tree", "Search hierarchy");
		const auto searchId = Wui::HashId("hierarchy.search");
		Wui::TextField(ctx, searchId, { rect.X + 4, rect.Y + 4, std::max(0.0f, rect.W - 8), 24 },
			m_Search, theme, nullptr, &search);
		const bool searching = !m_Search.empty();
		const auto& filter = host.GetSelectionFilter();
		const auto locked = [&](Entity entity)
		{
			return filter.GetLockedMask() != 0 &&
				filter.IsLayerLocked(SelectionFilter::ClassifyEntityLayer(entity, *scene));
		};
		uint64_t treeSig = 14695981039346656037ull;
		auto mixSig = [&treeSig](uint64_t v) { treeSig ^= v; treeSig *= 1099511628211ull; };
		mixSig(std::hash<std::string>{}(m_Search));
		mixSig(static_cast<uint64_t>(m_Collapsed.size()));
		for (uint32_t cid : m_Collapsed)
			mixSig(cid);
		mixSig(static_cast<uint64_t>(scene->PrefabInstances().size()));
		for (auto handle : registry.view<UUIDComponent>())
		{
			mixSig(static_cast<uint64_t>(static_cast<uint32_t>(handle)));
			if (const auto* tag = registry.try_get<TagComponent>(handle))
				mixSig(tag->Tag.Value);
			if (const auto* hc = registry.try_get<HierarchyComponent>(handle))
			{
				mixSig(static_cast<uint64_t>(static_cast<uint32_t>(hc->Parent)));
				for (const auto child : Hierarchy::ChildrenOf(registry, handle))
					mixSig(static_cast<uint32_t>(child));
			}
			if (registry.all_of<EditorOnlyComponent>(handle))
				mixSig(0xE0E0u);
			// Only the lock marker depends on classification. In the common
			// unlocked case avoid walking every component pool on every frame.
			mixSig(locked(Entity(scene.get(), handle)));
		}

		const bool treeUnchanged = m_Root
			&& m_LastTreeSignature == treeSig && m_Rows.size() == m_RowEntities.size();

		if (!treeUnchanged)
		{
		std::vector<Entity> entities;
		std::vector<uint32_t> depths;
		std::vector<uint8_t> prefabRoles;
		std::vector<std::string> prefabTips;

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

		std::unordered_set<uint32_t> matches;
		if (searching)
		{
			const auto lower = [](std::string text) {
				for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				return text;
			};
			const auto query = lower(m_Search);
			for (const auto handle : registry.view<UUIDComponent>())
			{
				if (lower(labelOf(handle)).find(query) == std::string::npos) continue;
				auto ancestor = handle;
				while (registry.valid(ancestor) && matches.insert(static_cast<uint32_t>(ancestor)).second)
				{
					const auto* hc = registry.try_get<HierarchyComponent>(ancestor);
					if (!hc) break;
					ancestor = hc->Parent;
				}
			}
		}
		std::unordered_set<uint32_t> visited;
		std::function<void(entt::entity, uint32_t, const Gameplay::PrefabInstanceRecord*)> visit =
			[&](entt::entity handle, uint32_t depth, const Gameplay::PrefabInstanceRecord* enclosingRecord)
		{
			constexpr uint32_t kMaxDisplayDepth = 64;
			if ((searching && !matches.count(static_cast<uint32_t>(handle)))
				|| !visited.insert(static_cast<uint32_t>(handle)).second)
				return;
			entities.push_back(Entity(scene.get(), handle));
			depths.push_back(std::min(depth, kMaxDisplayDepth));
			const Gameplay::PrefabInstanceRecord* ownRecord = scene->FindPrefabInstance(handle);
			const Gameplay::PrefabInstanceRecord* activeRecord = ownRecord ? ownRecord : enclosingRecord;
			prefabRoles.push_back(activeRecord ? (ownRecord ? 1 : 2) : 0);
			prefabTips.push_back(activeRecord ? PrefabRowTooltip(*activeRecord, ownRecord != nullptr)
				: std::string());

			if (!registry.any_of<HierarchyComponent>(handle))
				return;
			if (!searching && m_Collapsed.count(static_cast<uint32_t>(handle)))
			{
				// These descendants are reachable, just hidden. Do not resurrect
				// them in the disconnected/cyclic-node fallback below.
				const auto& children = Hierarchy::ChildrenOf(registry, handle);
				std::vector<entt::entity> pending(children.begin(), children.end());
				while (!pending.empty())
				{
					const auto next = pending.back();
					pending.pop_back();
					if (!registry.valid(next) || !visited.insert(static_cast<uint32_t>(next)).second) continue;
					const auto& nested = Hierarchy::ChildrenOf(registry, next);
					pending.insert(pending.end(), nested.begin(), nested.end());
				}
				return;
			}
			for (const entt::entity child : Hierarchy::ChildrenOf(registry, handle))
				if (registry.valid(child))
					visit(child, depth + 1, activeRecord);
		};
		for (const entt::entity root : roots)
			visit(root, 0, nullptr);
		for (auto handle : registry.view<UUIDComponent>())
			if (!visited.count(static_cast<uint32_t>(handle)))
				visit(handle, 0, nullptr);

		std::string orderKey = searching ? "filter" : "tree";
		for (size_t i = 0; i < entities.size(); ++i)
		{
			orderKey += std::to_string(depths[i]) + ":" + std::to_string(prefabRoles[i]) + (locked(entities[i]) ? ":L:" : "::")
				+ labelOf(entities[i]) + '\n';
		}

		if (!m_Root)
		{
			m_Root = std::make_shared<Wui::WuiBox>();
			m_Root->Direction = Wui::WuiDirection::Column;
			m_Scroll = std::make_shared<Wui::WuiScrollArea>();
			m_Root->Add(m_Scroll, { 0, 1e30f, 0, 1e30f, 1 });
		}

		m_LastTreeSignature = treeSig;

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
				const bool collapsed = !searching && m_Collapsed.find(static_cast<uint32_t>(static_cast<entt::entity>(entity)))
					!= m_Collapsed.end();
				const bool isEntLocked = locked(entity);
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
					if (!entity.IsValid() || entity.GetScene() != host.GetActiveScene().get()) return;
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
		m_RowPrefabRoles = std::move(prefabRoles);
		m_RowPrefabTips = std::move(prefabTips);
		for (size_t i = 0; i < m_Rows.size() && i < m_RowPrefabTips.size(); ++i)
			if (!m_RowPrefabTips[i].empty())
				m_Rows[i]->AccessTooltip = m_RowPrefabTips[i] + " — " + Wui::Tr("panel.hierarchy.row.tooltip",
					"Click to select this entity (shows in the Properties panel)");
		m_Scroll->ContentHeight = m_RowEntities.size() * 22.0f + 8.0f;
		}
		{
			const Entity selectedNow = host.GetSelectedEntity();
			for (size_t i = 0; i < m_Rows.size(); ++i)
				m_Rows[i]->Selected = (selectedNow == m_RowEntities[i]);
		}

		Wui::LayoutWidgetTree(m_Root, { rect.X + 4, rect.Y + 32, rect.W - 8, std::max(0.0f, rect.H - 36) });
		Wui::WuiPaintContext paint(ctx);
		m_Root->Paint(paint);

		for (size_t i = 0; i < m_Rows.size() && i < m_RowPrefabRoles.size(); ++i)
		{
			if (m_RowPrefabRoles[i] == 0 || !m_Rows[i])
				continue;
			const Wui::WuiRect rowRect = m_Rows[i]->Rect();
			const float slotX = rowRect.X + 6.0f + (m_Rows[i]->Indent - kPrefabMarkerSlot);
			const std::string& tip = (i < m_RowPrefabTips.size()) ? m_RowPrefabTips[i] : std::string();
			const uint32_t handle = static_cast<uint32_t>(static_cast<entt::entity>(m_RowEntities[i]));
			if (m_RowPrefabRoles[i] == 1)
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

		const bool keyboardOwner = ctx.KeyboardPanel() == ctx.BindingScope()
			&& !ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().BlocksShortcuts();
		if (keyboardOwner && !host.IsReadOnlyMode() && !ctx.HasOpenPopup() && !ctx.Modal()
			&& ctx.WasKeyPressed(KeyCodes::Delete))
		{
			Entity selected = host.GetSelectedEntity();
			if (selected.IsValid() && selected.GetScene() == scene.get() && !locked(selected)
				&& std::find(m_RowEntities.begin(), m_RowEntities.end(), selected) != m_RowEntities.end())
			{
				host.GetCommandHistory().PushAndExecute(
					std::make_unique<EntityDestroyCommand>(selected, "Destroy Entity"));
				host.SetSelectedEntity({});
				host.MarkDocumentDirty();
				return;
			}
		}

		if (m_RowEntities.empty())
		{
			const Wui::WuiRect emptyRect { rect.X + 8.0f, rect.Y + 32.0f,
				std::max(0.0f, rect.W - 16.0f), std::max(0.0f, rect.H - 40.0f) };
			const bool createRequested = Wui::EmptyState(ctx, emptyRect, std::string(),
				searching ? Wui::Tr("panel.workspace_tools.no_match", "No matching entities")
					: Wui::Tr("panel.hierarchy.empty.title", "No entities in this scene"),
				searching ? Wui::Tr("panel.workspace_tools.no_match.tip", "Change or clear the search text.")
					: Wui::Tr("panel.hierarchy.empty.hint",
					"Drag a model in from the Content Browser, or create an entity here."),
				searching || host.IsReadOnlyMode() ? std::string() : Wui::Tr("panel.hierarchy.empty.action", "Create Empty Entity"),
				Wui::HashId("hierarchy.empty.create"), theme);
			if (createRequested && !searching && !host.IsReadOnlyMode())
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
		bool dragging = ctx.IsDragActive(&dragPayload);
		const Editor::EntityDrop::Surface surface(ctx, host, *scene);
		const auto canDrag = [&](Entity item) {
			return !host.IsReadOnlyMode() && item.IsValid() && item.GetScene() == scene.get()
				&& !scene->IsPendingDestroy(item) && registry.all_of<UUIDComponent>(item)
				&& static_cast<uint64_t>(registry.get<UUIDComponent>(item).ID) && !locked(item);
		};
		// Only the row which captured the press may deliver the release. A
		// replacement entity, moved view or stale source generation cancels it.
		for (size_t i = 0; i < m_Rows.size(); ++i)
		{
			const auto item = m_RowEntities[i];
			if (ctx.Focus() != m_Rows[i]->Id() && item != m_DragOwner) continue;
			const auto input = m_Rows[i]->PointerInput(ctx);
			if (input.Pressed && input.Held && !input.Cancelled && canDrag(item))
			{
				m_DragOwner = item;
				m_DragPayload = Editor::EntityDrop::Payload(ctx, item, input.Generation);
				ctx.BeginDrag(m_Rows[i]->Id(), m_DragPayload);
			}
			if (item != m_DragOwner) continue;
			if (input.Held) ctx.SetCursor(Wui::WuiCursor::Hand);
			if (input.Released && dragging && dragPayload == m_DragPayload && surface.Ready())
			{
				if (!input.Cancelled && !ctx.WasKeyPressed(KeyCodes::Escape) && canDrag(item)
					&& Editor::EntityDrop::Payload(ctx, item, input.Generation) == dragPayload)
					surface.Deliver(input.ReleasePosition, dragPayload);
				ctx.EndDrag();
				dragging = false;
			}
		}
		if (!m_DragPayload.empty() && (!ctx.Input().MouseDown[0] || ctx.WasKeyPressed(KeyCodes::Escape)
			|| !canDrag(m_DragOwner) || PanelTargets::PointerCancelled(ctx)))
		{
			if (dragging && dragPayload == m_DragPayload && (surface.Ready() || ctx.WasKeyPressed(KeyCodes::Escape)
				|| !canDrag(m_DragOwner)))
			{
				ctx.EndDrag();
				dragging = false;
			}
			m_DragOwner = {};
			m_DragPayload.clear();
		}
		const auto sourceEntity = dragging ? Editor::EntityDrop::Resolve(*scene, dragPayload) : Entity{};
		const auto dropZone = [](const Wui::WuiRect& row, float y) {
			const float local = (y - row.Y) / std::max(1.f, row.H);
			return local < 0.25f ? 0u : local > 0.75f ? 2u : 1u;
		};
		const auto isPrefab = [](const std::string& payload) {
			return payload.rfind("file:", 0) == 0 && payload.size() > 13
				&& _stricmp(payload.c_str() + payload.size() - 8, ".wprefab") == 0;
		};
		const auto acceptPrefab = [&](const Wui::WuiRect& region, const std::string& key, uint64_t parent) {
			Editor::AssetDropBridge::Drop drop;
			if (!surface.Take(region, "hierarchy.prefab", key, "file:", drop) || !isPrefab(drop.Payload)) return;
			std::string message;
			if (!host.RequestPrefabPlacement(drop.Payload.substr(5), parent, &message) && !message.empty())
				host.Notify(message);
		};
		Entity hoveredRow;
		bool receivedEntity = false;
		float blankTop = m_Scroll->Rect().Y;
		if (dragging && dragPayload.rfind("entity:", 0) == 0)
		{
			m_PendingDropHandle = Entity();
			m_PendingDropSource = kNoDrop;
		}
		for (size_t i = 0; i < m_Rows.size(); ++i)
		{
			const Wui::WuiRect rowRect = m_Rows[i]->Rect();
			const auto visible = Wui::IntersectRect(rowRect, m_Scroll->Rect());
			if (visible.W <= 0 || visible.H <= 0) continue;
			blankTop = std::max(blankTop, visible.Y + visible.H);
			const bool hovered = ctx.IsHovered(rowRect) && ctx.IsHovered(m_Scroll->Rect());
			if (hovered) hoveredRow = m_RowEntities[i];
			const auto target = m_RowEntities[i];
			if (!canDrag(target)) continue;
			if (surface.Ready())
			{
				const auto key = Editor::EntityDrop::Address(target);
				acceptPrefab(visible, key, static_cast<uint64_t>(registry.get<UUIDComponent>(target).ID));
				Editor::AssetDropBridge::Drop drop;
				if (surface.Take(visible, "hierarchy.move", key, "entity:", drop))
				{
					const auto source = Editor::EntityDrop::Resolve(*scene, drop.Payload);
					if (source != target && canDrag(source))
					{
						m_PendingDropHandle = target;
						m_PendingDropSource = static_cast<uint32_t>(source);
						m_PendingDropZone = dropZone(rowRect, drop.Y);
						receivedEntity = true;
					}
				}
			}
			if (dragging && hovered && canDrag(sourceEntity) && sourceEntity != target)
			{
				const auto zone = dropZone(rowRect, ctx.Input().MousePos.y);
				if (!surface.Ready())
				{
					ctx.DropTarget(visible, "entity:");
					m_PendingDropHandle = target;
					m_PendingDropSource = static_cast<uint32_t>(sourceEntity);
					m_PendingDropZone = zone;
				}
				if (zone == 1)
					Wui::HighlightOutline(ctx, visible, theme.Accent, 2.0f, 2.0f);
				else
				{
					const float lineY = zone == 0 ? visible.Y : visible.Y + visible.H - 2.0f;
					Wui::PanelBackground(ctx, { visible.X, lineY, visible.W, 2.0f }, theme.Accent, 0.0f);
				}
			}
			if (dragging && hovered && isPrefab(dragPayload))
				Wui::HighlightOutline(ctx, visible, theme.Accent, 2.0f, 2.0f);
		}
		const auto list = m_Scroll->Rect();
		if (blankTop < list.Y + list.H)
			acceptPrefab({ list.X, blankTop, list.W, list.Y + list.H - blankTop }, "root", 0);
		// The drag context is shared by the entire window. Never consume another
		// panel's release or place a prefab just because the pointer passed over us.
		std::string acceptedPayload;
		const bool dropHere = ctx.IsHovered(m_Scroll->Rect()) && !host.IsReadOnlyMode();
		// Capture belongs to the source panel. Only EndFrame sees the window-wide
		// release, so register a candidate on every hovered frame, including the last.
		if (dragging) m_PrefabDropTarget.clear();
		if (dragging && dropHere && isPrefab(dragPayload))
		{
			const bool hasParent = hoveredRow.IsValid();
			const bool allowed = !hasParent || (!locked(hoveredRow) && registry.all_of<UUIDComponent>(hoveredRow));
			if (allowed)
			{
				ctx.DropTarget(m_Scroll->Rect(), "file:");
				m_PrefabDropTarget = dragPayload;
				m_PrefabTargetFrame = ctx.Frame();
				m_PrefabParentId = hasParent ? static_cast<uint64_t>(registry.get<UUIDComponent>(hoveredRow).ID) : 0;
			}
			else Wui::Tooltip(ctx, m_Scroll->Rect(), Wui::GetLanguage().rfind("zh", 0) == 0
				? "目标已锁定或失效。" : "The target is locked or unavailable.");
		}
		// WUI accepts at EndFrame. The cursor may already have moved on the next frame.
		if (!dragging && !m_PrefabDropTarget.empty())
		{
			std::string message;
			if (!host.IsReadOnlyMode() && ctx.Frame() == m_PrefabTargetFrame + 1 && ctx.AcceptDrop(&acceptedPayload, "file:")
				&& acceptedPayload == m_PrefabDropTarget &&
				!host.RequestPrefabPlacement(acceptedPayload.substr(5), m_PrefabParentId, &message) && !message.empty())
				host.Notify(message);
			m_PrefabDropTarget.clear();
		}
		if (!surface.Ready() && m_PendingDropSource != kNoDrop && ctx.AcceptDrop(&acceptedPayload, "entity:"))
		{
			const auto source = Editor::EntityDrop::Resolve(*scene, acceptedPayload);
			receivedEntity = canDrag(source) && static_cast<uint32_t>(source) == m_PendingDropSource;
		}
		if (receivedEntity && canDrag(m_PendingDropHandle))
		{
			const entt::entity child = static_cast<entt::entity>(m_PendingDropSource);
			const entt::entity target = m_PendingDropHandle;
			const auto parentOf = [&](entt::entity item) -> entt::entity {
				const auto* hc = registry.try_get<HierarchyComponent>(item);
				return hc ? hc->Parent : entt::null;
			};
			const auto uuid = [&](entt::entity item) -> uint64_t {
				const auto* component = registry.valid(item) ? registry.try_get<UUIDComponent>(item) : nullptr;
				return component ? static_cast<uint64_t>(component->ID) : 0;
			};
			if (uuid(child) && uuid(target) && !locked(Entity(scene.get(), child)) && !locked(m_PendingDropHandle))
			{
				const entt::entity from = parentOf(child);
				const entt::entity to = m_PendingDropZone == 1 ? target : parentOf(target);
				const int oldIndex = Hierarchy::GetChildIndex(registry, child);
				int newIndex = m_PendingDropZone == 1 ? static_cast<int>(Hierarchy::ChildrenOf(registry, target).size())
					: Hierarchy::GetChildIndex(registry, target) + (m_PendingDropZone == 2 ? 1 : 0);
				if (from == to && oldIndex >= 0 && oldIndex < newIndex) --newIndex;
				if ((from != to || (to != entt::null && oldIndex != newIndex))
					&& (to == entt::null || uuid(to)) && (from == entt::null || uuid(from)))
				{
					MoveHierarchyItem::Position before { uuid(from), static_cast<size_t>(std::max(0, oldIndex)) };
					MoveHierarchyItem::Position after { uuid(to), static_cast<size_t>(std::max(0, newIndex)) };
					auto command = std::make_unique<MoveHierarchyItem>(scene, uuid(child), before, after);
					if (command->Apply(after))
					{
						host.PushCommand(std::move(command));
						host.MarkDocumentDirty();
					}
				}
			}
		}
		if (!dragging && m_PendingDropSource != kNoDrop)
		{
			m_PendingDropHandle = Entity();
			m_PendingDropSource = kNoDrop;
			m_PendingDropZone = 1;
		}

		for (size_t i = 0; i < m_Rows.size(); ++i)
		{
			const Entity entity = m_RowEntities[i];
			if (searching || Hierarchy::ChildrenOf(registry, entity).empty())
				continue;
			const Wui::WuiRect rowRect = m_Rows[i]->Rect();
			const auto toggle = Wui::IntersectRect(m_Scroll->Rect(),
				{ rowRect.X + m_Rows[i]->Indent, rowRect.Y, 16.0f, rowRect.H });
			if (toggle.W <= 0.0f || toggle.H <= 0.0f) continue;
			const uint32_t handle = static_cast<uint32_t>(static_cast<entt::entity>(entity));
			const auto child = Wui::HashId(("hierarchy.expand." + std::to_string(handle)).c_str());
			const auto disclosure = ctx.RouteActionTarget(child, toggle, "tree-toggle", true,
				static_cast<uint64_t>(registry.get<UUIDComponent>(entity).ID));
			ctx.RegisterFocusable(child, toggle);
			Wui::DrawFocusRing(ctx, toggle, child, theme);
			if (disclosure.Activated)
			{
				if (m_Collapsed.find(handle) != m_Collapsed.end())
					m_Collapsed.erase(handle);
				else
					m_Collapsed.insert(handle);
				m_LastOrderKey.clear();
			}
			RegisterAccessNode(child, "tree-toggle", toggle, m_Rows[i]->Text,
				m_Collapsed.count(handle) ? "collapsed" : "expanded", true, {}, true);
		}

		struct MenuNavigation
		{
			float RootScroll = 0, ChildScroll = 0;
			Wui::WuiId Trigger = 0, Parent = 0;
			glm::vec2 Mouse {};
			bool FocusFirst = false, FocusChild = false;
		};
		auto& navigation = ctx.Persist<MenuNavigation>(Wui::HashId("hierarchy.menu.navigation"), {});
		const auto resetSubmenu = [&] {
			m_SubmenuPinned = false;
			m_ActiveSubmenuKey.clear();
			m_ActiveSubmenuParentRow = {};
			m_SubmenuPanel = {};
			navigation.ChildScroll = 0;
			navigation.FocusChild = false;
			navigation.Parent = 0;
		};
		const auto openMenu = [&](Wui::WuiId id, Wui::WuiId trigger) {
			ctx.ClosePopup(popup);
			ctx.ClosePopup(blankPopup);
			resetSubmenu();
			navigation = {};
			navigation.Trigger = trigger;
			navigation.Mouse = ctx.Input().MousePos;
			navigation.FocusFirst = true;
			ctx.OpenPopup(id);
		};
		// Declare the background first. The topmost visible entity owns a
		// secondary press even when the mouse has moved before this frame.
		const auto blank = PanelTargets::Press(ctx, "hierarchy.blank", m_Scroll->Rect());
		const bool menuKey = keyboardOwner && !ctx.HasOpenPopup() && !ctx.Modal()
			&& (ctx.WasKeyPressed(KeyCodes::Menu) || (ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10)));
		bool itemRightClicked = false;
		for (size_t i = 0; i < m_Rows.size(); ++i)
		{
			const auto visible = Wui::IntersectRect(m_Rows[i]->Rect(), m_Scroll->Rect());
			if (visible.W <= 0 || visible.H <= 0) continue;
			const auto id = m_Rows[i]->Id();
			const auto context = PanelTargets::ContextPress(ctx, id, visible, Wui::HashId(m_Rows[i]->AccessValue.c_str()));
			if ((context.Pressed || (menuKey && ctx.Focus() == id)) && m_RowEntities[i].IsValid())
			{
				itemRightClicked = true;
				host.SetSelectedEntity(m_RowEntities[i]);
				m_Context = m_RowEntities[i];
				m_MenuPos = context.Pressed ? context.PressPosition : glm::vec2(visible.X, visible.Y + visible.H);
				openMenu(popup, id);
			}
		}
		if (blank.Pressed && !itemRightClicked)
		{
			m_BlankMenuPos = blank.PressPosition;
			openMenu(blankPopup, ctx.Focus());
		}

		struct HierarchySubItem
		{
			Wui::WuiId Id = 0;
			std::string Label;
			std::function<void()> Action;
			bool Enabled = true;
			bool IsSeparator = false;
		};

		const auto computeSpawnPos = [&host]()
	{
		const auto gizmoCam = host.GetGizmoCamera();
		const float dist = (gizmoCam.Distance > 0.1f && gizmoCam.Distance < 50.0f) ? gizmoCam.Distance * 0.5f : 3.0f;
		return gizmoCam.Position + gizmoCam.Forward * dist;
	};

		const auto createEmpty = [&](Entity parent = Entity())
	{
		Entity created;
		if (scene->DeferStructuralChange([&created, parent](Scene& s)
			{
				created = Entity::CreateEntity(&s, parent.IsValid() ? "Empty Child" : "Empty Entity");
				created.AddComponent<TransformComponent>();
				if (parent.IsValid())
					Hierarchy::SetParent(s.GetRegistry(), static_cast<entt::entity>(created), static_cast<entt::entity>(parent));
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, parent.IsValid() ? "Create Child Entity" : "Create Entity"));
			host.MarkDocumentDirty();
		}
	};

		const auto createNetworkEntity = [&]()
	{
		if (host.IsReadOnlyMode())
			return;
		const UUID id;
		const glm::vec3 location = computeSpawnPos();
		if (!scene->DeferStructuralChange([id, location](Scene& target)
		{
			Entity created = Entity::CreateEntity(&target, "Network Entity", id);
			created.AddComponent<TransformComponent>().SetLocation(location);
			created.AddComponent<NetworkIdentityComponent>();
		}))
			return;
		Entity created = scene->GetEntityByUUID(static_cast<uint64_t>(id));
		if (created.IsValid())
		{
			host.SetSelectedEntity(created);
			ctx.Persist<bool>(Wui::HashId("prop.open.NetworkIdentityComponent"), true) = true;
			host.PushCommand(std::make_unique<EntityCreateCommand>(created,
				Wui::Tr("panel.network.identity.create", "Create Network Entity")));
			host.MarkDocumentDirty();
		}
	};

		const auto createCamera = [&]()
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
	};

		const auto createWhitebox = [&](WhiteboxComponent::ShapeType shape, const std::string& name, const glm::vec3& dim, uint8_t steps = 8, uint8_t subdivs = 16)
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createSplineRoad = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createLandscape = [&]()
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
	};

		const auto createOceanWater = [&]()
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
	};

		const auto createWeatherController = [&]()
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
	};

		const auto createWeatherVolume = [&]()
	{
		Entity created;
		if (scene->DeferStructuralChange([&created](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Weather Volume");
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
	};

		const auto createFoliage = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createAreaLight = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
			{
				created = Entity::CreateEntity(&targetScene, "Area Light");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				tc.SetRotation(glm::vec3(glm::radians(-35.0f), 0.0f, 0.0f));
				created.AddComponent<AreaLightComponent>();
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Area Light"));
			host.MarkDocumentDirty();
		}
	};

		const auto createSpotLight = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
			{
				created = Entity::CreateEntity(&targetScene, "Spot Light");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				tc.SetRotation(glm::vec3(glm::radians(-45.0f), 0.0f, 0.0f));
				created.AddComponent<SpotLight3DComponent>();
			}) && created.IsValid())
	{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Spot Light"));
			host.MarkDocumentDirty();
		}
	};

		const auto createGIProbe = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
			{
				created = Entity::CreateEntity(&targetScene, "GI Probe Volume");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.Location = spawnPos;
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
	};

		const auto createReflectionProbe = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
			{
				created = Entity::CreateEntity(&targetScene, "Reflection Probe");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.Location = spawnPos;
				created.AddComponent<ReflectionProbeComponent>();
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Reflection Probe"));
			host.MarkDocumentDirty();
		}
	};

		const auto createLightingSettings = [&]()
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
	};

		const auto createVolumetricFog = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& targetScene)
			{
				created = Entity::CreateEntity(&targetScene, "Volumetric Fog Volume");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.Location = spawnPos;
				auto& fog = created.AddComponent<VolumetricFogComponent>();
				fog.Density = 0.08f;
				fog.ScatteringColor = glm::vec3(0.85f, 0.9f, 1.0f);
			}) && created.IsValid())
	{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Volumetric Fog Volume"));
			host.MarkDocumentDirty();
		}
	};

		const auto createPhysicsVehicle = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createPhysicsRagdoll = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createBuoyantBody = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createSoftBody = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createDestructibleBody = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createPhysicsJoint = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos() + glm::vec3(0.0f, 1.5f, 0.0f);
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Physics Joint");
				auto& xf = created.AddComponent<TransformComponent>();
				xf.SetLocation(spawnPos);
				auto& mr = created.AddComponent<MeshRendererComponent>();
				mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
				mr.Color = glm::vec4(0.32f, 0.72f, 0.95f, 1.0f);
				auto& rb = created.AddComponent<RigidBody3DComponent>();
				rb.Type = RigidBody3DComponent::MotionType::Dynamic;
				rb.Mass = 5.0f;
				auto& col = created.AddComponent<BoxCollider3DComponent>();
				col.HalfExtents = glm::vec3(0.5f);
				auto& jt = created.AddComponent<JointComponent>();
				jt.Type = JointComponent::JointKind::Hinge;
				jt.Axis = glm::vec3(0.0f, 1.0f, 0.0f);
				jt.EnableMotor = true;
				jt.MotorTargetVelocity = 2.0f;
				jt.MotorMaxForce = 200.0f;
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Physics Joint"));
			host.MarkDocumentDirty();
		}
	};

		const auto createConvexCollider = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createDecal = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createAIAgent = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createPCGBiome = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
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
	};

		const auto createVFX = [&]()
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
	};

		const auto createStaticModel = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
			{
				created = Entity::CreateEntity(&s, "3D Static Model");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				auto& mr = created.AddComponent<MeshRendererComponent>();
				mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
				mr.Mesh = AssetRef::FromPath("engine/models/primitives/cube.wmodel");
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create 3D Static Model"));
			host.MarkDocumentDirty();
		}
	};

		const auto createSkinnedCharacter = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Animated Character");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				auto& smr = created.AddComponent<SkinnedMeshRendererComponent>();
				smr.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");
				smr.CastShadow = 1;
				smr.SkinningMode = 0;
				auto& ag = created.AddComponent<AnimGraphComponent>();
				ag.AnimGraphAsset = AssetRef::FromPath("engine/animation/mannequin_locomotion.wanimgraph");
				ag.PlaybackSpeed = 1.0f;
				created.AddComponent<MorphTargetComponent>();
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Animated Character"));
			host.MarkDocumentDirty();
		}
	};

		const auto createBoneSocket = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		uint64_t targetUuid = 0;
		Entity sel = host.GetSelectedEntity();
		if (sel.IsValid() && sel.GetScene() == scene.get() && sel.HasComponent<SkinnedMeshRendererComponent>() && sel.HasComponent<UUIDComponent>())
			targetUuid = static_cast<uint64_t>(sel.GetComponent<UUIDComponent>().ID);
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos, targetUuid](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Bone Socket Attachment");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				tc.SetScale(glm::vec3(0.18f));
				auto& mr = created.AddComponent<MeshRendererComponent>();
				mr.Primitive = MeshRendererComponent::PrimitiveShape::Cube;
				mr.Color = glm::vec4(0.95f, 0.72f, 0.20f, 1.0f);
				auto& bsa = created.AddComponent<BoneSocketAttachmentComponent>();
				bsa.TargetEntityUuid = targetUuid;
				bsa.SocketOrBoneName = StringPool::Get().InternName("Hand.R");
				bsa.Enabled = 1;
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Bone Socket Attachment"));
			host.MarkDocumentDirty();
		}
	};

		const auto createSequencer = [&]()
	{
		Entity created;
		if (scene->DeferStructuralChange([&created](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Level Sequencer");
				created.AddComponent<TransformComponent>();
				auto& seq = created.AddComponent<SequencerComponent>();
				seq.Duration = 5.0f;
				seq.PlaybackSpeed = 1.0f;
				seq.Loop = 1;
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Level Sequencer"));
			host.MarkDocumentDirty();
		}
	};

		const auto createAimIK = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Aim IK Character");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				auto& smr = created.AddComponent<SkinnedMeshRendererComponent>();
				smr.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");
				smr.CastShadow = 1;
				auto& ag = created.AddComponent<AnimGraphComponent>();
				ag.AnimGraphAsset = AssetRef::FromPath("engine/animation/mannequin_locomotion.wanimgraph");
				ag.PlaybackSpeed = 1.0f;
				auto& aim = created.AddComponent<AimIkComponent>();
				aim.TargetWorldPos = spawnPos + glm::vec3(0.0f, 1.55f, 3.0f);
				aim.AimBone = StringPool::Get().InternName("Head");
				aim.Weight = 1.0f;
				aim.MaxYawDeg = 70.0f;
				aim.MaxPitchDeg = 45.0f;
				aim.Enabled = 1;
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Aim IK Controller"));
			host.MarkDocumentDirty();
		}
	};

		const auto createSpringBone = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Spring Bone Character");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				auto& smr = created.AddComponent<SkinnedMeshRendererComponent>();
				smr.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");
				smr.CastShadow = 1;
				auto& ag = created.AddComponent<AnimGraphComponent>();
				ag.AnimGraphAsset = AssetRef::FromPath("engine/animation/mannequin_locomotion.wanimgraph");
				ag.PlaybackSpeed = 1.0f;
				auto& sb = created.AddComponent<SpringBoneComponent>();
				sb.RootBone = StringPool::Get().InternName("Head");
				sb.Stiffness = 18.0f;
				sb.Damping = 0.85f;
				sb.ColliderRadius = 0.12f;
				sb.WindInfluence = 0.6f;
				sb.ChainDepth = 3;
				sb.Enabled = 1;
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Spring Bone Chain"));
			host.MarkDocumentDirty();
		}
	};

		const auto createFabrikIK = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
			{
				created = Entity::CreateEntity(&s, "FABRIK IK Character");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				auto& smr = created.AddComponent<SkinnedMeshRendererComponent>();
				smr.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");
				smr.CastShadow = 1;
				auto& ag = created.AddComponent<AnimGraphComponent>();
				ag.AnimGraphAsset = AssetRef::FromPath("engine/animation/mannequin_locomotion.wanimgraph");
				ag.PlaybackSpeed = 1.0f;
				auto& fb = created.AddComponent<FabrikIkComponent>();
				fb.RootBone = StringPool::Get().InternName("UpperArm.R");
				fb.TipBone = StringPool::Get().InternName("Hand.R");
				fb.TargetWorldPos = spawnPos + glm::vec3(-0.22f, 1.42f, 0.35f);
				fb.Weight = 1.0f;
				fb.Tolerance = 0.005f;
				fb.MaxIterations = 12;
				fb.Enabled = 1;
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create FABRIK IK Character"));
			host.MarkDocumentDirty();
		}
	};

		const auto createMotionMatchingCharacter = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Motion Matching Character");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				auto& smr = created.AddComponent<SkinnedMeshRendererComponent>();
				smr.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");
				smr.CastShadow = 1;
				auto& mm = created.AddComponent<MotionMatchingComponent>();
				mm.DatabaseAsset = AssetRef::FromPath("engine/animation/mannequin_locomotion.wmm");
				mm.DesiredVelocity = glm::vec3(0.0f, 0.0f, 1.6f);
				mm.Enabled = 1;
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Motion Matching Character"));
			host.MarkDocumentDirty();
		}
	};

		const auto createSkinnedClothCharacter = [&]()
	{
		const glm::vec3 spawnPos = computeSpawnPos();
		Entity created;
		if (scene->DeferStructuralChange([&created, spawnPos](Scene& s)
			{
				created = Entity::CreateEntity(&s, "Skinned Cloth Character");
				auto& tc = created.AddComponent<TransformComponent>();
				tc.SetLocation(spawnPos);
				auto& smr = created.AddComponent<SkinnedMeshRendererComponent>();
				smr.Mesh = AssetRef::FromPath("engine/models/characters/mannequin.wmodel");
				smr.CastShadow = 1;
				smr.SkinningMode = 1;
				auto& ag = created.AddComponent<AnimGraphComponent>();
				ag.AnimGraphAsset = AssetRef::FromPath("engine/animation/mannequin_locomotion.wanimgraph");
				ag.PlaybackSpeed = 1.0f;
				auto& mt = created.AddComponent<MorphTargetComponent>();
				mt.Enabled = 1;
				mt.ApplyToShadow = 1;
				mt.GlobalWeightScale = 1.0f;
				auto& cloth = created.AddComponent<CharacterClothComponent>();
				cloth.StretchStiffness = 0.92f;
				cloth.BendStiffness = 0.25f;
				cloth.Damping = 0.04f;
				cloth.GravityScale = 1.0f;
				cloth.WindInfluence = 0.75f;
				cloth.MaxTetherDist = 0.35f;
				cloth.CapsuleRadius = 0.09f;
				cloth.PinTopRatio = 0.18f;
				cloth.TargetSubmesh = -1;
				cloth.Substeps = 4;
				cloth.Enabled = 1;
				cloth.CollideWithSkeleton = 1;
				cloth.ShowCollisionCapsules = 1;
				auto& psd = created.AddComponent<PoseSpaceDeformerComponent>();
				psd.KernelSigmaDeg = 35.0f;
				psd.Weight = 1.0f;
				psd.SmoothSpeed = 15.0f;
				psd.DriverBone0 = StringPool::Get().InternName("UpperArm.L");
				psd.DriverBone1 = StringPool::Get().InternName("UpperArm.R");
				psd.TargetMorphSlot0 = 0;
				psd.TargetMorphSlot1 = 1;
				psd.KernelType = 0;
				psd.Enabled = 1;
				auto& uro = created.AddComponent<AnimOptimizationComponent>();
				uro.FullRateDist = 15.0f;
				uro.HalfRateDist = 35.0f;
				uro.QuarterRateDist = 70.0f;
				uro.DisableSecondaryDist = 25.0f;
				uro.OffscreenRateDivisor = 4;
				uro.InterpolateSkippedFrames = 1;
				uro.Enabled = 1;
			}) && created.IsValid())
		{
			host.SetSelectedEntity(created);
			host.PushCommand(std::make_unique<EntityCreateCommand>(created, "Create Skinned Cloth Character"));
			host.MarkDocumentDirty();
		}
	};

		const auto getSubmenuItems = [&](const std::string& key, const Gameplay::PrefabInstanceRecord* record) -> std::vector<HierarchySubItem>
	{
		if (key == "3d_object")
		{
			return {
				{ Wui::HashId("hierarchy.sub.wb_cube"), Wui::Tr("panel.hierarchy.create_whitebox_cube", "Whitebox Cube"), [=] { createWhitebox(WhiteboxComponent::ShapeType::Box, "Whitebox Cube", glm::vec3(2.0f)); } },
				{ Wui::HashId("hierarchy.sub.wb_cyl"), Wui::Tr("panel.hierarchy.create_whitebox_cylinder", "Whitebox Cylinder"), [=] { createWhitebox(WhiteboxComponent::ShapeType::Cylinder, "Whitebox Cylinder", glm::vec3(2.0f), 8, 16); } },
				{ Wui::HashId("hierarchy.sub.wb_sph"), Wui::Tr("panel.hierarchy.create_whitebox_sphere", "Whitebox Sphere"), [=] { createWhitebox(WhiteboxComponent::ShapeType::Sphere, "Whitebox Sphere", glm::vec3(2.0f), 8, 3); } },
				{ Wui::HashId("hierarchy.sub.wb_stairs"), Wui::Tr("panel.hierarchy.create_whitebox_stairs", "Whitebox Stairs"), [=] { createWhitebox(WhiteboxComponent::ShapeType::Stairs, "Whitebox Stairs", glm::vec3(2.0f, 2.0f, 3.0f), 8); } },
				{ Wui::HashId("hierarchy.sub.wb_wedge"), Wui::Tr("panel.hierarchy.create_whitebox_wedge", "Whitebox Wedge"), [=] { createWhitebox(WhiteboxComponent::ShapeType::Wedge, "Whitebox Wedge", glm::vec3(2.0f, 2.0f, 4.0f)); } },
				{ Wui::HashId("hierarchy.sub.spline"), Wui::Tr("panel.hierarchy.create_spline_road", "3D Spline Road"), [=] { createSplineRoad(); } },
				{ Wui::HashId("hierarchy.sub.static_model"), Wui::Tr("panel.hierarchy.create_static_model", "3D Static Model"), [=] { createStaticModel(); } },
				{ Wui::HashId("hierarchy.sub.skinned_char"), Wui::Tr("panel.hierarchy.create_skinned_character", "Skinned Character (Animated)"), [=] { createSkinnedCharacter(); } },
				{ Wui::HashId("hierarchy.sub.skinned_cloth_char_3d"), Wui::Tr("panel.hierarchy.create_skinned_cloth_character", "Skinned Cloth Character"), [=] { createSkinnedClothCharacter(); } },
				{ Wui::HashId("hierarchy.sub.bone_socket"), Wui::Tr("panel.hierarchy.create_bone_socket", "Bone Socket Attachment"), [=] { createBoneSocket(); } },
			};
		}
		if (key == "environment")
		{
			return {
				{ Wui::HashId("hierarchy.sub.landscape"), Wui::Tr("panel.hierarchy.create_landscape", "3D Landscape"), [=] { createLandscape(); } },
				{ Wui::HashId("hierarchy.sub.ocean"), Wui::Tr("panel.hierarchy.create_ocean_water", "Ocean Water Surface"), [=] { createOceanWater(); } },
				{ Wui::HashId("hierarchy.sub.weather"), Wui::Tr("panel.hierarchy.create_weather", "Weather Controller"), [=] { createWeatherController(); } },
				{ Wui::HashId("hierarchy.sub.weathervol"), Wui::Tr("panel.hierarchy.create_weather_volume", "Weather Volume"), [=] { createWeatherVolume(); } },
				{ Wui::HashId("hierarchy.sub.foliage"), Wui::Tr("panel.hierarchy.create_foliage", "Foliage Interaction Entity"), [=] { createFoliage(); } },
			};
		}
		if (key == "lighting")
		{
			return {
				{ Wui::HashId("hierarchy.sub.arealight"), Wui::Tr("panel.hierarchy.create_area_light", "Area Light"), [=] { createAreaLight(); } },
				{ Wui::HashId("hierarchy.sub.spotlight"), Wui::Tr("panel.hierarchy.create_spot_light", "Spot Light"), [=] { createSpotLight(); } },
				{ Wui::HashId("hierarchy.sub.giprobe"), Wui::Tr("panel.hierarchy.create_gi_probe_volume", "GI Probe Volume"), [=] { createGIProbe(); } },
				{ Wui::HashId("hierarchy.sub.reflectionprobe"), Wui::Tr("panel.hierarchy.create_reflection_probe", "Reflection Probe"), [=] { createReflectionProbe(); } },
				{ Wui::HashId("hierarchy.sub.lightsettings"), Wui::Tr("panel.hierarchy.create_lighting_settings", "Lighting & Post-Process Volume"), [=] { createLightingSettings(); } },
				{ Wui::HashId("hierarchy.sub.volfog"), Wui::Tr("panel.hierarchy.create_volumetric_fog", "Volumetric Fog Volume"), [=] { createVolumetricFog(); } },
			};
		}
		if (key == "cloth")
		{
			const auto names = ClothAuthoring::ShapeNames();
			const char* ids[] = { "curtain", "flag", "cape", "skirt", "table", "net", "custom", "scarf" };
			std::vector<HierarchySubItem> items;
			for (uint8_t i = 0; i < names.size(); ++i)
			{
				const bool available = i != 6 || ClothAuthoring::CanConvert(host.GetSelectedEntity());
				const auto label = i != 6 ? names[i] : available
					? Wui::Tr("panel.hierarchy.cloth.convert", "Use selected model")
					: Wui::Tr("panel.hierarchy.cloth.need_model", "Custom mesh (select a model)");
				items.push_back({ Wui::HashId((std::string("hierarchy.sub.cloth.") + ids[i]).c_str()), label,
					[&host, computeSpawnPos, i, name = names[i]] { ClothAuthoring::Create(host, computeSpawnPos(), i, name); },
					available && !host.IsReadOnlyMode() });
			}
			return items;
		}
		if (key == "physics")
		{
			return {
				{ Wui::HashId("hierarchy.sub.vehicle"), Wui::Tr("panel.hierarchy.create_physics_vehicle", "Physics Vehicle"), [=] { createPhysicsVehicle(); } },
				{ Wui::HashId("hierarchy.sub.ragdoll"), Wui::Tr("panel.hierarchy.create_physics_ragdoll", "Physics Ragdoll"), [=] { createPhysicsRagdoll(); } },
				{ Wui::HashId("hierarchy.sub.buoyant"), Wui::Tr("panel.hierarchy.create_buoyant_body", "Buoyant RigidBody"), [=] { createBuoyantBody(); } },
				{ Wui::HashId("hierarchy.sub.softbody"), Wui::Tr("panel.hierarchy.create_soft_body", "XPBD Soft Body"), [=] { createSoftBody(); } },
				{ Wui::HashId("hierarchy.sub.destructible"), Wui::Tr("panel.hierarchy.create_destructible_body", "Destructible Body"), [=] { createDestructibleBody(); } },
				{ Wui::HashId("hierarchy.sub.convex"), Wui::Tr("panel.hierarchy.create_convex_collider", "Convex Collider 3D"), [=] { createConvexCollider(); } },
				{ Wui::HashId("hierarchy.sub.joint"), Wui::Tr("panel.hierarchy.create_physics_joint", "Physics Joint Constraint"), [=] { createPhysicsJoint(); } },
			};
		}
		if (key == "gameplay")
		{
			return {
				{ Wui::HashId("hierarchy.sub.network"), Wui::Tr("panel.network.identity.entity", "Network Entity"),
					[=] { createNetworkEntity(); }, !host.IsReadOnlyMode() },
				{ Wui::HashId("hierarchy.sub.ai"), Wui::Tr("panel.hierarchy.create_ai_agent", "AI Agent (BT Controller)"), [=] { createAIAgent(); } },
				{ Wui::HashId("hierarchy.sub.pcg"), Wui::Tr("panel.hierarchy.create_pcg", "PCG Biome Generator"), [=] { createPCGBiome(); } },
				{ Wui::HashId("hierarchy.sub.decal"), Wui::Tr("panel.hierarchy.create_decal", "Decal Projector"), [=] { createDecal(); } },
				{ Wui::HashId("hierarchy.sub.vfx"), Wui::Tr("panel.hierarchy.create_vfx", "VFX Entity"), [=] { createVFX(); } },
				{ Wui::HashId("hierarchy.sub.sequencer"), Wui::Tr("panel.hierarchy.create_sequencer", "Level Sequencer"), [=] { createSequencer(); } },
				{ Wui::HashId("hierarchy.sub.aim_ik"), Wui::Tr("panel.hierarchy.create_aim_ik", "Aim IK Controller"), [=] { createAimIK(); } },
				{ Wui::HashId("hierarchy.sub.spring_bone"), Wui::Tr("panel.hierarchy.create_spring_bone", "Spring Bone Chain"), [=] { createSpringBone(); } },
				{ Wui::HashId("hierarchy.sub.fabrik_ik"), Wui::Tr("panel.hierarchy.create_fabrik_ik", "FABRIK Multi-Bone IK Character"), [=] { createFabrikIK(); } },
				{ Wui::HashId("hierarchy.sub.motion_matching"), Wui::Tr("panel.hierarchy.create_motion_matching", "Motion Matching Character"), [=] { createMotionMatchingCharacter(); } },
				{ Wui::HashId("hierarchy.sub.skinned_cloth_char"), Wui::Tr("panel.hierarchy.create_skinned_cloth_character", "Skinned Cloth Character"), [=] { createSkinnedClothCharacter(); } },
			};
		}
		if (key == "prefab" && record)
		{
			const Entity instanceRoot(scene.get(), record->Root);
			const bool sourceMissing = record->PrefabPath.empty();
			const bool canRevert = !sourceMissing && Gameplay::CanRevert(*record, *scene);
			return {
				{ Wui::HashId("hierarchy.prefabrevert"), Wui::Tr("panel.hierarchy.prefab.revert", "Revert to Asset"),
					[&host, instanceRoot] {
						std::string message;
						if (!host.PrefabInstanceRevert(instanceRoot, &message))
							host.Notify(message);
					}, canRevert },
				{ Wui::HashId("hierarchy.prefabapply"), Wui::Tr("panel.hierarchy.prefab.apply", "Apply to Asset"),
					[this, &ctx, &host, instanceRoot, record] {
						OpenPrefabConfirm(ctx, host, PrefabConfirmAction::Apply, instanceRoot, record->PrefabPath);
					}, !sourceMissing },
				{ Wui::HashId("hierarchy.prefabunpack"), Wui::Tr("panel.hierarchy.prefab.unpack", "Unpack (break link)"),
					[this, &ctx, &host, instanceRoot, record] {
					OpenPrefabConfirm(ctx, host, PrefabConfirmAction::Unpack, instanceRoot, record->PrefabPath);
					}, true },
			};
		}
		return {};
	};

		struct HierarchyMenuEntry
		{
			enum class Kind { Action, Submenu, Separator };
			Kind Type = Kind::Action;
			Wui::WuiId Id = 0;
			std::string Label;
			std::string SubKey;
			std::function<void()> Action;
			bool Enabled = true;
			std::string Tooltip;
		};

		const auto renderHierarchyMenu = [&](Wui::WuiId popupId, const glm::vec2& menuPos,
			const std::vector<HierarchyMenuEntry>& entries, const Gameplay::PrefabInstanceRecord* record)
		{
			if (!ctx.IsPopupOpen(popupId)) return;
			using Kind = HierarchyMenuEntry::Kind;
			const auto viewport = ctx.ViewportSize();
			const auto mouse = ctx.Input().MousePos;
			const bool moved = mouse.x != navigation.Mouse.x || mouse.y != navigation.Mouse.y;
			navigation.Mouse = mouse;
			constexpr float pad = 4, rowH = 24, barW = 12;
			const auto heightOf = [=](const HierarchyMenuEntry& item) { return item.Type == Kind::Separator ? 2 * pad : rowH; };
			const auto fit = [&](const std::vector<HierarchyMenuEntry>& rows, glm::vec2 origin, float available) {
				float width = 208, height = 2 * pad;
				for (const auto& row : rows)
				{
					height += heightOf(row);
					if (row.Type == Kind::Separator) continue;
					const bool copy = row.Id == Wui::HashId("hierarchy.duplicate") || row.Id == Wui::HashId("hierarchy.duplicatesel");
					const float hint = row.Type == Kind::Submenu ? 32.0f : copy ? 72.0f : 40.0f;
					width = std::max(width, ctx.MeasureTextWidth(Wui::LocalizeLiteral(row.Label), theme.FontSizeBody) + 48 + hint);
				}
				height = std::min(height, std::max(0.0f, viewport.y - 2 * pad));
				width = std::min(width, std::max(0.0f, available));
				return Wui::WuiRect {
					std::clamp(origin.x, pad, std::max(pad, viewport.x - width - pad)),
					std::clamp(origin.y, pad, std::max(pad, viewport.y - height - pad)), width, height };
			};
			const auto panel = fit(entries, menuPos, viewport.x - 2 * pad);
			const float left = panel.X - pad, right = viewport.x - panel.X - panel.W - pad;
			const bool compact = std::max(left, right) < 192.0f;
			const bool back = !m_ActiveSubmenuKey.empty() &&
				(ctx.WasKeyPressed(KeyCodes::Left) || ctx.WasKeyPressed(KeyCodes::Escape));
			if (back)
			{
				ctx.SetFocus(navigation.Parent);
				resetSubmenu();
			}
			else if (ctx.WasKeyPressed(KeyCodes::Escape))
			{
				ctx.ClosePopup(popupId);
				ctx.SetFocus(navigation.Trigger);
				return;
			}
			const auto backId = Wui::HashId("hierarchy.menu.back");
			std::function<void()> pending;
			bool returnToParent = false;
			const auto draw = [&](const std::vector<HierarchyMenuEntry>& rows, const Wui::WuiRect& surface,
				float& scroll, bool child, bool focusFirst)
			{
				const Wui::WuiRect area { surface.X + pad, surface.Y + pad, std::max(0.0f, surface.W - 2 * pad),
					std::max(0.0f, surface.H - 2 * pad) };
				float total = 0;
				for (const auto& row : rows) total += heightOf(row);
				const bool overflow = total > area.H;
				const bool focusHere = std::any_of(rows.begin(), rows.end(),
					[&](const auto& item) { return item.Id && item.Id == ctx.Focus(); });
				const bool keys = focusHere || (!ctx.Focus() && child == m_SubmenuPinned);
				const bool up = keys && ctx.WasKeyTriggered(KeyCodes::Up);
				const bool down = keys && ctx.WasKeyTriggered(KeyCodes::Down);
				const bool home = keys && ctx.WasKeyPressed(KeyCodes::Home);
				const bool end = keys && ctx.WasKeyPressed(KeyCodes::End);
				if (focusFirst || up || down || home || end)
				{
					const int n = static_cast<int>(rows.size());
					const auto focused = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.Id == ctx.Focus(); });
					int index = static_cast<int>(focused - rows.begin());
					const int step = up || end ? -1 : 1;
					if (focusFirst || home || end || index == n) index = step < 0 ? 0 : -1;
					for (int count = 0; count < n; ++count)
					{
						index = (index + step + n) % n;
						const auto& item = rows[index];
						if (item.Type == Kind::Separator || !item.Enabled || (focusFirst && item.Id == backId)) continue;
						ctx.SetFocus(item.Id);
						float top = 0;
						for (int j = 0; j < index; ++j) top += heightOf(rows[j]);
						scroll = std::max(top + rowH - area.H, std::min(scroll, top));
						break;
					}
				}

				Wui::MenuSurface(ctx, surface, theme);
				ctx.RegisterOverlayRect(surface);
				Wui::BeginScrollArea(ctx, area, total, scroll, theme);
				float y = area.Y - scroll;
				for (const auto& item : rows)
				{
					const auto height = heightOf(item);
					const Wui::WuiRect row { area.X, y, area.W - (overflow ? barW : 0.0f), height };
					y += height;
					const auto visible = Wui::IntersectRect(row, area);
					if (visible.H <= 0) continue;
					if (item.Type == Kind::Separator)
					{
						Wui::ContextMenuSeparator(ctx, row, theme);
						continue;
					}
					const bool submenu = item.Type == Kind::Submenu;
					const bool copy = item.Id == Wui::HashId("hierarchy.duplicate") || item.Id == Wui::HashId("hierarchy.duplicatesel");
					const bool erase = item.Id == Wui::HashId("hierarchy.delete") || item.Id == Wui::HashId("hierarchy.deletesel");
					const bool edit = item.Id == Wui::HashId("hierarchy.toggle_editor_only") ||
						item.Id == Wui::HashId("hierarchy.setparent") || item.Id == Wui::HashId("hierarchy.unparent")
						|| (child && m_ActiveSubmenuKey == "prefab");
					const auto* icon = erase ? "remove" : copy ? "copy" : submenu ? "folder"
						: item.Id == backId ? "open" : edit ? "edit" : "add";
					const auto* hint = erase ? "Del" : copy ? "Ctrl+D" : submenu ? "→" : item.Id == backId ? "←" : "";
					const bool hover = ctx.IsHovered(visible);
					if (submenu && item.SubKey == m_ActiveSubmenuKey)
					{
						m_ActiveSubmenuParentRow = visible;
						Wui::PanelBackground(ctx, row, theme.Selection, theme.Radius);
					}
					const bool clicked = Wui::MenuCommand(ctx, item.Id, row, item.Label, theme, icon, hint, item.Enabled, erase);
					if (hover && !item.Tooltip.empty()) ctx.SetTooltip(item.Tooltip);
					if (submenu && item.Enabled)
					{
						const bool enter = clicked || (ctx.Focus() == item.Id && ctx.WasKeyPressed(KeyCodes::Right));
						// When there is only room for one page, hovering must not
						// hide the command the user is about to click.
						if (enter || (!compact && !m_SubmenuPinned && hover && moved && !back))
						{
							if (m_ActiveSubmenuKey != item.SubKey) navigation.ChildScroll = 0;
							m_ActiveSubmenuKey = item.SubKey;
							m_ActiveSubmenuParentRow = visible;
							navigation.Parent = item.Id;
							m_SubmenuPinned = enter;
							navigation.FocusChild = enter;
						}
					}
					else if (clicked && item.Enabled)
					{
						if (item.Id == backId) returnToParent = true;
						else pending = item.Action;
					}
					else if (!child && !m_SubmenuPinned && moved && hover && mouse.x < panel.X + panel.W - 12)
						resetSubmenu();
				}
				Wui::EndScrollArea(ctx);
				if (overflow)
					Wui::ScrollBar(ctx, Wui::HashId(child ? "hierarchy.menu.child.scroll" : "hierarchy.menu.root.scroll"),
						{ area.X + area.W - barW, area.Y, barW, area.H }, total, area.H, scroll, theme, false);
			};

			ctx.PushOverlay();
			const bool childOnly = compact && !m_ActiveSubmenuKey.empty();
			if (childOnly && !m_SubmenuPinned)
			{
				m_SubmenuPinned = true;
				navigation.FocusChild = true;
			}
			if (!childOnly)
			{
				draw(entries, panel, navigation.RootScroll, false, navigation.FocusFirst);
				navigation.FocusFirst = false;
			}
			if (!m_ActiveSubmenuKey.empty())
			{
				std::vector<HierarchyMenuEntry> children;
				if (compact)
					children.push_back({ Kind::Action, backId, Wui::Tr("asset.field.back", "Back") });
				for (const auto& item : getSubmenuItems(m_ActiveSubmenuKey, record))
					children.push_back({ item.IsSeparator ? Kind::Separator : Kind::Action,
						item.Id, item.Label, {}, item.Action, item.Enabled });
				if (children.size() == (compact ? 1u : 0u)) resetSubmenu();
				else
				{
					const bool onRight = right >= left;
					const auto origin = compact ? glm::vec2(panel.X, panel.Y)
						: glm::vec2(onRight ? panel.X + panel.W : pad, m_ActiveSubmenuParentRow.Y - pad);
					m_SubmenuPanel = fit(children, origin, compact ? viewport.x - 2 * pad : std::max(left, right));
					if (!compact && !onRight) m_SubmenuPanel.X = panel.X - m_SubmenuPanel.W;
					draw(children, m_SubmenuPanel, navigation.ChildScroll, true, navigation.FocusChild);
					navigation.FocusChild = false;
				}
			}
			ctx.PopOverlay();

			if (returnToParent)
			{
				ctx.SetFocus(navigation.Parent);
				resetSubmenu();
			}
			if (pending)
			{
				ctx.ClosePopup(popupId);
				ctx.SetFocus(navigation.Trigger);
				resetSubmenu();
				pending();
			}
			else
			{
				if (!childOnly) ctx.PushHoverBlocker(panel);
				if (!m_ActiveSubmenuKey.empty()) ctx.PushHoverBlocker(m_SubmenuPanel);
				if (childOnly || !ctx.HitTestRaw(m_SubmenuPanel, mouse))
					ctx.ClosePopupsOnOutsideClick({ popupId }, childOnly ? m_SubmenuPanel : panel);
				if (!ctx.IsPopupOpen(popupId)) ctx.SetFocus(navigation.Trigger);
			}
		};

		if (ctx.IsPopupOpen(popup) && (!m_Context.IsValid() || m_Context.GetScene() != scene.get()))
			ctx.ClosePopup(popup);
		if (ctx.IsPopupOpen(popup) && m_Context.IsValid())
		{
			const entt::entity contextHandle = static_cast<entt::entity>(m_Context);
			const Gameplay::PrefabInstanceRecord* contextRecord = OwningRecord(*scene, contextHandle);

			std::vector<HierarchyMenuEntry> contextEntries;
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.duplicate"), "Duplicate", "", [&] {
				if (!m_Context.IsValid() || m_Context.GetScene() != scene.get()) return;
				host.SetSelectedEntity(m_Context);
				host.DuplicateSelectedEntity();
				host.MarkDocumentDirty();
			} });
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.delete"), "Delete", "", [&] {
				Entity toDelete = m_Context;
				if (toDelete.IsValid() && toDelete.GetScene() == scene.get())
				{
					host.GetCommandHistory().PushAndExecute(
						std::make_unique<EntityDestroyCommand>(toDelete, "Destroy Entity"));
					if (host.GetSelectedEntity() == toDelete)
						host.SetSelectedEntity({});
					host.MarkDocumentDirty();
				}
			} });

			if (DeformableAuthoring::HasTarget(m_Context))
			{
				const bool canAttach = !host.IsReadOnlyMode() && DeformableAuthoring::CanAttach(m_Context);
				const auto hint = m_Context.HasComponent<DeformableComponent>()
					? Wui::Tr("panel.hierarchy.deform.exists", "Edit the existing region in Properties.")
					: !canAttach ? Wui::Tr("panel.hierarchy.deform.blocked", "Requires an editable mesh entity in a stopped scene.")
					: Wui::Tr("panel.hierarchy.deform.tip", "Add a disabled region to this mesh. Set its bounds in Properties before enabling it.");
				contextEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.add.deformable"),
					Wui::Tr("panel.properties.deform.add", "Add local deformation"), "", [&] {
						if (!DeformableAuthoring::Attach(host, m_Context)) return;
						host.SetSelectedEntity(m_Context);
						PropertiesPanelDetail::DeformationRevealForWindow(ctx) = m_Context;
						ctx.RecordOp("hierarchy", "add-component", "DeformableComponent", "World::DeformableComponent");
					}, canAttach, hint });
			}

			const bool isEditorOnly = m_Context.HasComponent<EditorOnlyComponent>();
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.toggle_editor_only"),
				isEditorOnly ? "Unmark Editor-Only" : "Mark as Editor-Only", "", [&, isEditorOnly] {
				if (isEditorOnly)
					m_Context.RemoveComponent<EditorOnlyComponent>();
				else
					m_Context.AddComponent<EditorOnlyComponent>();
				host.MarkDocumentDirty();
			} });

			const Entity selected = host.GetSelectedEntity();
			const bool canParent = selected.IsValid() && selected.GetScene() == scene.get() &&
				static_cast<entt::entity>(selected) != static_cast<entt::entity>(m_Context);
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.setparent"),
				canParent ? "Set Parent (Selected)" : "Set Parent (select another first)", "", [&, canParent, selected] {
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
			}, canParent });

			contextEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.unparent"), "Unparent", "", [&] {
				const entt::entity child = m_Context;
				scene->DeferStructuralChange([child](Scene& s) { Hierarchy::ClearParent(s.GetRegistry(), child); });
				host.MarkDocumentDirty();
			} });

			if (contextRecord)
			{
				contextEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.cat.prefab"),
					Wui::Tr("panel.hierarchy.cat_prefab", "Prefab"), "prefab" });
			}

			contextEntries.push_back({ HierarchyMenuEntry::Kind::Separator });

			contextEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.create_empty_child"),
				Wui::Tr("panel.hierarchy.create_empty_child", "Create Empty Child"), "", [&] {
				createEmpty(m_Context);
			} });

			contextEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.cat.3d"),
				Wui::Tr("panel.hierarchy.cat_3d_object", "Create 3D Object"), "3d_object" });
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.cat.env"),
				Wui::Tr("panel.hierarchy.cat_environment", "Create Environment"), "environment" });
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.cat.light"),
				Wui::Tr("panel.hierarchy.cat_lighting", "Create Lighting"), "lighting" });
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.cat.phys"),
				Wui::Tr("panel.hierarchy.cat_physics", "Create Physics"), "physics" });
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.cat.cloth"),
				Wui::Tr("panel.hierarchy.cat_cloth", "Create Cloth"), "cloth" });
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.cat.game"),
				Wui::Tr("panel.hierarchy.cat_gameplay", "Create Gameplay & AI"), "gameplay" });

			contextEntries.push_back({ HierarchyMenuEntry::Kind::Separator });

			const bool canCreatePrefab = !host.IsReadOnlyMode();
			contextEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.exportprefab"),
				Wui::Tr("panel.hierarchy.create_prefab.menu", "Create Prefab from Selection..."), "", [&] {
				OpenCreatePrefabModal(ctx, host, m_Context);
			}, canCreatePrefab, canCreatePrefab ? "" : Wui::Tr("panel.hierarchy.create_prefab.blocked", "Unavailable while Play/Simulate is running") });

			renderHierarchyMenu(popup, m_MenuPos, contextEntries, contextRecord);
		}
		else
		{
			m_Context = Entity();
			if (ctx.IsPopupOpen(popup))
				ctx.ClosePopup(popup);
		}

		if (ctx.IsPopupOpen(blankPopup))
		{
			std::vector<HierarchyMenuEntry> blankEntries;
			blankEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.create"), "Create Empty Entity", "", [&] {
				createEmpty();
			} });
			blankEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.createcamera"), "Create Camera", "", [&] {
				createCamera();
			} });

			blankEntries.push_back({ HierarchyMenuEntry::Kind::Separator });

			blankEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.blank.cat.3d"),
				Wui::Tr("panel.hierarchy.cat_3d_object", "Create 3D Object"), "3d_object" });
			blankEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.blank.cat.env"),
				Wui::Tr("panel.hierarchy.cat_environment", "Create Environment"), "environment" });
			blankEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.blank.cat.light"),
				Wui::Tr("panel.hierarchy.cat_lighting", "Create Lighting"), "lighting" });
			blankEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.blank.cat.phys"),
				Wui::Tr("panel.hierarchy.cat_physics", "Create Physics"), "physics" });
			blankEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.blank.cat.cloth"),
				Wui::Tr("panel.hierarchy.cat_cloth", "Create Cloth"), "cloth" });
			blankEntries.push_back({ HierarchyMenuEntry::Kind::Submenu, Wui::HashId("hierarchy.blank.cat.game"),
				Wui::Tr("panel.hierarchy.cat_gameplay", "Create Gameplay & AI"), "gameplay" });

			const bool hasSelection = host.GetSelectedEntity().IsValid() && host.GetSelectedEntity().GetScene() == scene.get();
			if (hasSelection)
			{
				blankEntries.push_back({ HierarchyMenuEntry::Kind::Separator });
				blankEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.duplicatesel"), "Duplicate Selected", "", [&] {
					host.DuplicateSelectedEntity();
					host.MarkDocumentDirty();
				} });
				blankEntries.push_back({ HierarchyMenuEntry::Kind::Action, Wui::HashId("hierarchy.deletesel"), "Delete Selected", "", [&] {
					Entity toDelete = host.GetSelectedEntity();
					if (toDelete.IsValid() && toDelete.GetScene() == scene.get())
					{
						host.GetCommandHistory().PushAndExecute(
							std::make_unique<EntityDestroyCommand>(toDelete, "Destroy Entity"));
						host.SetSelectedEntity({});
						host.MarkDocumentDirty();
					}
				} });
			}

			renderHierarchyMenu(blankPopup, m_BlankMenuPos, blankEntries, nullptr);
		}

		if (!ctx.IsPopupOpen(popup) && !ctx.IsPopupOpen(blankPopup))
		{
			m_SubmenuPinned = false;
			m_ActiveSubmenuKey.clear();
			m_ActiveSubmenuParentRow = {};
			m_SubmenuPanel = {};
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
		host.SetPanelModalOwner(ctx.PanelId().empty() ? Id() : ctx.PanelId());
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
		if (!m_PrefabConfirmRoot.IsValid() || m_PrefabConfirmRoot.GetScene() != host.GetActiveScene().get()
			|| host.IsReadOnlyMode())
		{
			ClosePrefabConfirm(ctx, host);
			return;
		}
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
		const Wui::WuiRect pathRect {frame.X + 16, frame.Y + 104, frame.W - 32, 24};
		const auto resolved = Gameplay::ResolvePrefabPath(m_PrefabConfirmSource);
		const auto target = resolved.empty() ? m_PrefabConfirmSource : resolved.generic_u8string();
		Wui::LiteralLabel(ctx, pathRect, Wui::EllipsizeMiddleToWidth(ctx, target, pathRect.W, theme.FontSizeBody),
			theme.Warning, theme.FontSizeBody);
		Wui::Tooltip(ctx, pathRect, target);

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
		host.SetPanelModalOwner(ctx.PanelId().empty() ? Id() : ctx.PanelId());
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
		if (!m_CreateRoot.IsValid() || m_CreateRoot.GetScene() != host.GetActiveScene().get() || host.IsReadOnlyMode())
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
			m_CreateFolderIndex, theme, {}, false, Wui::SelectorUse::Fill);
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
		const Wui::WuiRect targetRect {fieldX, frame.Y + 144, frame.W - 126, 24};
		Wui::LiteralLabel(ctx, targetRect, target, theme.Text, theme.FontSizeBody);
		Wui::Tooltip(ctx, targetRect, target);
		RegisterAccessNode(Wui::HashId("prefab.create.preview"), "text",
			{ fieldX, frame.Y + 144.0f, fieldW, 20.0f }, previewLabel, target, true,
			Wui::Tr("panel.hierarchy.create_prefab.preview.tooltip",
				"Logical path of the file that will be written (folder + name + .wprefab)"), false);

		std::error_code existsError;
		const bool targetExists = nameError.empty() && std::filesystem::exists(
			World::Paths::AssetRoot() / std::filesystem::u8path(target), existsError);
		const bool hasDraft = nameError.empty() && host.HasAssetDraft(target);
		const bool chinese = Wui::GetLanguage().rfind("zh", 0) == 0;
		std::string warningText;
		if (hasDraft)
			warningText = chinese ? "此目标有未保存草稿。请先保存草稿或改名。" : "Unsaved draft. Save the draft or choose a new name.";
		else if (existsError) warningText = existsError.message();
		else if (!m_CreateFailure.empty())
			warningText = m_CreateFailure;
		else if (targetExists)
			warningText = Wui::Tr("panel.hierarchy.create_prefab.exists",
				"Already exists — continuing will overwrite ") + target;
		if (!warningText.empty())
		{
			const Wui::WuiRect warningRect {frame.X + 16, frame.Y + 172, frame.W - 32, 24};
			Wui::LiteralLabel(ctx, warningRect, warningText, theme.Danger, theme.FontSizeBody);
			Wui::Tooltip(ctx, warningRect, warningText);
		}
		RegisterAccessNode(Wui::HashId("prefab.create.warning"), "text",
			{ fieldX, frame.Y + 170.0f, fieldW, 18.0f },
			Wui::Tr("panel.hierarchy.create_prefab.warning.label", "Warning"), warningText, true,
			Wui::Tr("panel.hierarchy.create_prefab.warning.tooltip",
				"Red line = the target exists and would be overwritten; empty = no conflict"), false);

		const bool canCreate = nameError.empty() && !existsError && !hasDraft;
		const float footerY = frame.Y + frame.H - Wui::ModalFooterPadding - Wui::ModalFooterHeight;
		const Wui::WuiRect okRect { frame.X + frame.W - 16.0f - 150.0f, footerY, 150.0f,
			Wui::ModalFooterHeight };
		const Wui::WuiRect cancelRect { okRect.X - 8.0f - 96.0f, footerY, 96.0f,
			Wui::ModalFooterHeight };
		const std::string okLabel = targetExists
			? Wui::Tr("panel.hierarchy.create_prefab.overwrite", "Overwrite")
			: Wui::Tr("panel.hierarchy.create_prefab.create", "Create Prefab");
		const std::string okTooltip = !canCreate
			? ((warningText.empty() ? nameError : warningText) + " — " + Wui::Tr("panel.hierarchy.create_prefab.ok.disabled",
				"fix the name to enable this button"))
			: (targetExists
				? Wui::Tr("panel.hierarchy.create_prefab.overwrite.tooltip",
					"The file exists: overwrite it with the current subtree")
				: Wui::Tr("panel.hierarchy.create_prefab.create.tooltip",
					"Write the subtree as a .wprefab asset, then select it in the Content Browser"));
		const bool okClicked = ModalActionButton(ctx, Wui::HashId("prefab.create.ok"), okRect, okLabel,
			okTooltip, canCreate, !targetExists, theme);
		const bool cancelClicked = ModalActionButton(ctx, Wui::HashId("prefab.create.cancel"), cancelRect,
			Wui::Tr("panel.hierarchy.create_prefab.cancel", "Cancel"),
			Wui::Tr("panel.hierarchy.create_prefab.cancel.tooltip",
				"Close without writing anything (Esc)"), true, false, theme);

		bool closeRequested = false;
		if ((targetExists || hasDraft) && ModalActionButton(ctx, Wui::HashId("prefab.create.rename"),
			{frame.X + 16, footerY, std::max(0.0f, cancelRect.X - frame.X - 24), Wui::ModalFooterHeight},
			chinese ? "使用新名称" : "Use new name", target, true, false, theme))
		{
			const auto base = CreatePrefabBaseName();
			const auto parent = std::filesystem::u8path(target).parent_path();
			for (size_t n = 1; ; ++n)
			{
				const auto name = base + "_" + std::to_string(n);
				const auto path = parent / std::filesystem::u8path(name + ".wprefab");
				if (std::filesystem::exists(Paths::AssetRoot() / path, existsError) || host.HasAssetDraft(path.generic_u8string())) continue;
				if (!existsError) m_CreateName = name;
				break;
			}
		}
		else if ((okClicked || (nameSubmitted && !justOpened && !targetExists)) && canCreate
			&& !host.HasAssetDraft(target))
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
