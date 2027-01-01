#include "wldpch.h"
#include "World/WUI/WuiEventRouter.h"

namespace World::Wui
{
	void WuiEventRouter::Cancel()
	{
		m_Captured.fill(0);
		m_CapturePanel.fill(0);
		m_RawCapture.fill(0);
		m_HeldPanel.fill(0);
		m_PanelInput.clear();
		m_Edges.clear();
		m_Timeline.clear();
		for (auto& action : m_Activations)
			if (!action.Taken)
				action.Generation = 0;
	}

	void WuiEventRouter::CancelPointer(int button)
	{
		m_Captured[button] = m_CapturePanel[button] = m_RawCapture[button] = m_HeldPanel[button] = 0;
		for (auto& action : m_Activations)
			if (!action.Taken && action.Button == button)
				action.Generation = 0;
		for (auto& event : m_Timeline) event.Targets[button] = 0;
		for (auto& edge : m_Edges)
			if (edge.Button == button)
				edge.Generation = 0;
	}

	void WuiEventRouter::Retire(uint64_t scope)
	{
		if (!scope) return;
		m_PanelInput.erase(scope);
		for (int i = 0; i < 3; ++i)
			if (m_CapturePanel[i] == scope || m_RawCapture[i] == scope || m_HeldPanel[i] == scope)
				CancelPointer(i);
		for (auto& action : m_Activations)
			if (action.Scope == scope || action.Owner == scope)
				action.Generation = 0;
	}

