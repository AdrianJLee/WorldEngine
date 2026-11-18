#include "wldpch.h"
#include "WUI/Panels/DataLayersPanel.h"

#include "World/Level/Authoring/LevelPackage.h"
#include <unordered_map>
#include "World/Scene/Components.h"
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
		m_PanelTitle = Wui::Tr("panel.data_layers.title", "数据层");
		const Wui::WuiTheme& theme = host.Theme();

		float y = rect.Y + 8.0f;
		Label(ctx, { rect.X + 10.0f, y }, Wui::Tr("panel.data_layers.title", "数据层"),
			theme.Text, 15.0f);
		y += 24.0f;

		std::vector<Level::DataLayerDefinition> hostLayers;
		const bool hasLevel = host.GetEditableDataLayers(&hostLayers);

		const std::filesystem::path entry = host.GetOpenDocumentPath().empty()
			? std::filesystem::path()
			: std::filesystem::path(host.GetOpenDocumentPath());
		if (!m_DraftValid || m_DraftFor != entry)
		{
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

		Label(ctx, { rect.X + 10.0f, y },
			Wui::TrFormat("panel.data_layers.level", "Level: {id}",
				{ { "id", entry.stem().string() } }),
			theme.Text, 12.0f);
		y += 18.0f;
		Label(ctx, { rect.X + 10.0f, y },
			Wui::Tr("panel.data_layers.hint",
				"One bit per layer; default-active layers are on when the level opens."),
			theme.TextMuted, 11.0f);
		y += 18.0f;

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

		for (size_t index = 0; index < m_Draft.size(); ++index)
		{
			Level::DataLayerDefinition& layer = m_Draft[index];
			const float rowY = y;

			const Wui::WuiRect nameRect { rect.X + 8.0f, rowY, rect.W - 16.0f - 56.0f, 22.0f };
			Wui::TextFieldA11y nameA11y;
			nameA11y.Label = Wui::Tr("panel.data_layers.layer_name_a11y", "层名称");
			nameA11y.Placeholder = Wui::Tr("panel.data_layers.layer_placeholder", "数据层") + std::to_string(layer.LayerMask);
			if (Wui::TextField(ctx, Wui::HashId(("level.layer.name." + std::to_string(layer.LayerMask)).c_str()),
				nameRect, layer.Name, theme, nullptr, &nameA11y))
			{
				pending = LayerAction::Rename;
				pendingMask = layer.LayerMask;
				pendingName = layer.Name;
			}
			if (Button(ctx, Wui::HashId(("level.layer.delete." + std::to_string(layer.LayerMask)).c_str()),
				{ nameRect.X + nameRect.W + 4.0f, rowY, 52.0f, 22.0f }, Wui::Tr("panel.data_layers.btn_delete", "删除"), theme))
			{
				pending = LayerAction::Delete;
				pendingMask = layer.LayerMask;
			}

			const size_t entityCount = layerEntityCounts[layer.LayerMask];
			const float secondY = rowY + 24.0f;
			Label(ctx, { rect.X + 10.0f, secondY + 3.0f },
				Wui::TrFormat("panel.data_layers.mask", "mask {mask} ({count})",
					{ { "mask", std::to_string(layer.LayerMask) },
					  { "count", std::to_string(entityCount) } }),
				theme.TextMuted, 11.0f);
			const Wui::WuiRect defaultRect { rect.X + 78.0f, secondY, rect.W - 86.0f - 56.0f, 20.0f };
			bool defaultActive = layer.DefaultActive;
			if (Wui::Checkbox(ctx,
				Wui::HashId(("level.layer.default." + std::to_string(layer.LayerMask)).c_str()),
				defaultRect,
				Wui::Tr("panel.data_layers.default_active", "默认激活"),
				defaultActive, theme))
			{
				pending = LayerAction::ToggleDefault;
				pendingMask = layer.LayerMask;
				pendingName = defaultActive ? "1" : "0";
			}

			Entity selected = host.GetSelectedEntity();
			const bool canAssign = selected.IsValid() && selected.GetScene() == host.GetActiveScene().get();
			const Wui::WuiRect assignRect { rect.X + rect.W - 58.0f, secondY, 50.0f, 20.0f };
			if (Button(ctx, Wui::HashId(("level.layer.assign." + std::to_string(layer.LayerMask)).c_str()),
				assignRect, Wui::Tr("panel.data_layers.assign", "指派"), theme))
			{
				if (canAssign)
				{
					if (selected.HasComponent<LevelEntityComponent>())
					{
						selected.GetComponent<LevelEntityComponent>().DataLayerMask |= layer.LayerMask;
					}
					else
					{
						selected.AddComponent<LevelEntityComponent>(LevelEntityComponent { layer.LayerMask });
					}
					host.MarkDocumentDirty();
					m_Notice = Wui::TrFormat("panel.data_layers.assigned", "Assigned selected entity to layer '{layer}'.",
						{ { "layer", layer.Name } });
				}
				else
				{
					m_Error = Wui::Tr("panel.data_layers.no_selection", "Select an entity in Hierarchy first.");
				}
			}
			y = secondY + 24.0f;
		}

		const Wui::WuiRect addNameRect { rect.X + 8.0f, y, rect.W - 16.0f - 56.0f, 22.0f };
		{
			Wui::TextFieldA11y addA11y;
			addA11y.Label = Wui::Tr("panel.data_layers.new_layer_name_a11y", "新层名称");
			addA11y.Placeholder = Wui::Tr("panel.data_layers.new_layer_placeholder", "新数据层");
			Wui::TextField(ctx, Wui::HashId("level.layer.add.name"), addNameRect, m_NewLayerName, theme,
				nullptr, &addA11y);
		}
		const bool canAdd = nextMask != 0 && !m_NewLayerName.empty();
		if (Button(ctx, Wui::HashId("level.layer.add"),
			{ addNameRect.X + addNameRect.W + 4.0f, y, 52.0f, 22.0f }, Wui::Tr("panel.data_layers.btn_add", "新建"), theme))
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
			(void)canAdd;
		}
		y += 26.0f;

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
			Label(ctx, { rect.X + 10.0f, y }, m_Error, theme.Danger, 12.0f);
			y += 18.0f;
		}
		else if (!m_Notice.empty())
		{
			Label(ctx, { rect.X + 10.0f, y }, m_Notice, theme.TextMuted, 11.0f);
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
