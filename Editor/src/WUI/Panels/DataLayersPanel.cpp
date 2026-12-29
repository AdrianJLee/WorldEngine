#include "wldpch.h"
#include "WUI/Panels/DataLayersPanel.h"

#include "World/Level/Authoring/LevelPackage.h"
#include <unordered_map>
#include "World/Scene/Components.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

namespace World
{
	//
	//
	//
	void DataLayersPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (rect.W <= 16.0f || rect.H <= 16.0f)
			return;
		m_PanelTitle = Wui::Tr("panel.data_layers.title", "Data Layers");
		const Wui::WuiTheme& theme = host.Theme();

		float y = rect.Y + 8.0f;
		Label(ctx, { rect.X + 10.0f, y }, m_PanelTitle,
			theme.Text, 15.0f);
		y += 24.0f;

		std::vector<Level::DataLayerDefinition> hostLayers;
		const bool hasLevel = host.GetEditableDataLayers(&hostLayers);

		const std::filesystem::path entry = host.GetOpenDocumentPath().empty()
			? std::filesystem::path()
			: std::filesystem::path(host.GetOpenDocumentPath());
		if (!m_DraftValid || m_DraftFor != entry)
		{
			if (m_DraftFor != entry) m_ListScroll = 0;
			m_Draft = hostLayers;
			m_DraftValid = true;
			m_DraftFor = entry;
			m_Error.clear();
			m_Notice.clear();
		}

		if (!hasLevel)
		{
			Label(ctx, { rect.X + 10.0f, y },
				Wui::Tr("panel.data_layers.no_level",
					"No level is open. Open one in the Levels panel to edit its data layers."),
				theme.TextMuted, 12.0f);
			y += 20.0f;
			return;
		}

		if (host.IsReadOnlyMode())
		{
			Wui::LiteralLabel(ctx, {rect.X + 8, y, rect.W - 16, 24},
				Wui::GetLanguage().rfind("zh", 0) == 0 ? "请停止运行后编辑数据层。" : "Stop playback before editing layers.",
				theme.Warning, theme.FontSizeCaption);
			return;
		}

		Label(ctx, { rect.X + 10.0f, y },
			Wui::TrFormat("panel.data_layers.level", "Level: {id}",
				{ { "id", entry.stem().string() } }),
			theme.Text, 12.0f);
		y += 18.0f;
		if (rect.H >= 192)
		{
			Wui::LiteralLabel(ctx, {rect.X + 8, y, rect.W - 16, 20}, Wui::Tr("panel.data_layers.hint",
				"One bit per layer; default-active layers are on when the level opens."), theme.TextMuted, theme.FontSizeCaption);
			y += 20;
		}

		enum class LayerAction { None, Rename, ToggleDefault, Delete, Add };
		LayerAction pending = LayerAction::None;
		uint32_t pendingMask = 0;
		std::string pendingName;

		std::unordered_map<uint32_t, size_t> layerEntityCounts;
		if (const Ref<Scene> scene = host.GetActiveScene())
		{
			const entt::registry& registry = std::as_const(*scene).GetRegistry();
			for (const entt::entity handle : registry.view<LevelEntityComponent>())
			{
				const uint32_t mask = registry.get<LevelEntityComponent>(handle).DataLayerMask;
				for (const Level::DataLayerDefinition& layer : m_Draft)
				{
					if ((mask & layer.LayerMask) != 0)
						layerEntityCounts[layer.LayerMask]++;
				}
			}
		}

		const uint32_t nextMask = Level::NextFreeLayerMask(m_Draft);
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const float footerY = std::max(y, rect.Y + rect.H - 56);
		const float height = std::max(0.0f, footerY - y - 4);
		constexpr float rowHeight = 56;
		const float totalHeight = m_Draft.size() * rowHeight;
		const bool scroll = totalHeight > height;
		const Wui::WuiRect list { rect.X + 8, y, std::max(0.0f, rect.W - (scroll ? 32 : 16)), height };
		Wui::BeginScrollArea(ctx, list, totalHeight, m_ListScroll, theme, Wui::HashId("level.layer.scroll"));
		y -= m_ListScroll;

