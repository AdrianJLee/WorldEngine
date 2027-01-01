// Included by MaterialEditorPanel_Preview.cpp inside namespace World.
void MaterialEditorPanel::InvalidatePreviewComparison(bool both)
{
	m_BaseView.Dirty = true;
	m_BaseView.Orbiting = false;
	if (both)
	{
		// A new subject has different bounds. Keep independent lighting, but
		// discard distances that were computed for the previous geometry.
		m_ResetSubjectInput = true;
		m_CurrentView.Dirty = true;
		m_CurrentView.Orbiting = false;
		m_CurrentView.Camera.Distance = m_BaseView.Camera.Distance = 0.f;
		m_IndependentBase.Camera.Distance = m_IndependentCurrent.Camera.Distance = 0.f;
	}
	else
	{
		m_ResetReferenceInput = true;
		m_IndependentBase = {};
		m_BaseView.Camera = m_CurrentView.Camera;
		m_BaseLight = { m_PreviewLighting, m_LightIntensity, m_LightAzimuth, m_LightElevation };
	}
}

void MaterialEditorPanel::TogglePreviewLink()
{
	const PreviewLight current { m_PreviewLighting, m_LightIntensity, m_LightAzimuth, m_LightElevation };
	const auto setCurrent = [&](const PreviewCamera& camera, const PreviewLight& light)
	{
		m_CurrentView.Camera = camera;
		m_PreviewLighting = light.Preset;
		m_LightIntensity = light.Intensity;
		m_LightAzimuth = light.Azimuth;
		m_LightElevation = light.Elevation;
	};
	if (!m_LinkViews)
	{
		m_IndependentBase = { m_BaseView.Camera, m_BaseLight, true };
		m_IndependentCurrent = { m_CurrentView.Camera, current, true };
		if (m_BaseActive) setCurrent(m_BaseView.Camera, m_BaseLight);
		else
		{
			m_BaseView.Camera = m_CurrentView.Camera;
			m_BaseLight = current;
		}
	}
	else
	{
		// Initialize a new reference from the shared view before restoring the
		// other side. A save or rebind can invalidate the left snapshot alone.
		m_BaseView.Camera = m_IndependentBase.Valid ? m_IndependentBase.Camera : m_CurrentView.Camera;
		m_BaseLight = m_IndependentBase.Valid ? m_IndependentBase.Light : current;
		if (m_IndependentCurrent.Valid) setCurrent(m_IndependentCurrent.Camera, m_IndependentCurrent.Light);
	}
	m_ResetLinkedInput = true;
	m_LinkViews = !m_LinkViews;
}

void MaterialEditorPanel::ClosePreviewTools(Wui::WuiContext& ctx)
{
	if (m_ActivePreviewPopup) ctx.ClosePopup(m_ActivePreviewPopup);
	m_ActivePreviewPopup = 0;
	if (ctx.HasOpenPopup() && ctx.BindingScope() == ctx.KeyboardPanel())
		for (const char* key : { "material.preview.source", "material.preview.slot", "material.preview.clip" })
			ctx.ClosePopup(Wui::HashId(key));
	m_Orbiting = m_BaseView.Orbiting = m_CurrentView.Orbiting = false;
}

namespace
{
	// Menu items carry a stable command ID. An optional trial callback points
	// only at frame-local values, so leaving the overlay needs no rollback.
	struct StudioItem
	{
		const char* Id;
		std::string Label;
		bool Selected;
		std::function<void()> Commit;
		std::function<void()> Trial {};
		bool Enabled = true;
		std::string Hint {};
	};
	using StudioMenu = std::vector<StudioItem>;

