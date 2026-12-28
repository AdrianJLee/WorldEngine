#include "wldpch.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiResponsive.h"
#include "World/UI/UiThemeResolver.h"

#include "World/UI/UiNodeRegistry.h"

#include "World/Core/Log.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <utility>

namespace World::UI
{
	namespace
	{
		void FlattenNode(const UiNode& node, int parent, int depth,
			std::vector<UiNodeInstance>& out)
		{
			const int index = static_cast<int>(out.size());
			UiNodeInstance instance;
			instance.Id = node.Id;
			instance.Type = node.Type;
			instance.Source = &node;
			instance.EffectiveLayout = node.Layout;
			instance.Parent = parent;
			instance.Depth = depth;
			out.push_back(std::move(instance));

			if (parent >= 0)
				out[static_cast<std::size_t>(parent)].Children.push_back(index);

			for (const UiNode& child : node.Children)
				FlattenNode(child, index, depth + 1, out);
		}
		//
		const std::string* FindPropValue(const UiNodeInstance& node, std::string_view name)
		{
			if (node.Source == nullptr)
				return nullptr;
			const UiProp* prop = node.Source->FindProp(name);
			if (prop == nullptr || prop->Value.empty())
				return nullptr;
			return &prop->Value;
		}

		float ParseNumberProp(const std::string* value, float fallback)
		{
			if (value == nullptr)
				return fallback;
			char* end = nullptr;
			const float parsed = std::strtof(value->c_str(), &end);
			return end != value->c_str() && std::isfinite(parsed) ? parsed : fallback;
		}

		float NumberPropValue(const UiNodeInstance& node, std::string_view name, float fallback)
		{
			return ParseNumberProp(FindPropValue(node, name), fallback);
		}

		bool BoolPropValue(const UiNodeInstance& node, std::string_view name, bool fallback)
		{
			const std::string* value = FindPropValue(node, name);
			if (value == nullptr || value->empty())
				return fallback;
			return *value == "1" || *value == "true" || *value == "True" || *value == "yes" || *value == "on";
		}

		std::string LocalizedText(const std::string& text)
		{
			if (text.empty() || text.front() != '@')
				return text;
			const std::size_t separator = text.find('|');
			if (separator == std::string::npos)
			{
				const std::string key(text.substr(1));
				return Wui::Tr(key, key);
			}
			const std::string key(text.substr(1, separator - 1));
			const std::string fallback(text.substr(separator + 1));
			if (key.empty() || fallback.empty())
				return text;
			return Wui::Tr(key, fallback);
		}
	}

	bool UiScreen::Build(const UiDocument& doc, std::string* error)
	{
		return Build(doc, error, {});
	}

	bool UiScreen::Build(const UiDocument& doc, std::string* error, const UiComponentLoader& loader)
	{
		return BuildInstance(doc, error, loader, nullptr);
	}

	bool UiScreen::BuildThemePreview(const UiDocument& doc, const std::string& yaml,
		std::string* error, const UiComponentLoader& loader)
	{
		if (error) error->clear();
		return BuildInstance(doc, error, loader, &yaml);
	}

	bool UiScreen::BuildInstance(const UiDocument& doc, std::string* error,
		const UiComponentLoader& loader, const std::string* themeDraft)
	{
		std::vector<UiValidationIssue> issues;
		if (!ValidateUiDocument(doc, &issues))
		{
			if (error)
			{
				std::string message = "cannot build UI screen: ";
				for (std::size_t i = 0; i < issues.size() && i < 3; ++i)
				{
					if (i)
						message += "; ";
					message += (issues[i].Path.empty() ? std::string("<root>") : issues[i].Path) + ": " + issues[i].Message;
				}
				*error = message;
			}
			return false;
		}

		// Expansion can fail on a nested override, missing source or cycle. Keep
		// the currently displayed document and every node pointer intact on failure.
		auto candidate = doc;
		if (!ExpandUiComponents(candidate, error, loader))
			return false;
		if (!ValidateUiResponsiveRules(candidate, error))
			return false;
		std::string diagnostic;
		auto theme = themeDraft ? ResolveGameThemeDraft(candidate, *themeDraft, diagnostic)
			: ResolveGameTheme(candidate, diagnostic);
		if (themeDraft && !diagnostic.empty())
		{
			if (error) *error = diagnostic;
			return false;
		}
		m_Document = std::move(candidate);
		m_GameTheme = std::move(theme);
		m_ThemeDiagnostic = std::move(diagnostic);
		m_Nodes.clear();
		m_Nodes.reserve(m_Document.NodeCount());
		for (const UiNode& root : m_Document.Nodes)
			FlattenNode(root, -1, 0, m_Nodes);

		m_ScrollOffsets.clear();
		m_ScrollContentSizes.clear();
		m_AppliedScrollOffsets.assign(m_Nodes.size(), glm::vec2 { 0.0f, 0.0f });
		m_AutoSizeStretchWarned.assign(m_Nodes.size(), 0);
		m_Responsive = HasUiResponsiveRules(m_Document);
		m_ResponsiveCache.clear();
		if (m_Responsive) m_ResponsiveCache.resize(m_Nodes.size());
		m_LayoutChanges = 0;
		return true;
	}