	void WuiEventRouter::Dispatch(WuiContext& ctx, const WuiTree& tree)
	{
		m_Activations.clear();
		m_Commands.clear();
		m_Edges.clear();
		m_Timeline.clear();
		m_PanelInput.clear();
		m_Owned.fill(false);
		const auto& input = ctx.Input();
		const auto& frame = tree.Presented;
		m_HoverPanel = frame.PanelAt(input.MousePos);
		if (frame.Modal || frame.Popup)
			ctx.m_KeyboardPanel = frame.Modal ? frame.ModalPanel : frame.PopupPanel;

		// EndFrame retains the payload for drop targets. Only the original
		// drag's release belongs to it, even if another click arrived since.
		bool dragAwaitingRelease = ctx.IsDragActive(nullptr);
		auto edge = [&](const WuiInputEvent& event)
		{
			const int button = static_cast<int>(event.Code);
			auto& captured = m_Captured[button];
			auto& raw = m_RawCapture[button];
			const auto* hit = frame.Pick(event.Position, button);
			auto& timed = m_Timeline.emplace_back();
			timed.Input = event;
			timed.Targets[button] = captured;
			const uint64_t target = hit && !hit->Ambiguous && hit->Enabled ? hit->Generation : 0;
			m_Owned[button] = m_Owned[button] || (event.Kind != WuiEventKind::PointerDown && captured)
				|| (hit && !raw);
			if (event.Kind == WuiEventKind::PointerDown)
			{
				if (captured)
				{
					m_Edges.push_back({ captured, button, WuiEventKind::PointerCancel, event.Position });
					ctx.RecordOp("input", "cancel", std::to_string(captured), "superseded-press");
				}
				const uint64_t owner = hit ? hit->Owner : frame.PanelAt(event.Position);
				// A title drag may transfer the focused editor and its unfinished
				// draft. Capture the pointer now, but leave keyboard ownership to
				// the editor until the tab bar resolves a genuine click.
				const bool dockPress = target && ((button == 0 && (hit->Kind == "attach-tag" ||
					hit->Kind == "window-move" || hit->Kind == "attach-close" || hit->Kind == "tab-close" ||
					(hit->Kind == "tab" && hit->Intent == WuiTargetIntent::Drag))) ||
					(button == 2 && hit->Kind == "tab-close-middle"));
				if (!dockPress)
				{
					if (ctx.m_Focus && (ctx.m_FocusPanel != owner || (button == 0 && hit
						&& (hit->Intent == WuiTargetIntent::Activate || hit->Intent == WuiTargetIntent::Text)
						&& (ctx.m_Focus != hit->Id || ctx.m_FocusScope != hit->Scope || ctx.m_FocusBinding != hit->Edit))))
						ctx.SetFocus(0);
					ctx.m_KeyboardPanel = owner;
				}
				m_HeldPanel[button] = owner;
				m_CapturePanel[button] = target ? (owner ? owner : hit->Scope) : 0;
				captured = target;
				timed.Targets[button] = captured;
				timed.Double = m_Double[button] = input.MouseDoubleClicked[button];
				raw = hit ? 0 : owner;
				if (captured)
					m_Edges.push_back({ captured, button, event.Kind, event.Position, input.MouseDoubleClicked[button] });
				if (hit)
					ctx.RecordOp("input", target ? "press" : "cancel", std::to_string(hit->Id),
						hit->Ambiguous ? "ambiguous" : (target ? hit->Panel : "disabled"));
				if (raw)
				{
					auto& panel = m_PanelInput[raw];
					panel.MouseClicked[button] = true;
					panel.MouseDoubleClicked[button] = input.MouseDoubleClicked[button];
					panel.Events.push_back(event);
				}
				return;
			}
			const bool cancel = event.Kind == WuiEventKind::PointerCancel;
			const bool dragRelease = button == 0 && dragAwaitingRelease;
			if (button == 0) dragAwaitingRelease = false;
			if (captured)
			{
				m_Edges.push_back({ captured, button, event.Kind, event.Position, m_Double[button] });
				// A panel may coalesce several live widget updates into a single
				// document edit. Losing capture must not look like a normal release
				// to that panel. Keep the event out of the panel under the cursor.
				if (cancel && m_HeldPanel[button])
					m_PanelInput[m_HeldPanel[button]].Events.push_back(event);
				const bool dragged = dragRelease && hit && hit->Intent == WuiTargetIntent::Activate;
				if (!cancel && !dragged && captured == target)
					m_Activations.push_back({ captured, hit->Id, button, hit->Scope, hit->Owner });
				else
					ctx.RecordOp("input", "cancel", std::to_string(captured),
						cancel ? "lost-capture" : dragged ? "drag" : !hit ? "release-outside" :
						!hit->Enabled ? "disabled" : hit->Ambiguous ? "ambiguous" : "release-different-target");
			}
			// Menu headers may consume their down edge to open a popup. Its owner
			// still needs the up edge for slide-to-select on a newly visible item.
			if (!raw && !captured && !cancel && ctx.m_PressOpenedPopup[button] && frame.Popup)
			{
				// Use this edge's position. A later motion event in the same batch
				// must not change which submenu item receives the release.
				if (target && hit->Kind == "menu-item" && hit->Layer >= frame.PopupLayer)
				{
					m_Edges.push_back({ target, button, event.Kind, event.Position });
					m_Activations.push_back({ target, hit->Id, button, hit->Scope, hit->Owner });
					ctx.m_PressOpenedPopup[button] = false;
				}
				else
					raw = frame.PopupPanel;
			}
			if (raw)
			{
				auto& panel = m_PanelInput[raw];
				if (cancel && !panel.MouseReleased[button])
					panel.MouseClicked[button] = panel.MouseDoubleClicked[button] = false;
				panel.MouseReleased[button] |= !cancel;
				panel.Events.push_back(event);
			}
			if (cancel)
			{
				m_Owned[button] = true;
				ctx.m_PressValid[button] = ctx.m_PressOpenedPopup[button] = false;
				if (button == 0) ctx.EndDrag();
			}
			captured = raw = m_CapturePanel[button] = m_HeldPanel[button] = 0;
		};

		bool ordered[3] {};
		bool wheel = false, pressed = false, repeated = false, text = false;
		for (const auto& event : input.Events)
		{
			switch (event.Kind)
			{
			case WuiEventKind::PointerDown:
			case WuiEventKind::PointerUp:
			case WuiEventKind::PointerCancel:
				if (event.Code < 3)
				{
					ordered[event.Code] = true;
					edge(event);
				}
				break;
			case WuiEventKind::Wheel:
			case WuiEventKind::PointerMove:
			{
				uint64_t owner = frame.PanelAt(event.Position);
				if (event.Kind == WuiEventKind::Wheel)
					wheel = true;
				else
					for (const auto capture : m_HeldPanel)
						if (capture) { owner = capture; break; }
				auto& timed = m_Timeline.emplace_back();
				timed.Input = event;
				timed.Panel = owner;
				if (event.Kind == WuiEventKind::PointerMove)
				{
					timed.Targets = m_Captured;
					if (!m_HeldPanel[0] && !m_Captured[0])
					{
						const auto* hover = frame.Pick(event.Position, 0);
						if (hover && hover->Enabled && !hover->Ambiguous) timed.Targets[0] = hover->Generation;
					}
				}
				if (owner)
				{
					auto& panel = m_PanelInput[owner];
					panel.Events.push_back(event);
					if (event.Kind == WuiEventKind::Wheel) panel.Wheel += event.Scroll.y;
				}
				break;
			}
			default:
			{
				pressed |= event.Kind == WuiEventKind::KeyDown;
				repeated |= event.Kind == WuiEventKind::KeyRepeat;
				text |= event.Kind == WuiEventKind::Text;
				m_Timeline.push_back({ event, {}, ctx.m_KeyboardPanel });
				if (!ctx.m_KeyboardPanel) break;
				auto& panel = m_PanelInput[ctx.m_KeyboardPanel];
				panel.Events.push_back(event);
				if (event.Kind == WuiEventKind::KeyDown) panel.KeyPressed.push_back(event.Code);
				if (event.Kind == WuiEventKind::KeyRepeat) panel.KeyRepeated.push_back(event.Code);
				if (event.Kind == WuiEventKind::Text) panel.TextInput.push_back(event.Code);
				break;
			}
			}
		}
		// Snapshot-only hosts have one position per frame and no historical edges.
		for (int button = 0; button < 3; ++button)
		{
			auto snapshot = [&](WuiEventKind kind)
			{
				edge({ input.SourceMount, input.MousePos, {}, UiScale(), static_cast<uint32_t>(button),
					kind, input.Ctrl, input.Shift, input.Alt });
			};
			if (!ordered[button])
			{
				if (input.MouseClicked[button]) snapshot(WuiEventKind::PointerDown);
				if (input.MouseReleased[button]) snapshot(WuiEventKind::PointerUp);
				if ((m_Captured[button] || m_RawCapture[button]) && !input.MouseDown[button]
					&& !input.MouseClicked[button])
					snapshot(WuiEventKind::PointerCancel);
			}
			if (m_HeldPanel[button] && input.MouseDown[button])
				m_PanelInput[m_HeldPanel[button]].MouseDown[button] = true;
		}
		if (!wheel && input.Wheel && m_HoverPanel)
			m_PanelInput[m_HoverPanel].Wheel = input.Wheel;
		if (ctx.m_KeyboardPanel)
		{
			auto& panel = m_PanelInput[ctx.m_KeyboardPanel];
			if (!pressed) panel.KeyPressed = input.KeyPressed;
			if (!repeated) panel.KeyRepeated = input.KeyRepeated;
			if (!text) panel.TextInput = input.TextInput;
			panel.KeyDown = input.KeyDown;
			panel.WantKeyboard = input.WantKeyboard;
		}
		m_Order = m_Activations.size();
	}