	void StudioDropdown(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const std::string& owner,
		const Wui::WuiRect& anchor, const char* name, const char* icon, const std::string& label,
		const std::string& value, bool enabled, bool marked, const StudioMenu& items, Wui::WuiId& active,
		bool& keyNavigation, glm::vec2& pointer)
	{
		const auto id = Wui::HashId(name);
		const auto popup = DocumentPopupId(owner, name);
		const bool open = ctx.IsPopupOpen(popup);
		const bool keyboard = ctx.Focus() == id && !ctx.IsTextInputActive() &&
			(ctx.WasKeyPressed(KeyCodes::Down) || ctx.WasKeyPressed(KeyCodes::Enter) || ctx.WasKeyPressed(KeyCodes::Space));
		const auto tip = value.empty() ? label : label + " · " + value;
		const bool pressed = Wui::ToolbarCommand(ctx, id, anchor, icon, label, tip, theme, enabled, open || marked);
		auto& access = Wui::WuiAccessibility::Get();
		if (const auto* orig = access.Find(id))
		{
			auto node = *orig;
			node.Value = value;
			access.Register(node);
		}
		if (!enabled || (open && pressed))
		{
			if (open) ctx.ClosePopup(popup);
			return;
		}
		if (!open && (pressed || keyboard))
		{
			if (active && active != popup) ctx.ClosePopup(active);
			ctx.SetFocus(id);
			ctx.OpenPopup(popup);
			active = popup;
		}
		if (!ctx.IsPopupOpen(popup)) return;
		if (!open || pointer != ctx.Input().MousePos || ctx.Input().MouseClicked[0])
			keyNavigation = false;
		pointer = ctx.Input().MousePos;
		if ((!open && keyboard) || ctx.WasKeyPressed(KeyCodes::Tab)
			|| ctx.WasKeyTriggered(KeyCodes::Down) || ctx.WasKeyTriggered(KeyCodes::Up))
			keyNavigation = true;
		if (ctx.Tooltip() == tip) ctx.SetTooltip({});
		float width = 168.f;
		for (const auto& item : items)
			width = std::max(width, std::ceil(ctx.MeasureTextWidth(item.Label, theme.FontSizeBody) / 4.f) * 4.f + 48.f);
		width = std::min(width, std::max(80.f, ctx.ViewportSize().x - 2.f * theme.Pad));
		Wui::WuiRect panel;
		if (!Wui::BeginContextMenu(ctx, popup, {anchor.X, anchor.Y + anchor.H + theme.PadSmall},
			width, items.size(), &panel, theme)) return;
		const StudioItem *chosen = nullptr, *hover = nullptr, *focused = nullptr;
		// NavigateFocus has already advanced within an existing menu.
		// Only seed the very first keyboard-opened frame here.
		if (keyboard && !open)
		{
			const auto first = std::find_if(items.begin(), items.end(), [](const auto& item){ return item.Enabled; });
			if (first != items.end()) ctx.SetFocus(Wui::HashId(first->Id));
		}
		for (const auto& item : items)
		{
			const auto line = Wui::ContextMenuNextItem(ctx, theme.ControlHeight);
			const auto leaf = Wui::HashId(item.Id);
			if (Wui::MenuCommand(ctx, leaf, line, item.Label, theme, item.Selected ? "checked" : "", {}, item.Enabled) && open)
				chosen = &item;
			if (item.Enabled && ctx.IsHovered(line)) hover = &item;
			if (item.Enabled && ctx.Focus() == leaf) focused = &item;
			if (!item.Hint.empty()) Wui::Tooltip(ctx, line, item.Hint);
		}
		const bool cancel = ctx.WasKeyPressed(KeyCodes::Escape);
		if (chosen || cancel)
		{
			ctx.ClosePopup(popup);
			ctx.SetFocus(id);
		}
		Wui::EndAutoPopup(ctx, popup, theme);
		if (chosen && !cancel) chosen->Commit();
		else if (ctx.IsPopupOpen(popup))
		{
			const auto* sample = keyNavigation ? focused : hover;
			if (sample && sample->Trial) sample->Trial();
		}
		if (!ctx.IsPopupOpen(popup) && active == popup) active = 0;
	}
}