	int UiScreen::IndexOf(std::string_view id) const
	{
		for (std::size_t i = 0; i < m_Nodes.size(); ++i)
		{
			if (m_Nodes[i].Id == id)
				return static_cast<int>(i);
		}
		return -1;
	}

	const UiNodeInstance* UiScreen::Find(std::string_view id) const
	{
		const int index = IndexOf(id);
		return index >= 0 ? &m_Nodes[static_cast<std::size_t>(index)] : nullptr;
	}

	Wui::WuiRect UiScreen::RectOf(std::string_view id) const
	{
		const UiNodeInstance* node = Find(id);
		return node ? node->Rect : Wui::WuiRect { 0, 0, 0, 0 };
	}

	void UiScreen::SetNodeRect(std::size_t index, const Wui::WuiRect& rect)
	{
		if (index < m_Nodes.size())
			m_Nodes[index].Rect = rect;
	}

	void UiScreen::TranslateSubtree(std::size_t index, glm::vec2 delta)
	{
		TranslateDescendants(index, delta);
	}

	void UiScreen::PlaceNode(int index, const Wui::WuiRect& rect)
	{
		m_Nodes[static_cast<std::size_t>(index)].Rect = rect;

		const auto& children = m_Nodes[static_cast<std::size_t>(index)].Children;
		if (children.empty())
			return;

		const UiNode& source = *m_Nodes[static_cast<std::size_t>(index)].Source;
		const UiLayoutSpec& spec = source.Layout;
		const std::size_t count = children.size();

		// Legacy layouts retain their equal slots. A basis is in design units,
		// "content" uses measured glyphs, and grow divides only the remainder.
		if ((spec.Kind == UiLayoutKind::Row || spec.Kind == UiLayoutKind::Column || spec.Kind == UiLayoutKind::Flex)
			&& std::any_of(children.begin(), children.end(), [&](int child) {
				return FindPropValue(m_Nodes[child], "basis") || FindPropValue(m_Nodes[child], "grow");
			}))
		{
			const bool row = spec.Kind == UiLayoutKind::Row || (spec.Kind == UiLayoutKind::Flex && spec.RowMajor);
			const auto inner = ApplyPadding(spec, rect);
			// Small navigation rows need only a few pairs of scalar values.
			// Storage is local to this call because PlaceNode recurses.
			struct ItemSize { float Basis, Grow; };
			std::array<ItemSize, 8> local;
			std::unique_ptr<ItemSize[]> overflow;
			if (count > local.size()) overflow = std::make_unique<ItemSize[]>(count);
			auto* sizes = overflow ? overflow.get() : local.data();
			float fixed = 0, weight = 0;
			const float space = std::max(0.0f, (row ? inner.W : inner.H) - spec.Gap * float(count - 1));
			for (size_t i = 0; i < count; ++i)
			{
				auto& item = m_Nodes[children[i]];
				item.Rect = inner;
				const auto* basis = FindPropValue(item, "basis");
				glm::vec2 measured{};
				if (basis && *basis == "content" && ComputeAutoSizeContent(item, measured))
					sizes[i].Basis = row ? measured.x : measured.y;
				else sizes[i].Basis = std::max(0.0f, ParseNumberProp(basis, 0));
				sizes[i].Grow = std::max(0.0f, NumberPropValue(item, "grow", basis ? 0.0f : 1.0f));
				fixed += sizes[i].Basis;
				weight += sizes[i].Grow;
			}
			float cursor = row ? inner.X : inner.Y;
			for (size_t i = 0; i < count; ++i)
			{
				const float main = sizes[i].Basis + (weight > 0 ? sizes[i].Grow * std::max(0.0f, space - fixed) / weight : 0);
				auto slot = inner;
				if (row) { slot.X = cursor; slot.W = main; }
				else { slot.Y = cursor; slot.H = main; }
				const auto& anchor = m_Nodes[children[i]].Source->Anchor;
				PlaceNode(children[i], IsDefaultAnchor(anchor) ? slot : ResolveAnchor(anchor, slot));
				cursor += main + spec.Gap;
			}
			return;
		}

		switch (spec.Kind)
		{
		case UiLayoutKind::Absolute:
		{
			for (const int child : children)
			{
				const UiNode& childSource = *m_Nodes[static_cast<std::size_t>(child)].Source;
				PlaceNode(child, ResolveAnchor(childSource.Anchor, childSource.Anchor.RelativeToSafeArea ? m_Viewport.ContentRect : rect));
			}
			return;
		}
		case UiLayoutKind::Overlay:
		{
			for (const int child : children)
				PlaceNode(child, rect);
			return;
		}
		case UiLayoutKind::Flex:
		{
			const Wui::WuiRect inner = ApplyPadding(spec, rect);
			const Wui::WuiFlexLayout layout {
				spec.RowMajor ? Wui::WuiDirection::Row : Wui::WuiDirection::Column,
				Wui::WuiAlign::Start, Wui::WuiAlign::Stretch, spec.Gap };
			const float boundedMain = spec.RowMajor ? inner.W : inner.H;
			const float availableMain = std::max(0.0f, boundedMain - spec.Gap * static_cast<float>(count - 1));
			const float each = availableMain / static_cast<float>(count);

			std::vector<Wui::WuiFlexItem> items(count);
			for (std::size_t i = 0; i < count; ++i)
			{
				items[i].MinMain = 0.0f;
				items[i].MaxMain = each;
				items[i].MinCross = 0.0f;
				items[i].MaxCross = spec.RowMajor ? inner.H : inner.W;
				items[i].Grow = 1.0f;
			}

			const Wui::WuiConstraints constraints { inner.X, inner.Y, inner.X + inner.W, inner.Y + inner.H };
			const Wui::WuiFlexResult result = Wui::SolveFlex(layout, items, constraints);
			for (std::size_t i = 0; i < count; ++i)
			{
				const Wui::WuiRect slot {
					inner.X + result.Rects[i].X, inner.Y + result.Rects[i].Y,
					result.Rects[i].W, result.Rects[i].H };
				const UiNode& childSource = *m_Nodes[static_cast<std::size_t>(children[i])].Source;
				PlaceNode(children[i], IsDefaultAnchor(childSource.Anchor)
					? slot : ResolveAnchor(childSource.Anchor, slot));
			}
			return;
		}
		case UiLayoutKind::Column:
		case UiLayoutKind::Row:
		case UiLayoutKind::Grid:
		default:
		{
			for (std::size_t i = 0; i < count; ++i)
			{
				const Wui::WuiRect slot = SolveChildSlot(spec, rect, i, count);
				const UiNode& childSource = *m_Nodes[static_cast<std::size_t>(children[i])].Source;
				PlaceNode(children[i], IsDefaultAnchor(childSource.Anchor)
					? slot : ResolveAnchor(childSource.Anchor, slot));
			}
			return;
		}
		}
	}

