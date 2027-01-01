#pragma once

#include "World/WUI/WuiCore.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace World::EditorShellDetail::WindowPlacement
{
	using Wui::WuiRect;

	// Layout rectangles, GLFW positions and Win32 work areas are physical pixels.
	// Only the minimum usable size and the grip come from logical UI dimensions.
	inline float Scale(float value)
	{
		return std::isfinite(value) ? std::clamp(value, 1.0f, 4.0f) : 1.0f;
	}

	inline WuiRect Sanitize(WuiRect rect, float scale)
	{
		const auto finite = [](float v) { return std::isfinite(v) ? std::round(std::clamp(v, -1.0e6f, 1.0e6f)) : 0.0f; };
		const float factor = Scale(scale);
		return { finite(rect.X), finite(rect.Y),
			std::clamp(finite(rect.W), std::ceil(240.0f * factor), 32768.0f),
			std::clamp(finite(rect.H), std::ceil(160.0f * factor), 32768.0f) };
	}

	inline WuiRect Fit(WuiRect rect, const WuiRect& work, float scale)
	{
		rect = Sanitize(rect, scale);
		if (!(work.W > 0 && work.H > 0)) return rect;
		rect.W = std::min(rect.W, work.W);
		rect.H = std::min(rect.H, work.H);
		rect.X = std::clamp(rect.X, work.X, work.X + (work.W - rect.W));
		rect.Y = std::clamp(rect.Y, work.Y, work.Y + (work.H - rect.H));
		return rect;
	}

	// A window can intentionally span displays. Only rescue it when the user
	// cannot reach enough of the top strip to drag it back.
	inline bool CanGrab(const WuiRect& rect, const WuiRect& work, float scale)
	{
		if (!(rect.W > 0 && rect.H > 0 && work.W > 0 && work.H > 0)) return false;
		const float factor = Scale(scale);
		const float width = std::min({ rect.W, work.W, std::ceil(96.0f * factor) });
		const float height = std::min({ rect.H, work.H, std::ceil(24.0f * factor) });
		// The rightmost controls minimize, maximize or close the window.
		const float controls = std::min(std::ceil(102.0f * factor), rect.W - width);
		const float visible = std::min(rect.X + rect.W - controls, work.X + work.W) - std::max(rect.X, work.X);
		return visible >= width && rect.Y >= work.Y && rect.Y + height <= work.Y + work.H;
	}

	inline bool Same(const WuiRect& a, const WuiRect& b)
	{
		return a.X == b.X && a.Y == b.Y && a.W == b.W && a.H == b.H;
	}

	struct Display
	{
		// Physical device interface path. GDI names and desktop indices can
		// change when a different monitor becomes primary.
		std::string Id;
		WuiRect Work;
		unsigned Dpi = 96;

		bool operator==(const Display& other) const
		{
			return Id == other.Id && Dpi == other.Dpi && Same(Work, other.Work);
		}
	};
	using Desktop = std::vector<Display>;

	inline const Display* UniqueDisplay(const Desktop& desktop, const std::string& id)
	{
		if (id.empty()) return nullptr;
		const Display* result = nullptr;
		for (const auto& screen : desktop)
			if (screen.Id == id)
			{
				if (result) return nullptr;
				result = &screen;
			}
		return result;
	}

	struct Position
	{
		Display Screen;
		WuiRect Normal;
		bool Maximized = false;

		bool operator==(const Position& other) const
		{
			return Maximized == other.Maximized && Screen == other.Screen && Same(Normal, other.Normal);
		}
	};

	// Keep the logical client size and the relative position within the
	// remaining travel on each axis. Original physical pixels are retained so
	// rotating twice, or going 100% -> 150% -> 100%, never accumulates rounding.
	inline Position Project(const Position& stored, const Display& target, float userScale)
	{
		const auto& source = stored.Screen;
		const auto& from = source.Work;
		const auto& to = target.Work;
		const auto& rect = stored.Normal;
		const float scale = userScale * target.Dpi / 96.0f;
		if (source == target && Same(Sanitize(rect, scale), rect) && CanGrab(rect, to, scale)) return stored;
		const float ratio = static_cast<float>(target.Dpi) / std::max(1u, source.Dpi);
		auto next = Fit({ to.X, to.Y, rect.W * ratio, rect.H * ratio }, to, scale);
		const auto offset = [](float distance, float travel, float available) {
			return travel > 0 ? std::round(std::clamp(distance / travel, 0.0f, 1.0f) * available) : 0.0f;
		};
		next.X += offset(rect.X - from.X, from.W - rect.W, to.W - next.W);
		next.Y += offset(rect.Y - from.Y, from.H - rect.H, to.H - next.H);
		return { target, next, stored.Maximized };
	}

	struct Memory
	{
		Position Home;                 // last multi-display arrangement
		Position Current;              // actual readback, including OS corrections
		std::optional<Position> User;  // manual arrangement while displaced
		unsigned HomeDisplayCount = 0;

		bool operator==(const Memory& other) const
		{
			return Home == other.Home && Current == other.Current && User == other.User &&
				HomeDisplayCount == other.HomeDisplayCount;
		}
	};

	struct Observation
	{
		bool Mounted = false;     // first sample after loading or replacing the HWND
		bool Changed = false;     // desktop changed since this window was sampled
		bool UserMove = false;    // native size/move even if hotplug happened in the same tick
		bool Restore = false;     // explicit full-layout restore
	};

	// Decide from a copy, then commit the actual native readback only after a
	// successful move. A missing/ambiguous identity is never a migration match.
	inline Position Resolve(Memory& memory, const Position& observed, const Desktop& desktop,
		Observation event, float userScale)
	{
		if (desktop.empty()) return observed;
		const auto reachable = [&](const Position& position) {
			return std::any_of(desktop.begin(), desktop.end(), [&](const Display& screen) {
				return CanGrab(position.Normal, screen.Work, userScale * screen.Dpi / 96.0f);
			});
		};
		auto safe = observed;
		if (!reachable(safe))
			safe.Normal = Fit(safe.Normal, safe.Screen.Work, userScale * safe.Screen.Dpi / 96.0f);

		const auto count = static_cast<unsigned>(desktop.size());
		if (!memory.HomeDisplayCount || (memory.Home.Screen.Id.empty() &&
			UniqueDisplay(desktop, observed.Screen.Id) && (!memory.User || memory.User->Screen.Id.empty())))
		{
			memory = { safe, safe, std::nullopt, count };
			return safe;
		}
		const auto* home = UniqueDisplay(desktop, memory.Home.Screen.Id);
		const auto& last = memory.Current;
		const bool moved = !Same(observed.Normal, last.Normal) || observed.Maximized != last.Maximized;
		const bool sameFallback = last.Screen.Id != memory.Home.Screen.Id && last.Screen == observed.Screen;
		if (event.Restore && home)
		{
			memory.User.reset();
			return Project(memory.Home, *home, userScale);
		}
		if (!event.Mounted && moved && (event.UserMove || !event.Changed || sameFallback))
		{
			// Only a reachable user placement supersedes a remembered display.
			if (reachable(observed))
			{
				if (!home || count < memory.HomeDisplayCount ||
					(event.Changed && last.Screen.Id != memory.Home.Screen.Id))
					memory.User = observed;
				else
				{
					memory.Home = observed;
					memory.HomeDisplayCount = count;
					memory.User.reset();
				}
			}
			return safe;
		}
		if (!event.Mounted && !event.Changed) return safe;

		const auto& preferred = memory.User ? *memory.User : memory.Home;
		if (const auto* target = UniqueDisplay(desktop, preferred.Screen.Id))
		{
			if (!memory.User) memory.HomeDisplayCount = std::max(memory.HomeDisplayCount, count);
			if (preferred.Screen == *target && reachable(preferred) &&
				Same(Sanitize(preferred.Normal, userScale * target->Dpi / 96.0f), preferred.Normal))
				return preferred;
			return Project(preferred, *target, userScale);
		}
		if (preferred.Screen.Id.empty() || std::any_of(desktop.begin(), desktop.end(), [&](const Display& screen) {
			return screen.Id.empty() || screen.Id == preferred.Screen.Id;
		})) return safe; // unavailable identity or multiple matches
		// A restart with the original screen still unplugged should reproduce
		// the previous temporary arrangement, not the creation-time default.
		if (const auto* fallback = UniqueDisplay(desktop, last.Screen.Id))
			return Project(last, *fallback, userScale);
		if (UniqueDisplay(desktop, observed.Screen.Id))
			return Project(preferred, observed.Screen, userScale);
		return safe;
	}
}
