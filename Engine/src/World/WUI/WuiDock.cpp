#include "wldpch.h"
#include "World/WUI/WuiDock.h"
#include "World/WUI/WuiJson.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace World::Wui
{
	namespace
	{
		DockNode Split(WuiDirection direction, float ratio, DockNode first, DockNode second)
		{
			if (first.IsTabs() && first.Panels.empty()) return second;
			if (second.IsTabs() && second.Panels.empty()) return first;
			DockNode split;
			split.Type = DockNode::Type::Split;
			split.Direction = direction;
			split.Ratio = ratio;
			split.Children.push_back(std::move(first));
			split.Children.push_back(std::move(second));
			return split;
		}

		bool ContentStrip(const DockNode& node)
		{
			if (node.IsTabs() || node.Direction != WuiDirection::Column || node.Children.size() != 2) return false;
			const auto& tabs = node.Children.back();
			return tabs.IsTabs() && std::find(tabs.Panels.begin(), tabs.Panels.end(), "content_browser") != tabs.Panels.end();
		}
	}

	DockLayout DockLayout::Workspace(const std::vector<PanelId>& panels, WorkspacePreset preset)
	{
		DockLayout layout;
		DockNode left, center, right, bottom;
		std::set<PanelId> added;
		for (const auto& panel : panels)
		{
			if (panel.empty() || !added.insert(panel).second) continue;
			if (panel == "view") center.Panels.push_back(panel);
			else if (panel == "hierarchy" || panel == "levels" || panel == "data_layers")
				left.Panels.push_back(panel);
			else if (panel == "content_browser" || panel == "sequencer_panel" || panel == "operations" ||
				panel == "systems" || panel == "profiler" || panel == "memory" || panel == "save")
				bottom.Panels.push_back(panel);
			else right.Panels.push_back(panel);
		}
		const bool wide = preset == WorkspacePreset::WideViewport;
		const bool animation = preset == WorkspacePreset::Animation;
		auto centerRight = Split(WuiDirection::Row, wide ? 0.78f : 0.70f, std::move(center), std::move(right));
		auto upper = Split(WuiDirection::Row, wide ? 0.16f : 0.20f, std::move(left), std::move(centerRight));
		layout.Root = Split(WuiDirection::Column, animation ? 0.60f : 0.72f, std::move(upper), std::move(bottom));
		layout.Activate("hierarchy");
		layout.Activate("properties");
		layout.Activate("view");
		layout.Activate("content_browser");
		if (animation) layout.Activate("sequencer_panel");
		layout.ContentCollapsed = wide && layout.HasContentStrip();
		return layout;
	}

	void DockLayout::ApplyWorkspace(const DockLayout& preset)
	{
		Root = preset.Root;
		ContentCollapsed = preset.ContentCollapsed && HasContentStrip();
	}

	bool DockLayout::HasContentStrip() const
	{
		const auto contains = [](const auto& self, const DockNode& node) -> bool
		{
			if (ContentStrip(node)) return true;
			for (const auto& child : node.Children) if (self(self, child)) return true;
			return false;
		};
		return contains(contains, Root);
	}

	bool DockLayout::IsCollapsedSplit(const DockNode& node) const
	{
		return ContentCollapsed && ContentStrip(node);
	}

	DockLayout DockLayout::Default(const std::vector<PanelId>& panels)
	{
		DockLayout layout;
		DockNode leftColumn;
		leftColumn.Type = DockNode::Type::Split;
		leftColumn.Direction = WuiDirection::Column;
		leftColumn.Ratio = 0.58f;
		DockNode hierarchyTabs;
		DockNode contentTabs;
		DockNode viewTabs;
		DockNode miscTabs;
		for (const PanelId& panel : panels)
		{
			if (panel == "view") viewTabs.Panels.push_back(panel);
			else if (panel == "memory" || panel == "operations" || panel == "sequencer_panel") miscTabs.Panels.push_back(panel);
			else if (panel == "content_browser") contentTabs.Panels.push_back(panel);
			else hierarchyTabs.Panels.push_back(panel);
		}
		leftColumn.Children.push_back(std::move(hierarchyTabs));
		leftColumn.Children.push_back(std::move(contentTabs));
		DockNode rightColumn;
		rightColumn.Type = DockNode::Type::Split;
		rightColumn.Direction = WuiDirection::Column;
		rightColumn.Ratio = 0.82f;
		rightColumn.Children.push_back(std::move(viewTabs));
		rightColumn.Children.push_back(std::move(miscTabs));
		layout.Root.Type = DockNode::Type::Split;
		layout.Root.Direction = WuiDirection::Row;
		layout.Root.Ratio = 0.24f;
		layout.Root.Children.push_back(std::move(leftColumn));
		layout.Root.Children.push_back(std::move(rightColumn));
		return layout;
	}

	DockNode* DockLayout::FindTabNode(DockNode& node, const PanelId& panel, std::vector<DockNode*>* path)
	{
		if (path)
			path->push_back(&node);
		if (node.IsTabs())
		{
			const bool found = std::find(node.Panels.begin(), node.Panels.end(), panel) != node.Panels.end();
			if (!found && path)
				path->pop_back();
			return found ? &node : nullptr;
		}
		for (DockNode& child : node.Children)
		{
			DockNode* found = FindTabNode(child, panel, path);
			if (found)
				return found;
		}
		if (path)
			path->pop_back();
		return nullptr;
	}

	const DockNode* DockLayout::FindTabNode(const DockNode& node, const PanelId& panel)
	{
		if (node.IsTabs())
			return std::find(node.Panels.begin(), node.Panels.end(), panel) != node.Panels.end() ? &node : nullptr;
		for (const DockNode& child : node.Children)
		{
			const DockNode* found = FindTabNode(child, panel);
			if (found)
				return found;
		}
		return nullptr;
	}

	bool DockLayout::Contains(const PanelId& panel) const
	{
		return FindTabNode(Root, panel) != nullptr;
	}

	void DockLayout::ComputeRects(const WuiRect& area, std::vector<std::pair<PanelId, WuiRect>>* out) const
	{
		if (!out)
			return;
		if (Root.IsTabs())
		{
			for (const PanelId& panel : Root.Panels)
				out->push_back({ panel, area });
			return;
		}
		float cursor = 0;
		for (const DockNode& child : Root.Children)
		{
			const bool row = Root.Direction == WuiDirection::Row;
			const float total = row ? area.W : area.H;
			const float firstSize = IsCollapsedSplit(Root) ? std::max(0.0f, total - 24.0f) : total * Root.Ratio;
			const float size = Root.Children.size() != 2 ? total / static_cast<float>(Root.Children.size()) :
				(&child == &Root.Children.front()) ? firstSize : total - firstSize;
			WuiRect childArea = row
				? WuiRect { area.X + cursor, area.Y, size, area.H }
				: WuiRect { area.X, area.Y + cursor, area.W, size };
			cursor += size;
			if (child.IsTabs())
			{
				for (const PanelId& panel : child.Panels)
					out->push_back({ panel, childArea });
			}
			else
			{
				DockLayout nested;
				nested.Root = child;
				nested.ContentCollapsed = ContentCollapsed;
				nested.ComputeRects(childArea, out);
			}
		}
	}

	bool DockLayout::IsActive(const PanelId& panel) const
	{
		const DockNode* node = FindTabNode(Root, panel);
		if (!node)
			return false;
		if (ContentCollapsed && std::find(node->Panels.begin(), node->Panels.end(), "content_browser") != node->Panels.end() && HasContentStrip())
			return false;
		return node->Active < node->Panels.size() && node->Panels[node->Active] == panel;
	}

	bool DockLayout::AddTab(const PanelId& panel, const PanelId& target, DropZone zone)
	{
		if (Contains(panel) || !Contains(target))
			return false;

		if (zone == DropZone::Center)
		{
			DockNode* targetNode = FindTabNode(Root, target, nullptr);
			targetNode->Panels.push_back(panel);
			targetNode->Active = targetNode->Panels.size() - 1;
			return true;
		}

		std::vector<DockNode*> path;
		DockNode* targetNode = FindTabNode(Root, target, &path);
		DockNode newTabs;
		newTabs.Panels.push_back(panel);

		const bool before = zone == DropZone::Left || zone == DropZone::Top;
		const WuiDirection direction = (zone == DropZone::Left || zone == DropZone::Right)
			? WuiDirection::Row : WuiDirection::Column;

		if (path.size() <= 1)
		{
			DockNode split;
			split.Type = DockNode::Type::Split;
			split.Direction = direction;
			split.Ratio = 0.5f;
			if (before)
			{
				split.Children.push_back(std::move(newTabs));
				split.Children.push_back(std::move(Root));
			}
			else
			{
				split.Children.push_back(std::move(Root));
				split.Children.push_back(std::move(newTabs));
			}
			Root = std::move(split);
			return true;
		}

		DockNode* parent = path[path.size() - 2];
		auto it = std::find_if(parent->Children.begin(), parent->Children.end(), [&](const DockNode& child)
			{
				return &child == targetNode;
			});
		if (it == parent->Children.end())
			return false;

		DockNode existing = std::move(*it);
		DockNode split;
		split.Type = DockNode::Type::Split;
		split.Direction = direction;
		split.Ratio = 0.5f;
		if (before)
		{
			split.Children.push_back(std::move(newTabs));
			split.Children.push_back(std::move(existing));
		}
		else
		{
			split.Children.push_back(std::move(existing));
			split.Children.push_back(std::move(newTabs));
		}
		*it = std::move(split);
		return true;
	}

	bool DockLayout::MoveTab(const PanelId& panel, const PanelId& target, DropZone zone)
	{
		if (!Contains(panel) || !Contains(target))
			return false;
		if (panel == target && zone == DropZone::Center)
		{
			Activate(panel);
			return true;
		}
		std::string anchor = target;
		if (anchor == panel)
			anchor = FindSibling(panel);
		RemoveTab(panel);
		if (!Contains(anchor))
			anchor = FirstPanel();
		if (anchor.empty() || anchor == panel)
			return false;
		return AddTab(panel, anchor, zone);
	}

	bool DockLayout::DockToRoot(const PanelId& panel, DropZone zone)
	{
		if (zone == DropZone::Center || panel.empty())
			return false;
		if (Contains(panel))
			RemoveTab(panel);

		DockNode dock;
		dock.Type = DockNode::Type::Tabs;
		dock.Panels.push_back(panel);

		if (Root.IsTabs() && Root.Panels.empty())
		{
			Root = std::move(dock);
			return true;
		}

		DockNode split;
		split.Type = DockNode::Type::Split;
		split.Direction = (zone == DropZone::Left || zone == DropZone::Right)
			? WuiDirection::Row : WuiDirection::Column;
		const bool before = zone == DropZone::Left || zone == DropZone::Top;
		split.Ratio = before ? 0.25f : 0.75f;
		if (before)
		{
			split.Children.push_back(std::move(dock));
			split.Children.push_back(std::move(Root));
		}
		else
		{
			split.Children.push_back(std::move(Root));
			split.Children.push_back(std::move(dock));
		}
		Root = std::move(split);
		return true;
	}

	bool DockLayout::RemoveFromTree(DockNode& parent, DockNode* child)
	{
		auto it = std::find_if(parent.Children.begin(), parent.Children.end(), [&](const DockNode& node)
			{
				return &node == child;
			});
		if (it == parent.Children.end())
			return false;
		parent.Children.erase(it);
		if (parent.Children.size() == 1)
		{
			DockNode remaining = std::move(parent.Children.front());
			parent = std::move(remaining);
		}
		return true;
	}

	bool DockLayout::RemoveTab(const PanelId& panel)
	{
		std::vector<DockNode*> path;
		DockNode* node = FindTabNode(Root, panel, &path);
		if (!node)
			return false;
		auto it = std::find(node->Panels.begin(), node->Panels.end(), panel);
		if (it == node->Panels.end())
			return false;
		node->Panels.erase(it);
		if (node->Active >= node->Panels.size())
			node->Active = node->Panels.empty() ? 0 : node->Panels.size() - 1;
		if (!node->Panels.empty())
			return true;
		if (path.size() <= 1)
		{
			Root = DockNode {};
			return true;
		}
		return RemoveFromTree(*path[path.size() - 2], node);
	}

	bool DockLayout::IsFloating(const PanelId& panel) const
	{
		return FindFloat(panel) != nullptr;
	}

	DockFloat* DockLayout::FindFloat(const PanelId& panel)
	{
		for (DockFloat& floating : Floating)
			if (floating.Panel == panel)
				return &floating;
		return nullptr;
	}

	const DockFloat* DockLayout::FindFloat(const PanelId& panel) const
	{
		for (const DockFloat& floating : Floating)
			if (floating.Panel == panel)
				return &floating;
		return nullptr;
	}

	bool DockLayout::Float(const PanelId& panel, const WuiRect& rect)
	{
		if (IsFloating(panel))
		{
			FindFloat(panel)->Rect = rect;
			return true;
		}
		if (!Contains(panel))
			return false;

		DockFloat floating;
		floating.Panel = panel;
		floating.Rect = rect;
		if (!RemoveTab(panel))
			return false;
		Floating.push_back(std::move(floating));
		return true;
	}

	bool DockLayout::DockFloating(const PanelId& panel, const PanelId& target, DropZone zone)
	{
		DockFloat* floating = FindFloat(panel);
		if (!floating)
			return false;
		if (!Contains(target))
			return false;
		const DockFloat saved = *floating;
		auto it = std::find_if(Floating.begin(), Floating.end(), [&](const DockFloat& candidate)
			{
				return candidate.Panel == panel;
			});
		if (it != Floating.end())
			Floating.erase(it);
		if (AddTab(panel, target, zone))
			return true;
		Floating.push_back(saved);
		return false;
	}

	bool DockLayout::DockFloatingToRoot(const PanelId& panel, DropZone zone)
	{
		DockFloat* floating = FindFloat(panel);
		if (!floating)
			return false;
		const DockFloat saved = *floating;
		auto it = std::find_if(Floating.begin(), Floating.end(), [&](const DockFloat& candidate)
			{
				return candidate.Panel == panel;
			});
		if (it != Floating.end())
			Floating.erase(it);
		if (DockToRoot(panel, zone))
			return true;
		Floating.push_back(saved);
		return false;
	}

	bool DockLayout::CloseFloating(const PanelId& panel)
	{
		auto it = std::find_if(Floating.begin(), Floating.end(), [&](const DockFloat& candidate)
			{
				return candidate.Panel == panel;
			});
		if (it == Floating.end())
			return false;
		RememberFloat(*it);
		Floating.erase(it);
		return true;
	}

	void DockLayout::RememberFloat(const DockFloat& entry)
	{
		auto it = std::find_if(FloatMemory.begin(), FloatMemory.end(), [&](const DockFloat& candidate)
			{
				return candidate.Panel == entry.Panel;
			});
		if (it != FloatMemory.end())
			*it = entry;
		else
			FloatMemory.push_back(entry);
	}

	bool DockLayout::FindFloatMemory(const PanelId& panel, WuiRect* out) const
	{
		auto it = std::find_if(FloatMemory.begin(), FloatMemory.end(), [&](const DockFloat& candidate)
			{
				return candidate.Panel == panel;
			});
		if (it == FloatMemory.end())
			return false;
		if (out)
			*out = it->Rect;
		return true;
	}

	void DockLayout::BringFloatToFront(const PanelId& panel)
	{
		auto it = std::find_if(Floating.begin(), Floating.end(), [&](const DockFloat& candidate)
			{
				return candidate.Panel == panel;
			});
		if (it == Floating.end() || it + 1 == Floating.end())
			return;
		DockFloat moved = *it;
		Floating.erase(it);
		Floating.push_back(std::move(moved));
	}

	bool DockLayout::Activate(const PanelId& panel)
	{
		DockNode* node = FindTabNode(Root, panel, nullptr);
		if (!node)
			return false;
		auto it = std::find(node->Panels.begin(), node->Panels.end(), panel);
		if (it == node->Panels.end())
			return false;
		node->Active = static_cast<size_t>(it - node->Panels.begin());
		if (ContentCollapsed && std::find(node->Panels.begin(), node->Panels.end(), "content_browser") != node->Panels.end())
			ContentCollapsed = false;
		return true;
	}

	PanelId DockLayout::FindSibling(const PanelId& panel) const
	{
		const DockNode* node = FindTabNode(Root, panel);
		if (!node)
			return {};
		for (const PanelId& candidate : node->Panels)
			if (candidate != panel)
				return candidate;
		return {};
	}

	PanelId DockLayout::FirstPanel() const
	{
		std::function<PanelId(const DockNode&)> walk = [&](const DockNode& node) -> PanelId
		{
			if (node.IsTabs())
				return node.Panels.empty() ? PanelId {} : node.Panels.front();
			for (const DockNode& child : node.Children)
			{
				const PanelId found = walk(child);
				if (!found.empty())
					return found;
			}
			return {};
		};
		return walk(Root);
	}

	void DockLayout::AllPanels(std::vector<PanelId>* out) const
	{
		if (!out)
			return;
		out->clear();
		const std::function<void(const DockNode&)> visit = [&](const DockNode& node)
		{
			if (node.IsTabs())
			{
				for (const PanelId& panel : node.Panels)
					out->push_back(panel);
				return;
			}
			for (const DockNode& child : node.Children)
				visit(child);
		};
		visit(Root);
	}

	bool DockLayout::SerializeNode(const DockNode& node, JsonValue* out)
	{
		if (node.IsTabs())
		{
			JsonValue object;
			object.type = JsonValue::Type::Object;
			object.Object.push_back({ "type", JsonValue::MakeString("tabs") });
			JsonValue panels;
			panels.type = JsonValue::Type::Array;
			for (const PanelId& panel : node.Panels)
				panels.Array.push_back(JsonValue::MakeString(panel));
			object.Object.push_back({ "panels", std::move(panels) });
			if (!node.GroupId.empty()) object.Object.push_back({ "group_id", JsonValue::MakeString(node.GroupId) });
			object.Object.push_back({ "active", JsonValue::MakeNumber(static_cast<double>(node.Active)) });
			*out = std::move(object);
			return true;
		}

		JsonValue object;
		object.type = JsonValue::Type::Object;
		object.Object.push_back({ "type", JsonValue::MakeString("split") });
		object.Object.push_back({ "direction", JsonValue::MakeString(node.Direction == WuiDirection::Row ? "row" : "column") });
		object.Object.push_back({ "ratio", JsonValue::MakeNumber(node.Ratio) });
		JsonValue children;
		children.type = JsonValue::Type::Array;
		for (const DockNode& child : node.Children)
		{
			JsonValue serialized;
			if (!SerializeNode(child, &serialized))
				return false;
			children.Array.push_back(std::move(serialized));
		}
		object.Object.push_back({ "children", std::move(children) });
		*out = std::move(object);
		return true;
	}

	std::string DockLayout::Serialize() const
	{
		JsonValue root;
		root.type = JsonValue::Type::Object;
		root.Object.push_back({ "version", JsonValue::MakeNumber(2) });
		JsonValue node;
		SerializeNode(Root, &node);
		root.Object.push_back({ "root", std::move(node) });
		if (ContentCollapsed) root.Object.push_back({ "content_collapsed", JsonValue::MakeBool(true) });
		if (!Floating.empty())
		{
			JsonValue floating;
			floating.type = JsonValue::Type::Array;
			for (const DockFloat& entry : Floating)
			{
				JsonValue item;
				item.type = JsonValue::Type::Object;
				item.Object.push_back({ "panel", JsonValue::MakeString(entry.Panel) });
				if (entry.Attached)
					item.Object.push_back({ "attached", JsonValue::MakeBool(true) });
				if (!entry.Group.empty()) item.Object.push_back({ "group", JsonValue::MakeString(entry.Group) });
				if (entry.GroupActive) item.Object.push_back({ "group_active", JsonValue::MakeBool(true) });
				JsonValue rect;
				rect.type = JsonValue::Type::Array;
				rect.Array.push_back(JsonValue::MakeNumber(entry.Rect.X));
				rect.Array.push_back(JsonValue::MakeNumber(entry.Rect.Y));
				rect.Array.push_back(JsonValue::MakeNumber(entry.Rect.W));
				rect.Array.push_back(JsonValue::MakeNumber(entry.Rect.H));
				item.Object.push_back({ "rect", std::move(rect) });
				floating.Array.push_back(std::move(item));
			}
			root.Object.push_back({ "floating", std::move(floating) });
		}
		if (!FloatMemory.empty())
		{
			JsonValue memory;
			memory.type = JsonValue::Type::Array;
			for (const DockFloat& entry : FloatMemory)
			{
				JsonValue item;
				item.type = JsonValue::Type::Object;
				item.Object.push_back({ "panel", JsonValue::MakeString(entry.Panel) });
				JsonValue rect;
				rect.type = JsonValue::Type::Array;
				rect.Array.push_back(JsonValue::MakeNumber(entry.Rect.X));
				rect.Array.push_back(JsonValue::MakeNumber(entry.Rect.Y));
				rect.Array.push_back(JsonValue::MakeNumber(entry.Rect.W));
				rect.Array.push_back(JsonValue::MakeNumber(entry.Rect.H));
				item.Object.push_back({ "rect", std::move(rect) });
				memory.Array.push_back(std::move(item));
			}
			root.Object.push_back({ "float_memory", std::move(memory) });
		}
		return root.Dump();
	}

	bool DockLayout::DeserializeNode(const JsonValue& value, DockNode* out, std::string* error)
	{
		const JsonValue* typeNode = value.Find("type");
		const std::string type = typeNode ? typeNode->AsString() : std::string();
		if (type == "tabs")
		{
			out->Type = DockNode::Type::Tabs;
			if (const auto* group = value.Find("group_id")) out->GroupId = group->AsString();
			const JsonValue* panels = value.Find("panels");
			if (!panels || panels->type != JsonValue::Type::Array)
			{
				*error = "tabs node missing panels array";
				return false;
			}
			for (const JsonValue& panel : panels->Array)
				out->Panels.push_back(panel.AsString());
			const JsonValue* active = value.Find("active");
			const double selected = active ? active->AsNumber(0) : 0;
			out->Active = selected >= 0 && selected < out->Panels.size() ? static_cast<size_t>(selected) : 0;
			if (out->Active >= out->Panels.size())
				out->Active = out->Panels.empty() ? 0 : out->Panels.size() - 1;
			return true;
		}
		if (type == "split")
		{
			out->Type = DockNode::Type::Split;
			out->Direction = value.Find("direction") && value.Find("direction")->AsString("row") == "column"
				? WuiDirection::Column : WuiDirection::Row;
			const JsonValue* ratio = value.Find("ratio");
			out->Ratio = ratio ? static_cast<float>(ratio->AsNumber(0.5)) : 0.5f;
			if (!std::isfinite(out->Ratio) || out->Ratio <= 0 || out->Ratio >= 1)
			{
				*error = "invalid split ratio";
				return false;
			}
			const JsonValue* children = value.Find("children");
			if (!children || children->type != JsonValue::Type::Array)
			{
				*error = "split node missing children array";
				return false;
			}
			for (const JsonValue& child : children->Array)
			{
				DockNode node;
				if (!DeserializeNode(child, &node, error))
					return false;
				out->Children.push_back(std::move(node));
			}
			if (out->Children.size() < 2)
			{
				*error = "split node needs at least two children";
				return false;
			}
			return true;
		}
		*error = "unknown dock node type '" + type + "'";
		return false;
	}

	bool DockLayout::Deserialize(const std::string& text, DockLayout* out, std::string* error)
	{
		std::string ignored;
		if (!error) error = &ignored;
		if (!out) { *error = "missing layout destination"; return false; }
		auto parsed = JsonValue::Parse(text, error);
		if (!parsed)
			return false;
		const JsonValue* root = parsed->Find("root");
		if (!root)
		{
			*error = "missing root node";
			return false;
		}
		DockLayout layout;
		if (!DeserializeNode(*root, &layout.Root, error))
			return false;
		std::vector<PanelId> panels;
		layout.AllPanels(&panels);
		std::set<PanelId> seen;
		for (const auto& panel : panels)
			if (panel.empty() || !seen.insert(panel).second)
			{
				*error = "invalid or duplicate dock panel";
				return false;
			}
		if (const auto* collapsed = parsed->Find("content_collapsed"))
			layout.ContentCollapsed = collapsed->AsBool() && layout.HasContentStrip();
		std::set<std::pair<bool, PanelId>> activeGroups;
		if (const JsonValue* floating = parsed->Find("floating"))
		{
			if (floating->type != JsonValue::Type::Array)
			{
				*error = "floating must be an array";
				return false;
			}
			for (const JsonValue& entry : floating->Array)
			{
				const JsonValue* panel = entry.Find("panel");
				if (!panel || panel->type != JsonValue::Type::String || panel->String.empty())
					continue;
				DockFloat window;
				window.Panel = panel->String;
				if (!seen.insert(window.Panel).second)
					continue;
				const DockFloat defaults;
				window.Rect = defaults.Rect;
				if (const JsonValue* rect = entry.Find("rect"))
				{
					if (rect->type == JsonValue::Type::Array && rect->Array.size() == 4)
					{
						window.Rect.X = static_cast<float>(rect->Array[0].AsNumber(0));
						window.Rect.Y = static_cast<float>(rect->Array[1].AsNumber(0));
						window.Rect.W = static_cast<float>(rect->Array[2].AsNumber(0));
						window.Rect.H = static_cast<float>(rect->Array[3].AsNumber(0));
						if (window.Rect.W < 80.0f || window.Rect.H < 60.0f)
							window.Rect = defaults.Rect;
					}
				}
				if (const JsonValue* attached = entry.Find("attached"))
					if (attached->type == JsonValue::Type::Bool)
						window.Attached = attached->Bool;
				if (const auto* group = entry.Find("group")) window.Group = group->AsString();
				if (const auto* active = entry.Find("group_active"))
					window.GroupActive = active->AsBool() && activeGroups.emplace(window.Attached,
						window.Group.empty() ? window.Panel : window.Group).second;
				layout.Floating.push_back(std::move(window));
			}
		}
		if (const JsonValue* memory = parsed->Find("float_memory"))
		{
			if (memory->type != JsonValue::Type::Array)
			{
				*error = "float_memory must be an array";
				return false;
			}
			for (const JsonValue& entry : memory->Array)
			{
				const JsonValue* panel = entry.Find("panel");
				if (!panel || panel->type != JsonValue::Type::String || panel->String.empty())
					continue;
				DockFloat window;
				window.Panel = panel->String;
				if (const JsonValue* rect = entry.Find("rect"))
				{
					if (rect->type == JsonValue::Type::Array && rect->Array.size() == 4)
					{
						window.Rect.X = static_cast<float>(rect->Array[0].AsNumber(0));
						window.Rect.Y = static_cast<float>(rect->Array[1].AsNumber(0));
						window.Rect.W = static_cast<float>(rect->Array[2].AsNumber(0));
						window.Rect.H = static_cast<float>(rect->Array[3].AsNumber(0));
					}
				}
				layout.FloatMemory.push_back(std::move(window));
			}
		}
		*out = std::move(layout);
		return true;
	}
}