	bool UiScreen::Layout(const UiViewport& viewport)
	{
		if (!(viewport.Scale > 0.0f) || !std::isfinite(viewport.Scale))
			return false;
		m_Viewport = viewport;
		if (m_Responsive)
		{
			ArrangeUiResponsive(*this);
			m_AppliedScrollOffsets.assign(m_Nodes.size(), glm::vec2(0));
			if (!m_ScrollOffsets.empty()) ApplyScrollOffsets();
			return true;
		}
		m_LayoutChanges = m_Nodes.size();

		for (std::size_t i = 0; i < m_Nodes.size(); ++i)
		{
			if (m_Nodes[i].Parent != -1)
				continue;
			const UiAnchor& anchor = m_Nodes[i].Source->Anchor;
			PlaceNode(static_cast<int>(i), ResolveAnchor(anchor, viewport.ContentRect));
		}

		TightenAutoSizeNodes();
		m_AppliedScrollOffsets.assign(m_Nodes.size(), glm::vec2 { 0.0f, 0.0f });
		// All rects have just been placed without scrolling. With no pending
		// offsets there is nothing to translate or clamp. SetScrollOffset still
		// applies a reset immediately, including removal of the last offset.
		if (!m_ScrollOffsets.empty()) ApplyScrollOffsets();
		return true;
	}
	//
	//

