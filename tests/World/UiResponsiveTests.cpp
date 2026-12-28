// Responsive authoring and runtime geometry, using private copies of the real UI fixtures.
#include "World/Core/Log.h"
#include "World/UI/UiResponsive.h"
#include "World/UI/UiScreen.h"
#include "World/UI/UiHost.h"
#include "World/UI/UiInputRouter.h"
#include "World/UI/UiLuauDocument.h"
#include "World/UI/UiTimeline.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace
{
	using namespace World;
	using namespace World::UI;
	namespace fs = std::filesystem;
	using Rect = Wui::WuiRect;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::to_string(__LINE__) + ": " + #expr); } while (false)
	bool Near(float a, float b) { return std::abs(a - b) < 0.001f; }
	glm::vec2 Center(Rect r) { return { r.X + r.W / 2, r.Y + r.H / 2 }; }
	UiNode& Node(UiDocument& doc, const std::string& id)
	{
		UiNode* found = nullptr;
		doc.ForEachNode([&](UiNode& node, const std::string&) { if (node.Id == id) found = &node; });
		if (!found) throw std::runtime_error("Missing fixture node " + id);
		return *found;
	}
	UiDocument Load(const fs::path& path)
	{
		UiDocument doc;
		std::string error;
		if (!UiDocumentIO::LoadFile(path, doc, &error)) throw std::runtime_error(error);
		return doc;
	}

	void Build(UiScreen& screen, const UiDocument& page, const UiSurface& surface)
	{
		std::string error;
		if (!screen.Build(page, &error)) throw std::runtime_error(error);
		CHECK(screen.Layout(ComputeUiViewport(page, surface)));
	}

	UiDocument AdaptInventory(const fs::path& assets, std::string& group)
	{
		auto page = Load(assets / "ui/inventory.wui");
		UiScreen screen;
		Build(screen, page, { page.Design.Resolution, 1 });
		const auto original = screen.RectOf("root");
		CHECK(original.W == 784 && original.H == 400 && page.SafeArea.Left == 16 && page.SafeArea.Right == 16);
		std::string error;
		CHECK(WrapUiResponsiveItems(page, { "body", "detail" }, screen, UiLayoutKind::Row, group, &error));
		auto& root = Node(page, "root");
		root.Layout.Kind = UiLayoutKind::Column;
		root.Layout.Gap = 8;
		page.Design.ScaleMode = UiScaleMode::Responsive;
		SetUiResponsiveValue(root, "margin", false, "8");
		for (const auto* fixed : { "header", "footer" })
		{
			auto& item = Node(page, fixed);
			SetUiResponsiveValue(item, "height", false, "Fixed");
			SetUiResponsiveValue(item, "fixedHeight", false, std::to_string(item.Anchor.Size.y));
		}
		auto& split = Node(page, group);
		split.Layout.Padding[0] = split.Layout.Padding[2] = 16;
		SetUiResponsiveValue(split, "gap", false, "16");
		SetUiResponsiveValue(split, "breakpoint", false, "600");
		SetUiResponsiveValue(split, "kind", true, "Column");
		SetUiResponsiveValue(split, "gap", true, "8");
		SetUiResponsiveValue(split, "scroll", true, "true");
		SetUiResponsiveValue(Node(page, "body"), "minWidth", false, "224");
		SetUiResponsiveValue(Node(page, "detail"), "minWidth", false, "328");
		for (auto& item : split.Children)
			SetUiResponsiveValue(item, "minHeight", false, std::to_string(screen.RectOf(item.Id).H));
		return page;
	}

	void CheckBoundaries(UiDocument page, const std::string& group)
	{
		const auto source = UiDocumentIO::Serialize(page);
		const auto key = Node(page, "slot_1").NodeKey;
		UiScreen screen;
		Build(screen, page, { { 640, 360 }, 1 });
		UiInputRouter router;
		router.RestoreFocus(screen, "close_button", 1);
		for (int width : { 640, 647, 648, 649, 648, 647, 648, 640 })
		{
			const auto viewport = ComputeUiViewport(page, { { float(width), 360 }, 1 });
			CHECK(screen.Layout(viewport));
			const auto root = screen.RectOf("root");
			const auto* split = screen.Find(group);
			CHECK(split && Near(root.W, float(width) - 48) && Near(root.H, 312));
			CHECK(Near(split->AllocatedRect.W, root.W) && split->Compact == (width < 648));
			const auto list = screen.RectOf("body"), detail = screen.RectOf("detail");
			if (width < 648)
			{
				CHECK(split->EffectiveLayout.Kind == UiLayoutKind::Column && Near(split->EffectiveLayout.Gap, 8));
				CHECK(Near(list.X, detail.X) && Near(detail.Y - list.Y - list.H, 8));
				CHECK(screen.IsScrollContainer(*split) && screen.MaxScrollOffset(group, 1) > 0);
				const auto footer = screen.RectOf("footer");
				CHECK(screen.EnsureScrollVisible(group, "detail"));
				CHECK(Near(screen.RectOf("detail").Y + detail.H, split->Rect.Y + split->Rect.H));
				CHECK(Near(screen.RectOf("footer").Y, footer.Y));
				const auto scrolled = screen.RectOf("detail");
				CHECK(screen.Layout(viewport) && screen.LayoutChanges() == 0);
				CHECK(Near(screen.RectOf("detail").Y, scrolled.Y));
				screen.SetScrollOffset(group, { 0, 0 });
				CHECK(Near(screen.RectOf("detail").Y, detail.Y));
				CHECK(screen.Layout(viewport) && Near(screen.RectOf("detail").Y, detail.Y));
			}
			else
			{
				CHECK(split->EffectiveLayout.Kind == UiLayoutKind::Row && Near(split->EffectiveLayout.Gap, 16));
				CHECK(Near(list.Y, detail.Y) && Near(detail.X - list.X - list.W, 16));
				if (width == 648) CHECK(Near(list.W, 224) && Near(detail.W, 328));
			}
			const auto* back = screen.Find("close_button");
			CHECK(back && back->LayoutVisible && UiInputRouter::CanFocus(screen, *back));
			const auto button = viewport.DesignRectToPhysical(back->Rect);
			router.Refresh(screen, Center(button));
			CHECK(router.FocusedId() == "close_button");
			CHECK(button.Y + button.H <= 360 - 16);
			CHECK(screen.HitTest(Center(button)) == back);
			CHECK(screen.HitTest({ button.X + 0.1f, Center(button).y }) == back);
			CHECK(screen.HitTest({ button.X - 0.1f, Center(button).y }) != back);
			CHECK(screen.Find("slot_1")->Source->NodeKey == key);
			for (float zoom : { 0.35f, 1.25f, 2.0f })
			{
				const auto preview = ComputeUiViewport(page, { { float(width), 360 }, 1, 1, zoom });
				CHECK(screen.Layout(preview) && screen.LayoutChanges() == 0);
				CHECK(Near(preview.LayoutScale, viewport.LayoutScale) && Near(preview.Scale, zoom * viewport.Scale));
				CHECK(screen.Find(group)->Compact == (width < 648));
				CHECK(screen.HitTest(preview.DesignToPhysical(Center(back->Rect))) == back);
			}
		}
		CHECK(UiDocumentIO::Serialize(page) == source);
		auto& split = Node(page, group);
		const auto original = page;
		SetUiResponsiveValue(split, "gap", false, "12");
		CHECK(UiResponsiveLayout(split, true).Gap == 8);
		SetUiResponsiveValue(split, "gap", false, "16");
		CHECK(UiResponsiveLayout(split, false).Gap == 16 && UiResponsiveLayout(split, true).Gap == 8);
		CHECK(ResetUiResponsiveValue(split, "gap", true) && UiResponsiveLayout(split, true).Gap == 16);
		page = original;
		CHECK(UiResponsiveLayout(Node(page, group), true).Gap == 8);
		auto& order = Node(page, group);
		CHECK(MoveUiResponsiveItem(order, "detail", "body", true));
		CHECK(order.Children[0].Id == "body" && order.Children[1].Id == "detail");
		Build(screen, page, { { 647, 360 }, 1 });
		CHECK(screen.RectOf("detail").Y < screen.RectOf("body").Y);
		CHECK(screen.Layout(ComputeUiViewport(page, { { 648, 360 }, 1 })));
		CHECK(screen.RectOf("body").X < screen.RectOf("detail").X);
		SetUiResponsiveValue(order, "hidden." + order.Children.front().NodeKey, true, "true");
		Build(screen, page, { { 647, 360 }, 1 });
		CHECK(!screen.Find("body")->LayoutVisible && !screen.Find("slot_1")->LayoutVisible);
		CHECK(!UiInputRouter::CanFocus(screen, *screen.Find("slot_1")));
		CHECK(screen.Layout(ComputeUiViewport(page, { { 648, 360 }, 1 })));
		CHECK(screen.Find("slot_1")->LayoutVisible);
	}

	void CheckPersistence(const UiDocument& page, const std::string& group, const fs::path& scratch)
	{
		for (const bool luau : { false, true })
		{
			const auto path = scratch / (luau ? "inventory.ui.luau" : "inventory.wui");
			auto source = luau ? UiLuauDocument::Serialize(page) : UiDocumentIO::Serialize(page);
			std::string error;
			if (!UiDocumentIO::WriteSource(path, source, nullptr, &error)) throw std::runtime_error(error);
			const auto reopened = Load(path);
			CHECK(UiDocumentsEquivalent(page, reopened));
			auto changed = reopened;
			SetUiResponsiveValue(Node(changed, group), "gap", true, "11");
			std::string edited;
			if (luau) CHECK(UiLuauDocument::Rewrite(source, changed, edited, &error));
			else edited = UiDocumentIO::Serialize(changed);
			CHECK(UiDocumentIO::WriteSource(path, edited, &source, &error));
			const auto reloaded = Load(path);
			CHECK(UiDocumentsEquivalent(changed, reloaded));
			UiScreen screen;
			Build(screen, reloaded, { { 647, 360 }, 1 });
			CHECK(screen.Find(group)->EffectiveLayout.Gap == 11);
			CHECK(screen.Layout(ComputeUiViewport(reloaded, { { 648, 360 }, 1 })));
			CHECK(screen.Find(group)->EffectiveLayout.Gap == 16);
		}
	}

	void CheckTextAndProjection(const fs::path& assets)
	{
		auto page = Load(assets / "ui/inventory.wui");
		auto panel = Node(page, "detail");
		auto description = Node(page, "detail_desc");
		auto stats = Node(page, "stats_grid");
		panel.Children = { description, stats };
		panel.Layout.Kind = UiLayoutKind::Column;
		panel.Layout.Gap = 8;
		panel.Anchor.Offset = { 0, 0 };
		SetUiResponsiveValue(panel.Children[0], "height", false, "Content");
		SetUiResponsiveValue(panel.Children[1], "height", false, "Fixed");
		page.Nodes = { panel };
		page.Design.ScaleMode = UiScaleMode::Responsive;
		UiScreen screen;
		Build(screen, page, { { 640, 360 }, 1 });
		const auto shortY = screen.RectOf("stats_grid").Y;
		CHECK(screen.Layout(ComputeUiViewport(page, { { 640, 360 }, 1, 2 })));
		const auto* text = screen.Find("detail_desc");
		CHECK(text && text->TextLines.size() >= 2 && screen.RectOf("stats_grid").Y > shortY);
		CHECK(Near(screen.RectOf("stats_grid").Y, text->Rect.Y + text->Rect.H + 8));
		CHECK(screen.Layout(ComputeUiViewport(page, { { 640, 360 }, 1, 1 })));
		CHECK(Near(screen.RectOf("stats_grid").Y, shortY));

		const auto hud = Load(assets / "ui/hud.wui");
		auto icon = *hud.FindNode("hp_icon");
		icon.Anchor.Offset = { 0, 0 };
		const auto source = icon.Anchor.Size;
		icon.Anchor.Size.x *= 2;
		page.Nodes = { icon };
		auto& art = page.Nodes.front();
		SetUiResponsiveValue(art, "referenceWidth", false, std::to_string(source.x));
		SetUiResponsiveValue(art, "referenceHeight", false, std::to_string(source.y));
		SetUiResponsiveValue(art, "fit", false, "Cover");
		Build(screen, page, { { 640, 360 }, 1 });
		const auto* image = screen.Find("hp_icon");
		CHECK(image && image->HasLayoutClip && Near(image->LocalScale, 2));
		CHECK(Near(image->Rect.W / image->Rect.H, source.x / source.y));
		CHECK(screen.HitTest(screen.Viewport().DesignToPhysical(Center(image->Rect))) == image);
		CHECK(!screen.HitTest(screen.Viewport().DesignToPhysical({ Center(image->Rect).x, image->Rect.Y + 1 })));
		SetUiResponsiveValue(art, "fit", false, "Contain");
		Build(screen, page, { { 640, 360 }, 1 });
		image = screen.Find("hp_icon");
		CHECK(image && !image->HasLayoutClip && Near(image->LocalScale, 1) && Near(image->Rect.W, source.x));
	}

	void CheckAutomaticSlots(const fs::path& assets)
	{
		auto page = Load(assets / "ui/inventory.wui");
		auto footer = Node(page, "footer");
		footer.Anchor.Offset = { 0, 0 };
		page.Nodes = { footer };
		page.Design.ScaleMode = UiScaleMode::Responsive;
		auto& bar = page.Nodes.front();
		SetUiResponsiveValue(bar, "width", false, "Fill");
		auto& equip = Node(page, "equip_button");
		auto& drop = Node(page, "drop_button");
		SetUiResponsiveValue(equip, "minWidth", false, "132");
		SetUiResponsiveValue(drop, "minWidth", false, "90");
		SetUiResponsiveValue(equip, "shrink", false, "1");
		SetUiResponsiveValue(drop, "shrink", false, "1");
		const UiSurface narrow { { 448, 360 }, 1 };
		UiScreen screen;
		Build(screen, page, narrow);
		const auto back = screen.RectOf("close_button");
		const auto inner = ApplyPadding(bar.Layout, screen.RectOf("footer"));
		CHECK(Near(screen.RectOf("equip_button").W, 132));
		CHECK(Near(screen.RectOf("drop_button").W, 96));
		CHECK(Near(back.W, 128) && Near(back.X + back.W, inner.X + inner.W));
		{
			// The selected inventory action sits between two available siblings.
			// The next item wins a tie. If that item also goes away, fall back.
			auto hiding = page;
			auto& actions = hiding.Nodes.front();
			SetUiResponsiveValue(actions, "breakpoint", false, "600");
			SetUiResponsiveValue(actions, "hidden." + drop.NodeKey, true, "true");
			for (const bool hideNext : { false, true })
			{
				if (hideNext)
					SetUiResponsiveValue(actions, "hidden." + Node(hiding, "close_button").NodeKey, true, "true");
				UiScreen switching;
				Build(switching, hiding, { hiding.Design.Resolution, 1 });
				UiInputRouter router;
				router.RestoreFocus(switching, "drop_button", 1);
				CHECK(router.FocusedId() == "drop_button");
				CHECK(switching.Layout(ComputeUiViewport(hiding, narrow)));
				router.Refresh(switching, { -1, -1 });
				CHECK(!switching.Find("drop_button")->LayoutVisible);
				CHECK(router.FocusedId() == (hideNext ? "equip_button" : "close_button"));
				CHECK(switching.Layout(ComputeUiViewport(hiding, { hiding.Design.Resolution, 1 })));
				router.Refresh(switching, { -1, -1 });
				CHECK(router.FocusedId() == (hideNext ? "equip_button" : "close_button"));
			}
		}
		SetUiResponsiveValue(bar, "wrap", false, "true");
		SetUiResponsiveValue(bar, "scroll", false, "true");
		Build(screen, page, narrow);
		CHECK(screen.RectOf("close_button").Y > screen.RectOf("equip_button").Y);
		CHECK(screen.MaxScrollOffset("footer", 1) > 0);
		bar.Layout.Kind = UiLayoutKind::Grid;
		bar.Layout.Columns = 4;
		SetUiResponsiveValue(bar, "minCellWidth", false, "128");
		SetUiResponsiveValue(bar, "cellAspect", false, "2");
		Build(screen, page, narrow);
		CHECK(screen.Find("footer")->EffectiveLayout.Columns == 2);
		const auto cell = screen.RectOf("drop_button");
		CHECK(Near(cell.W, cell.H * 2) && cell.Y > screen.RectOf("equip_button").Y);
		CHECK(screen.Layout(ComputeUiViewport(page, { page.Design.Resolution, 1 })));
		CHECK(screen.Find("footer")->EffectiveLayout.Columns == 4);
		const auto valid = screen.RectOf("drop_button");
		SetUiResponsiveValue(drop, "maxWidth", false, "48");
		std::string error;
		CHECK(!screen.Build(page, &error) && error.find("drop_button") != std::string::npos);
		CHECK(Near(screen.RectOf("drop_button").W, valid.W) && Near(screen.RectOf("drop_button").X, valid.X));
	}

	void CheckSteadyHud(const fs::path& assets)
	{
		auto hud = Load(assets / "ui/hud.wui");
		CHECK(hud.Design.ScaleMode == UiScaleMode::Shrink);
		auto& bar = Node(hud, "hp_bar");
		const auto duration = std::stof(bar.FindProp("durationMs")->Value);
		const auto full = bar.FindProp("value")->Value;
		UiTimelineTrack track;
		track.Property = "value";
		track.Curve = "Linear";
		track.Keys = { { 0, full }, { duration, "0" } };
		std::string error;
		CHECK(WriteUiTimelineTrack(bar, track, error));
		UiHost host;
		host.InitializeSimulation(assets);
		CHECK(host.OpenDraft(hud, "ui/hud.wui", &error));
		Wui::WuiContext ctx;
		Wui::WuiInputState input;
		input.ViewportSize = hud.Design.Resolution;
		const auto draw = [&](float seconds = 0) {
			ctx.BeginFrame(input);
			host.DrawFrame(ctx, input, seconds);
			ctx.EndFrame();
		};
		const auto& screen = host.Screen();
		draw();
		CHECK(screen.LayoutChanges() == screen.Count());
		const auto initial = screen.RectOf("menu_button");
		const auto text = Node(hud, "enemy_value").FindProp("text")->Value;
		const auto basis = Node(hud, "world_button").FindProp("basis")->Value;
		host.SetProperty("hp_value", "text", text);
		host.SetProperty("menu_button", "basis", basis);
		host.SetProperty("navigation", "overflow", "auto");
		draw();
		CHECK(screen.IsScrollContainer("navigation"));
		CHECK(Near(screen.RectOf("menu_button").W, std::stof(basis)));
		const auto& entries = host.PropertyOverrides().Entries();
		CHECK(entries.size() == 3);
		const auto storage = reinterpret_cast<std::uintptr_t>(entries.data());
		for (int i = 0; i < 3; ++i)
		{
			draw();
			CHECK(reinterpret_cast<std::uintptr_t>(entries.data()) == storage);
			CHECK(screen.Find("hp_value")->Source->FindProp("text")->Value == text);
			CHECK(Near(screen.RectOf("menu_button").W, std::stof(basis)));
			CHECK(screen.HitTest(screen.Viewport().DesignToPhysical(Center(screen.RectOf("menu_button"))))
				== screen.Find("menu_button"));
		}

		// The script inputs stay identical when a track starts. Compose must
		// still publish its first sample and restore the authored value on stop.
		const auto instance = host.PageInstance(screen);
		CHECK(host.ControlTimeline(instance, { "play", track.Clip }));
		draw(duration / 2000);
		CHECK(Near(std::stof(screen.Find("hp_bar")->Source->FindProp("value")->Value), std::stof(full) / 2));
		CHECK(host.ControlTimeline(instance, { "stop", track.Clip }));
		draw();
		CHECK(screen.Find("hp_bar")->Source->FindProp("value")->Value == full);
		host.ClearScriptOverrides();
		draw();
		CHECK(host.PropertyOverrides().Empty() && !screen.IsScrollContainer("navigation"));
		CHECK(!screen.Find("navigation")->Source->FindProp("overflow"));
		CHECK(screen.Find("hp_value")->Source->FindProp("text")->Value == Node(hud, "hp_value").FindProp("text")->Value);
		CHECK(Near(screen.RectOf("menu_button").X, initial.X) && Near(screen.RectOf("menu_button").W, initial.W));
	}

	void CheckSurfaces(const fs::path& assets)
	{
		for (const auto* file : { "hud.wui", "inventory.wui", "world_hud.wui" })
		{
			auto page = Load(assets / "ui" / file);
			const auto previous = UiDocumentIO::Serialize(page);
			for (const glm::vec2 size : { glm::vec2(640, 360), glm::vec2(960, 540), glm::vec2(1280, 720),
				glm::vec2(1024, 768), glm::vec2(1920, 1080), glm::vec2(2560, 1080) })
			for (const float dpi : { 1.0f, 1.25f, 1.5f, 2.0f })
			{
				const UiSurface surface { size, dpi };
				const auto legacy = ComputeUiViewport(page.Design, page.SafeArea, surface);
				const auto actual = ComputeUiViewport(page, surface);
				CHECK(Near(legacy.Scale, actual.Scale) && Near(legacy.ContentRect.W, actual.ContentRect.W));
				UiScreen screen;
				Build(screen, page, surface);
				for (const auto& n : screen.Nodes())
				{
					const auto p = Center(n.Rect);
					CHECK(glm::length(actual.PhysicalToDesign(actual.DesignToPhysical(p)) - p) < 0.001f);
				}
			}
			CHECK(UiDocumentIO::Serialize(page) == previous);
			page.Design.ScaleMode = UiScaleMode::Responsive;
			UiSurface surface { page.Design.Resolution, 2 };
			surface.DeviceInsets = { 20, 16, 12, 8 };
			surface.PhysicalOrigin = { 63, 78 };
			const auto pixels = ComputeUiViewport(page, surface);
			CHECK(Near(pixels.Scale, 2) && Near(pixels.ContentRect.X, 10 + page.SafeArea.Left));
			CHECK(Near(pixels.DesignToPhysical({ pixels.ContentRect.X, 0 }).x, 63 + 20 + 2 * page.SafeArea.Left));
			surface.LogicalUnits = true;
			const auto logical = ComputeUiViewport(page, surface);
			CHECK(Near(logical.Scale, 1) && Near(logical.ContentRect.X, 20 + page.SafeArea.Left));
		}
	}
}

int main()
{
	try
	{
		World::Log::Init();
		const auto assets = fs::current_path() / "templates/project-example/assets";
		const auto scratch = fs::temp_directory_path() / ("we-responsive-" + NewUiKey());
		CHECK(fs::create_directory(scratch));
		struct Restore
		{
			fs::path Previous, Scratch;
			~Restore()
			{
				Paths::SetAssetRootOverride(Previous);
				std::error_code ec;
				fs::remove_all(Scratch, ec);
			}
		} restore { Paths::AssetRoot(), scratch };
		Paths::SetAssetRootOverride(assets);
		std::string group;
		const auto page = AdaptInventory(assets, group);
		CheckBoundaries(page, group);
		CheckPersistence(page, group, scratch);
		CheckTextAndProjection(assets);
		CheckAutomaticSlots(assets);
		CheckSteadyHud(assets);
		CheckSurfaces(assets);
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "World.UiResponsive FAILED: %s\n", e.what());
		return 1;
	}
	std::puts("World.UiResponsive OK");
	return 0;
}
