#pragma once

#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiWidgets.h"

#include <glm/geometric.hpp>
#include <algorithm>
#include <string>

namespace World::PanelTargets
{
	using Input = Wui::WuiTargetInput;

	inline Wui::WuiId Id(const std::string& key) { return Wui::HashId(key.c_str()); }

	inline void Access(Wui::WuiId id, const Wui::WuiRect& rect, const char* kind,
		const std::string& label, bool enabled, const std::string& value = {})
	{
		auto& tree = Wui::WuiAccessibility::Get();
		if (!tree.Enabled()) return;
		Wui::WuiAccessNode node;
		node.Id = id;
		node.Window = tree.CurrentWindow();
		node.Panel = tree.CurrentPanel();
		node.Kind = kind;
		node.Label = label;
		node.Value = value;
		node.Rect = rect;
		node.Enabled = enabled;
		node.Interactive = true;
		tree.Register(node);
	}

	// Use this variant for custom rows that already publish an access node.
	inline Input Existing(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect,
		const char* kind, const Wui::WuiTheme& theme, bool enabled = true, uint64_t binding = 0)
	{
		auto input = ctx.RouteActionTarget(id, rect, kind, enabled, binding);
		if (enabled)
		{
			ctx.RegisterFocusable(id, rect);
			Wui::DrawFocusRing(ctx, rect, id, theme);
		}
		return input;
	}

	inline Input Action(Wui::WuiContext& ctx, const std::string& key, const Wui::WuiRect& rect,
		const std::string& label, const Wui::WuiTheme& theme, bool enabled = true, uint64_t binding = 0,
		const char* kind = "button")
	{
		const auto id = Id(key);
		auto input = Existing(ctx, id, rect, kind, theme, enabled, binding);
		Access(id, rect, kind, label, enabled);
		return input;
	}

	inline Input Drag(Wui::WuiContext& ctx, const std::string& key, const Wui::WuiRect& rect,
		const std::string& label, uint64_t binding = 0, int button = 0, bool enabled = true)
	{
		const auto id = Id(button ? key + "/drag." + std::to_string(button) : key);
		auto input = ctx.RouteDragTarget(id, rect, "drag", enabled, binding, button);
		if (!button || !label.empty()) Access(id, rect, "drag", label, enabled);
		return input;
	}

	inline Input Press(Wui::WuiContext& ctx, const std::string& key, const Wui::WuiRect& rect,
		uint64_t binding = 0, int button = 1, bool enabled = true)
	{
		return ctx.RouteTarget(Id(key + "/press." + std::to_string(button)), rect, "press",
			Wui::WuiTargetIntent::Press, enabled, binding, button);
	}

	// A secondary action on an existing accessible row shares the primary
	// target's identity and model binding (see WuiAccessibility::CanInvoke).
	inline Input ContextPress(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect,
		uint64_t binding = 0, bool enabled = true)
	{
		return ctx.RouteTarget(id, rect, "context-press", Wui::WuiTargetIntent::Press, enabled, binding, 1);
	}

	inline void PopupOpen(Wui::WuiContext& ctx, Wui::WuiId id, bool open)
	{
		if (open) ctx.OpenPopup(id);
		else ctx.ClosePopup(id);
	}

	// The owner receives outside presses. Popup children are a separate hit
	// layer and the dismissal edge never reaches the canvas underneath.
	struct Menu
	{
		Wui::WuiContext& Context;
		Wui::WuiId Id;
		bool& Open;
		Menu(Wui::WuiContext& ctx, Wui::WuiId id, bool& open, const Wui::WuiRect& box,
			const Wui::WuiRect& trigger = {}) : Context(ctx), Id(id), Open(open)
		{
			if (!ctx.HitTestRaw(trigger, ctx.Input().MousePos)) ctx.ClosePopupsOnOutsideClick({id}, box);
			if (!ctx.IsPopupOpen(id) || ctx.WasKeyPressed(KeyCodes::Escape)) open = false;
			ctx.PushOverlay();
			if (open) ctx.RegisterOverlayRect(box);
		}
		~Menu()
		{
			Context.PopOverlay();
			if (!Open) Context.ClosePopup(Id);
		}
	};

