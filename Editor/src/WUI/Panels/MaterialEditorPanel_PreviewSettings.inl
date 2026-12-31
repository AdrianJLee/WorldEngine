// Included in namespace World by MaterialEditorPanel_Preview.cpp.
namespace
{
	constexpr float kPreviewAzimuthLimit = 180.f;
	constexpr float kPreviewElevationLimit = 85.f;

	bool PreviewLightPad(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& area,
		const Wui::WuiTheme& theme, float& azimuth, float& elevation)
	{
		const auto label = Wui::Tr("panel.material.tune.aim", "Key light direction");
		const auto tip = Wui::Tr("panel.material.tune.aim_doc",
			"Drag the sun to aim the key light. Arrow keys move by 1°, Shift by 0.1° and Ctrl by 10°.");
		const float radius = theme.ControlHeight * .5f;
		const glm::vec2 center { area.X + area.W * .5f, area.Y + area.H * .5f };
		const glm::vec2 travel { std::max(1.f, area.W * .5f - radius - theme.PadSmall),
			std::max(1.f, area.H * .5f - radius - theme.PadSmall) };
		const auto drag = ctx.RouteDragTarget(id, area, "drag", true);
		ctx.RegisterFocusable(id, area);
		if (drag.Pressed) ctx.SetFocus(id);
		const bool focus = ctx.Focus() == id;
		const bool hover = ctx.IsHovered(area);
		const float oldAzimuth = azimuth, oldElevation = elevation;
		if (PanelTargets::Tracking(drag))
		{
			const auto p = (PanelTargets::Position(drag, ctx) - center) / travel;
			azimuth = std::clamp(p.x, -1.f, 1.f) * kPreviewAzimuthLimit;
			elevation = std::clamp(-p.y, -1.f, 1.f) * kPreviewElevationLimit;
			if (drag.Held) ctx.SetTextInputActive(true);
		}
		else if (focus && ctx.ClipAllows(area) && !ctx.HasOpenPopup() && !ctx.IsTextInputActive()
			&& !Wui::WuiTextFocus::Get().BlocksShortcuts())
		{
			const float step = ctx.Input().Shift ? .1f : ctx.Input().Ctrl ? 10.f : 1.f;
			const int x = int(ctx.WasKeyTriggered(KeyCodes::Right)) - int(ctx.WasKeyTriggered(KeyCodes::Left));
			const int y = int(ctx.WasKeyTriggered(KeyCodes::Up)) - int(ctx.WasKeyTriggered(KeyCodes::Down));
			azimuth = std::clamp(azimuth + x * step, -kPreviewAzimuthLimit, kPreviewAzimuthLimit);
			elevation = std::clamp(elevation + y * step, -kPreviewElevationLimit, kPreviewElevationLimit);
		}

		Wui::PanelBackground(ctx, area, theme.CardBg, theme.Radius);
		Wui::HighlightOutline(ctx, area, hover || drag.Held ? theme.Accent : theme.BorderStrong, theme.Radius, 1.f);
		const glm::vec2 sun = center + travel * glm::vec2(azimuth / kPreviewAzimuthLimit,
			-elevation / kPreviewElevationLimit);
		for (int i = -3; i <= 3; ++i)
		{
			const float x = center.x + travel.x * (.25f * i);
			Wui::LineSegment(ctx, { x, area.Y + theme.PadSmall }, { x, area.Y + area.H - theme.PadSmall },
				i == 0 ? theme.BorderStrong : theme.Border);
		}
		for (int i = -1; i <= 1; ++i)
		{
			const float y = center.y + travel.y * (.5f * i);
			Wui::LineSegment(ctx, { area.X + theme.PadSmall, y }, { area.X + area.W - theme.PadSmall, y },
				i == 0 ? theme.BorderStrong : theme.Border);
		}
		Wui::LineSegment(ctx, center, sun, theme.Warning);
		const Wui::WuiRect disc { sun.x - radius, sun.y - radius, radius * 2.f, radius * 2.f };
		Wui::PanelBackground(ctx, disc, theme.Warning, radius);
		if (hover || drag.Held)
			Wui::HighlightOutline(ctx, disc, drag.Held ? theme.TextBright : theme.Accent, radius, 2.f);
		const float core = radius * .27f;
		Wui::HighlightOutline(ctx, { sun.x - core, sun.y - core, 2.f * core, 2.f * core },
			theme.ContentBg, core, 1.5f);
		for (int i = 0; i < 8; ++i)
		{
			const float angle = glm::radians(45.f * i);
			const glm::vec2 ray = glm::vec2(std::cos(angle), std::sin(angle)) * radius;
			Wui::LineSegment(ctx, sun + .47f * ray, sun + .72f * ray, theme.ContentBg, 1.5f);
		}
		if (hover || drag.Held) ctx.SetCursor(Wui::WuiCursor::Hand);
		Wui::DrawFocusRing(ctx, area, id, theme);
		if (!drag.Held) Wui::Tooltip(ctx, area, tip);
		auto& tree = Wui::WuiAccessibility::Get();
		if (tree.Enabled())
		{
			char value[80] {};
			std::snprintf(value, sizeof(value), "azimuth=%.2f elevation=%.2f", azimuth, elevation);
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Kind = "drag";
			node.Label = label;
			node.Tooltip = tip;
			node.Value = value;
			node.Rect = area;
			node.Focused = focus;
			tree.Register(node);
		}
		return azimuth != oldAzimuth || elevation != oldElevation;
	}
}

