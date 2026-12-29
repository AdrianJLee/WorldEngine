#include "MaterialEditorPanel_Internal.h"
#include "WUI/Common/PanelTargets.h"

namespace World
{

using namespace MaterialEditorPanelDetail;


float MaterialEditorPanel::DrawPreview(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float tabRowH = kPreviewTabHeight - 6.0f;
		const float maxSide = rect.H - 2.0f * pad - tabRowH - 2.0f * gap - theme.ControlHeight;
		const bool scrollCard = maxSide < kPreviewImageMinSide;
		const float rail = scrollCard ? pad : 0.0f;
		const float innerW = rect.W - 2.0f * pad - rail;
		if (innerW <= 0.0f || rect.H <= 0.0f)
			return 0.0f;
		const int previewColumns = GridColumnCount(innerW, theme);
		const float previewCellWidth = std::max(0.0f, (innerW
			- theme.PadSmall * static_cast<float>(previewColumns - 1))
			/ static_cast<float>(previewColumns));
		const float previewLabelWidth = previewColumns >= 2
			? std::clamp(previewCellWidth * 0.42f, 64.0f, 110.0f) : -1.0f;
		const bool stacked = previewColumns == 1 && innerW < kPreviewInlineMinWidth;
		const float rowH = stacked ? kRowHeightStacked : kRowHeight;
		const auto previewPlans = [this, rowH](int tab)
		{
			std::vector<RowPlan> plans;
			for (int index = 0; index < kRowSpecCount; ++index)
			{
				const RowSpec& spec = kRowSpecs[index];
				if (std::string(spec.Group) != std::string("preview") || PreviewTabFor(spec.Key) != tab)
					continue;
				const CachedRowSpecText& specText = RowSpecText(index);
				RowPlan plan;
				plan.Group = spec.Group;
				plan.Key = spec.Key;
				plan.SpecIndex = index;
				plan.ControlId = std::string("material.") + spec.Key;
				plan.Label = specText.Label;
				plan.ReadOnly = spec.ReadOnly != 0;
				plan.HasReset = spec.HasReset != 0;
				plan.Modified = plan.HasReset && !plan.ReadOnly && PreviewOptionModified(plan.Key);
				plan.Height = rowH;
				plans.push_back(std::move(plan));
			}
			return plans;
		};
		const int activeTab = std::clamp(m_PreviewTab, 0, 3);
		int maxPreviewRows = 0;
		for (int tab = 0; tab < 4; ++tab)
		{
			if (scrollCard && tab != activeTab)
				continue;
			int count = 0;
			for (int index = 0; index < kRowSpecCount; ++index)
				if (std::string_view(kRowSpecs[index].Group) == "preview" && PreviewTabFor(kRowSpecs[index].Key) == tab)
					++count;
			maxPreviewRows = std::max(maxPreviewRows, count);
		}
		const int cols = std::max(1, previewColumns);
		const int maxPreviewLines = (maxPreviewRows + cols - 1) / cols;
		const float rowsReserveH = static_cast<float>(maxPreviewLines) * rowH;
		const float stripH = tabRowH + kPreviewNoteHeight + 3.0f * gap + rowsReserveH;
		const float side = std::min(innerW, std::max(kPreviewImageMinSide,
			std::min(maxSide, rect.H - 2.0f * pad - stripH)));
		const float contentH = 2.0f * pad + side + stripH;
		const float cardH = scrollCard ? contentH : std::min(rect.H, contentH);
		auto& offset = ctx.Persist<float>(Wui::HashId("material.preview.card.offset"), 0.0f);
		offset = std::clamp(offset, 0.0f, std::max(0.0f, cardH - rect.H));
		Wui::WuiRect view { rect.X + pad, rect.Y + pad - offset, side, side };
		UpdatePreviewTargetSize(view);
		const uint64_t textureId = RenderPreview();
		// Route the wheel before moving the card. A newly revealed image must not
		// also zoom on the wheel event that brought it under the pointer.
		const bool scrollWheel = scrollCard && ctx.IsHovered(rect)
			&& (textureId == 0 || !ctx.IsHovered(view));
		if (scrollCard)
		{
			if (scrollWheel)
				offset -= ctx.Input().Wheel * 40.0f;
			const Wui::WuiRect bar { rect.X + rect.W - rail, rect.Y, rail, rect.H };
			NoteFocusOwningRect(bar);
			Wui::ScrollBar(ctx, Wui::HashId("material.preview.card.bar"), bar, cardH, rect.H, offset, theme, false);
			view.Y = rect.Y + pad - offset;
		}
		const Wui::ClipScope clip(ctx, { rect.X, rect.Y, rect.W - rail, rect.H });
		const Wui::WuiRect card { rect.X, rect.Y - offset, rect.W - rail, cardH };
		m_PreviewZoneRect = card;
		Wui::PanelBackground(ctx, card, theme.ContentBg, theme.Radius + 2.0f);
		Wui::HighlightOutline(ctx, card, theme.BorderStrong, theme.Radius + 2.0f, 1.0f);

		m_PreviewRect = view;
		const std::string hint = Wui::Tr("panel.material.preview.hint",
			"Drag = orbit, wheel = zoom, double-click or F = frame");
		if (textureId != 0)
		{
			const float uiScale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
			const Wui::WuiRect pixelView {
				std::round(view.X * uiScale) / uiScale,
				std::round(view.Y * uiScale) / uiScale,
				static_cast<float>(std::lround(view.W * uiScale)) / uiScale,
				static_cast<float>(std::lround(view.H * uiScale)) / uiScale };
			if (m_PreviewBackground == PreviewBackground::Gradient)
			{
				Wui::GradientFill(ctx, pixelView,
					theme.HoverBg, theme.HoverBg,
					theme.WindowBg, theme.WindowBg);
			}
			Wui::Image(ctx, pixelView, textureId, ViewChrome::kPreviewImageUv, theme);
			const bool hovered = ctx.IsHovered(pixelView);
			if (ctx.Input().Wheel != 0.0f && hovered && !scrollWheel)
			{
				const float step = std::max(0.05f, m_CameraDistance * 0.1f);
				m_CameraDistance = std::clamp(m_CameraDistance - ctx.Input().Wheel * step,
					m_CameraMinDistance, m_CameraMaxDistance);
			}
			const auto orbit = ctx.RouteDragTarget(Wui::HashId("material.preview"), pixelView, "image", true, PanelTargets::Id(m_Path));
			if (orbit.Pressed)
			{
				m_Orbiting = !orbit.DoubleClicked;
				m_LastMouse = orbit.PressPosition;
			}
			if (m_Orbiting && PanelTargets::Tracking(orbit))
			{
				const glm::vec2 position = PanelTargets::Position(orbit, ctx);
				ViewChrome::ApplyOrbitDrag(m_OrbitYaw, m_OrbitPitch, position - m_LastMouse, kPitchLimit);
				m_LastMouse = position;
			}
			if (!orbit.Held) m_Orbiting = false;
			if ((orbit.Activated && orbit.DoubleClicked) || (hovered && !ctx.IsTextInputActive() && ctx.WasKeyPressed(KeyCodes::F)))
				FramePreview();
			if (hovered)
				ctx.SetCursor(m_Orbiting ? Wui::WuiCursor::Hand : Wui::WuiCursor::Arrow);
			glm::vec3 axisRight { 1.0f, 0.0f, 0.0f };
			glm::vec3 axisUp { 0.0f, 1.0f, 0.0f };
			ViewChrome::OrbitBasis(m_OrbitYaw, m_OrbitPitch, &axisRight, &axisUp, nullptr);
			m_AxisRect = ViewChrome::DrawAxisIndicator(ctx, pixelView, axisRight, axisUp);
			const std::string targetLabel = std::to_string(m_PreviewTargetW) + "×"
				+ std::to_string(m_PreviewTargetH) + "px";
			const float labelWidth = ctx.MeasureTextWidth(targetLabel, 10.0f);
			Wui::Label(ctx, { pixelView.X + std::max(4.0f, pixelView.W - labelWidth - 6.0f),
				pixelView.Y + 4.0f }, targetLabel, theme.TextDisabled, 10.0f);
			Wui::Label(ctx, { pixelView.X + 6.0f, pixelView.Y + pixelView.H - 14.0f },
				EllipsizeToWidth(ctx, hint, std::max(40.0f, pixelView.W - 90.0f), 11.0f),
				theme.TextDisabled, 11.0f);
			Wui::Tooltip(ctx, pixelView, hint);
		}
		else
		{
			Wui::LiteralLabel(ctx, { view.X + pad, view.Y + pad, view.W - 2.0f * pad, theme.ControlHeight },
				Wui::Tr("panel.material.preview_unavailable", "Preview unavailable (RHI device not ready)"),
				theme.TextMuted, theme.FontSizeSmall);
		}
		const char* tabKeys[4] = { "mesh", "bg", "light", "display" };
		const std::vector<std::string> tabLabels {
			Wui::Tr("material.preview.tab.mesh", "Mesh"),
			Wui::Tr("material.preview.tab.bg", "Background"),
			Wui::Tr("material.preview.tab.light", "Lighting"),
			Wui::Tr("material.preview.tab.display", "Display") };
		const Wui::WuiRect tabRect { card.X + pad, view.Y + view.H + gap, innerW, tabRowH };
		int tabSelection = activeTab;
		if (Wui::TabBar(ctx, Wui::HashId("material.preview.tabs"), tabRect, tabLabels,
			tabSelection, theme))
			m_PreviewTab = tabSelection;
		const float tabWidth = tabRect.W / 4.0f;
		for (int index = 0; index < 4; ++index)
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId((std::string("material.preview.tab.") + tabKeys[index]).c_str());
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "tab";
			node.Label = tabLabels[static_cast<size_t>(index)];
			node.Value = index == m_PreviewTab ? "true" : "false";
			node.Tooltip = Wui::Tr("panel.material.preview.tab.tooltip",
				"Preview settings are split into tabs: the preview scene never changes, "
				"only which options you are looking at.");
			node.Rect = { tabRect.X + tabWidth * static_cast<float>(index), tabRect.Y, tabWidth,
				tabRect.H };
			Wui::Tooltip(ctx, node.Rect, node.Label + "\n" + node.Tooltip);
			node.Enabled = true;
			node.Interactive = true;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		const std::string previewNote = Wui::Tr("panel.material.preview.note",
			"Preview display only — never written into the material");
		const std::string previewNoteDoc = Wui::Tr("panel.material.preview.note.tooltip",
			"Preview settings change how you look at the material (mesh, background, lighting, "
			"display overlays). They are never saved into the .wmat and never change the material "
			"that objects render with.");
		const std::vector<RowPlan> plans = previewPlans(m_PreviewTab);
		std::vector<const RowPlan*> refs;
		refs.reserve(plans.size());
		for (const RowPlan& plan : plans)
			refs.push_back(&plan);
		const auto lines = BuildGridLines(refs, previewColumns);
		const Wui::WuiRect options { card.X + pad, tabRect.Y + tabRect.H + gap, innerW,
			std::max(0.0f, card.Y + card.H - tabRect.Y - tabRect.H - gap - pad) };
		const float optionsHeight = kPreviewNoteHeight + gap + static_cast<float>(lines.size()) * rowH;
		auto& scroll = ctx.Persist<float>(Wui::HashId("material.preview.options.offset"), 0.0f);
		// A short card scrolls as a unit. Only a fixed image needs a separate
		// viewport for the settings below it.
		if (scrollCard || activeTab != m_PreviewTab) scroll = 0.0f;
		if (!scrollCard)
			Wui::BeginScrollArea(ctx, options, optionsHeight, scroll, theme, Wui::HashId("material.preview.options"));
		const Wui::WuiRect noteRect { options.X, options.Y - scroll, innerW, kPreviewNoteHeight };
		Wui::Label(ctx, { noteRect.X, noteRect.Y },
			EllipsizeToWidth(ctx, previewNote, noteRect.W, 11.0f), theme.TextDisabled, 11.0f);
		Wui::Tooltip(ctx, noteRect, previewNoteDoc);
		RegisterReadOnlyNode(Wui::HashId("material.preview.note"), previewNote, "preview-only",
			noteRect, previewNoteDoc);
		float rowY = noteRect.Y + noteRect.H + gap;
		{
			for (const std::vector<const RowPlan*>& line : lines)
			{
				float lineHeight = 0.0f;
				for (const RowPlan* plan : line)
					lineHeight = std::max(lineHeight, plan->Height);
				if (rowY >= options.Y + options.H)
					break;
				for (size_t cell = 0; cell < line.size(); ++cell)
				{
					const float cellX = card.X + pad
						+ static_cast<float>(cell) * (previewCellWidth + gap);
					DrawParameterRow(ctx, host, theme, *line[cell], cellX, rowY, previewCellWidth,
						stacked, previewLabelWidth, previewColumns >= 2);
				}
				rowY += lineHeight;
			}
		}
		if (!scrollCard)
		{
			Wui::EndScrollArea(ctx);
			if (optionsHeight > options.H)
				Wui::ScrollBar(ctx, Wui::HashId("material.preview.options.bar"),
					{ options.X + options.W, options.Y, pad, options.H }, optionsHeight, options.H, scroll, theme, false);
		}
		if (Wui::WuiAccessibility::Get().Enabled())
		{
			Wui::WuiAccessNode zone;
			zone.Id = Wui::HashId("material.preview.zone");
			zone.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			zone.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			zone.Kind = "group";
			zone.Label = Wui::Tr("panel.material.preview.zone", "Preview");
			zone.Value = "preview-only";
			zone.Tooltip = previewNoteDoc;
			zone.Rect = card;
			zone.Enabled = true;
			zone.Interactive = false;
			zone.Visible = true;
			Wui::WuiAccessibility::Get().Register(zone);

			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.preview");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "image";
			node.Label = Wui::Tr("panel.material.preview", "Preview");
			node.Value = textureId != 0
				? (Wui::Tr("panel.material.preview.of", "preview of ") + m_Path + " ("
					+ std::to_string(m_PreviewTargetW) + "x"
					+ std::to_string(m_PreviewTargetH) + ")")
				: Wui::Tr("panel.material.preview_unavailable", "Preview unavailable (RHI device not ready)");
			node.Tooltip = hint;
			node.Rect = view;
			node.Enabled = true;
			node.Interactive = textureId != 0;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			char targetText[256] = {};
			std::snprintf(targetText, sizeof(targetText),
				"target=%ux%u view=%.0fx%.0f uiScale=%.2f renderScale=%.2f (echo only)",
				m_PreviewTargetW, m_PreviewTargetH, static_cast<double>(m_PreviewViewW),
				static_cast<double>(m_PreviewViewH), static_cast<double>(m_PreviewUiScale),
				static_cast<double>(RenderSettings::RenderScale()));
			RegisterReadOnlyNode(Wui::HashId("material.preview.target"),
				Wui::Tr("panel.material.preview.target", "Preview render target"), targetText,
				{ view.X, view.Y, std::max(20.0f, view.W), 14.0f },
				Wui::Tr("material.prop.preview.target.doc",
					"Preview render target = preview rect in physical pixels, long side clamped to [128, 2048]. "
					"Independent of rendering.render_scale."));
			char cameraText[256] = {};
			std::snprintf(cameraText, sizeof(cameraText),
				"yaw=%.2f pitch=%.2f pitchLimitDeg=89 dist=%.3f minDist=%.3f maxDist=%.3f mesh=%d",
				static_cast<double>(m_OrbitYaw), static_cast<double>(m_OrbitPitch),
				static_cast<double>(m_CameraDistance), static_cast<double>(m_CameraMinDistance),
				static_cast<double>(m_CameraMaxDistance), static_cast<int>(m_PreviewMesh));
			RegisterReadOnlyNode(Wui::HashId("material.preview.camera"),
				Wui::Tr("panel.material.preview.camera", "Preview camera"), cameraText,
				{ view.X, view.Y + 14.0f, std::max(20.0f, view.W), 14.0f }, hint);
			ViewChrome::RegisterAxisNode(m_AxisRect, "material.axis",
				Wui::Tr("panel.material.axis", "Preview axes"),
				ViewChrome::AxisReadout(glm::degrees(m_OrbitYaw), glm::degrees(m_OrbitPitch), false),
				Wui::Tr("panel.material.axis.tooltip",
					"World axes drawn in the preview's corner: X red, Y green, Z blue. "
					"They follow the preview camera; yaw/pitch of that camera are in the value."));
		}
		return std::min(cardH, rect.H);
	}

}
