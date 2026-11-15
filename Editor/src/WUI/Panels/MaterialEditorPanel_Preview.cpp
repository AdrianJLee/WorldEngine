#include "MaterialEditorPanel_Internal.h"

namespace World
{

using namespace MaterialEditorPanelDetail;


	//
float MaterialEditorPanel::DrawPreview(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float innerW = std::max(80.0f, rect.W - 2.0f * pad);
		const int previewColumns = GridColumnCount(innerW, theme);
		const float previewCellWidth = std::max(80.0f, (innerW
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
				RowPlan plan;
				plan.Group = spec.Group;
				plan.Key = spec.Key;
				plan.ControlId = std::string("material.") + spec.Key;
				plan.Label = Wui::Tr(spec.LabelKey, spec.LabelEn);
				plan.Doc = Wui::Tr(spec.DocKey, spec.DocEn);
				plan.ReadOnly = spec.ReadOnly != 0;
				plan.HasReset = spec.HasReset != 0;
				plan.Modified = plan.HasReset && !plan.ReadOnly && PreviewOptionModified(plan.Key);
				plan.Height = rowH;
				plans.push_back(std::move(plan));
			}
			return plans;
		};
		const auto packedHeight = [](const std::vector<std::vector<const RowPlan*>>& lines)
		{
			float height = 0.0f;
			for (const std::vector<const RowPlan*>& line : lines)
			{
				float lineHeight = 0.0f;
				for (const RowPlan* plan : line)
					lineHeight = std::max(lineHeight, plan->Height);
				height += lineHeight;
			}
			return height;
		};
		float tabRowsH[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		for (int tab = 0; tab < 4; ++tab)
		{
			const std::vector<RowPlan> plans = previewPlans(tab);
			std::vector<const RowPlan*> refs;
			refs.reserve(plans.size());
			for (const RowPlan& plan : plans)
				refs.push_back(&plan);
			tabRowsH[tab] = packedHeight(BuildGridLines(refs, previewColumns));
		}
		const float rowsReserveH = std::max(std::max(tabRowsH[0], tabRowsH[1]),
			std::max(tabRowsH[2], tabRowsH[3]));
		const float tabRowH = kPreviewTabHeight - 6.0f;
		const float stripH = (tabRowH + gap) + (kPreviewNoteHeight + gap) + rowsReserveH;
		const float side = std::clamp(innerW, kPreviewImageMinSide,
			std::max(kPreviewImageMinSide, rect.H - 2.0f * pad - stripH));
		const float cardH = std::min(rect.H, 2.0f * pad + side + stripH);
		const Wui::WuiRect card { rect.X, rect.Y, rect.W, cardH };
		m_PreviewZoneRect = card;
		Wui::PanelBackground(ctx, card, theme.ContentBg, theme.Radius + 2.0f);
		Wui::HighlightOutline(ctx, card, theme.BorderStrong, theme.Radius + 2.0f, 1.0f);

		const Wui::WuiRect view { card.X + pad, card.Y + pad, side, side };
		m_PreviewRect = view;
		UpdatePreviewTargetSize(view);
		const uint64_t textureId = RenderPreview();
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
			if (ctx.Input().Wheel != 0.0f && hovered)
			{
				const float step = std::max(0.05f, m_CameraDistance * 0.1f);
				m_CameraDistance = std::clamp(m_CameraDistance - ctx.Input().Wheel * step,
					m_CameraMinDistance, m_CameraMaxDistance);
			}
			if (hovered && ctx.Input().MouseClicked[0])
			{
				m_Orbiting = true;
				m_LastMouse = ctx.Input().MousePos;
			}
			if (m_Orbiting && ctx.Input().MouseDown[0] && !ctx.IsDoubleClicked(pixelView))
			{
				const glm::vec2 delta = ctx.Input().MousePos - m_LastMouse;
				m_LastMouse = ctx.Input().MousePos;
				ViewChrome::ApplyOrbitDrag(m_OrbitYaw, m_OrbitPitch, delta, kPitchLimit);
			}
			if (m_Orbiting && !ctx.Input().MouseDown[0])
				m_Orbiting = false;
			if (ctx.IsDoubleClicked(pixelView) || (hovered && ctx.WasKeyPressed(KeyCodes::F)))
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
			Wui::Label(ctx, { view.X + pad, view.Y + pad },
				Wui::Tr("panel.material.preview_unavailable", "Preview unavailable (RHI device not ready)"),
				theme.TextMuted, 12.0f);
		}
		const char* tabKeys[4] = { "mesh", "bg", "light", "display" };
		const std::vector<std::string> tabLabels {
			Wui::Tr("material.preview.tab.mesh", "Mesh"),
			Wui::Tr("material.preview.tab.bg", "Background"),
			Wui::Tr("material.preview.tab.light", "Lighting"),
			Wui::Tr("material.preview.tab.display", "Display") };
		const int activeTab = std::clamp(m_PreviewTab, 0, 3);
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
			node.Value = index == activeTab ? "true" : "false";
			node.Tooltip = Wui::Tr("panel.material.preview.tab.tooltip",
				"Preview settings are split into tabs: the preview scene never changes, "
				"only which options you are looking at.");
			node.Rect = { tabRect.X + tabWidth * static_cast<float>(index), tabRect.Y, tabWidth,
				tabRect.H };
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
		const Wui::WuiRect noteRect { card.X + pad, tabRect.Y + tabRect.H + gap, innerW,
			kPreviewNoteHeight };
		Wui::Label(ctx, { noteRect.X, noteRect.Y },
			EllipsizeToWidth(ctx, previewNote, noteRect.W, 11.0f), theme.TextDisabled, 11.0f);
		Wui::Tooltip(ctx, noteRect, previewNoteDoc);
		RegisterReadOnlyNode(Wui::HashId("material.preview.note"), previewNote, "preview-only",
			noteRect, previewNoteDoc);
		float rowY = noteRect.Y + noteRect.H + gap;
		{
			const std::vector<RowPlan> plans = previewPlans(activeTab);
			std::vector<const RowPlan*> refs;
			refs.reserve(plans.size());
			for (const RowPlan& plan : plans)
				refs.push_back(&plan);
			for (const std::vector<const RowPlan*>& line : BuildGridLines(refs, previewColumns))
			{
				float lineHeight = 0.0f;
				for (const RowPlan* plan : line)
					lineHeight = std::max(lineHeight, plan->Height);
				if (rowY + lineHeight > card.Y + cardH + 0.5f)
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
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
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
		return cardH;
	}

}
