#pragma once

//

#include "World/Core/Export.h"
#include "World/UI/UiDocument.h"
#include "World/UI/UiComponents.h"
#include "World/WUI/WuiWidgets.h"
#include "World/UI/UiTypes.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace World::UI
{
	struct UiNodeInstance
	{
		std::string Id;
		std::string Type;
		const UiNode* Source = nullptr;
		int Parent = -1;
		int Depth = 0;
		std::vector<int> Children;
		Wui::WuiRect Rect { 0, 0, 0, 0 };
		UiLayoutSpec EffectiveLayout;
		bool Compact = false;
		bool LayoutVisible = true;
		bool HasLayoutClip = false;
		bool LayoutScroll = false;
		float LocalScale = 1.0f;
		Wui::WuiRect LayoutClip { 0, 0, 0, 0 };
		Wui::WuiRect AllocatedRect { 0, 0, 0, 0 };
		std::vector<std::string> TextLines;
		std::string LayoutDiagnostic;
	};

	class WLD_API UiScreen
	{
	public:
		bool Build(const UiDocument& doc, std::string* error = nullptr);
		bool Build(const UiDocument& doc, std::string* error, const UiComponentLoader& loader);
		bool BuildThemePreview(const UiDocument& doc, const std::string& yaml,
			std::string* error = nullptr, const UiComponentLoader& loader = {});

		const UiDocument& Document() const { return m_Document; }
		const Wui::WuiTheme& GameTheme() const { return m_GameTheme; }
		const std::string& ThemeDiagnostic() const { return m_ThemeDiagnostic; }

		bool Layout(const UiViewport& viewport);
		const UiViewport& Viewport() const { return m_Viewport; }
		size_t LayoutChanges() const { return m_LayoutChanges; }

		std::size_t Count() const { return m_Nodes.size(); }
		const std::vector<UiNodeInstance>& Nodes() const { return m_Nodes; }

		int IndexOf(std::string_view id) const;
		const UiNodeInstance* Find(std::string_view id) const;
		Wui::WuiRect RectOf(std::string_view id) const;

		void SetNodeRect(std::size_t index, const Wui::WuiRect& rect);

		void TranslateSubtree(std::size_t index, glm::vec2 delta);

		const UiNodeInstance* HitTest(glm::vec2 physicalPoint) const;

		//
		bool IsScrollContainer(std::string_view id) const;
		bool IsScrollContainer(const UiNodeInstance& node) const;

		glm::vec2 ScrollOffset(std::string_view id) const;
		void SetScrollOffset(std::string_view id, glm::vec2 offset);

		void SetScrollContentSize(std::string_view id, glm::vec2 size);
		glm::vec2 ScrollContentSize(std::string_view id) const;
		float MaxScrollOffset(std::string_view id, int axis) const;

		bool EnsureScrollVisible(std::string_view containerId, std::string_view targetId);

	private:
		friend class UiFrameState;
		friend class UiResponsiveSolver;
		bool BuildInstance(const UiDocument& doc, std::string* error,
			const UiComponentLoader& loader, const std::string* themeDraft);
		void PlaceNode(int index, const Wui::WuiRect& rect);
		void ApplyScrollOffsets();
		void TightenAutoSizeNodes();
		bool IsAutoSizeEligible(std::size_t index);
		bool ComputeAutoSizeContent(const UiNodeInstance& node, glm::vec2& outSize) const;
		void TranslateDescendants(std::size_t index, glm::vec2 delta);
		bool PointInsideScrollAncestors(int index, glm::vec2 designPoint) const;
		bool IsDescendantOf(int index, int ancestor) const;
		bool IsScrollContainerIndex(std::size_t index) const;

		UiDocument m_Document;
		Wui::WuiTheme m_GameTheme;
		std::string m_ThemeDiagnostic;
		std::vector<UiNodeInstance> m_Nodes;
		UiViewport m_Viewport;
		std::unordered_map<std::string, glm::vec2> m_ScrollOffsets;
		std::unordered_map<std::string, glm::vec2> m_ScrollContentSizes;
		std::vector<glm::vec2> m_AppliedScrollOffsets;
		std::vector<uint8_t> m_AutoSizeStretchWarned;
		struct ResponsiveCache
		{
			uint64_t Signature = 0;
			bool Valid = false;
			Wui::WuiRect Rect {}, Clip {}, Allocation {};
			glm::vec2 Intrinsic {};
			float LastWidth = -1, LastScale = -1;
			uint64_t MeasureSignature = 0;
		};
		std::vector<ResponsiveCache> m_ResponsiveCache;
		size_t m_LayoutChanges = 0;
		bool m_Responsive = false;
	};
}
