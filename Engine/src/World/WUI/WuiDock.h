#pragma once

#include "World/WUI/WuiCore.h"

#include <optional>
#include <string>
#include <vector>

namespace World::Wui
{
	using PanelId = std::string;
	class JsonValue;

	enum class DropZone : uint8_t
	{
		Center,
		Left,
		Right,
		Top,
		Bottom,
	};

	struct DockNode
	{
		enum class Type : uint8_t
		{
			Tabs,
			Split,
		};

		Type Type = Type::Tabs;
		WuiDirection Direction = WuiDirection::Row;
		float Ratio = 0.5f;
		std::vector<DockNode> Children; // Split
		std::vector<PanelId> Panels;    // Tabs
		size_t Active = 0;
		std::string GroupId; // Stable while this group survives reordering, docking and split collapse.

		bool IsTabs() const { return Type == Type::Tabs; }
	};

	struct DockFloat
	{
		PanelId Panel;
		WuiRect Rect { 220, 140, 480, 320 };
		bool Attached = false;
		PanelId Group;
		bool GroupActive = false;
	};

	enum class WorkspacePreset : uint8_t { Scene, WideViewport, Animation };

	class WLD_API DockLayout
	{
	public:
		static DockLayout Default(const std::vector<PanelId>& panels);
		static DockLayout Workspace(const std::vector<PanelId>& panels, WorkspacePreset preset);
		// Presets describe docking only. Project windows and their live document
		// instances remain owned by the receiving workspace.
		void ApplyWorkspace(const DockLayout& preset);
		bool HasContentStrip() const;
		bool IsCollapsedSplit(const DockNode& node) const;

		void ComputeRects(const WuiRect& area, std::vector<std::pair<PanelId, WuiRect>>* out) const;

		bool Contains(const PanelId& panel) const;
		bool IsFloating(const PanelId& panel) const;
		DockFloat* FindFloat(const PanelId& panel);
		const DockFloat* FindFloat(const PanelId& panel) const;
		bool IsActive(const PanelId& panel) const;

		bool AddTab(const PanelId& panel, const PanelId& target, DropZone zone);
		bool MoveTab(const PanelId& panel, const PanelId& target, DropZone zone);
		bool DockToRoot(const PanelId& panel, DropZone zone);
		bool RemoveTab(const PanelId& panel);
		bool Float(const PanelId& panel, const WuiRect& rect);
		bool DockFloating(const PanelId& panel, const PanelId& target, DropZone zone);
		bool DockFloatingToRoot(const PanelId& panel, DropZone zone);
		bool CloseFloating(const PanelId& panel);
		void BringFloatToFront(const PanelId& panel);
		void RememberFloat(const DockFloat& entry);
		bool FindFloatMemory(const PanelId& panel, WuiRect* out) const;
		bool Activate(const PanelId& panel);
		PanelId FindSibling(const PanelId& panel) const;
		PanelId FirstPanel() const;
		void AllPanels(std::vector<PanelId>* out) const;

		std::string Serialize() const;
		static bool Deserialize(const std::string& text, DockLayout* out, std::string* error);

		DockNode Root;
		std::vector<DockFloat> Floating;
		std::vector<DockFloat> FloatMemory;
		bool ContentCollapsed = false;

	private:
		static DockNode* FindTabNode(DockNode& node, const PanelId& panel, std::vector<DockNode*>* path);
		static const DockNode* FindTabNode(const DockNode& node, const PanelId& panel);
		static bool RemoveFromTree(DockNode& parent, DockNode* child);
		static bool SerializeNode(const DockNode& node, JsonValue* out);
		static bool DeserializeNode(const JsonValue& value, DockNode* out, std::string* error);
	};
}
