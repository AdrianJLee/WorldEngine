#include "MaterialEditorPanel_Internal.h"
#include "WUI/Common/PanelTargets.h"
#include "World/Renderer/AnimationSystem.h"

#include <limits>

namespace World
{

using namespace MaterialEditorPanelDetail;

#include "MaterialEditorPanel_ModelPreview.inl"
#include "MaterialEditorPanel_PreviewTools.inl"
#include "MaterialEditorPanel_PreviewSettings.inl"

void MaterialEditorPanel::DrawPreviewImage(Wui::WuiContext& ctx, const Wui::WuiRect& view,
	PanelHost& host, PreviewView& state, const Ref<Material>& material, const PreviewLight& light,
	const std::string& label)
{
	const auto& theme = host.Theme();
	const bool primary = &state == &m_CurrentView;
	if (!ctx.ClipAllows(view) && (!primary || m_PendingPreviewCapture.empty())) return;
	const char* name = primary ? "material.preview" : "material.preview.base";
	const auto id = Wui::HashId(name);
	const auto subId = [name](const char* suffix) { return Wui::HashId((std::string(name) + suffix).c_str()); };
	const auto& camera = state.Camera;
	const auto hint = Wui::Tr("panel.material.preview.hint", "Drag = orbit, wheel = zoom, double-click or F = frame");
	const uint64_t texture = RenderPreview(state, material, light);
	const Wui::ClipScope imageClip(ctx, view);
	const bool focused = ctx.Focus() == id;
	const bool active = m_ComparePreview && m_BaseActive != primary;
	std::string error;
	if (!texture)
	{
		error = !m_PreviewModel.Error.empty() ? m_PreviewModel.Error
			: !m_PreviewModel.Path.empty() && !m_PreviewModel.MeshAsset
				? Wui::Tr("panel.material.preview.loading", "Loading model…")
				: Wui::Tr("panel.material.preview_unavailable", "Preview unavailable (RHI device not ready)");
		Wui::LiteralLabel(ctx, { view.X + theme.PadSmall, view.Y + theme.PadSmall,
			std::max(0.0f, view.W - theme.Pad), theme.ControlHeight },
			EllipsizeToWidth(ctx, error, view.W - theme.Pad, theme.FontSizeSmall), theme.TextMuted, theme.FontSizeSmall);
		Wui::Tooltip(ctx, view, error);
	}
	else
	{
		// A rendered material is already shaded. Never multiply it by the
		// current editor theme's foreground color.
		Wui::Icon(ctx, view, texture, ViewChrome::kPreviewImageUv, Wui::WuiColor{}, theme);
		if (focused || active)
			Wui::HighlightOutline(ctx, view, focused ? theme.FocusRing : theme.Accent, theme.Radius, 1.0f);
		if (ctx.IsHovered(view))
			ctx.SetCursor(state.Orbiting ? Wui::WuiCursor::Hand : Wui::WuiCursor::Arrow);
		if (view.W >= 220.0f && view.H >= 220.0f)
		{
			glm::vec3 right {}, up {};
			ViewChrome::OrbitBasis(camera.Yaw, camera.Pitch, &right, &up, nullptr);
			const auto axes = ViewChrome::DrawAxisIndicator(ctx, view, right, up);
			ViewChrome::RegisterAxisNode(axes, primary ? "material.axis" : "material.axis.base",
				Wui::Tr("panel.material.axis", "Preview axes"),
				ViewChrome::AxisReadout(glm::degrees(camera.Yaw), glm::degrees(camera.Pitch), false),
				Wui::Tr("panel.material.axis.tooltip", "World axes drawn in the preview's corner: X red, Y green, Z blue. "
					"They follow the preview camera; yaw/pitch of that camera are in the value."));
		}
		Wui::Tooltip(ctx, view, hint);
	}
	if (state.SubmitFailed)
		error = Wui::Tr("panel.material.preview.draw_error", "Some model parts could not be rendered");
	else if (m_PreviewModel.Slot == -2)
		error = Wui::Tr("panel.material.preview.rebind", "Model changed. Choose a slot again.");
	const auto key = material ? material->SurfaceKey() : std::string();
	const auto version = MaterialSurfaceRuntime::PublishedVersion(key);
	const auto surface = m_PreviewSurfaces.find(key);
	std::string shaderStatus, detail;
	if (surface != m_PreviewSurfaces.end())
	{
		const auto& job = surface->second;
		if (!job.Error.empty())
		{
			shaderStatus = version ? Wui::Tr("panel.material.preview.last_good", "Failed · last good")
				: Wui::Tr("panel.material.preview.fallback", "Failed · built-in");
			detail = job.Error;
		}
		else if (job.Job.valid() || !job.Checked)
			shaderStatus = Wui::Tr("panel.material.preview.compiling", "Compiling…");
		else
			shaderStatus = Wui::Tr("panel.material.preview.installed", "Installed") + " v" + std::to_string(version);
	}
	if (!error.empty() || !shaderStatus.empty())
	{
		const Wui::WuiRect message { view.X + theme.PadSmall, view.Y + view.H - theme.ControlHeight,
			view.W - 2.0f * theme.PadSmall, theme.ControlHeight };
		const auto summary = !error.empty() ? error : shaderStatus;
		if (texture)
			Wui::LiteralLabel(ctx, message, EllipsizeToWidth(ctx, summary, message.W, theme.FontSizeCaption),
				!error.empty() || !detail.empty() ? theme.Warning : theme.TextBright, theme.FontSizeCaption);
		Wui::Tooltip(ctx, message, detail.empty() ? summary : summary + "\n" + detail);
		RegisterReadOnlyNode(subId(".status"), label, summary, message, detail);
	}
	if (!Wui::WuiAccessibility::Get().Enabled()) return;
	Wui::WuiAccessNode image;
	image.Id = id;
	image.Window = Wui::WuiAccessibility::Get().CurrentWindow();
	image.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
	image.Kind = "image";
	image.Label = label;
	image.Value = texture ? Wui::Tr("panel.material.preview.of", "preview of ") + m_Path + " ("
		+ std::to_string(state.TargetW) + "x" + std::to_string(state.TargetH) + ")" : error;
	image.Tooltip = hint;
	image.Rect = view;
	image.Enabled = texture != 0;
	image.Interactive = texture != 0;
	image.Focused = focused;
	image.Visible = true;
	Wui::WuiAccessibility::Get().Register(image);
	uint64_t submitted = 0;
	for (const auto& frame : state.Gpu.Frames)
		if (frame.Submitted != UINT64_MAX) submitted = std::max(submitted, frame.Submitted);
	char target[256] {};
	std::snprintf(target, sizeof(target),
		"target=%ux%u view=%.0fx%.0f uiScale=%.2f renderScale=%.2f (echo only) texture=%llu msaa=%u submitted=%llu",
		state.TargetW, state.TargetH, static_cast<double>(view.W), static_cast<double>(view.H),
		static_cast<double>(Wui::UiScale()), static_cast<double>(RenderSettings::RenderScale()),
		static_cast<unsigned long long>(texture), state.Gpu.Samples, static_cast<unsigned long long>(submitted));
	RegisterReadOnlyNode(subId(".target"), Wui::Tr("panel.material.preview.target", "Preview render target"), target,
		{ view.X, view.Y, view.W, 16.0f }, Wui::Tr("material.prop.preview.target.doc",
			"Preview render target = preview rect in physical pixels, long side clamped to [128, 2048]. "
			"Independent of rendering.render_scale."));
	char reading[320] {};
	std::snprintf(reading, sizeof(reading),
		"yaw=%.3f pitch=%.3f pitchLimitDeg=89 dist=%.5f minDist=%.5f maxDist=%.5f mesh=%d focusDist=%.5f light=%d intensity=%.3f azimuth=%.2f elevation=%.2f display=%d background=%d",
		camera.Yaw, camera.Pitch, camera.Distance, camera.Minimum, camera.Maximum,
		m_PreviewModel.MeshAsset ? 3 : static_cast<int>(m_PreviewMesh), camera.FocusDistance,
		static_cast<int>(light.Preset), light.Intensity, light.Azimuth, light.Elevation, int(m_PreviewDisplay), int(m_PreviewBackground));
	RegisterReadOnlyNode(subId(".camera"), Wui::Tr("panel.material.preview.camera", "Preview camera"), reading,
		{ view.X, view.Y + 16.0f, view.W, 16.0f }, hint);
	if (const auto& mesh = m_PreviewModel.MeshAsset)
	{
		const auto& model = m_PreviewModel;
		const auto info = model.Path + " slots=" + std::to_string(mesh->GetMaterialSlots().size())
			+ " selected=" + std::to_string(model.Slot) + " parts=" + std::to_string(model.Parts.size())
			+ " skinned=" + std::to_string(mesh->GetVertexLayoutId() == Mesh::kVertexLayoutSkinned)
			+ " clip=" + std::to_string(model.Clip) + " complete=" + std::to_string(!state.SubmitFailed);
		RegisterReadOnlyNode(subId(".model"), label, info, { view.X, view.Y + 32.0f, view.W, 16.0f }, info);
	}
}

float MaterialEditorPanel::DrawPreview(Wui::WuiContext& ctx, const Wui::WuiRect& bounds, PanelHost& host)
{
	const auto& theme = host.Theme();
	const float pad = theme.Pad, gap = theme.PadSmall, controlH = theme.ControlHeight;
	auto rect = bounds;
	if (rect.W <= 2.0f * pad || rect.H <= 0.0f) return 0.0f;
	const auto selected = host.GetSelectedEntity();
	const bool showScene = !m_ShaderMode && (m_LevelPreview || IsLocalMaterial() || (selected.IsValid()
		&& (selected.HasComponent<MeshRendererComponent>() || selected.HasComponent<SkinnedMeshRendererComponent>())));
	const bool sceneHeader = !m_ShaderMode && m_LevelPreview;
	if (sceneHeader)
	{
		const float stopW = std::min(rect.W, controlH + gap);
		DrawScenePreviewToggle(ctx, {rect.X + rect.W - stopW, rect.Y, stopW, controlH}, host);
		const Wui::WuiRect label {rect.X + gap, rect.Y, std::max(0.f, rect.W - stopW - pad), controlH};
		if (m_LevelPreview)
			Wui::LiteralLabel(ctx, label, m_LevelTarget.Label(), theme.TextMuted, theme.FontSizeSmall);
		rect.Y += controlH + gap;
		rect.H = std::max(0.f, rect.H - controlH - gap);
	}
	if (!m_ShaderMode && DrawLevelPreview(ctx, rect, host))
	{
		if (m_CurrentView.Gpu.Device) ReleaseGpuResources(m_CurrentView, true);
		if (m_BaseView.Gpu.Device) ReleaseGpuResources(m_BaseView, true);
		m_Orbiting = m_CurrentView.Orbiting = m_BaseView.Orbiting = false;
		return bounds.H;
	}
	const bool studio = !m_ShaderMode;
	if (studio)
		UpdatePreviewModel();
	else if (!m_PreviewModel.Path.empty())
		SetPreviewModel({});
	const bool sceneButton = showScene && !sceneHeader;
	const bool many = sceneButton && !IsLocalMaterial() && (Editor::EnumerateSlots(selected, false).size()
		+ Editor::EnumerateSlots(selected, true).size() > 1);
	const Wui::ClipScope clip(ctx, rect);
	Wui::PanelBackground(ctx, rect, theme.ContentBg, theme.Radius);
	Wui::HighlightOutline(ctx, rect, theme.BorderStrong, theme.Radius, 1.0f);
	const float innerW = rect.W - 2.f * pad;
	if (innerW < controlH || rect.H < controlH) { ClosePreviewTools(ctx); return bounds.H; }
	int trialLight = -1, trialDisplay = -1, trialBackground = -1;
	const Wui::WuiRect tools { rect.X + pad, rect.Y + pad, innerW, controlH };
	const float toolbarH = DrawStudioTools(ctx, tools, host, sceneButton, many, trialLight, trialDisplay, trialBackground);
	const bool compare = studio && m_ComparePreview;
	const auto baseLabel = IsLocalMaterial() ? Wui::Tr("panel.material.preview.base", "Base")
		: Wui::Tr("panel.material.preview.saved", "Saved");
	const auto currentLabel = compare ? Wui::Tr("panel.material.preview.current", "Current")
		: Wui::Tr("panel.material.preview", "Preview");
	float top = tools.Y + toolbarH;
	if (compare)
	{
		const float linkWidth = std::min(innerW * .36f, 80.f);
		const float headingW = std::max(0.f, (innerW - linkWidth) * .5f - gap);
		const Wui::WuiRect link { tools.X + headingW + gap, top, linkWidth, controlH };
		const auto linkLabel = m_LinkViews ? Wui::Tr("panel.material.preview.linked", "Linked")
			: Wui::Tr("panel.material.preview.link", "Link");
		NoteFocusOwningRect(link);
		if (Wui::ButtonEx(ctx, Wui::HashId("material.preview.link"), link, linkLabel, theme, true,
			m_LinkViews, Wui::Tr("panel.material.preview.link_hint",
				"Link views from the active side. Unlink to restore each camera and light.")))
			TogglePreviewLink();
		const auto heading = [&](bool left, const std::string& title)
		{
			const Wui::WuiRect area { left ? tools.X : link.X + linkWidth + gap, top, headingW, controlH };
			NoteFocusOwningRect(area);
			if (Wui::ButtonEx(ctx, Wui::HashId(left ? "material.preview.side.base" : "material.preview.side.current"),
				area, EllipsizeToWidth(ctx, title, std::max(0.f, headingW - pad), theme.FontSizeBody), theme,
				true, false, title, m_BaseActive == left ? Wui::ButtonTone::Action : Wui::ButtonTone::Muted))
				m_BaseActive = left;
		};
		heading(true, baseLabel);
		heading(false, currentLabel);
		top += controlH + gap;
		m_PreviewSingleSide = innerW < 2.f * 152.f + gap + (m_PreviewSingleSide ? 16.f : 0.f);
	}
	const bool pair = compare && !m_PreviewSingleSide;
	const bool showBase = compare && (pair || m_BaseActive);
	const bool showCurrent = !compare || pair || !m_BaseActive;
	float height = rect.Y + rect.H - pad - top;
	const bool inlinePage = (m_ShaderMode || m_MaterialLayout == 2) && m_PreviewInlineSettings;
	const bool canSplit = height >= kPreviewImageMinSide + 4.f * controlH + gap;
	// A short window normally devotes the whole page to the settings. Let a
	// menu trial temporarily reveal the subject without toggling the page.
	const bool revealTrial = inlinePage && !canSplit && (trialLight >= 0 || trialDisplay >= 0 || trialBackground >= 0);
	if (inlinePage && !revealTrial)
	{
		const float imageH = canSplit ? std::max(kPreviewImageMinSide, std::floor(height * .45f)) : 0.f;
		const float settingsTop = top + (imageH > 0.f ? imageH + gap : 0.f);
		DrawPreviewSettings(ctx, {tools.X, settingsTop, innerW, rect.Y + rect.H - settingsTop - gap}, host);
		height = imageH;
	}
	const auto previewNoteDoc = Wui::Tr("panel.material.preview.note.tooltip",
		"These settings affect the preview only. They are not saved to the material.");
	RegisterReadOnlyNode(Wui::HashId("material.preview.zone"), Wui::Tr("panel.material.preview.zone","Preview"),
		"preview-only", rect, previewNoteDoc, "group");
	if (height < 1.f) return bounds.H;
	const float side = std::min(height, pair ? (innerW - gap) * .5f : innerW);
	const float left = revealTrial && !pair ? tools.X : tools.X + (innerW - (pair ? 2.f * side + gap : side)) * .5f;
	const float scale = std::max(.01f, Wui::UiScale());
	const auto snap = [scale](float value) { return std::round(value * scale) / scale; };
	const Wui::WuiRect base { snap(left), snap(top + (height - side) * .5f), snap(side), snap(side) };
	const Wui::WuiRect view { snap(left + (pair ? side + gap : 0.f)), base.Y, base.W, base.H };
	if (m_PreviewDirty)
	{
		m_CurrentView.Dirty = m_BaseView.Dirty = true;
		m_PreviewDirty = false;
	}
	const auto interact = [&](PreviewView& state, const Wui::WuiRect& area, bool isBase)
	{
		UpdatePreviewTargetSize(state, area);
		if (state.Camera.Distance <= 0.0f)
			FramePreview(state);
		if (!m_PreviewModel.Path.empty() && !m_PreviewModel.MeshAsset) return;
		const auto id = Wui::HashId(isBase ? "material.preview.base" : "material.preview");
		const auto& input = ctx.Input();
		const bool hovered = ctx.IsHovered(area) && !ctx.HasOpenPopup();
		ctx.RegisterFocusable(id, area);
		NoteFocusOwningRect(area);
		const auto orbit = ctx.RouteDragTarget(id, area, "image", !HasPanelModal(),
			PanelTargets::Id(m_PanelId) ^ m_ModelRequest);
		const bool draggingOther = isBase ? m_CurrentView.Orbiting : m_BaseView.Orbiting;
		const bool editingText = ctx.IsTextInputActive() || Wui::WuiTextFocus::Get().BlocksShortcuts();
		const bool wheel = !editingText && (state.Orbiting || (hovered && !draggingOther && !input.MouseDown[0]))
			&& input.Wheel != 0.f && !HasPanelModal() && !ctx.HasOpenPopup();
		const float wheelDelta = input.Wheel;
		if (wheel) ctx.Input().Wheel = 0.f;
		if (orbit.Pressed || wheel)
		{
			m_BaseActive = isBase;
			ctx.SetFocus(id);
		}
		auto& camera = state.Camera;
		if (wheel)
			camera.Distance = std::clamp(camera.Distance * std::pow(0.9f, wheelDelta), camera.Minimum, camera.Maximum);
		if (orbit.Pressed)
		{
			state.Orbiting = !orbit.DoubleClicked;
			state.LastMouse = orbit.PressPosition;
		}
		if (state.Orbiting && PanelTargets::Tracking(orbit))
		{
			const auto position = PanelTargets::Position(orbit, ctx);
			ViewChrome::ApplyOrbitDrag(camera.Yaw, camera.Pitch, position - state.LastMouse, kPitchLimit);
			state.LastMouse = position;
		}
		if (!orbit.Held || orbit.Cancelled) state.Orbiting = false;
		const bool shortcut = (ctx.Focus() == id || (ctx.Focus() == 0 && hovered))
			&& !input.Ctrl && !input.Shift && !input.Alt && !editingText && !HasPanelModal() && !ctx.HasOpenPopup()
			&& ctx.WasKeyPressed(KeyCodes::F);
		if ((orbit.Activated && orbit.DoubleClicked) || shortcut)
		{
			m_BaseActive = isBase;
			FramePreview(state);
		}
	};
	if (showBase) interact(m_BaseView, base, true);
	else m_BaseView.Orbiting = false;
	if (showCurrent) interact(m_CurrentView, view, false);
	else m_CurrentView.Orbiting = false;
	m_Orbiting = m_CurrentView.Orbiting || m_BaseView.Orbiting;
	PreviewLight primaryLight { m_PreviewLighting, m_LightIntensity, m_LightAzimuth, m_LightElevation };
	if (compare && m_LinkViews)
	{
		if (m_BaseActive) m_CurrentView.Camera = m_BaseView.Camera;
		else m_BaseView.Camera = m_CurrentView.Camera;
		m_BaseLight = primaryLight;
	}
	PreviewLight referenceLight = m_BaseLight;
	if (trialLight >= 0)
	{
		if (!compare || m_LinkViews || !m_BaseActive) primaryLight.Preset = static_cast<PreviewLighting>(trialLight);
		if (compare && (m_LinkViews || m_BaseActive)) referenceLight.Preset = static_cast<PreviewLighting>(trialLight);
	}
	const auto committedDisplay = m_PreviewDisplay;
	const auto committedBackground = m_PreviewBackground;
	if (trialDisplay >= 0) m_PreviewDisplay = static_cast<PreviewDisplay>(trialDisplay);
	if (trialBackground >= 0) m_PreviewBackground = static_cast<PreviewBackground>(trialBackground);
	if (showBase)
		DrawPreviewImage(ctx, base, host, m_BaseView, IsLocalMaterial() ? LocalBaseMaterial() : SavedMaterial(),
			referenceLight, baseLabel);
	if (showCurrent)
		DrawPreviewImage(ctx, view, host, m_CurrentView, m_ShaderMode ? m_Material : PreviewMaterial(),
			primaryLight, currentLabel);
	m_PreviewDisplay = committedDisplay;
	m_PreviewBackground = committedBackground;
	return bounds.H;
}

}