	bool UiScreen::IsAutoSizeEligible(std::size_t index)
	{
		const UiNodeInstance& node = m_Nodes[index];
		if (node.Source == nullptr || !node.Source->Layout.AutoSize)
			return false;

		const UiAnchor& anchor = node.Source->Anchor;
		if (anchor.Min.x == anchor.Max.x && anchor.Min.y == anchor.Max.y)
			return true;

		if (index < m_AutoSizeStretchWarned.size() && m_AutoSizeStretchWarned[index] == 0)
		{
			m_AutoSizeStretchWarned[index] = 1;
			WLD_CORE_WARN("[ui] node '{0}' has Layout.AutoSize but a stretched anchor (Min != Max): "
				"AutoSize is ignored, size comes from the anchor box", node.Id);
		}
		return false;
	}

	bool UiScreen::ComputeAutoSizeContent(const UiNodeInstance& node, glm::vec2& outSize) const
	{
		const UiNodeTypeDesc* type = UiNodeRegistry::Find(node.Type);
		glm::vec2 reported { 0.0f, 0.0f };
		if (type != nullptr && type->ContentSize != nullptr && type->ContentSize(node, reported))
		{
			outSize = reported;
			return true;
		}

		//
		const std::string typeName = node.Type;
		const float font = NumberPropValue(node, "fontSize", 15.0f);
		const bool bold = BoolPropValue(node, "bold", false);
		const float scale = m_Viewport.Scale;
		const auto measure = [&](const std::string& text) {
			return text.empty() ? 0.0f : Wui::MeasureTextWithHook(text, font * scale, Wui::WuiFontFamily::Game, bold) / scale;
		};
		const auto propText = [&](const char* name) -> std::string {
			const std::string* raw = FindPropValue(node, name);
			return raw != nullptr ? LocalizedText(*raw) : std::string();
		};
		const std::string labelText = propText("label");
		const std::string valueText = propText("value");
		const std::string placeholderText = propText("placeholder");
		const std::string contentText = propText("text");
		const std::string titleText = propText("title");

		if (typeName == "TextField")
		{
			const float padding = NumberPropValue(node, "padding", 8.0f);
			const std::string shown = valueText.empty() ? placeholderText : valueText;
			const float labelPart = labelText.empty() ? 0.0f : measure(labelText) + 6.0f;
			outSize = glm::vec2 { padding + labelPart + measure(shown) + padding,
				std::max(font, 0.0f) + padding * 2.0f };
			return true;
		}
		if (typeName == "Checkbox" || typeName == "Toggle")
		{
			const float box = NumberPropValue(node, "boxSize", 16.0f);
			outSize = glm::vec2 { box + (labelText.empty() ? 0.0f : 6.0f + measure(labelText)),
				std::max(box, font) };
			return true;
		}
		if (typeName == "Button")
		{
			const float padding = NumberPropValue(node, "padding", 8.0f);
			outSize = glm::vec2 { measure(labelText) + padding * 2.0f, std::max(font, 0.0f) + padding * 2.0f };
			return true;
		}
		if (typeName == "Label")
		{
			const std::string shown = contentText.empty() ? labelText : contentText;
			const bool wrap = BoolPropValue(node, "wrap", false);
			const float lineStep = std::max(font, 0.0f)
				* std::max(1.0f, NumberPropValue(node, "lineHeight", 1.25f));
			const std::vector<std::string> lines = Wui::WrapTextLines(shown, font * scale,
				wrap ? node.Rect.W * scale : 0.0f, Wui::WuiFontFamily::Game, true, bold);
			float widest = 0.0f;
			for (const std::string& line : lines)
				widest = std::max(widest, measure(line));
			outSize = glm::vec2 { widest, static_cast<float>(lines.size()) * lineStep };
			return true;
		}
		if (typeName == "ProgressBar")
		{
			if (labelText.empty())
				return false;
			outSize = glm::vec2 { measure(labelText), std::max(font, 0.0f) };
			return true;
		}
		if (!titleText.empty())
		{
			const float padding = NumberPropValue(node, "padding", 0.0f);
			outSize = glm::vec2 { measure(titleText) + padding * 2.0f, std::max(font, 0.0f) + padding * 2.0f };
			return true;
		}

		if (node.Source != nullptr && !node.Children.empty())
		{
			bool any = false;
			float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
			for (const int child : node.Children)
			{
				const Wui::WuiRect& rect = m_Nodes[static_cast<std::size_t>(child)].Rect;
				if (!any)
				{
					minX = rect.X; minY = rect.Y;
					maxX = rect.X + rect.W; maxY = rect.Y + rect.H;
					any = true;
					continue;
				}
				minX = std::min(minX, rect.X);
				minY = std::min(minY, rect.Y);
				maxX = std::max(maxX, rect.X + rect.W);
				maxY = std::max(maxY, rect.Y + rect.H);
			}
			const UiLayoutSpec& spec = node.Source->Layout;
			outSize = glm::vec2 {
				std::max(maxX - minX, 0.0f) + spec.Padding[0] + spec.Padding[2],
				std::max(maxY - minY, 0.0f) + spec.Padding[1] + spec.Padding[3] };
			return true;
		}

		return false;
	}

