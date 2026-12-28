#pragma once

#include "World/Core/KeyCodes.h"
#include "World/Utils/Paths.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace World::Editor::UiCreation
{
	struct Layout
	{
		const char* Type;
		const char* Button;
		bool Menu, Luau;
		const char* Extension() const { return Luau ? ".ui.luau" : ".wui"; }
	};

	inline constexpr std::array<Layout, 4> Layouts {{
		{ "ui",           "ui_designer.new.hud.wui",   false, false },
		{ "ui_luau",      "ui_designer.new.hud.luau",  false, true  },
		{ "ui_menu",      "ui_designer.new.menu.wui",  true,  false },
		{ "ui_luau_menu", "ui_designer.new.menu.luau", true,  true  }
	}};

	// Resolve copy on each draw so a language change does not require reopening the menu.
	struct Choice
	{
		std::string Title, Extension, Purpose, Example;
	};

	inline Choice Describe(const Layout& layout)
	{
		const auto title = layout.Menu ? Wui::Tr("panel.ui_designer.new.menu", "Menu") : std::string("HUD");
		if (layout.Menu && layout.Luau)
			return { title, layout.Extension(),
				Wui::Tr("panel.ui_designer.new.menu_luau.purpose", "Declare a menu in Luau"),
				Wui::Tr("panel.ui_designer.new.menu_luau.example", "Declare a pause menu here. Handle Resume in a separate .luau script.") };
		if (layout.Menu)
			return { title, layout.Extension(),
				Wui::Tr("panel.ui_designer.new.menu_wui.purpose", "Design a menu visually"),
				Wui::Tr("panel.ui_designer.new.menu_wui.example", "Arrange Start, Settings and Quit buttons on a title screen.") };
		if (layout.Luau)
			return { title, layout.Extension(),
				Wui::Tr("panel.ui_designer.new.hud_luau.purpose", "Declare an overlay in Luau"),
				Wui::Tr("panel.ui_designer.new.hud_luau.example", "Declare a health bar here. Update its value from a separate .luau script.") };
		return { title, layout.Extension(),
			Wui::Tr("panel.ui_designer.new.hud_wui.purpose", "Design an in-game overlay"),
			Wui::Tr("panel.ui_designer.new.hud_wui.example", "Place the health bar and ammo count over the game view.") };
	}

	inline Choice Describe(const std::string& type, const std::string& name)
	{
		for (const auto& layout : Layouts)
			if (type == layout.Type) return Describe(layout);
		if (type == "ui_theme")
			return { Wui::Tr("panel.ui_designer.new.theme.title", "Game theme"), ".wuitheme",
				Wui::Tr("panel.ui_designer.new.theme.purpose", "Share colors and control styles"),
				Wui::Tr("panel.ui_designer.new.theme.example", "Edit button colors once and reuse the theme on multiple pages.") };
		if (type.rfind("ui_package_", 0) == 0)
			return { Wui::Tr("panel.ui_designer.new.install", "Install") + " " + name, ".wuipackage",
				Wui::Tr("panel.ui_designer.new.pack.purpose", "Install a locked theme and artwork"),
				Wui::Tr("panel.ui_designer.new.pack.example", "Install this pack in the project, then choose its theme on a page.") };
		if (type == "script")
			return { Wui::Tr("panel.ui_designer.new.script.title", "Luau script…"), ".luau",
				Wui::Tr("panel.ui_designer.new.script.purpose", "Write behavior and event handlers"),
				Wui::Tr("panel.ui_designer.new.script.example", "Handle a button press here. Declare the layout in .ui.luau or .wui.") };
		return {};
	}

	// Called at browser registration and when the designer opens its package selector.
	// Installation still validates the manifest and all dependencies at the time of use.
	inline std::vector<std::string> BuiltinPackages()
	{
		namespace fs = std::filesystem;
		std::vector<std::string> names;
		if (Paths::EngineContentRoot().empty()) return names;
		std::error_code ec;
		const auto directory = Paths::EngineContentRoot() / "ui/themes";
		for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
		{
			const auto& path = it->path();
			if (path.extension() != ".wuipackage") continue;
			std::error_code fileError;
			if (fs::is_regular_file(it->symlink_status(fileError)) && !fileError)
				names.push_back(path.stem().u8string());
		}
		std::sort(names.begin(), names.end());
		return names;
	}

	inline std::string Manifest(const std::string& name) { return "engine/ui/themes/" + name + ".wuipackage"; }

	// Keyboard navigation also works for rows outside the current scroll viewport.
	// Tab traversal, activation and pointer capture remain WUI responsibilities.
	inline bool Navigate(Wui::WuiContext& ctx, const std::vector<Wui::WuiId>& ids, int columns = 1)
	{
		const auto current = std::find(ids.begin(), ids.end(), ctx.Focus());
		if (current == ids.end()) return false;
		const auto count = static_cast<int>(ids.size());
		int next = static_cast<int>(current - ids.begin());
		const int stride = count > columns ? columns : 1;
		if (ctx.WasKeyTriggered(KeyCodes::Home)) next = 0;
		else if (ctx.WasKeyTriggered(KeyCodes::End)) next = count - 1;
		else if (ctx.WasKeyTriggered(KeyCodes::Up)) next -= stride;
		else if (ctx.WasKeyTriggered(KeyCodes::Down)) next += stride;
		else if (columns > 1 && ctx.WasKeyTriggered(KeyCodes::Left)) --next;
		else if (columns > 1 && ctx.WasKeyTriggered(KeyCodes::Right)) ++next;
		else return ctx.WasKeyPressed(KeyCodes::Tab);
		ctx.SetFocus(ids[(next + count) % count]);
		return true;
	}

	inline void Reveal(float top, float height, float viewport, float& offset)
	{
		if (top < offset || height > viewport) offset = top;
		else if (top + height > offset + viewport) offset = top + height - viewport;
	}

	inline bool StackBadge(const Wui::WuiContext& ctx, const Choice& choice, float textWidth, const Wui::WuiTheme& theme)
	{
		return ctx.MeasureTextWidth(choice.Title, theme.FontSizeBody)
			+ ctx.MeasureTextWidth(choice.Extension, theme.FontSizeSmall) + 16.0f > textWidth;
	}

	inline float ChoiceHeight(const Wui::WuiContext& ctx, const Choice& choice, float width, const Wui::WuiTheme& theme, bool menu)
	{
		const float textWidth = std::max(1.0f, width - (menu ? 36.0f : 16.0f));
		const float lines = Wui::MeasureWrappedTextHeight(choice.Purpose, textWidth, theme.FontSizeSmall, 4.0f);
		return (StackBadge(ctx, choice, textWidth, theme) ? 52.0f : 28.0f) + 4.0f * std::ceil(lines / 4.0f);
	}

	struct Hint
	{
		bool Keyboard = false;
		glm::vec2 LastPointer {};
		void Update(const Wui::WuiContext& ctx)
		{
			if (ctx.Input().MousePos != LastPointer || ctx.Input().MouseClicked[0]) Keyboard = false;
			if (!ctx.Input().KeyPressed.empty()) Keyboard = true;
			LastPointer = ctx.Input().MousePos;
		}
		bool Active(const Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& row) const
		{
			return Keyboard ? ctx.Focus() == id : ctx.IsHovered(row);
		}
	};

	// A single input target covers title, suffix and purpose. The footer shows an
	// example without placing a floating tooltip over adjacent choices.
	inline bool Draw(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& row,
		const Choice& choice, const Wui::WuiTheme& theme, bool menu, bool enabled)
	{
		const bool clicked = menu ? Wui::MenuCommand(ctx, id, row, {}, theme, "add", {}, enabled)
			: Wui::ButtonEx(ctx, id, row, {}, theme, enabled);
		Wui::WuiAccessNode node;
		node.Id = id;
		node.Kind = menu ? "menu-item" : "button";
		node.Label = choice.Title + " (" + choice.Extension + ")";
		node.Value = choice.Extension;
		node.Tooltip = choice.Purpose + "\n" + choice.Example;
		node.Rect = row;
		node.Enabled = node.Interactive = enabled;
		node.Focused = ctx.Focus() == id;
		node.Localized = true;
		Wui::WuiAccessibility::Get().Register(node);

		const float x = row.X + (menu ? 28.0f : 8.0f);
		const float width = row.X + row.W - x - 8.0f;
		if (width <= 0.0f) return clicked;
		const auto& text = enabled ? theme.Text : theme.TextDisabled;
		const float badge = std::min(width, ctx.MeasureTextWidth(choice.Extension, theme.FontSizeSmall) + 12.0f);
		const bool stacked = StackBadge(ctx, choice, width, theme);
		const float labelWidth = stacked ? width : width - badge - 4.0f;
		Wui::ClipScope clip(ctx, row);
		Wui::LiteralLabel(ctx, { x, row.Y + 4, labelWidth, 20 }, choice.Title, text, theme.FontSizeBody);
		Wui::Badge(ctx, { stacked ? x : x + width - badge, row.Y + (stacked ? 24 : 4), badge, 20 }, choice.Extension,
			theme.TrackBg, text, theme, theme.FontSizeSmall, false, 4);
		Wui::LabelWrapped(ctx, { x, row.Y + (stacked ? 48 : 24) }, choice.Purpose, width,
			enabled ? theme.TextMuted : theme.TextDisabled, theme.FontSizeSmall, theme, 4);
		return clicked;
	}
}