	WuiInputState WuiEventRouter::PanelInput(const WuiContext& ctx, const WuiInputState& source, uint64_t scope) const
	{
		WuiInputState result;
		// Dispatch ran before the shell installed its modal barrier. Do not
		// rehydrate a covered panel's keyboard, text or captured pointer edges
		// from that snapshot. The shell removes the barrier around the owner.
		const auto viewport = ctx.ViewportSize();
		if (std::any_of(ctx.m_HoverBlockers.begin(), ctx.m_HoverBlockers.end(),
			[&](const auto& rect) { return rect.X == 0 && rect.Y == 0 && rect.W == viewport.x && rect.H == viewport.y; }))
		{
			result.MousePos = { -1.0f, -1.0f };
			result.ViewportSize = source.ViewportSize;
			result.SourceMount = source.SourceMount;
			result.FPS = source.FPS;
			return result;
		}
		const auto found = m_PanelInput.find(scope);
		const bool blocked = std::any_of(ctx.m_HoverBlockers.begin(), ctx.m_HoverBlockers.end(),
			[&](const auto& rect) { return rect.Contains(source.MousePos); });
		if (found != m_PanelInput.end() && (!ctx.m_Modal || ctx.m_ModalPanel == scope))
			result = found->second;
		if (blocked)
		{
			result.Wheel = 0;
			result.Events.erase(std::remove_if(result.Events.begin(), result.Events.end(), [](const auto& event)
				{ return event.Kind == WuiEventKind::Wheel || event.Kind == WuiEventKind::PointerDown; }),
				result.Events.end());
			for (int i = 0; i < 3; ++i)
				result.MouseClicked[i] = result.MouseDoubleClicked[i] = false;
		}
		result.MousePos = source.MousePos;
		result.ViewportSize = source.ViewportSize;
		result.SourceMount = source.SourceMount;
		result.FPS = source.FPS;
		result.Ctrl = source.Ctrl;
		result.Shift = source.Shift;
		result.Alt = source.Alt;
		for (int i = 0; i < 3; ++i)
		{
			if (!ctx.IsPointerClickConsumed(i)) continue;
			result.MouseDown[i] = result.MouseClicked[i] = result.MouseReleased[i] = result.MouseDoubleClicked[i] = false;
			result.Events.erase(std::remove_if(result.Events.begin(), result.Events.end(), [&](const auto& event)
			{
				return event.Code == i && event.Kind >= WuiEventKind::PointerDown && event.Kind <= WuiEventKind::PointerCancel;
			}), result.Events.end());
		}
		return result;
	}

