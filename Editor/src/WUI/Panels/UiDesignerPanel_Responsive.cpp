#include "WUI/Panels/UiDesignerPanel.h"
#include "World/UI/UiResponsive.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiResetField.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace World
{
	namespace
	{
		std::string DisplayNumber(float n)
		{
			std::ostringstream out;
			out << std::setprecision(6) << n;
			return out.str();
		}
		struct LayoutPreview
		{
			std::string Kind, Message;
			bool Valid = false;
			uint64_t Revision = 0;
			glm::vec2 Bounds { -1, -1 };
			float TextScale = 0;
		};
	}

	void UiDesignerPanel::DrawResponsiveProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		PanelHost& host, float& y)
	{
		auto* node = MutableSelectedNode();
		if (!node || rect.W < 120) return;
		const auto& theme = host.Theme();
		const auto owner = node->NodeKey.empty() ? node->Id : node->NodeKey;
		const auto identity = "ui_designer.responsive." + m_Path.generic_u8string() + "." + owner + ".";
		const auto id = [&](const std::string& name) { return Wui::HashId((identity + name).c_str()); };
		const auto tr = [](const std::string& name, const std::string& fallback)
		{
			return Wui::Tr("panel.ui_responsive." + name, fallback);
		};
		const auto row = [&]()
		{
			Wui::WuiRect box { rect.X + 8, y, rect.W - 24, 24 };
			y += 28;
			return box;
		};
		const auto note = [&](const std::string& message, const Wui::WuiColor& color)
		{
			y += Wui::LabelWrapped(ctx, { rect.X + 8, y + 4 }, message, rect.W - 24, color, theme.FontSizeSmall, theme) + 12;
		};
		const auto action = [&](const std::string& key, const std::string& label, const std::string& tip, bool enabled = true)
		{
			return Wui::ButtonEx(ctx, id(key), row(), label, theme, enabled && !m_ReadOnly, false, tip);
		};
		const auto selection = EffectiveSelection();
		if (selection.size() > 1)
		{
			for (const auto kind : { UI::UiLayoutKind::Row, UI::UiLayoutKind::Column, UI::UiLayoutKind::Grid })
			{
				const std::string layout = UI::UiLayoutKindName(kind);
				if (!action("group." + layout, tr("group", "Wrap selection") + " · " + tr(layout, layout),
					tr("group_tip", "Group siblings under one automatic container. Actions and stable identities are preserved."))) continue;
				CommitNodeEdit();
				const auto before = m_Document;
				std::string group;
				if (UI::WrapUiResponsiveItems(m_Document, selection, m_Screen, kind, group, &m_Status))
				{
					m_SelectedId = group;
					m_SelectedIds.clear();
					m_ScreenDirty = true;
					PushDocumentUndo(tr("group", "Wrap selection"), before);
				}
				return;
			}
			return;
		}
		if (UI::IsUiComponentInstance(*node)) return;
		if (m_ResponsiveOwner != owner)
		{
			m_ResponsiveOwner = owner;
			m_EditCompact = false;
		}
		Wui::PropertyGroupHeaderDesc heading;
		heading.Label = heading.A11yLabel = tr("section", "Adaptive layout");
		heading.Open = m_ShowLayoutSection;
		if (Wui::PropertyGroupHeader(ctx, id("group"), row(), heading, theme).Toggled)
			m_ShowLayoutSection = !m_ShowLayoutSection;
		if (!m_ShowLayoutSection) return;
		const auto* live = m_Screen.Find(node->Id);
		const auto scopeName = [&](bool compact) { return compact ? tr("compact", "Compact") : tr("base", "Base"); };
		const bool active = live && live->Compact;
		const float parentScale = live && live->Parent >= 0 ? m_Screen.Nodes()[live->Parent].LocalScale : 1.0f;
		const float assigned = live ? (live->AllocatedRect.W > 0 ? live->AllocatedRect.W : live->Rect.W) / parentScale : 0;
		auto beginEdit = [&]()
		{
			if (!m_PendingEditValid)
			{
				m_PendingEditBeforeDoc = m_Document;
				m_PendingEditBatch = true;
				m_PendingEditValid = true;
				m_PendingEditNodeId = m_SelectedId;
				m_PendingEditName = heading.Label + " · " + scopeName(m_EditCompact);
			}
			m_ScreenDirty = true;
		};
		const auto restore = [&](const std::string& key, const std::string& label, const Wui::WuiRect& tail, bool modified)
		{
			const bool clicked = Wui::ResetFieldEnd(ctx, id(key + ".reset"), tail, modified, !m_ReadOnly, theme,
				Wui::Tr("wui.prop.reset.name", "Reset") + "  " + label,
				tr("reset", "Remove this override and inherit the base value"));
			if (clicked) Wui::DiscardResetDraft(ctx, id(key));
			return clicked;
		};
		const auto number = [&](const std::string& key, const std::string& label, const std::string& tip,
			float& value, float low, float high, int digits, const std::string& unit, bool reset, bool& clear, bool canOverride = false)
		{
			Wui::PropertyRowDesc desc;
			desc.Label = desc.A11yLabel = label;
			desc.A11yValue = DisplayNumber(value) + unit;
			desc.Tooltip = tip;
			desc.LabelWidth = std::min(132.0f, rect.W * 0.42f);
			desc.FieldHeight = 24;
			const auto outer = Wui::PropertyRow(ctx, id(key + ".row"), row(), desc, theme).FieldRect;
			const auto field = canOverride ? Wui::SplitResetField(outer) : Wui::PropertyRowLayout { outer };
			Wui::WuiNumberStyle style;
			style.Unit = unit.c_str();
			style.Decimals = digits;
			style.Steppers = true;
			const bool changed = Wui::DragBarFloat(ctx, id(key), field.Field, value, low, high, theme, style);
			clear = canOverride && restore(key, label, field.Reset, reset);
			if (ctx.Focus() == id(key)) ctx.SetTextInputActive(true);
			if (!changed || !std::isfinite(value)) return false;
			value = std::clamp(value, low, high);
			if (digits == 0) value = std::round(value);
			return true;
		};
		const auto combo = [&](const std::string& key, const std::string& label, const std::string& tip,
			const std::vector<std::string>& values, std::string& value, bool reset, bool& clear, bool canOverride = false)
		{
			std::vector<std::string> labels;
			int selected = 0;
			for (const auto& option : values)
			{
				if (option == value) selected = static_cast<int>(labels.size());
				labels.push_back(tr(option, option));
			}
			Wui::PropertyRowDesc desc;
			desc.Label = desc.A11yLabel = label;
			desc.A11yValue = labels[selected];
			desc.Tooltip = tip;
			desc.LabelWidth = std::min(132.0f, rect.W * 0.42f);
			desc.FieldHeight = 24;
			const auto outer = Wui::PropertyRow(ctx, id(key + ".row"), row(), desc, theme).FieldRect;
			const auto field = canOverride ? Wui::SplitResetField(outer) : Wui::PropertyRowLayout { outer };
			const bool changed = Wui::Combo(ctx, id(key), field.Field, label, labels, selected, theme);
			clear = canOverride && restore(key, label, field.Reset, reset);
			if (!changed) return false;
			if (selected < 0 || size_t(selected) >= values.size()) return false;
			value = values[selected];
			return true;
		};

		bool clear = false;
		const bool responsive = m_Document.Design.ScaleMode == UI::UiScaleMode::Responsive;
		std::string scaleMode = UI::UiScaleModeName(m_Document.Design.ScaleMode);
		if (combo("scaleMode", tr("page", "Page scaling"), tr("page_tip",
			"Responsive pages reflow within the safe area. Legacy scaling is preserved until you choose another mode."),
			{ "Responsive", "Shrink", "ConstantPixelSize", "ScaleWithScreenSize", "Expand" }, scaleMode, false, clear) && !m_ReadOnly)
		{
			auto mode = m_Document.Design.ScaleMode;
			if (UI::ParseUiScaleMode(scaleMode, mode) && mode != m_Document.Design.ScaleMode)
			{
				CommitNodeEdit();
				const auto before = m_Document;
				m_Document.Design.ScaleMode = mode;
				m_ScreenDirty = true;
				PushDocumentUndo(tr("page", "Page scaling"), before);
			}
		}
		float zoom = m_PreviewTextScale * 100;
		if (number("previewText", tr("font", "Preview text"), tr("font_tip",
			"Device text scaling for this preview only. Default 100%. Canvas zoom never changes the layout."),
			zoom, 50, 400, 0, "%", false, clear))
			m_PreviewTextScale = zoom / 100;
		if (live)
		{
			note(tr("preview", "Preview") + " · " + scopeName(active) + "   " + DisplayNumber(assigned) + " × " +
				DisplayNumber((live->AllocatedRect.H > 0 ? live->AllocatedRect.H : live->Rect.H) / parentScale) + " px   " +
				tr("gap", "Gap") + " " + DisplayNumber(live->EffectiveLayout.Gap) + " px · " +
				(active && node->FindProp("responsive.compact.gap") ? scopeName(true) : scopeName(false)), theme.TextMuted);
			if (!live->LayoutDiagnostic.empty()) note(live->LayoutDiagnostic, theme.Warning);
		}
		if (!responsive)
			note(tr("legacy", "Legacy scaling. Choose Responsive to enable automatic fitting at the device size."), theme.TextMuted);
		if (node->NodeKey.empty())
		{
			if (action("upgrade", tr("upgrade", "Assign stable layout identities"),
				tr("upgrade_tip", "Explicitly upgrade this page to version 2. Undo restores the original document.")))
			{
				CommitNodeEdit();
				const auto before = m_Document;
				UI::EnsureUiDocumentIdentity(m_Document);
				m_ScreenDirty = true;
				PushDocumentUndo(tr("upgrade", "Assign stable layout identities"), before);
			}
		}
		const bool hasRule = node->FindProp("responsive.breakpoint") != nullptr;
		if (!hasRule && action("addRule", tr("add", "Add a rule for this width"),
			tr("add_tip", "Record a strict upper width just above the current allocation. Preview resizing never changes the edit scope."),
			assigned > 0 && !node->NodeKey.empty()))
		{
			CommitNodeEdit();
			const auto before = m_Document;
			UI::SetUiResponsiveValue(*node, "breakpoint", false, DisplayNumber(std::floor(assigned) + 1));
			m_ScreenDirty = true;
			PushDocumentUndo(tr("add", "Add a rule for this width"), before);
			return;
		}
		if (!hasRule) m_EditCompact = false;
		if (hasRule)
		{
			std::string scope = m_EditCompact ? "compact" : "base";
			if (combo("scope", tr("editing", "Editing"), tr("editing_tip",
				"Only this control changes the edit scope. Compact values inherit the base until explicitly overridden."),
				{ "base", "compact" }, scope, false, clear))
			{
				CommitNodeEdit();
				m_EditCompact = scope == "compact";
			}
		}
		const bool compact = m_EditCompact;
		const auto prefix = compact ? "compact." : "base.";
		const auto overridden = [&](const std::string& field)
		{
			return compact && node->FindProp("responsive.compact." + field);
		};
		const auto apply = [&](const std::string& field, const std::string& value, bool reset, bool target)
		{
			if (m_ReadOnly) return;
			beginEdit();
			if (reset) UI::ResetUiResponsiveValue(*node, field, target);
			else UI::SetUiResponsiveValue(*node, field, target, value);
			if (reset || target || !live) return;
			// New automatic slots need not have authored anchor sizes. Capture
			// their actual dimensions before switching them to a fixed box.
			const auto initialize = [&](const std::string& key, float amount)
			{
				if (!node->FindProp("responsive." + key))
					UI::SetUiResponsiveValue(*node, key, false, DisplayNumber(std::max(1.0f, amount)));
			};
			const float height = (live->AllocatedRect.H > 0 ? live->AllocatedRect.H : live->Rect.H) / parentScale;
			if (field == "width" && value == "Fixed") initialize("fixedWidth", assigned);
			if (field == "height" && value == "Fixed") initialize("fixedHeight", height);
			if (field == "fit" && value != "None")
			{
				initialize("referenceWidth", assigned);
				initialize("referenceHeight", height);
			}
		};
		const auto scalar = [&](const std::string& field, const std::string& label, float fallback, float low,
			float high, int digits = 0, const std::string& unit = " px", bool baseOnly = false)
		{
			const bool target = compact && !baseOnly;
			const auto value = UI::UiResponsiveValue(*node, field, target);
			const auto bound = [&](const std::string& key, float otherwise)
			{
				const auto raw = UI::UiResponsiveValue(*node, key, false);
				if (raw.empty()) return otherwise;
				const float result = std::strtof(raw.c_str(), nullptr);
				return std::isfinite(result) ? result : otherwise;
			};
			if (field == "minWidth" || field == "minHeight" || field == "minScale")
				high = std::clamp(bound("max" + field.substr(3), high), low, high);
			if (field == "maxWidth" || field == "maxHeight" || field == "maxScale")
				low = std::clamp(bound("min" + field.substr(3), low), low, high);
			char* end = nullptr;
			float n = std::strtof(value.c_str(), &end);
			if (end == value.c_str() || *end || !std::isfinite(n)) n = fallback;
			const auto tooltip = label + " · " + scopeName(target) + "  " + DisplayNumber(low) + "–" + DisplayNumber(high) + unit +
				"  " + tr("default", "Default") + " " + DisplayNumber(fallback) + unit;
			bool reset = false;
			const bool changed = number(prefix + field, label, tooltip, n, low, high, digits, unit, target && overridden(field), reset, target);
			if (changed || reset) apply(field, DisplayNumber(n), reset, target);
		};
		const auto choice = [&](const std::string& field, const std::string& label, std::vector<std::string> options)
		{
			auto value = UI::UiResponsiveValue(*node, field, compact, options.front());
			if (options.front() == "false") value = UI::IsUiPropertyTruthy(value) ? "true" : "false";
			bool reset = false;
			const bool changed = combo(prefix + field, label, label + " · " + scopeName(compact) + " · " +
				tr("default", "Default") + " " + tr(options.front(), options.front()), options, value, overridden(field), reset, compact);
			if (changed || reset) apply(field, value, reset, compact);
			return value;
		};
		const auto toggle = [&](const std::string& field, const std::string& label)
		{
			choice(field, label, { "false", "true" });
		};
		if (hasRule)
		{
			scalar("breakpoint", tr("threshold", "Compact below"), std::floor(assigned) + 1, 1, 32768, 1, " px", true);
			if (action("remove", tr("remove", "Remove compact rule"), tr("remove_tip",
				"Remove this container's compact overrides in one undoable edit.")))
			{
				CommitNodeEdit();
				const auto before = m_Document;
				node->Props.erase(std::remove_if(node->Props.begin(), node->Props.end(), [](const auto& p) {
					return p.Name == "responsive.breakpoint" || p.Name.rfind("responsive.compact.", 0) == 0;
				}), node->Props.end());
				m_EditCompact = false;
				m_ScreenDirty = true;
				PushDocumentUndo(tr("remove", "Remove compact rule"), before);
				return;
			}
		}

		auto& preview = ctx.Persist<LayoutPreview>(id(std::string(prefix) + "preview"), {});
		auto kind = UI::UiResponsiveValue(*node, "kind", compact);
		const auto currentKind = kind;
		if (combo(std::string(prefix) + "kind", tr("kind", "Arrangement"), tr("kind_tip",
			"Preview child placement before applying. Automatic layouts own their children's positions."),
			{ "Absolute", "Row", "Column", "Grid", "Flex", "Overlay" }, kind, overridden("kind"), clear, compact) && !m_ReadOnly)
		{
			preview = {};
			if (kind != currentKind) preview.Kind = kind;
		}
		if (clear) { apply("kind", {}, true, compact); preview = {}; }
		if (!preview.Kind.empty())
		{
			const auto& viewport = m_Screen.Viewport();
			const glm::vec2 bounds { viewport.ContentRect.W, viewport.ContentRect.H };
			if (preview.Bounds != bounds || preview.Revision != m_SessionRevision ||
				preview.TextScale != viewport.TextScale || m_ScreenDirty)
			{
				// Use the live expanded component tree, including unsaved slot
				// drafts, without rebinding the designer's dependency observer.
				auto candidate = live ? m_Screen.Document() : m_Document;
				candidate.ForEachNode([&](UI::UiNode& n, const std::string&) {
					if (n.Id == node->Id) UI::SetUiResponsiveValue(n, "kind", compact, preview.Kind);
				});
				UI::UiScreen trial;
				preview.Valid = trial.Build(candidate, &preview.Message) && trial.Layout(viewport);
				preview.Bounds = bounds;
				preview.TextScale = viewport.TextScale;
				preview.Revision = m_SessionRevision;
				if (preview.Valid)
				{
					preview.Message = tr(currentKind, currentKind) + " → " + tr(preview.Kind, preview.Kind);
					for (const auto& child : node->Children)
					{
						const auto a = m_Screen.RectOf(child.Id), b = trial.RectOf(child.Id);
						preview.Message += "\n" + child.Id + "  " + DisplayNumber(a.W) + "×" + DisplayNumber(a.H) +
							" → " + DisplayNumber(b.W) + "×" + DisplayNumber(b.H);
						if (preview.Message.size() > 400) { preview.Message += " …"; break; }
					}
				}
			}
			note(preview.Message, preview.Valid ? theme.Text : theme.Warning);
			if (action("applyKind", tr("apply", "Apply arrangement"), tr("apply_tip", "Commit this preview as one undoable edit."), preview.Valid))
			{
				CommitNodeEdit();
				apply("kind", preview.Kind, false, compact);
				CommitNodeEdit();
				preview = {};
			}
			if (action("cancelKind", tr("cancel", "Cancel preview"), tr("cancel_tip", "Keep the original arrangement."))) preview = {};
		}
		scalar("gap", tr("gap", "Gap"), 0, 0, 4096, 1);
		for (const auto* edge : { "left", "top", "right", "bottom" })
			scalar(edge, tr(edge, edge), 0, 0, 4096, 1);
		if (currentKind == "Grid")
		{
			scalar("columns", tr("columns", "Maximum columns"), 2, 1, 256);
			scalar("minCellWidth", tr("minCellWidth", "Minimum cell width"), 0, 0, 4096, 1);
			scalar("cellAspect", tr("cellAspect", "Cell aspect ratio"), 0, 0, 64, 2, "×");
		}
		if (currentKind == "Flex") toggle("rowMajor", tr("rowMajor", "Horizontal flex"));
		if (currentKind == "Row" || currentKind == "Column" || currentKind == "Flex")
		{
			toggle("wrap", tr("wrap", "Wrap items"));
			choice("align", tr("align", "Cross alignment"), { "Stretch", "Start", "Center", "End", "Baseline" });
		}
		toggle("scroll", tr("scroll", "Scroll overflow"));
		toggle("clip", tr("clip", "Clip overflow"));
		if (compact)
		{
			for (const auto& child : node->Children)
			{
				if (child.NodeKey.empty() || !child.On.empty() || UI::IsUiComponentInstance(child)) continue;
				toggle("hidden." + child.NodeKey, tr("hide", "Hide") + " · " + child.Id);
			}
			return;
		}
		toggle("autoSize", tr("autoSize", "Fit content"));
		if (!m_Document.Nodes.empty() && node == &m_Document.Nodes.front() && responsive)
		{
			scalar("minScale", tr("minScale", "Minimum page scale"), 1, 0.125f, 8, 3, "×");
			scalar("maxScale", tr("maxScale", "Maximum page scale"), 2, 0.125f, 8, 3, "×");
		}
		if (live && live->Parent < 0)
		{
			toggle("fullBleed", tr("fullBleed", "Ignore safe area"));
			scalar("margin", tr("margin", "Outer margin"), 0, 0, 4096);
		}
		for (const std::string axis : { "Width", "Height" })
		{
			const auto mode = choice(axis == "Width" ? "width" : "height", tr(axis, axis),
				{ "Auto", "Fixed", "Content", "Fill", "Percent" });
			if (mode == "Fixed")
				scalar("fixed" + axis, tr("Fixed", "Fixed") + " · " + tr(axis, axis),
					axis == "Width" ? node->Anchor.Size.x : node->Anchor.Size.y, 0, 32768, 1);
			if (mode == "Percent")
				scalar("percent" + axis, tr("Percent", "Proportion") + " · " + tr(axis, axis), 100, 0, 100, 1, "%");
			scalar("min" + axis, tr("min" + axis, "Minimum " + axis), 0, 0, 32768, 1);
			scalar("max" + axis, tr("max" + axis, "Maximum " + axis), 32768, 0, 32768, 1);
		}
		if (live && live->Parent >= 0)
		{
			const auto* grow = node->FindProp("grow");
			const float inheritedGrowth = grow ? std::strtof(grow->Value.c_str(), nullptr) : (node->FindProp("basis") ? 0.0f : 1.0f);
			scalar("grow", tr("grow", "Grow weight"), std::isfinite(inheritedGrowth) ? inheritedGrowth : 0.0f, 0, 100, 2, "×");
			scalar("shrink", tr("shrink", "Shrink weight"), 0, 0, 100, 2, "×");
		}
		if (node->Type == "Button") toggle("wrapText", tr("wrapText", "Wrap button text"));
		const auto fit = choice("fit", tr("fit", "Local scaling"), { "None", "Contain", "Cover" });
		if (fit != "None")
		{
			scalar("referenceWidth", tr("referenceWidth", "Reference width"), std::max(1.0f, node->Anchor.Size.x), 1, 32768, 1);
			scalar("referenceHeight", tr("referenceHeight", "Reference height"), std::max(1.0f, node->Anchor.Size.y), 1, 32768, 1);
		}
	}
}