		for (size_t index = 0; index < m_Draft.size(); ++index)
		{
			Level::DataLayerDefinition& layer = m_Draft[index];
			const float rowY = y;
			y += rowHeight;
			if (rowY + rowHeight <= list.Y || rowY >= list.Y + list.H) continue;

			const Wui::WuiRect nameRect { list.X, rowY, std::max(0.0f, list.W - 76), 24 };
			Wui::TextFieldA11y nameA11y;
			nameA11y.Label = Wui::Tr("panel.data_layers.layer_name_a11y", "Layer name");
			nameA11y.Placeholder = Wui::Tr("panel.data_layers.layer_placeholder", "Data layer ") + std::to_string(layer.LayerMask);
			if (Wui::TextField(ctx, Wui::HashId(("level.layer.name." + std::to_string(layer.LayerMask)).c_str()),
				nameRect, layer.Name, theme, nullptr, &nameA11y))
			{
				pending = LayerAction::Rename;
				pendingMask = layer.LayerMask;
				pendingName = layer.Name;
			}
			if (Button(ctx, Wui::HashId(("level.layer.delete." + std::to_string(layer.LayerMask)).c_str()),
				{ nameRect.X + nameRect.W + 4.0f, rowY, 72, 24 }, Wui::Tr("panel.data_layers.btn_delete", "Delete"), theme))
			{
				pending = LayerAction::Delete;
				pendingMask = layer.LayerMask;
			}

			const size_t entityCount = layerEntityCounts[layer.LayerMask];
			const float secondY = rowY + 28;
			const auto countText = Wui::TrFormat("panel.data_layers.mask", "mask {mask} ({count})",
				{ { "mask", std::to_string(layer.LayerMask) }, { "count", std::to_string(entityCount) } });
			const float maskWidth = std::min(list.W * 0.34f, ctx.MeasureTextWidth(countText, theme.FontSizeCaption) + 8);
			const Wui::WuiRect countRect { list.X, secondY, maskWidth, 24 };
			Wui::LiteralLabel(ctx, countRect, countText, theme.TextMuted, theme.FontSizeCaption);
			Wui::Tooltip(ctx, countRect, countText);
			auto& tree = Wui::WuiAccessibility::Get();
			if (tree.Enabled() && ctx.ClipAllows(countRect))
			{
				Wui::WuiAccessNode node;
				node.Id = Wui::HashId(("level.layer.count." + std::to_string(layer.LayerMask)).c_str());
				node.Window = tree.CurrentWindow();
				node.Panel = tree.CurrentPanel();
				node.Kind = "text";
				node.Rect = countRect;
				node.Label = countText;
				node.Value = std::to_string(entityCount);
				node.Interactive = false;
				tree.Register(node);
			}
			const Wui::WuiRect defaultRect { list.X + maskWidth, secondY, std::max(0.f, list.W - maskWidth - 76), 24 };
			bool defaultActive = layer.DefaultActive;
			if (Wui::Checkbox(ctx,
				Wui::HashId(("level.layer.default." + std::to_string(layer.LayerMask)).c_str()),
				defaultRect,
				Wui::Tr("panel.data_layers.default_active", "Active by default"),
				defaultActive, theme))
			{
				pending = LayerAction::ToggleDefault;
				pendingMask = layer.LayerMask;
				pendingName = defaultActive ? "1" : "0";
			}

			Entity selected = host.GetSelectedEntity();
			const bool canAssign = selected.IsValid() && selected.GetScene() == host.GetActiveScene().get() && !host.IsReadOnlyMode();
			const bool member = canAssign && selected.HasComponent<LevelEntityComponent>()
				&& (selected.GetComponent<LevelEntityComponent>().DataLayerMask & layer.LayerMask) != 0;
			const Wui::WuiRect assignRect { list.X + list.W - 72, secondY, 72, 24 };
			const auto action = member ? (zh ? "移出" : "Remove") : (zh ? "加入" : "Join");
			const auto hint = !canAssign ? Wui::Tr("panel.data_layers.no_selection", "Select an entity in Hierarchy first.")
				: (member ? (zh ? "已加入，点击移出 " : "Member. Remove from ") : (zh ? "加入 " : "Join ")) + layer.Name;
			if (Wui::ButtonEx(ctx, Wui::HashId(("level.layer.assign." + std::to_string(layer.LayerMask)).c_str()),
				assignRect, action, theme, canAssign, member, hint))
			{
				if (!selected.HasComponent<LevelEntityComponent>())
					selected.AddComponent<LevelEntityComponent>(LevelEntityComponent { layer.LayerMask });
				else if (member)
					selected.GetComponent<LevelEntityComponent>().DataLayerMask &= ~layer.LayerMask;
				else
					selected.GetComponent<LevelEntityComponent>().DataLayerMask |= layer.LayerMask;
				host.MarkDocumentDirty();
				m_Error.clear();
				m_Notice = std::string(member ? (zh ? "已移出 " : "Removed from ") : (zh ? "已加入 " : "Joined ")) + layer.Name;
			}
		}
		Wui::EndScrollArea(ctx);
		if (scroll && height > 0)
			Wui::ScrollBar(ctx, Wui::HashId("level.layer.bar"), {list.X + list.W + 4, list.Y, 12, height},
				totalHeight, height, m_ListScroll, theme, false);
		y = footerY;