	void WuiEventRouter::CopyPointerEvents(uint64_t generation, uint64_t owner, WuiInputState& out) const
	{
		auto retained = std::move(out.Events);
		out.Events.clear();
		retained.erase(std::remove_if(retained.begin(), retained.end(),
			[](const auto& event) { return event.Kind < WuiEventKind::Wheel; }), retained.end());
		for (int button = 0; button < 3; ++button)
		{
			out.MouseDown[button] = generation && m_Captured[button] == generation;
			out.MouseClicked[button] = out.MouseReleased[button] = out.MouseDoubleClicked[button] = false;
		}
		auto next = retained.begin();
		for (const auto& slot : m_Timeline)
		{
			const auto& event = slot.Input;
			if (event.Kind >= WuiEventKind::Wheel)
			{
				if (next != retained.end() && (!owner || slot.Panel == owner) &&
					next->Kind == event.Kind && next->Code == event.Code && next->Mount == event.Mount &&
					next->Position == event.Position && next->Scroll == event.Scroll && next->Scale == event.Scale &&
					next->Ctrl == event.Ctrl && next->Alt == event.Alt && next->Shift == event.Shift)
					out.Events.push_back(*next++);
				continue;
			}
			if (!generation || std::find(slot.Targets.begin(), slot.Targets.end(), generation) == slot.Targets.end())
				continue;
			out.Events.push_back(event);
			if (event.Kind == WuiEventKind::PointerDown)
			{
				out.MouseClicked[event.Code] = true;
				out.MouseDoubleClicked[event.Code] |= slot.Double;
			}
			else if (event.Kind == WuiEventKind::PointerUp)
				out.MouseReleased[event.Code] = true;
		}
		out.Events.insert(out.Events.end(), next, retained.end());
	}

	glm::vec2 WuiEventRouter::EdgePosition(uint64_t generation, int button, glm::vec2 fallback) const
	{
		for (auto edge = m_Edges.rbegin(); edge != m_Edges.rend(); ++edge)
			if (edge->Generation == generation && edge->Button == button)
				return edge->Position;
		return fallback;
	}

	WuiTargetInput WuiEventRouter::Gesture(const WuiTreeNode& node, int button)
	{
		WuiTargetInput input;
		input.Generation = node.Generation;
		input.Held = m_Captured[button] == node.Generation;
		for (const auto& edge : m_Edges)
		{
			if (edge.Generation != node.Generation || edge.Button != button) continue;
			if (edge.Kind == WuiEventKind::PointerDown)
			{
				// Losing an earlier capture must not cancel a subsequent
				// press on the same control in this input batch.
				input.Cancelled = false;
				input.Pressed = true;
				input.DoubleClicked = edge.DoubleClicked;
				input.PressPosition = edge.Position;
			}
			else if (edge.Kind == WuiEventKind::PointerUp)
			{
				input.Released = true;
				input.DoubleClicked = edge.DoubleClicked;
				input.ReleasePosition = edge.Position;
			}
			else
				input.Cancelled = true;
		}
		m_Order = m_Activations.size();
		input.Activated = Take(node, button);
		if (input.Cancelled && !input.Held && !input.Activated)
			input.Pressed = false;
		return input;
	}