	void UiScreen::TightenAutoSizeNodes()
	{
		for (std::size_t i = m_Nodes.size(); i-- > 0;)
		{
			if (!IsAutoSizeEligible(i))
				continue;

			UiNodeInstance& node = m_Nodes[i];
			glm::vec2 content { 0.0f, 0.0f };
			if (!ComputeAutoSizeContent(node, content))
				continue;

			const UiAnchor& anchor = node.Source->Anchor;
			const float width = std::max(content.x, 0.0f);
			const float height = std::max(content.y, 0.0f);
			const float anchorX = node.Rect.X + anchor.Pivot.x * node.Rect.W;
			const float anchorY = node.Rect.Y + anchor.Pivot.y * node.Rect.H;
			node.Rect.W = width;
			node.Rect.H = height;
			node.Rect.X = anchorX - anchor.Pivot.x * width;
			node.Rect.Y = anchorY - anchor.Pivot.y * height;
		}
	}

	const UiNodeInstance* UiScreen::HitTest(glm::vec2 physicalPoint) const
	{
		const glm::vec2 designPoint = m_Viewport.PhysicalToDesign(physicalPoint);
		for (std::size_t i = m_Nodes.size(); i-- > 0;)
		{
			if (!m_Nodes[i].LayoutVisible || (m_Nodes[i].HasLayoutClip && !m_Nodes[i].LayoutClip.Contains(designPoint)))
				continue;
			if (!HitTestDesign(m_Nodes[i].Rect, m_Viewport, physicalPoint))
				continue;
			if (!PointInsideScrollAncestors(static_cast<int>(i), designPoint))
				continue;
			return &m_Nodes[i];
		}
		return nullptr;
	}


	bool UiScreen::IsScrollContainerIndex(std::size_t index) const
	{
		return index < m_Nodes.size() && IsScrollContainer(m_Nodes[index]);
	}

	bool UiScreen::IsScrollContainer(std::string_view id) const
	{
		const int index = IndexOf(id);
		return index >= 0 && IsScrollContainer(m_Nodes[static_cast<std::size_t>(index)]);
	}

	bool UiScreen::IsScrollContainer(const UiNodeInstance& node) const
	{
		if (node.LayoutScroll) return true;
		if (node.Source == nullptr)
			return false;
		// This also runs for every painted node. Inspect the live props once,
		// preserving FindProp's first-match rule for all three spellings.
		const UiProp* scrollable = nullptr;
		const UiProp* scroll = nullptr;
		const UiProp* overflow = nullptr;
		for (const auto& prop : node.Source->Props)
		{
			if (prop.Name.empty()) continue;
			if (prop.Name.front() == 's')
			{
				if (!scrollable && prop.Name == "scrollable") scrollable = &prop;
				else if (!scroll && prop.Name == "scroll") scroll = &prop;
			}
			else if (!overflow && prop.Name == "overflow") overflow = &prop;
		}
		const auto valueOf = [](const UiProp* prop) -> std::string_view {
			return prop != nullptr ? std::string_view(prop->Value) : std::string_view();
		};
		return IsUiScrollContainerProps(valueOf(scrollable), valueOf(scroll), valueOf(overflow));
	}