// All commands act on observation state only. Trial values are consumed by the
// two render calls in DrawPreview; settings and document commands see commits.
float MaterialEditorPanel::DrawStudioTools(Wui::WuiContext& ctx, const Wui::WuiRect& row, PanelHost& host,
	bool scene, bool many, int& trialLight, int& trialDisplay, int& trialBackground)
{
	const auto& theme = host.Theme();
	const float h = theme.ControlHeight, gap = theme.PadSmall, pitch = h + gap;
	const bool inlinePage = m_ShaderMode || m_MaterialLayout == 2;
	const bool primitive = m_PreviewModel.Path.empty();
	const bool base = m_ComparePreview && !m_LinkViews && m_BaseActive;
	auto& preset = base ? m_BaseLight.Preset : m_PreviewLighting;
	const auto tuneLabel = Wui::Tr("panel.material.tab.preview_settings", "Preview settings");
	const auto tune = [&] {
		if (inlinePage) m_PreviewInlineSettings = true;
		else m_MaterialInspectorPage = 1;
		m_PreviewLightExpanded = true;
		m_OptionsScroll = 0.f;
	};
	const auto frameLabel = Wui::Tr("panel.material.studio.frame", "Frame subject");
	const auto frame = [&] {
		FramePreview(base ? m_BaseView : m_CurrentView);
		if (m_LinkViews) m_BaseView.Camera = m_CurrentView.Camera;
	};
	const auto frameTip = frameLabel + " (F)";
	const auto meshLabel = Wui::Tr("material.prop.preview.mesh", "Shape");
	const auto displayLabel = Wui::Tr("panel.material.studio.display", "Display mode");
	const auto lightingLabel = Wui::Tr("material.prop.preview.light", "Lighting");
	const auto bgLabel = Wui::Tr("material.prop.preview.bg", "Background");
	const bool lit = m_PreviewDisplay == PreviewDisplay::Lit;
	const auto diag = Wui::Tr("panel.material.tune.diagnostic", "Lighting is inactive while inspecting a channel.");
	const auto chooseShape = [&](PreviewMesh mesh) {
		if (mesh == m_PreviewMesh) return;
		m_PreviewMesh = mesh;
		InvalidatePreviewComparison(true);
		FramePreview();
	};
	const StudioMenu shapes {
		{ "material.preview.mesh.sphere", Wui::Tr("material.mesh.sphere", "Sphere"), m_PreviewMesh == PreviewMesh::Sphere,
			[&]{ chooseShape(PreviewMesh::Sphere); } },
		{ "material.preview.mesh.cube", Wui::Tr("material.mesh.cube", "Cube"), m_PreviewMesh == PreviewMesh::Cube,
			[&]{ chooseShape(PreviewMesh::Cube); } },
		{ "material.preview.mesh.plane", Wui::Tr("material.mesh.plane", "Plane"), m_PreviewMesh == PreviewMesh::Plane,
			[&]{ chooseShape(PreviewMesh::Plane); } }
	};
	const StudioMenu lights {
		{ "material.preview.lighting.three", Wui::Tr("material.light.three_point", "Three-point"),
			preset == PreviewLighting::ThreePoint, [&]{ preset = PreviewLighting::ThreePoint; }, [&]{ trialLight = 0; }, lit, lit ? "" : diag },
		{ "material.preview.lighting.single", Wui::Tr("material.light.single", "Single directional"),
			preset == PreviewLighting::Single, [&]{ preset = PreviewLighting::Single; }, [&]{ trialLight = 1; }, lit, lit ? "" : diag },
		{ "material.preview.lighting.tune", Wui::Tr("panel.material.studio.tune", "Adjust lighting…"), false, tune }
	};
	const StudioMenu backgrounds {
		{ "material.preview.background.solid", Wui::Tr("material.bg.solid", "Solid"), m_PreviewBackground == PreviewBackground::Solid,
			[&]{ m_PreviewBackground = PreviewBackground::Solid; }, [&]{ trialBackground = 0; } },
		{ "material.preview.background.gradient", Wui::Tr("material.bg.gradient", "Gradient"), m_PreviewBackground == PreviewBackground::Gradient,
			[&]{ m_PreviewBackground = PreviewBackground::Gradient; }, [&]{ trialBackground = 1; } }
	};
	StudioMenu display {
		{ "material.preview.display.lit", Wui::Tr("panel.material.studio.lit", "Full shading"), lit,
			[&]{ m_PreviewDisplay = PreviewDisplay::Lit; }, [&]{ trialDisplay = 0; } },
		{ "material.preview.display.base_color", Wui::Tr("panel.material.studio.base", "Base color only"),
			m_PreviewDisplay == PreviewDisplay::BaseColor, [&]{ m_PreviewDisplay = PreviewDisplay::BaseColor; }, [&]{ trialDisplay = 1; } },
		{ "material.preview.display.emissive", Wui::Tr("panel.material.studio.emission", "Emission only"),
			m_PreviewDisplay == PreviewDisplay::Emissive, [&]{ m_PreviewDisplay = PreviewDisplay::Emissive; }, [&]{ trialDisplay = 2; } }
	};
	if (primitive)
	{
		display.push_back({ "material.preview.wireframe", Wui::Tr("material.prop.preview.wireframe", "Wireframe"),
			m_ShowWireframe, [&]{ m_ShowWireframe = !m_ShowWireframe; } });
		display.push_back({ "material.preview.normals", Wui::Tr("material.prop.preview.normals", "Normals"),
			m_ShowNormals, [&]{ m_ShowNormals = !m_ShowNormals; } });
		display.push_back({ "material.preview.uvchecker", Wui::Tr("material.prop.preview.uvchecker", "UV checker"),
			m_ShowUvChecker && lit, [&]{ m_ShowUvChecker = !m_ShowUvChecker; }, {}, lit,
			lit ? "" : Wui::Tr("panel.material.studio.checker", "Return to full shading to use the UV checker.") });
	}
	const float sceneWidth = scene ? (many ? std::min(96.f, row.W * .36f) : h) + gap : 0.f;
	const float minSource = m_ShaderMode ? 0.f : 116.f + gap;
	const bool secondRow = minSource + sceneWidth + 3.f * pitch > row.W + gap;
	const float toolSpace = row.W - (secondRow ? 0.f : minSource + sceneWidth);
	const int slots = std::max(1, static_cast<int>((toolSpace + gap) / pitch));
	// Budget the geometry slot even for project models, so that changing
	// the source cannot make the common tools slide across the viewport.
	const int count = 4 + int(primitive) + int(inlinePage);
	const bool fold = slots < count;
	const int direct = fold ? slots - 1 : count;
	const float buttonWidth = std::min(slots, 5 + int(inlinePage)) * pitch - gap;
	const unsigned mask = unsigned(direct) | (unsigned(primitive) << 5) | (unsigned(secondRow) << 6)
		| (unsigned(scene) << 7) | (unsigned(many) << 8) | (unsigned(inlinePage) << 9);
	if (m_PreviewToolMask != mask)
	{
		if (m_PreviewToolMask) ClosePreviewTools(ctx);
		m_PreviewToolMask = mask;
	}
	const float sourceRoom = row.W - sceneWidth - (secondRow ? 0.f : buttonWidth + gap);
	const float sourceW = Wui::SelectorWidth(Wui::SelectorUse::PreviewModel, sourceRoom - pitch) + std::min(pitch, std::max(0.f, sourceRoom));
	if (!m_ShaderMode)
	{
		DrawPreviewSource(ctx, { row.X, row.Y, std::max(1.f, sourceW), h }, theme);
		if (scene)
			DrawScenePreviewToggle(ctx, { row.X + sourceW + (secondRow ? 0.f : (direct + int(fold)) * pitch) + gap, row.Y, sceneWidth - gap, h }, host);
		else CloseLevelMenu(ctx);
	}
	float x = row.X + (m_ShaderMode || secondRow ? 0.f : sourceW + gap);
	const float y = row.Y + (secondRow ? pitch : 0.f);
	const auto next = [&]{
		const Wui::WuiRect r { x,y,h,h };
		x += pitch;
		NoteFocusOwningRect(r);
		return r;
	};
	StudioMenu overflow;
	int index = 0;
	const auto dropdown = [&](const char* id, const char* glyph, const std::string& label, const std::string& value,
		bool enabled, bool marked, const StudioMenu& items)
	{
		if (index++ < direct)
			StudioDropdown(ctx, theme, ViewId(), next(), id, glyph, label, value, enabled, marked, items, m_ActivePreviewPopup, m_StudioKeyNavigation, m_StudioPointer);
		else overflow.insert(overflow.end(), items.begin(), items.end());
	};
	const auto tool = [&](const char* id, const char* glyph, const std::string& label, const std::string& hint,
		bool on, const std::function<void()>& action)
	{
		if (index++ < direct)
		{
			if (Wui::ToolbarCommand(ctx, Wui::HashId(id), next(), glyph, label, hint, theme, true, on)) action();
		}
		else overflow.push_back({ id, label, on, action });
	};
	dropdown("material.preview.display", "preview", displayLabel, display[int(m_PreviewDisplay)].Label, true,
		!lit || (primitive && (m_ShowWireframe || m_ShowNormals || m_ShowUvChecker)), display);
	dropdown("material.preview.lighting", "sun", lightingLabel, lit ? lights[int(preset)].Label : diag,
		lit, preset == PreviewLighting::Single, lights);
	dropdown("material.preview.background", "backdrop", bgLabel, backgrounds[int(m_PreviewBackground)].Label,
		true, m_PreviewBackground == PreviewBackground::Gradient, backgrounds);
	if (inlinePage)
		tool("material.preview.settings", "tune", tuneLabel, tuneLabel, m_PreviewInlineSettings, [&]{
			m_PreviewInlineSettings = !m_PreviewInlineSettings;
		});
	tool("material.preview.frame", "locate", frameLabel, frameTip, false, frame);
	if (primitive)
		dropdown("material.preview.mesh", m_PreviewMesh == PreviewMesh::Sphere ? "sphere" : m_PreviewMesh == PreviewMesh::Cube ? "scene" : "plane",
			meshLabel, shapes[int(m_PreviewMesh)].Label, true, false, shapes);
	if (fold)
		StudioDropdown(ctx, theme, ViewId(), next(), "material.preview.more", "more",
			Wui::Tr("panel.material.studio.more", "More preview tools"), {}, true, false, overflow, m_ActivePreviewPopup, m_StudioKeyNavigation, m_StudioPointer);
	return secondRow ? pitch * 2.f : pitch;
}