void MaterialEditorPanel::DrawPreviewSettings(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
{
	const auto& theme = host.Theme();
	const float pad = theme.Pad, gap = theme.PadSmall, control = theme.ControlHeight;
	if (rect.W <= 3.f * pad + 2.f * control || rect.H <= 0.f) return;
	Wui::PanelBackground(ctx, rect, theme.ContentBg, theme.Radius);
	// A floating studio can still sit alongside a live main-viewport preview.
	if (m_LevelPreview && !m_LevelFloating)
	{
		const Wui::ClipScope clip(ctx, rect);
		const auto text = Wui::Tr("panel.material.tune.scene",
			"The level uses its own camera and lights. Stop the level preview to adjust studio settings.");
		Wui::LabelWrapped(ctx, { rect.X + pad, rect.Y + pad }, text, rect.W - 2.f * pad,
			theme.TextMuted, theme.FontSizeSmall, theme, gap);
		Wui::Tooltip(ctx, rect, text);
		RegisterReadOnlyNode(Wui::HashId("material.preview.settings.scene"), text, "scene", rect, text);
		return;
	}

	const bool linked = m_ComparePreview && m_LinkViews;
	const bool base = m_ComparePreview && !m_LinkViews && m_BaseActive;
	auto& view = base ? m_BaseView : m_CurrentView;
	auto& camera = view.Camera;
	auto& preset = base ? m_BaseLight.Preset : m_PreviewLighting;
	auto& intensity = base ? m_BaseLight.Intensity : m_LightIntensity;
	auto& azimuth = base ? m_BaseLight.Azimuth : m_LightAzimuth;
	auto& elevation = base ? m_BaseLight.Elevation : m_LightElevation;
	const std::string side = !m_ComparePreview ? std::string()
		: linked ? Wui::Tr("panel.material.tune.both", "Both views")
		: !base ? Wui::Tr("panel.material.preview.current", "Current")
		: IsLocalMaterial() ? Wui::Tr("panel.material.preview.base", "Base")
		: Wui::Tr("panel.material.preview.saved", "Saved");
	const std::string prefix = base ? "material.base.preview." : "material.preview.";
	const auto fieldId = [&](const std::string& suffix) { return PanelTargets::Id(prefix + suffix); };

	// Reserve the scroll rail at all heights. Folding a group or loading a
	// model cannot change the field width and consequently the row count.
	const Wui::WuiRect viewport { rect.X, rect.Y, rect.W - pad, rect.H };
	const float x = viewport.X + pad, width = viewport.W - pad * 2.f;
	const float labelWidth = std::clamp(width * .30f, 76.f, 112.f);
	const bool stacked = width < labelWidth + gap + 136.f;
	const float labelHeight = stacked ? control - gap : 0.f;
	const float pitch = control + gap, fieldPitch = pitch + labelHeight;
	const float aimHeight = std::clamp(std::floor(rect.H / (5.f * gap)) * gap, 3.f * control, 4.f * control + pad);
	const auto& model = m_PreviewModel;
	const auto* skin = model.MeshAsset ? model.MeshAsset->GetSkinSourceData() : nullptr;
	const bool clips = skin && !skin->Skins.empty() && !skin->Animations.empty();
	const int modelRows = !model.MeshAsset ? 0 : clips ? 2 : 1;
	const bool lit = m_PreviewDisplay == PreviewDisplay::Lit;
	const bool lightOpen = m_PreviewLightExpanded, cameraOpen = m_PreviewCameraExpanded;
	const float lightingHeight = !lit ? 2.f * pitch : lightOpen ? 4.f * fieldPitch + aimHeight + gap : 0.f;
	const float content = gap + (modelRows + 2) * pitch + lightingHeight
		+ (cameraOpen ? 3.f * fieldPitch : 0.f) + control;
	const float limit = std::max(0.f, content - viewport.H);
	const bool blocked = ctx.HasOpenPopup() || HasPanelModal();
	const float wheel = ctx.Input().Wheel;
	if (blocked) ctx.Input().Wheel = 0.f;
	Wui::BeginScrollArea(ctx, viewport, content, m_OptionsScroll, theme, Wui::HashId("material.preview.options"));
	if (blocked) ctx.Input().Wheel = wheel;
	float y = viewport.Y + gap - m_OptionsScroll;
	const auto reveal = [&](const Wui::WuiRect& area)
	{
		if (blocked || !ctx.WasKeyPressed(KeyCodes::Tab)) return;
		const float bottom = viewport.Y + viewport.H;
		const float delta = area.Y < viewport.Y ? area.Y - viewport.Y : std::max(0.f, area.Y + area.H - bottom);
		m_OptionsScroll = std::clamp(m_OptionsScroll + delta, 0.f, limit);
	};
	if (modelRows)
	{
		const auto slotId = Wui::HashId("material.preview.slot");
		const auto clipId = Wui::HashId("material.preview.clip");
		const float indent = stacked ? 0.f : labelWidth + gap;
		const Wui::WuiRect slot { x + indent, y, width - indent, control };
		if (!stacked)
			Wui::LiteralLabel(ctx, { x, y, labelWidth, control }, Wui::Tr("panel.material.preview.slot", "Material slot"),
				theme.Text, theme.FontSizeSmall);
		NoteFocusOwningRect(slot);
		if (ctx.Focus() == slotId) reveal(slot);
		if (clips)
		{
			const Wui::WuiRect clip { slot.X, y + pitch, slot.W, control };
			if (!stacked)
				Wui::LiteralLabel(ctx, { x, y + pitch, labelWidth, control },
					Wui::Tr("panel.material.preview.animation", "Preview animation"), theme.Text, theme.FontSizeSmall);
			NoteFocusOwningRect(clip);
			if (ctx.Focus() == clipId) reveal(clip);
		}
		DrawPreviewSlots(ctx, slot, theme);
		if (ctx.IsPopupOpen(slotId)) m_FieldPopup = slotId;
		else if (clips && ctx.IsPopupOpen(clipId)) m_FieldPopup = clipId;
		y += pitch * modelRows;
	}

	// WUI retains raw numeric text, selection and caret by edit binding. Keep
	// even the linked working copy separate from both independent cameras.
	constexpr auto document = Wui::WuiContext::TransientEditDocument;
	const auto scope = [&](const char* name) { return PanelTargets::Id(m_PanelId + "/preview/" + name); };
	if (std::exchange(m_ResetReferenceInput, false)) ctx.DiscardNumericDrafts(document, scope("base"));
	if (std::exchange(m_ResetLinkedInput, false)) ctx.DiscardNumericDrafts(document, scope("linked"));
	if (std::exchange(m_ResetSubjectInput, false))
	{
		// A different model changes the camera fit, not the lighting setup.
		for (const auto* viewName : { "base", "linked", "current" })
		{
			const auto zoomId = PanelTargets::Id(std::string(std::string_view(viewName) == "base"
				? "material.base.preview." : "material.preview.") + "camera.zoom");
			ctx.DiscardNumericDrafts(document, scope(viewName), zoomId);
		}
	}
	const auto object = scope(linked ? "linked" : base ? "base" : "current");
	const auto parent = ctx.SetEditBinding(document, object);
	const auto pending = [&](const char* suffix)
	{
		return ctx.PendingNumericDrafts(document, object, fieldId(suffix)) != 0;
	};
	const auto header = [&](const char* group, const std::string& title, bool& open,
		const std::string& restore, bool enabled, bool modified)
	{
		const auto id = fieldId(std::string(group) + ".group");
		const Wui::WuiRect row { viewport.X + gap, y, viewport.W - 2.f * gap, control };
		Wui::PropertyGroupHeaderDesc desc;
		desc.Label = title;
		desc.Trailing = side;
		desc.A11yLabel = side.empty() ? title : title + " · " + side;
		desc.Open = !enabled || open;
		desc.Enabled = enabled;
		desc.ShowReset = enabled;
		desc.ResetId = fieldId(std::string(group) + ".reset");
		desc.ResetEnabled = modified;
		desc.ResetLabel = desc.ResetTooltip = restore;
		const auto result = Wui::PropertyGroupHeader(ctx, id, row, desc, theme);
		if (result.Toggled) open = !open;
		NoteFocusOwningRect(row);
		if (ctx.Focus() == id || ctx.Focus() == desc.ResetId) reveal(row);
		y += pitch;
		return result.ResetClicked;
	};
	const auto field = [&](const std::string& name, const std::string& hint)
	{
		const Wui::WuiRect row { x, y, width, control + labelHeight };
		const Wui::WuiRect label { x, y, stacked ? width : labelWidth, stacked ? labelHeight : control };
		const float indent = stacked ? 0.f : labelWidth + gap;
		const Wui::WuiRect box { x + indent, y + labelHeight, width - indent, control };
		Wui::LiteralLabel(ctx, label, name, theme.Text, theme.FontSizeSmall);
		Wui::Tooltip(ctx, row, hint);
		NoteFocusOwningRect(box);
		y += fieldPitch;
		return box;
	};
	const auto editHint = Wui::Tr("panel.material.numeric.tooltip",
		"Drag the bar or click the value to type. Enter commits, Esc cancels.");
	const auto number = [&](const char* key, const std::string& label, const std::string& help,
		float& value, float lo, float hi, const char* unit, int decimals)
	{
		const auto id = fieldId(key);
		const auto hint = help + "\n" + editHint;
		const auto box = field(label, hint);
		Wui::WuiNumberStyle style;
		style.Unit = unit;
		style.Decimals = decimals;
		style.ValueWidth = 68.f;
		// A scrolled-away editor keeps its text without trapping the keyboard.
		if (ctx.Focus() == id && !ctx.ClipAllows(box) && !ctx.WasKeyPressed(KeyCodes::Tab)
			&& !ctx.Input().MouseDown[0])
			ctx.SetFocus(0);
		const bool changed = Wui::DragBarFloat(ctx, id, box, value, lo, hi, theme, style);
		AnnotateNode(ctx, id, label, hint);
		if (ctx.Focus() == id) reveal(box);
		return changed;
	};

	const PreviewLight defaults {};
	const bool lightModified = preset != defaults.Preset || intensity != defaults.Intensity
		|| azimuth != defaults.Azimuth || elevation != defaults.Elevation
		|| pending("light.intensity") || pending("light.azimuth") || pending("light.elevation");
	bool lightChanged = header("light", Wui::Tr("panel.material.tune.light", "Preview lighting"),
		m_PreviewLightExpanded, Wui::Tr("panel.material.tune.light_reset",
			"Restore three-point lighting with intensity 1, azimuth 35° and elevation 45°."), lit, lightModified);
	if (lightChanged)
	{
		preset = defaults.Preset;
		intensity = defaults.Intensity;
		azimuth = defaults.Azimuth;
		elevation = defaults.Elevation;
		for (const auto* key : { "light.intensity", "light.azimuth", "light.elevation" })
			Wui::DiscardResetDraft(ctx, fieldId(key));
	}
	if (!lit)
	{
		const auto reason = Wui::Tr("panel.material.tune.diagnostic", "Channel views ignore lighting.");
		const auto label = Wui::Tr("panel.material.tune.lit", "Return to full shading");
		const Wui::WuiRect message { x, y, width, control }, button { x, y + pitch, width, control };
		const auto id = Wui::HashId("material.preview.settings.lit");
		Wui::LiteralLabel(ctx, message, reason, theme.TextMuted, theme.FontSizeSmall);
		Wui::Tooltip(ctx, message, reason);
		NoteFocusOwningRect(button);
		if (ctx.Focus() == id) reveal(button);
		if (Wui::ButtonEx(ctx, id, button, label, theme, true, false, reason + "\n" + label))
		{
			m_PreviewDisplay = PreviewDisplay::Lit;
			m_PreviewLightExpanded = m_PreviewDirty = true;
		}
		y += 2.f * pitch;
	}
	else if (lightOpen)
	{
		const auto id = fieldId("light");
		const auto label = Wui::Tr("material.prop.preview.light", "Lighting");
		const auto tip = Wui::Tr("panel.material.tune.preset_doc",
			"Both presets use the same key light. Three-point lighting adds fill and rim lights.");
		const auto presets = field(label, tip);
		const auto binding = ctx.SetEditBinding(document, object, id);
		int selected = static_cast<int>(preset);
		if (Wui::Segmented(ctx, id, presets, { Wui::Tr("material.light.three_point", "Three-Point"),
			Wui::Tr("material.light.single", "Single") }, selected, theme))
		{
			preset = static_cast<PreviewLighting>(selected);
			lightChanged = true;
		}
		AnnotateNode(ctx, id, label, tip);
		if (ctx.Focus()) reveal(presets);
		ctx.SetEditBinding(binding);
		lightChanged |= number("light.intensity", Wui::Tr("material.prop.preview.light.intensity", "Light Intensity"),
			Wui::Tr("material.prop.preview.light.intensity.doc", "Key light multiplier from 0 to 4. Default 1."),
			intensity, 0.f, 4.f, "", 2);
		const auto padId = fieldId("light.aim");
		const Wui::WuiRect aim { x, y, width, aimHeight };
		NoteFocusOwningRect(aim);
		if (ctx.Focus() == padId) reveal(aim);
		if (PreviewLightPad(ctx, padId, aim, theme, azimuth, elevation))
		{
			Wui::DiscardResetDraft(ctx, fieldId("light.azimuth"));
			Wui::DiscardResetDraft(ctx, fieldId("light.elevation"));
			lightChanged = true;
		}
		y += aimHeight + gap;
		lightChanged |= number("light.azimuth", Wui::Tr("material.prop.preview.light.azimuth", "Light Azimuth"),
			Wui::Tr("material.prop.preview.light.azimuth.doc", "Key light azimuth from -180° to 180°. Default 35°."),
			azimuth, -kPreviewAzimuthLimit, kPreviewAzimuthLimit, "°", 1);
		lightChanged |= number("light.elevation", Wui::Tr("material.prop.preview.light.elevation", "Light Elevation"),
			Wui::Tr("material.prop.preview.light.elevation.doc", "Key light elevation from -85° to 85°. Default 45°."),
			elevation, -kPreviewElevationLimit, kPreviewElevationLimit, "°", 1);
	}

	const PreviewCamera home {};
	const bool cameraModified = camera.Yaw != home.Yaw || camera.Pitch != home.Pitch
		|| camera.Distance != camera.FocusDistance || pending("camera.yaw") || pending("camera.pitch") || pending("camera.zoom");
	bool cameraChanged = header("camera", Wui::Tr("panel.material.preview.camera", "Preview camera"),
		m_PreviewCameraExpanded, Wui::Tr("panel.material.tune.camera_reset", "Restore the default angles and frame the model."),
		true, cameraModified);
	if (cameraChanged)
	{
		camera.Yaw = home.Yaw;
		camera.Pitch = home.Pitch;
		FramePreview(view);
		for (const auto* key : { "camera.yaw", "camera.pitch", "camera.zoom" })
			Wui::DiscardResetDraft(ctx, fieldId(key));
	}
	if (cameraOpen)
	{
		// Orbit dragging can accumulate several full turns. Only normalize the
		// readout, and only convert it back to radians after an actual edit.
		float yaw = std::remainder(glm::degrees(camera.Yaw), 360.f);
		float tilt = glm::degrees(camera.Pitch);
		const float limitDegrees = glm::degrees(kPitchLimit);
		if (number("camera.yaw", Wui::Tr("panel.material.tune.yaw", "Yaw"),
			Wui::Tr("panel.material.tune.yaw_doc", "Horizontal orbit from -180° to 180°. Default 34.4°."),
			yaw, -180.f, 180.f, "°", 1))
		{
			camera.Yaw = glm::radians(yaw);
			cameraChanged = true;
		}
		if (number("camera.pitch", Wui::Tr("panel.material.tune.pitch", "Pitch"),
			Wui::Tr("panel.material.tune.pitch_doc", "Vertical orbit from -89° to 89°. Default 14.3°."),
			tilt, -limitDegrees, limitDegrees, "°", 1))
		{
			camera.Pitch = std::clamp(glm::radians(tilt), -kPitchLimit, kPitchLimit);
			cameraChanged = true;
		}
		if (camera.Distance <= 0.f || camera.FocusDistance <= 0.f || camera.Minimum <= 0.f || camera.Maximum <= camera.Minimum)
		{
			FramePreview(view);
			cameraChanged = true;
		}
		const float fit = camera.FocusDistance * 100.f;
		float zoom = fit / camera.Distance;
		if (number("camera.zoom", Wui::Tr("panel.material.tune.zoom", "Zoom"),
			Wui::Tr("panel.material.tune.zoom_doc", "100% fits the model. Zoom limits follow the model bounds."),
			zoom, fit / camera.Maximum, fit / camera.Minimum, "%", 1))
		{
			camera.Distance = std::clamp(fit / zoom, camera.Minimum, camera.Maximum);
			cameraChanged = true;
		}
	}
	if (lightChanged || cameraChanged)
	{
		view.Dirty = true;
		if (linked)
		{
			if (lightChanged) m_BaseLight = { preset, intensity, azimuth, elevation };
			if (cameraChanged) m_BaseView.Camera = camera;
			m_BaseView.Dirty = true;
		}
	}
	ctx.SetEditBinding(parent);
	const auto note = Wui::Tr("panel.material.preview.note", "Preview display only — never written into the material");
	const auto info = Wui::Tr("panel.material.preview.note.tooltip",
		"Preview settings change how you look at the material, without changing the material or level.");
	const Wui::WuiRect footer { x, y, width, control - gap };
	Wui::LiteralLabel(ctx, footer, note, theme.TextMuted, theme.FontSizeCaption);
	Wui::Tooltip(ctx, footer, info);
	RegisterReadOnlyNode(Wui::HashId("material.preview.note"), note, "preview-only", footer, info);
	Wui::EndScrollArea(ctx);
	if (content > viewport.H)
	{
		const Wui::WuiRect rail { viewport.X + viewport.W, viewport.Y, pad, viewport.H };
		NoteFocusOwningRect(rail);
		Wui::ScrollBar(ctx, Wui::HashId("material.preview.options.bar"), rail,
			content, viewport.H, m_OptionsScroll, theme, false);
	}
}