	glm::vec2 UiScreen::ScrollOffset(std::string_view id) const
	{
		const auto it = m_ScrollOffsets.find(std::string(id));
		return it != m_ScrollOffsets.end() ? it->second : glm::vec2 { 0.0f, 0.0f };
	}

	glm::vec2 UiScreen::ScrollContentSize(std::string_view id) const
	{
		const int index = IndexOf(id);
		if (index < 0)
			return glm::vec2 { 0.0f, 0.0f };
		const UiNodeInstance& node = m_Nodes[static_cast<std::size_t>(index)];

		const auto explicitIt = m_ScrollContentSizes.find(std::string(id));
		if (explicitIt != m_ScrollContentSizes.end())
			return explicitIt->second;

		const UiNodeTypeDesc* type = UiNodeRegistry::Find(node.Type);
		glm::vec2 reported { 0.0f, 0.0f };
		if (type != nullptr && type->ContentSize != nullptr && type->ContentSize(node, reported))
			return reported;

		//
		const glm::vec2 applied = (static_cast<std::size_t>(index) < m_AppliedScrollOffsets.size())
			? m_AppliedScrollOffsets[static_cast<std::size_t>(index)]
			: glm::vec2 { 0.0f, 0.0f };
		float right = node.Rect.X + node.Rect.W;
		float bottom = node.Rect.Y + node.Rect.H;
		for (const int child : node.Children)
		{
			if (!m_Nodes[child].LayoutVisible) continue;
			const Wui::WuiRect& rect = m_Nodes[static_cast<std::size_t>(child)].Rect;
			right = std::max(right, rect.X + rect.W + applied.x);
			bottom = std::max(bottom, rect.Y + rect.H + applied.y);
		}
		return glm::vec2 { std::max(right - node.Rect.X, 0.0f), std::max(bottom - node.Rect.Y, 0.0f) };
	}

	float UiScreen::MaxScrollOffset(std::string_view id, int axis) const
	{
		const int index = IndexOf(id);
		if (index < 0)
			return 0.0f;
		const UiNodeInstance& node = m_Nodes[static_cast<std::size_t>(index)];
		const glm::vec2 content = ScrollContentSize(id);
		const float extent = axis == 0 ? content.x : content.y;
		const float container = axis == 0 ? node.Rect.W : node.Rect.H;
		return std::max(extent - container, 0.0f);
	}

	void UiScreen::SetScrollOffset(std::string_view id, glm::vec2 offset)
	{
		const int index = IndexOf(id);
		if (index < 0 || !IsScrollContainerIndex(static_cast<std::size_t>(index)))
			return;

		const UiNodeInstance& node = m_Nodes[static_cast<std::size_t>(index)];
		const glm::vec2 content = ScrollContentSize(id);
		const glm::vec2 clamped {
			ClampUiScrollOffset(offset.x, content.x, node.Rect.W),
			ClampUiScrollOffset(offset.y, content.y, node.Rect.H) };

		const std::string key(id);
		if (clamped.x == 0.0f && clamped.y == 0.0f)
			m_ScrollOffsets.erase(key);
		else
			m_ScrollOffsets[key] = clamped;

		ApplyScrollOffsets();
	}

	void UiScreen::SetScrollContentSize(std::string_view id, glm::vec2 size)
	{
		if (IndexOf(id) < 0)
			return;
		m_ScrollContentSizes[std::string(id)] =
			glm::vec2 { std::max(size.x, 0.0f), std::max(size.y, 0.0f) };
	}