	inline Wui::WuiRect Around(glm::vec2 point, float radius, const Wui::WuiRect& clip)
	{
		return Wui::IntersectRect(clip, { point.x - radius, point.y - radius, 2 * radius, 2 * radius });
	}

	inline glm::vec2 Position(const Input& input, const Wui::WuiContext& ctx)
	{
		return input.Released ? input.ReleasePosition : ctx.Input().MousePos;
	}

	inline bool Tracking(const Input& input)
	{
		return !input.Cancelled && (input.Held || input.Released);
	}

	// For a panel that batches edits across frames after a routed control
	// has handled the gesture. Cancellation is distinct from mouse-up.
	inline bool PointerCancelled(const Wui::WuiContext& ctx, uint32_t button = 0)
	{
		const auto& events = ctx.Input().Events;
		return std::any_of(events.begin(), events.end(), [button](const auto& event) {
			return event.Kind == Wui::WuiEventKind::PointerCancel && event.Code == button;
		});
	}

	struct CurveInput
	{
		Input Plot, Point, Context;
		int Key = -1;
		int ContextKey = -1;
		bool In = false;
		bool Out = false;
		bool Moving = false;
		bool BeginMove = false;
		glm::vec2 Position { 0.0f };
	};

	// Plot, individual keys and tangent handles have separate capture owners.
	// Selection and key positions may change during a drag, so they are not
	// part of the key's binding. Structural edits invalidate the gesture.
	template<class PointAt>
	CurveInput Curve(Wui::WuiContext& ctx, const std::string& key, const std::string& owner,
		const Wui::WuiRect& plot, size_t count, PointAt pointAt, int selected, glm::vec2 inHandle,
		glm::vec2 outHandle, float radius, float handleRadius)
	{
		CurveInput result;
		const auto binding = Id(owner + "/" + std::to_string(count));
		result.Plot = ctx.RouteActionTarget(Id(key), plot, "curve", true, binding);
		Access(Id(key), plot, "curve", "Curve", true);
		result.Context = Press(ctx, key, plot, binding);
		for (size_t i = 0; i < count; ++i)
		{
			const auto rect = Around(pointAt(i), radius, plot);
			const auto item = key + "/key." + std::to_string(i);
			const auto point = Drag(ctx, item, rect, "Keyframe " + std::to_string(i + 1), binding);
			if (point.Pressed || Tracking(point))
			{
				result.Point = point;
				result.Key = static_cast<int>(i);
			}
			const auto menu = Press(ctx, item, rect, binding);
			if (menu.Pressed)
			{
				result.ContextKey = static_cast<int>(i);
				result.Context = menu;
			}
		}
		if (selected >= 0 && static_cast<size_t>(selected) < count)
		{
			const auto item = key + "/key." + std::to_string(selected);
			const auto in = Drag(ctx, item + "/in", Around(inHandle, handleRadius, plot), "In tangent", binding);
			const auto out = Drag(ctx, item + "/out", Around(outHandle, handleRadius, plot), "Out tangent", binding);
			if (in.Pressed || Tracking(in) || out.Pressed || Tracking(out))
			{
				result.In = in.Pressed || Tracking(in);
				result.Out = !result.In;
				result.Point = result.In ? in : out;
				result.Key = selected;
			}
		}
		if (result.Key >= 0)
		{
			struct Anchor
			{
				glm::vec2 Press { 0.0f }, Offset { 0.0f };
				bool Moved = false;
			};
			auto& anchor = ctx.Persist<Anchor>(Id(key + "/anchor"), {});
			if (result.Point.Pressed)
			{
				anchor.Press = result.Point.PressPosition;
				const auto center = result.In ? inHandle : result.Out ? outHandle : pointAt(static_cast<size_t>(result.Key));
				anchor.Offset = center - anchor.Press;
				anchor.Moved = false;
			}
			const glm::vec2 pointer = Position(result.Point, ctx);
			result.Position = pointer + anchor.Offset;
			result.BeginMove = !anchor.Moved && glm::distance(pointer, anchor.Press) > 0.5f;
			anchor.Moved |= result.BeginMove;
			result.Moving = anchor.Moved && Tracking(result.Point);
		}
		return result;
	}
}
