#include "wldpch.h"
#include "World/UI/UiInputRouter.h"
#include "World/UI/UiNativeControls.h"

#include "World/Core/KeyCodes.h"
#include "World/UI/UiNodeRegistry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace World::UI
{
	namespace
	{
		const std::string* FindProp(const UiNodeInstance& node, std::string_view name)
		{
			if (node.Source == nullptr)
				return nullptr;
			const UiProp* prop = node.Source->FindProp(name);
			return prop != nullptr ? &prop->Value : nullptr;
		}

		bool BoolProp(const UiNodeInstance& node, std::string_view name, bool fallback)
		{
			const std::string* value = FindProp(node, name);
			if (value == nullptr || value->empty())
				return fallback;
			return *value == "1" || *value == "true" || *value == "True" ||
				*value == "yes" || *value == "on";
		}

		bool WasTriggered(const Wui::WuiInputState& input, uint32_t key)
		{
			return std::find(input.KeyPressed.begin(), input.KeyPressed.end(), key) != input.KeyPressed.end() ||
				std::find(input.KeyRepeated.begin(), input.KeyRepeated.end(), key) != input.KeyRepeated.end();
		}

		bool PressedOnce(const Wui::WuiInputState& input, uint32_t key)
		{
			return std::find(input.KeyPressed.begin(), input.KeyPressed.end(), key) != input.KeyPressed.end();
		}

		bool HasPointerEvent(const Wui::WuiInputState& input)
		{
			for (int button = 0; button < 3; ++button)
			{
				if (input.MouseDown[button] || input.MouseClicked[button] ||
					input.MouseReleased[button] || input.MouseDoubleClicked[button])
				{
					return true;
				}
			}
			return std::any_of(input.Events.begin(), input.Events.end(), [](const auto& event) {
				using Kind = Wui::WuiEventKind;
				return event.Kind == Kind::PointerDown || event.Kind == Kind::PointerUp || event.Kind == Kind::PointerCancel;
			});
		}

		glm::vec2 NodeCenter(const UiNodeInstance& node)
		{
			return glm::vec2 { node.Rect.X + node.Rect.W * 0.5f, node.Rect.Y + node.Rect.H * 0.5f };
		}

		float NumberProp(const UiNodeInstance& node, std::string_view name, float fallback)
		{
			const std::string* value = FindProp(node, name);
			if (value == nullptr || value->empty())
				return fallback;
			char* end = nullptr;
			const float parsed = std::strtof(value->c_str(), &end);
			return end != value->c_str() ? parsed : fallback;
		}

		std::string TextProp(const UiNodeInstance& node, std::string_view name, std::string fallback = std::string())
		{
			const std::string* value = FindProp(node, name);
			return value != nullptr ? *value : std::move(fallback);
		}

		std::string FormatNumber(float value)
		{
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.3f", value);
			return std::string(buffer);
		}

		void AppendUtf8(std::string& text, uint32_t codepoint)
		{
			if (codepoint <= 0x7Fu)
			{
				text.push_back(static_cast<char>(codepoint));
			}
			else if (codepoint <= 0x7FFu)
			{
				text.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
				text.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
			}
			else if (codepoint <= 0xFFFFu)
			{
				text.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
				text.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
				text.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
			}
			else if (codepoint <= 0x10FFFFu)
			{
				text.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
				text.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
				text.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
				text.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
			}
		}

		void PopUtf8(std::string& text)
		{
			if (text.empty())
				return;
			std::size_t index = text.size() - 1;
			while (index > 0 && (static_cast<unsigned char>(text[index]) & 0xC0u) == 0x80u)
				--index;
			text.erase(index);
		}
	}


	bool UiInputRouter::IsInteractiveType(const UiNodeInstance& node)
	{
		const UiNodeTypeDesc* type = UiNodeRegistry::Find(node.Type);
		return type != nullptr && type->Interactive;
	}

	bool UiInputRouter::IsNodeEnabled(const UiNodeInstance& node)
	{
		if (BoolProp(node, "disabled", false))
			return false;
		if (FindProp(node, "enabled") != nullptr && !BoolProp(node, "enabled", true))
			return false;
		return true;
	}

	bool UiInputRouter::IsNodeVisible(const UiNodeInstance& node, const UiViewport& viewport)
	{
		const Wui::WuiRect& rect = node.Rect;
		if (!(rect.W > 0.0f) || !(rect.H > 0.0f))
			return false;
		if (FindProp(node, "visible") != nullptr && !BoolProp(node, "visible", true))
			return false;
		const Wui::WuiRect& content = viewport.ContentRect;
		const float rectRight = rect.X + rect.W;
		const float rectBottom = rect.Y + rect.H;
		const float contentRight = content.X + content.W;
		const float contentBottom = content.Y + content.H;
		return rect.X < contentRight && rectRight > content.X &&
			rect.Y < contentBottom && rectBottom > content.Y;
	}

	bool UiInputRouter::IsFocusable(const UiNodeInstance& node, const UiViewport& viewport)
	{
		return node.LayoutVisible && IsInteractiveType(node) && IsNodeEnabled(node) && IsNodeVisible(node, viewport);
	}

	bool UiInputRouter::CanFocus(const UiScreen& screen, const UiNodeInstance& node)
	{
		if (!node.LayoutVisible || !IsFocusable(node, screen.Viewport()))
			return false;
		const auto& content = screen.Viewport().ContentRect;
		float left = std::max(node.Rect.X, content.X);
		float top = std::max(node.Rect.Y, content.Y);
		float right = std::min(node.Rect.X + node.Rect.W, content.X + content.W);
		float bottom = std::min(node.Rect.Y + node.Rect.H, content.Y + content.H);
		const auto intersect = [&](const Wui::WuiRect& clip) {
			left = std::max(left, clip.X);
			top = std::max(top, clip.Y);
			right = std::min(right, clip.X + clip.W);
			bottom = std::min(bottom, clip.Y + clip.H);
		};
		if (node.HasLayoutClip) intersect(node.LayoutClip);
		for (int index = node.Parent; index >= 0;)
		{
			const auto& ancestor = screen.Nodes()[static_cast<std::size_t>(index)];
			if (!ancestor.LayoutVisible || !IsNodeEnabled(ancestor) || !BoolProp(ancestor, "visible", true))
				return false;
			if (ancestor.HasLayoutClip) intersect(ancestor.LayoutClip);
			if (screen.IsScrollContainer(ancestor)) intersect(ancestor.Rect);
			index = ancestor.Parent;
		}
		return left < right && top < bottom;
	}

	bool UiInputRouter::IsScrollContainer(const UiNodeInstance& node)
	{
		if (node.LayoutScroll || BoolProp(node, "scrollable", false) || BoolProp(node, "scroll", false))
			return true;
		const std::string* overflow = FindProp(node, "overflow");
		return overflow != nullptr && (*overflow == "scroll" || *overflow == "auto" || *overflow == "Scroll");
	}


	std::vector<std::string> UiInputRouter::FocusOrder(const UiScreen& screen) const
	{
		std::vector<std::string> order;
		for (const UiNodeInstance& node : screen.Nodes())
		{
			if (CanFocus(screen, node))
				order.push_back(node.Id);
		}
		return order;
	}

	bool UiInputRouter::SetFocus(const UiScreen& screen, std::string_view nodeId)
	{
		return SetFocus(screen, nodeId, UiFocusDomain::Navigation);
	}

	bool UiInputRouter::SetFocus(const UiScreen& screen, std::string_view nodeId, UiFocusDomain domain)
	{
		const UiNodeInstance* node = screen.Find(nodeId);
		if (node == nullptr)
			return false;
		if (!CanFocus(screen, *node))
			return false;
		if (m_Owner != nullptr && m_Owner != &screen)
			Reset();
		m_Owner = &screen;
		SetFocusedInternal(std::string(nodeId), domain);
		return true;
	}

	void UiInputRouter::ClearFocus()
	{
		CancelEditing();
		m_FocusedId.clear();
		m_Domain = UiFocusDomain::Navigation;
	}

	void UiInputRouter::RestoreFocus(const UiScreen& screen, std::string_view nodeId, uint64_t instance)
	{
		if (SetFocus(screen, nodeId))
			m_PageInstance = instance;
	}

	void UiInputRouter::SetFocusedInternal(std::string nodeId, UiFocusDomain domain)
	{
		m_FocusedId = std::move(nodeId);
		m_Domain = domain;
	}

	void UiInputRouter::ValidateFocus(const UiScreen& screen)
	{
		if (m_FocusedId.empty())
			return;
		const UiNodeInstance* node = screen.Find(m_FocusedId);
		if (node && CanFocus(screen, *node) && (!m_Editing || IsTextFieldNode(*node))) return;
		const bool hidden = node && !node->LayoutVisible;
		ClearFocus();
		if (!hidden) return;
		CancelCapture();
		// A responsive reflow keeps identity. If this control disappears,
		// prefer its nearest focusable sibling, then the enclosing group.
		const auto& nodes = screen.Nodes();
		const auto* owner = node;
		while (owner->Parent >= 0)
		{
			const auto& group = nodes[owner->Parent];
			const auto& siblings = group.Children;
			const auto index = std::find(siblings.begin(), siblings.end(), int(owner - nodes.data())) - siblings.begin();
			for (size_t d = 1; d < siblings.size(); ++d)
			{
				if (index + d < siblings.size() && SetFocus(screen, nodes[siblings[index + d]].Id)) return;
				if (size_t(index) >= d && SetFocus(screen, nodes[siblings[index - d]].Id)) return;
			}
			if (SetFocus(screen, group.Id)) return;
			owner = &group;
		}
		MoveFocusLinear(screen, 1);
	}

	bool UiInputRouter::MoveFocusLinear(const UiScreen& screen, int delta)
	{
		const std::vector<std::string> order = FocusOrder(screen);
		if (order.empty())
			return false;
		const long long count = static_cast<long long>(order.size());
		long long index = 0;
		bool found = false;
		for (long long i = 0; i < count; ++i)
		{
			if (order[static_cast<std::size_t>(i)] == m_FocusedId)
			{
				index = i;
				found = true;
				break;
			}
		}
		if (!found)
			index = delta >= 0 ? 0 : count - 1;
		else
			index = ((index + delta) % count + count) % count;
		SetFocusedInternal(order[static_cast<std::size_t>(index)], UiFocusDomain::Navigation);
		return true;
	}

	bool UiInputRouter::MoveFocusGeometric(const UiScreen& screen, NavDirection direction)
	{
		const std::vector<std::string> order = FocusOrder(screen);
		if (order.empty())
			return false;
		const UiNodeInstance* current = m_FocusedId.empty() ? nullptr : screen.Find(m_FocusedId);
		if (current == nullptr || !CanFocus(screen, *current))
		{
			SetFocusedInternal(order.front(), UiFocusDomain::Navigation);
			return true;
		}

		const glm::vec2 origin = NodeCenter(*current);
		const UiNodeInstance* best = nullptr;
		float bestScore = 0.0f;
		for (const std::string& id : order)
		{
			if (id == m_FocusedId)
				continue;
			const UiNodeInstance* candidate = screen.Find(id);
			if (candidate == nullptr)
				continue;
			const glm::vec2 center = NodeCenter(*candidate);
			const float dx = center.x - origin.x;
			const float dy = center.y - origin.y;
			float primary = 0.0f;
			float perpendicular = 0.0f;
			switch (direction)
			{
			case NavDirection::Right: primary = dx; perpendicular = std::fabs(dy); break;
			case NavDirection::Left: primary = -dx; perpendicular = std::fabs(dy); break;
			case NavDirection::Down: primary = dy; perpendicular = std::fabs(dx); break;
			case NavDirection::Up: primary = -dy; perpendicular = std::fabs(dx); break;
			}
			if (primary <= 0.001f)
				continue;
			const float score = primary + 2.0f * perpendicular;
			if (best == nullptr || score < bestScore - 0.0001f)
			{
				best = candidate;
				bestScore = score;
			}
		}
		if (best == nullptr)
			return false;
		SetFocusedInternal(best->Id, UiFocusDomain::Navigation);
		return true;
	}


	const UiNodeInstance* UiInputRouter::ResolveTarget(const UiScreen& screen, const UiNodeInstance* hit) const
	{
		const UiNodeInstance* current = hit;
		while (current != nullptr)
		{
			if (IsInteractiveType(*current))
			{
				return CanFocus(screen, *current) ? current : nullptr;
			}
			current = current->Parent >= 0
				? &screen.Nodes()[static_cast<std::size_t>(current->Parent)] : nullptr;
		}
		return nullptr;
	}

	const UiNodeInstance* UiInputRouter::ResolveScrollContainer(const UiScreen& screen, const UiNodeInstance* hit) const
	{
		const UiNodeInstance* current = hit;
		while (current != nullptr)
		{
			if (IsScrollContainer(*current) && IsNodeEnabled(*current) &&
				IsNodeVisible(*current, screen.Viewport()))
			{
				return current;
			}
			current = current->Parent >= 0
				? &screen.Nodes()[static_cast<std::size_t>(current->Parent)] : nullptr;
		}
		return nullptr;
	}

	bool UiInputRouter::IsSliderNode(const UiNodeInstance& node)
	{
		const UiNodeTypeDesc* type = UiNodeRegistry::Find(node.Type);
		return type != nullptr && type->Type == "Slider";
	}

	bool UiInputRouter::IsTextFieldNode(const UiNodeInstance& node)
	{
		const UiNodeTypeDesc* type = UiNodeRegistry::Find(node.Type);
		return type != nullptr && type->Type == "TextField";
	}

	void UiInputRouter::EmitNodeEvent(const UiNodeInstance& node, std::string_view event, std::string value)
	{
		UiInputCommand command;
		command.NodeId = node.Id;
		command.PageInstance = m_PageInstance;
		const UiDocument& document = m_Owner->Document();
		command.DocumentKey = document.DocumentKey.empty() ? document.Screen : document.DocumentKey;
		command.NodeKey = node.Source && !node.Source->NodeKey.empty() ? node.Source->NodeKey : node.Id;
		command.Event = std::string(event);
		command.Value = std::move(value);
		if (node.Source != nullptr)
		{
			for (const UiCommandDecl& decl : node.Source->On)
			{
				if (std::string_view(decl.Event) == event)
				{
					command.Command = decl.Command;
					break;
				}
			}
		}
		if (m_Queue != nullptr)
		{
			m_Queue->Push(std::move(command));
			++m_Frame.CommandsEmitted;
		}
	}

	void UiInputRouter::EmitClick(const UiNodeInstance& node)
	{
		EmitNodeEvent(node, ClickEventName(), std::string());
	}

	// fraction = clamp((x - rect.X) / rect.W, 0, 1);value = min + fraction*(max-min);
	float UiInputRouter::SliderValueFromPointer(const UiNodeInstance& node, glm::vec2 designPoint) const
	{
		const float minValue = NumberProp(node, "min", 0.0f);
		const float maxValue = NumberProp(node, "max", 1.0f);
		if (!(node.Rect.W > 0.0f))
			return minValue;

		const float fraction = std::clamp((designPoint.x - node.Rect.X) / node.Rect.W, 0.0f, 1.0f);
		float value = minValue + fraction * (maxValue - minValue);

		const float step = NumberProp(node, "step", 0.0f);
		if (step > 0.0f)
			value = minValue + std::round((value - minValue) / step) * step;

		const float low = std::min(minValue, maxValue);
		const float high = std::max(minValue, maxValue);
		return std::clamp(value, low, high);
	}

	void UiInputRouter::BeginEditing(const UiNodeInstance& node)
	{
		m_Editing = true;
		m_EditingNodeId = node.Id;
		m_EditingOriginal = TextProp(node, "value", TextProp(node, "text"));
		const auto preset = m_TextPresets.find(node.Id);
		m_EditingText = preset != m_TextPresets.end() ? preset->second : m_EditingOriginal;
		SetFocusedInternal(node.Id, UiFocusDomain::Text);
	}

	void UiInputRouter::CommitEditing(const UiScreen& screen)
	{
		if (!m_Editing)
			return;
		const std::string nodeId = m_EditingNodeId;
		const std::string text = m_EditingText;
		m_Editing = false;
		m_EditingNodeId.clear();
		m_EditingText.clear();
		m_EditingOriginal.clear();
		m_Domain = UiFocusDomain::Navigation;
		if (const UiNodeInstance* node = screen.Find(nodeId); node != nullptr)
			EmitNodeEvent(*node, CommitEventName(), text);
	}

	void UiInputRouter::CancelEditing()
	{
		if (!m_Editing)
			return;
		m_EditingText = m_EditingOriginal;
		m_Editing = false;
		m_EditingNodeId.clear();
		m_EditingOriginal.clear();
		m_Domain = UiFocusDomain::Navigation;
	}

	void UiInputRouter::SetEditingText(std::string_view nodeId, std::string text)
	{
		const std::string key(nodeId);
		m_TextPresets[key] = text;
		if (m_Editing && m_EditingNodeId == key)
			m_EditingText = std::move(text);
	}


	void UiInputRouter::HandleKeyboard(const UiScreen& screen, const Wui::WuiInputState& input)
	{
		if (HasCapture() && WasTriggered(input, World::Escape))
		{
			CancelCapture();
			m_Frame.PointerConsumed = m_Frame.KeyboardConsumed = true;
			return;
		}
		const bool tab = WasTriggered(input, World::Tab);
		const bool activate = PressedOnce(input, World::Enter) ||
			PressedOnce(input, World::KPEnter) || PressedOnce(input, World::Space);

		if (tab)
		{
			if (m_Domain == UiFocusDomain::Text)
				m_Domain = UiFocusDomain::Navigation;
			m_Frame.KeyboardConsumed |= MoveFocusLinear(screen, input.Shift ? -1 : 1);
			return;
		}

		if (m_Domain == UiFocusDomain::Text)
		{
			if (!input.TextInput.empty() || !input.KeyPressed.empty() || !input.KeyRepeated.empty())
				m_Frame.KeyboardConsumed = true;
			return;
		}

		bool directionPressed = false;
		if (WasTriggered(input, World::Right))
		{
			directionPressed = true;
			MoveFocusGeometric(screen, NavDirection::Right);
		}
		else if (WasTriggered(input, World::Left))
		{
			directionPressed = true;
			MoveFocusGeometric(screen, NavDirection::Left);
		}
		else if (WasTriggered(input, World::Up))
		{
			directionPressed = true;
			MoveFocusGeometric(screen, NavDirection::Up);
		}
		else if (WasTriggered(input, World::Down))
		{
			directionPressed = true;
			MoveFocusGeometric(screen, NavDirection::Down);
		}
		if (directionPressed && !m_FocusedId.empty())
			m_Frame.KeyboardConsumed = true;

		if (activate && !HasCapture())
		{
			const UiNodeInstance* focused = m_FocusedId.empty() ? nullptr : screen.Find(m_FocusedId);
			if (focused != nullptr && CanFocus(screen, *focused))
			{
				if (IsTextFieldNode(*focused))
					BeginEditing(*focused);
				else
					EmitClick(*focused);
				m_Frame.KeyboardConsumed = true;
			}
		}
	}

	void UiInputRouter::HandleEditingKeyboard(const UiScreen& screen, const Wui::WuiInputState& input)
	{
		m_Frame.KeyboardConsumed = true;
		if (WasTriggered(input, World::Escape))
		{
			CancelEditing();
			return;
		}
		if (WasTriggered(input, World::Backspace))
			PopUtf8(m_EditingText);
		for (const uint32_t codepoint : input.TextInput)
			if (codepoint >= 0x20 && codepoint != 0x7f && !(codepoint >= 0xd800 && codepoint <= 0xdfff))
				AppendUtf8(m_EditingText, codepoint);
		if (PressedOnce(input, World::Enter) || PressedOnce(input, World::KPEnter))
		{
			CommitEditing(screen);
			return;
		}
		if (PressedOnce(input, World::Tab))
		{
			CommitEditing(screen);
			MoveFocusLinear(screen, input.Shift ? -1 : 1);
		}
	}


	void UiInputRouter::Reset()
	{
		CancelCapture();
		ClearFocus();
		m_Owner = nullptr;
		m_PageInstance = 0;
		m_InputMount = 0;
		m_NavigatorRevision = 0;
		m_Frame = {};
		m_TextPresets.clear();
		m_EditingText.clear();
	}

	void UiInputRouter::CancelCapture()
	{
		m_Dragging = false;
		m_DragNodeId.clear();
		m_PressedNodeId.clear();
		m_PressedNodeKey.clear();
		m_PressedType.clear();
		m_PressedDocument.clear();
		m_PressedControlGeneration = 0;
		m_PressCancelled = false;
	}

	bool UiInputRouter::SameControl(const UiNodeInstance& node) const
	{
		if (!m_Owner || !node.Source || m_PressedType != node.Type || m_PressedNodeKey != node.Source->NodeKey ||
			m_PressedControlGeneration != NativeControlGeneration(node.Type)) return false;
		const auto& doc = m_Owner->Document();
		return m_PressedDocument == (doc.DocumentKey.empty() ? doc.Screen : doc.DocumentKey);
	}

	void UiInputRouter::Refresh(const UiScreen& screen, glm::vec2 pointer)
	{
		ValidateFocus(screen);
		const UiNodeInstance* target = ResolveTarget(screen, screen.HitTest(pointer));
		m_Frame.HitId = target ? target->Id : std::string();
		if (m_Dragging)
		{
			const auto* node = screen.Find(m_DragNodeId);
			if (!node || !SameControl(*node) || !IsSliderNode(*node) || !CanFocus(screen, *node))
				CancelCapture();
			else
				m_Frame.HitId = m_DragNodeId;
		}
		if (!m_PressedNodeId.empty() && (!target || m_PressedNodeId != target->Id || !SameControl(*target)))
			m_PressCancelled = true;
	}

	void UiInputRouter::RoutePointer(const UiScreen& screen, glm::vec2 position, bool pressed, bool released,
		bool held, bool moved, bool otherButton)
	{
		const bool captured = HasCapture();
		Refresh(screen, position);
		const auto* target = ResolveTarget(screen, screen.HitTest(position));
		m_Frame.PointerConsumed |= (captured || target != nullptr) && (pressed || released || held || otherButton);

		// The down edge alone acquires a gesture. Activation requires an up on
		// that exact control, with no intervening cancellation or exit.
		if (pressed)
		{
			CancelCapture();
			if (m_Editing && (!target || target->Id != m_EditingNodeId))
			{
				CommitEditing(screen);
				m_Frame.PointerConsumed = true;
			}
			if (target && IsTextFieldNode(*target))
			{
				if (!m_Editing) BeginEditing(*target);
			}
			else if (target && target->Source)
			{
				SetFocusedInternal(target->Id, UiFocusDomain::Navigation);
				const auto& doc = screen.Document();
				m_PressedDocument = doc.DocumentKey.empty() ? doc.Screen : doc.DocumentKey;
				m_PressedNodeKey = target->Source->NodeKey;
				m_PressedType = target->Type;
				m_PressedControlGeneration = NativeControlGeneration(target->Type);
				if (IsSliderNode(*target))
				{
					m_Dragging = true;
					m_DragNodeId = target->Id;
				}
				else m_PressedNodeId = target->Id;
			}
		}
		if (m_Dragging)
		{
			const auto* node = screen.Find(m_DragNodeId);
			if (node && (pressed || (moved && held) || released))
			{
				const auto value = FormatNumber(SliderValueFromPointer(*node, screen.Viewport().PhysicalToDesign(position)));
				if (pressed || (moved && held && !released)) EmitNodeEvent(*node, ChangeEventName(), value);
				if (released) EmitNodeEvent(*node, CommitEventName(), value);
			}
		}
		else if (released && !m_PressCancelled && target && target->Id == m_PressedNodeId && SameControl(*target))
			EmitClick(*target);
		if (released) CancelCapture();
	}

	void UiInputRouter::RouteWheel(const UiScreen& screen, glm::vec2 position, float delta, UiScreen* scrollTarget)
	{
		if (!std::isfinite(delta) || delta == 0.0f) return;
		const auto* scroller = ResolveScrollContainer(screen, screen.HitTest(position));
		if (!scroller) return;
		m_Frame.WheelConsumed = true;
		m_Frame.WheelTargetId = scroller->Id;
		if (scrollTarget)
		{
			const float step = NumberProp(*scroller, "scrollStep", 40.0f);
			glm::vec2 offset = screen.ScrollOffset(scroller->Id);
			offset.y -= delta * step;
			scrollTarget->SetScrollOffset(scroller->Id, offset);
		}
	}

	bool UiInputRouter::Route(const UiScreen& screen, const Wui::WuiInputState& input, UiScreen* scrollTarget)
	{
		using Kind = Wui::WuiEventKind;
		m_Frame = {};
		m_Frame.Focus.From = m_FocusedId;
		m_Frame.TextConsumed = m_Editing;
		ValidateFocus(screen);
		const auto keyboard = [&](const Wui::WuiInputState& sample) {
			if (m_Editing) HandleEditingKeyboard(screen, sample);
			else HandleKeyboard(screen, sample);
			m_Frame.TextConsumed |= m_Editing;
		};
		if (input.Events.empty())
		{
			// Standalone callers may only have the legacy scalar snapshot.
			const bool pressed = input.MouseClicked[0] || input.MouseDoubleClicked[0];
			const bool wasEditing = m_Editing;
			RoutePointer(screen, input.MousePos, pressed, input.MouseReleased[0], input.MouseDown[0], true,
				HasPointerEvent(input));
			if (!input.MouseDown[0]) CancelCapture();
			RouteWheel(screen, input.MousePos, input.Wheel, scrollTarget);
			m_Frame.TextConsumed |= m_Editing;
			if (!wasEditing || m_Editing) keyboard(input);
		}
		else
		{
			// Events already carry their collection-time design coordinates.
			// Do not replay the aggregate click/key bits, nor apply the final
			// cursor position retroactively to earlier edges in this batch.
			bool held = HasCapture();
			bool positioned = false;
			Wui::WuiInputState key;
			for (const auto& event : input.Events)
			{
				switch (event.Kind)
				{
				case Kind::PointerCancel:
					if (event.Code == 0)
					{
						m_Frame.PointerConsumed |= HasCapture();
						CancelCapture();
						held = false;
					}
					break;
				case Kind::PointerMove:
				case Kind::PointerDown:
				case Kind::PointerUp:
				{
					const bool move = event.Kind == Kind::PointerMove;
					if (!move && event.Code >= 3) break;
					const bool down = event.Kind == Kind::PointerDown && event.Code == 0;
					const bool up = event.Kind == Kind::PointerUp && event.Code == 0;
					if (down || up) held = down;
					RoutePointer(screen, event.Position, down, up, held, move, !move && event.Code != 0);
					positioned = true;
					m_Frame.TextConsumed |= m_Editing;
					break;
				}
				case Kind::Wheel:
					Refresh(screen, event.Position);
					positioned = true;
					RouteWheel(screen, event.Position, event.Scroll.y, scrollTarget);
					break;
				case Kind::KeyDown:
				case Kind::KeyRepeat:
				case Kind::Text:
					key.Ctrl = event.Ctrl;
					key.Shift = event.Shift;
					key.Alt = event.Alt;
					if (event.Kind == Kind::Text) key.TextInput.push_back(event.Code);
					else if (event.Kind == Kind::KeyRepeat) key.KeyRepeated.push_back(event.Code);
					else key.KeyPressed.push_back(event.Code);
					keyboard(key);
					key.KeyPressed.clear();
					key.KeyRepeated.clear();
					key.TextInput.clear();
					break;
				case Kind::KeyUp: break;
				}
			}
			if (!positioned)
			{
				Refresh(screen, input.MousePos);
				if (HasCapture() && !input.MouseDown[0])
				{
					// Device suppression or a lost up cannot commit a held control.
					m_Frame.PointerConsumed = true;
					CancelCapture();
				}
			}
			m_Frame.PointerConsumed |= HasCapture() && held;
		}
		m_Frame.KeyboardConsumed |= m_Frame.TextConsumed;
		m_Frame.Focus.To = m_FocusedId;
		m_Frame.Focus.Changed = m_Frame.Focus.From != m_Frame.Focus.To;
		return m_Frame.PointerConsumed;
	}

	bool UiInputRouter::UpdatePage(const UiScreen& screen, const Wui::WuiInputState& input,
		uint64_t instance, bool modal, UiScreen* scrollTarget)
	{
		uint64_t mount = input.SourceMount;
		for (const auto& event : input.Events)
		{
			if (!event.Mount) continue;
			if (mount && mount != event.Mount)
			{
				const bool captured = HasCapture();
				Reset();
				m_Frame.PointerConsumed = captured || (modal && m_ModalBarrier);
				m_Frame.KeyboardConsumed = modal && m_ModalBarrier;
				return m_Frame.PointerConsumed;
			}
			mount = event.Mount;
		}
		if (m_Owner && (m_Owner != &screen || ((m_PageInstance || HasCapture()) && m_PageInstance != instance) ||
			(m_InputMount && mount && m_InputMount != mount)))
			Reset();
		m_Owner = &screen;
		m_PageInstance = instance;
		if (mount) m_InputMount = mount;
		Route(screen, input, scrollTarget);
		if (modal && m_ModalBarrier)
		{
			if (!m_Frame.PointerConsumed && HasPointerEvent(input))
			{
				m_Frame.ModalBarrier = true;
				m_Frame.PointerConsumed = true;
			}
			m_Frame.WheelConsumed |= input.Wheel != 0.0f || std::any_of(input.Events.begin(), input.Events.end(),
				[](const auto& event) { return event.Kind == Wui::WuiEventKind::Wheel; });
			m_Frame.KeyboardConsumed = true;
		}
		return m_Frame.PointerConsumed;
	}

	bool UiInputRouter::Update(const UiScreen& screen, const Wui::WuiInputState& input)
	{
		return UpdatePage(screen, input, 0, false);
	}

	bool UiInputRouter::Update(UiScreen& screen, const Wui::WuiInputState& input)
	{
		return UpdatePage(screen, input, 0, false, &screen);
	}

	bool UiInputRouter::Update(const UiScreen& screen, const Wui::WuiInputState& input, UiCommandQueue& queue)
	{
		m_Queue = &queue;
		return Update(screen, input);
	}

	bool UiInputRouter::Update(UiScreen& screen, const Wui::WuiInputState& input, UiCommandQueue& queue)
	{
		m_Queue = &queue;
		return Update(screen, input);
	}

	bool UiInputRouter::Update(const UiNavigator& navigator, const Wui::WuiInputState& input)
	{
		const UiPage* page = navigator.TopInteractivePage();
		if (!page)
		{
			Reset();
			return false;
		}
		// A modal may have opened and closed between two samples, exposing
		// the identical page and instance while invalidating its old gesture.
		if (m_NavigatorRevision && m_NavigatorRevision != navigator.Revision()) Reset();
		const bool consumed = UpdatePage(*page->Screen, input, page->Instance, navigator.TopLayer() != UiLayer::Page);
		m_NavigatorRevision = navigator.Revision();
		return consumed;
	}
}