	bool UiScreen::EnsureScrollVisible(std::string_view containerId, std::string_view targetId)
	{
		const int containerIndex = IndexOf(containerId);
		const int targetIndex = IndexOf(targetId);
		if (containerIndex < 0 || targetIndex < 0 ||
			!IsScrollContainerIndex(static_cast<std::size_t>(containerIndex)) ||
			!IsDescendantOf(targetIndex, containerIndex))
			return false;

		const UiNodeInstance& container = m_Nodes[static_cast<std::size_t>(containerIndex)];
		const UiNodeInstance& target = m_Nodes[static_cast<std::size_t>(targetIndex)];
		if (!target.LayoutVisible) return false;
		glm::vec2 want = ScrollOffset(containerId);
		const auto applied = m_AppliedScrollOffsets[static_cast<size_t>(containerIndex)];

		if (MaxScrollOffset(containerId, 1) > 0.0f)
		{
			const float top = target.Rect.Y - container.Rect.Y + applied.y;
			const float bottom = top + target.Rect.H;
			if (top - want.y < 0.0f)
				want.y = top;
			else if (bottom - want.y > container.Rect.H)
				want.y = bottom - container.Rect.H;
		}
		if (MaxScrollOffset(containerId, 0) > 0.0f)
		{
			const float left = target.Rect.X - container.Rect.X + applied.x;
			const float right = left + target.Rect.W;
			if (left - want.x < 0.0f)
				want.x = left;
			else if (right - want.x > container.Rect.W)
				want.x = right - container.Rect.W;
		}

		const glm::vec2 before = ScrollOffset(containerId);
		SetScrollOffset(containerId, want);
		return ScrollOffset(containerId) != before;
	}

	void UiScreen::ApplyScrollOffsets()
	{
		if (m_AppliedScrollOffsets.size() != m_Nodes.size())
			m_AppliedScrollOffsets.assign(m_Nodes.size(), glm::vec2 { 0.0f, 0.0f });

		for (std::size_t i = 0; i < m_Nodes.size(); ++i)
		{
			if (!IsScrollContainerIndex(i))
				continue;

			const std::string& id = m_Nodes[i].Id;
			const glm::vec2 content = ScrollContentSize(id);
			const glm::vec2 requested = ScrollOffset(id);
			const glm::vec2 desired {
				ClampUiScrollOffset(requested.x, content.x, m_Nodes[i].Rect.W),
				ClampUiScrollOffset(requested.y, content.y, m_Nodes[i].Rect.H) };

			const glm::vec2 applied = m_AppliedScrollOffsets[i];
			if (m_Responsive && desired != requested)
			{
				if (desired == glm::vec2(0)) m_ScrollOffsets.erase(id);
				else m_ScrollOffsets[id] = desired;
			}
			const glm::vec2 delta { applied.x - desired.x, applied.y - desired.y };
			if (delta.x != 0.0f || delta.y != 0.0f)
				TranslateDescendants(i, delta);
			m_AppliedScrollOffsets[i] = desired;
		}
	}

	void UiScreen::TranslateDescendants(std::size_t index, glm::vec2 delta)
	{
		if (index >= m_Nodes.size())
			return;
		for (const int child : m_Nodes[index].Children)
		{
			const std::size_t childIndex = static_cast<std::size_t>(child);
			m_Nodes[childIndex].Rect.X += delta.x;
			m_Nodes[childIndex].Rect.Y += delta.y;
			if (m_Nodes[childIndex].HasLayoutClip)
			{
				m_Nodes[childIndex].LayoutClip.X += delta.x;
				m_Nodes[childIndex].LayoutClip.Y += delta.y;
			}
			TranslateDescendants(childIndex, delta);
		}
	}

	bool UiScreen::PointInsideScrollAncestors(int index, glm::vec2 designPoint) const
	{
		for (int parent = m_Nodes[static_cast<std::size_t>(index)].Parent; parent >= 0;
			parent = m_Nodes[static_cast<std::size_t>(parent)].Parent)
		{
			const std::size_t p = static_cast<std::size_t>(parent);
			if (!m_Nodes[p].LayoutVisible || (m_Nodes[p].HasLayoutClip && !m_Nodes[p].LayoutClip.Contains(designPoint)))
				return false;
			if (IsScrollContainerIndex(p) && !m_Nodes[p].Rect.Contains(designPoint))
				return false;
		}
		return true;
	}

	bool UiScreen::IsDescendantOf(int index, int ancestor) const
	{
		if (index < 0 || ancestor < 0 || index >= static_cast<int>(m_Nodes.size()))
			return false;
		for (int parent = m_Nodes[static_cast<std::size_t>(index)].Parent; parent >= 0;
			parent = m_Nodes[static_cast<std::size_t>(parent)].Parent)
		{
			if (parent == ancestor)
				return true;
		}
		return false;
	}
}