		const Wui::WuiRect addNameRect { rect.X + 8, y, std::max(0.f, rect.W - 92), 24 };
		{
			Wui::TextFieldA11y addA11y;
			addA11y.Label = Wui::Tr("panel.data_layers.new_layer_name_a11y", "New layer name");
			addA11y.Placeholder = Wui::Tr("panel.data_layers.new_layer_placeholder", "New data layer");
			Wui::TextField(ctx, Wui::HashId("level.layer.add.name"), addNameRect, m_NewLayerName, theme,
				nullptr, &addA11y);
		}

		if (Button(ctx, Wui::HashId("level.layer.add"),
			{ addNameRect.X + addNameRect.W + 4, y, 72, 24 }, Wui::Tr("panel.data_layers.btn_add", "Create"), theme))
		{
			if (nextMask == 0)
			{
				m_Error = Wui::Tr("panel.data_layers.full", "All 32 layer bits are in use.");
			}
			else if (m_NewLayerName.empty())
			{
				m_Error = Wui::Tr("panel.data_layers.add_name", "Enter a name for the new layer.");
			}
			else
			{
				pending = LayerAction::Add;
				pendingMask = nextMask;
				pendingName = m_NewLayerName;
			}

		}
		y += 28;

		if (pending != LayerAction::None)
		{
			m_Error.clear();
			m_Notice.clear();
			switch (pending)
			{
			case LayerAction::Rename:
				for (Level::DataLayerDefinition& layer : m_Draft)
					if (layer.LayerMask == pendingMask)
						layer.Name = pendingName;
				break;
			case LayerAction::ToggleDefault:
				for (Level::DataLayerDefinition& layer : m_Draft)
					if (layer.LayerMask == pendingMask)
						layer.DefaultActive = pendingName == "1";
				break;
			case LayerAction::Delete:
			{
				if (m_Draft.size() <= 1)
				{
					m_Error = Wui::Tr("panel.data_layers.keep_one",
						"A level must keep at least one data layer.");
					break;
				}
				if (const Ref<Scene> scene = host.GetActiveScene())
				{
					const entt::registry& registry = std::as_const(*scene).GetRegistry();
					for (const entt::entity handle : registry.view<LevelEntityComponent>())
					{
						const uint32_t mask = registry.get<LevelEntityComponent>(handle).DataLayerMask;
						if ((mask & pendingMask) != 0)
						{
							m_Error = Wui::Tr("panel.data_layers.in_use",
								"Entities still belong to this layer — reassign them first.");
							break;
						}
					}
				}
				if (!m_Error.empty())
					break;
				for (size_t index = 0; index < m_Draft.size(); ++index)
					if (m_Draft[index].LayerMask == pendingMask)
					{
						m_Draft.erase(m_Draft.begin() + static_cast<ptrdiff_t>(index));
						break;
					}
				break;
			}
			case LayerAction::Add:
				m_Draft.push_back({ pendingMask, pendingName, true });
				m_NewLayerName.clear();
				break;
			case LayerAction::None:
				break;
			}

			if (m_Error.empty())
			{
				std::string message;
				if (!CommitLayerDraft(host, &message))
					m_Error = message;
				else
					m_Notice = message;
			}
		}

		if (!m_Error.empty())
		{
			const Wui::WuiRect errorRow { rect.X + 8, y, rect.W - 16, 24 };
			Wui::LiteralLabel(ctx, errorRow, m_Error, theme.Danger, theme.FontSizeCaption);
			Wui::Tooltip(ctx, errorRow, m_Error);
			y += 18.0f;
		}
		else if (!m_Notice.empty())
		{
			Wui::LiteralLabel(ctx, {rect.X + 8, y, rect.W - 16, 24}, m_Notice, theme.TextMuted, theme.FontSizeCaption);
			y += 16.0f;
		}
	}


	bool DataLayersPanel::CommitLayerDraft(PanelHost& host, std::string* error)
	{
		std::string message;
		if (!host.ApplyDataLayers(m_Draft, &message))
		{
			if (error) *error = message;
			return false;
		}
		m_DraftValid = false;
		if (error) *error = message;
		return true;
	}
}