	void WuiEventRouter::CaptureInitial(const WuiTreeNode& node, int button)
	{
		if (!m_Owned[button] && node.Enabled && !node.Ambiguous)
		{
			m_Captured[button] = node.Generation;
			m_CapturePanel[button] = node.Owner ? node.Owner : node.Scope;
			for (auto& slot : m_Timeline)
			{
				if (slot.Input.Code != button || slot.Targets[button]) continue;
				if (slot.Input.Kind == WuiEventKind::PointerDown)
				{
					slot.Targets[button] = node.Generation;
					m_Double[button] = slot.Double;
				}
				if (slot.Input.Kind == WuiEventKind::PointerUp)
				{
					slot.Targets[button] = node.Generation;
					m_Captured[button] = m_CapturePanel[button] = 0;
				}
			}
			m_Owned[button] = true;
		}
	}

	bool WuiEventRouter::Take(const WuiTreeNode& node, int button)
	{
		if (!node.Enabled || node.Ambiguous)
			return false;
		for (size_t i = 0; i < m_Activations.size(); ++i)
		{
			auto& action = m_Activations[i];
			if (!action.Taken && action.Generation == node.Generation && action.Button == button)
			{
				action.Taken = true;
				m_Order = i;
				return true;
			}
		}
		return false;
	}

	void WuiEventRouter::Enqueue(std::function<void()> command)
	{
		if (!command)
			return;
		// The bool adapter is evaluated once while painting, even for two
		// complete clicks in one batch. Dispatch the callback once per up.
		if (m_Order < m_Activations.size())
		{
			const auto& first = m_Activations[m_Order];
			for (size_t i = m_Order + 1; i < m_Activations.size(); ++i)
			{
				auto& next = m_Activations[i];
				if (!next.Taken && next.Generation == first.Generation && next.Button == first.Button)
				{
					m_Commands.push_back({ i, command });
					next.Taken = true;
				}
			}
		}
		m_Commands.push_back({ m_Order, std::move(command) });
		m_Order = m_Activations.size();
	}

	void WuiEventRouter::Commit(WuiContext& ctx)
	{
		for (const auto& action : m_Activations)
			if (!action.Taken)
			{
				const auto& frame = ctx.m_Tree->Candidate;
				const auto range = frame.Index.equal_range(action.Id);
				const char* reason = action.Generation ? "removed" : "consumed-or-retired";
				for (auto it = range.first; action.Generation && it != range.second; ++it)
				{
					const auto& node = frame.Nodes[it->second];
					if (!node.Routed || node.Button != action.Button || node.Owner != action.Owner) continue;
					reason = node.Ambiguous ? "ambiguous" : !node.Enabled ? "disabled" :
						node.Generation == action.Generation ? "blocked" : "rebound";
					if (node.Generation == action.Generation) break;
				}
				ctx.RecordOp("input", "cancel", std::to_string(action.Id), reason);
			}
		std::stable_sort(m_Commands.begin(), m_Commands.end(),
			[](const auto& a, const auto& b) { return a.Order < b.Order; });
		auto commands = std::move(m_Commands);
		for (auto& command : commands)
		{
			if (command.Order < m_Activations.size())
			{
				const auto& action = m_Activations[command.Order];
				const auto& nodes = ctx.m_Tree->Candidate.Nodes;
				const auto match = std::find_if(nodes.begin(), nodes.end(), [&](const auto& node)
					{ return node.Generation == action.Generation; });
				if (match == nodes.end() || match->Ambiguous || !match->Enabled)
				{
					ctx.RecordOp("input", "cancel", std::to_string(action.Id), "ambiguous-or-retired");
					continue;
				}
			}
			command.Run();
		}
	}
}
