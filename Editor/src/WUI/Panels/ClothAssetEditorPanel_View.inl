// Panel-local prompts replace the body while active. A detached editor must
// never put its confirmation behind another OS window or block other pages.
void ClothAssetEditorPanel::Document::DrawPrompt(Context& ctx, Rect area, PanelHost& host)
{
	const auto& t = host.Theme();
	const float pad = t.Pad, gap = t.PadSmall, h = t.ControlHeight;
	const bool copy = Dialog == Prompt::SaveAs, reload = Dialog == Prompt::Reload;
	const bool editable = !host.IsReadOnlyMode();
	const float width = std::min(560.f, std::max(h, area.W - 2 * pad));
	const float height = std::min(area.H, 4 * (h + gap) + 2 * pad);
	const Rect box { area.X + (area.W - width) * 0.5f, area.Y + (area.H - height) * 0.5f, width, height };
	Wui::BarSurface(ctx, box, t.CardBg, t.Border);
	Rect row { box.X + pad, box.Y + pad, box.W - 2 * pad, h };
	const auto title = copy ? ClothText("copy_title", "Save a new cloth asset")
		: reload ? ClothText("reload_title", "Discard edits and reload from disk?")
		: ClothText("close_title", "Save changes before closing?");
	Caption(ctx, row, title, t.Text, t.FontSizeHeading, "cloth.prompt");
	row.Y += h + gap;
	bool cancel = ctx.WasKeyPressed(KeyCodes::Escape);
	bool submit = false;
	if (copy)
	{
		const auto pathId = Wui::HashId("cloth.path");
		if (StartTyping)
		{
			ctx.CloseAllPopups();
			ctx.ErasePersist(pathId);
			ctx.SetFocus(pathId);
			StartTyping = false;
		}
		Wui::TextFieldA11y field;
		field.Label = ClothText("path", "Project-relative cloth path");
		bool cancelled = false;
		submit = Wui::TextField(ctx, pathId, row, Destination, t, &cancelled, &field);
		if (ctx.Focus() == pathId) ctx.SetTextInputActive(true, true);
		cancel |= cancelled;
	}
	else Caption(ctx, row, Logical, t.Text, t.FontSizeBody, "cloth.prompt.file");
	row.Y += h + gap;
	const auto hint = copy ? ClothText("copy_tip", "Use a new .wcloth path inside assets. The copy gets a new ID.")
		: reload ? ClothText("reload_tip", "Reloading drops this document's unsaved edits and undo history.")
		: ClothText("close_tip", "Saving keeps the rest mesh, fabric, weight maps and rig.");
	Caption(ctx, row, Error.empty() ? hint : Error, Error.empty() ? t.TextMuted : t.Warning,
		t.FontSizeSmall, "cloth.prompt.detail");
	row.Y += h + gap;
	Buttons buttons(ctx, t, row, copy || reload ? 2 : Writable ? 4 : 3);
	const auto saveAs = ClothText("save_as", "Save As");
	const auto discard = ClothText("discard", "Discard");
	const auto cancelLabel = ClothText("cancel", "Cancel");
	if (copy)
	{
		const bool enabled = editable && !Destination.empty();
		const bool clicked = buttons.Add("cloth.confirmSaveAs", saveAs, hint, enabled, true);
		if (!cancel && enabled && (submit || clicked) && Save(host, true)) Dialog = Prompt::None;
	}
	else if (reload)
	{
		if (buttons.Add("cloth.discard", discard, hint))
		{
			Read();
			Dialog = Prompt::None;
		}
	}
	else
	{
		if (buttons.Add("cloth.closeSave", Writable ? ClothText("save", "Save") : saveAs, hint, editable, true))
		{
			if (!Writable) BeginCopy();
			else if (Save(host, false)) Pending = { true, Resume, {} };
		}
		if (Writable && buttons.Add("cloth.closeSaveAs", saveAs, ClothText("copy_tip",
			"Use a new .wcloth path inside assets. The copy gets a new ID."), editable))
			BeginCopy();
		if (buttons.Add("cloth.discard", discard, ClothText("discard_tip", "Close this document without writing to disk.")))
		{
			Current = Saved;
			Pending = { true, Resume, {} };
		}
	}
	if (buttons.Add("cloth.cancel", cancelLabel, ClothText("cancel_tip", "Keep editing this draft. Esc")) || cancel)
	{
		Resume = {};
		Dialog = Prompt::None;
	}
	if (Dialog == Prompt::None || Pending.Close) ctx.SetFocus(0);
}

ClothAssetEditorPanel::Document::Browse ClothAssetEditorPanel::Document::DrawBrowser(
	Context& ctx, Rect row, const Wui::WuiTheme& t, bool editable)
{
	Browse action;
	const float gap = t.PadSmall, pad = t.Pad, h = t.ControlHeight;
	const bool stacked = row.W < 720.f;
	const float left = stacked ? row.W : std::floor((row.W - pad) * .45f / gap) * gap;
	const float right = stacked ? row.W : row.W - pad - left;
	const float buttonW = std::min(104.f, std::floor(right * .24f / gap) * gap);
	const float nextW = std::min(104.f, std::floor(left * .32f / gap) * gap);
	const Rect clothBox { row.X, row.Y, std::max(gap, left - nextW - gap), h };
	const Rect characterBox { stacked ? row.X : row.X + left + pad, stacked ? row.Y + h + gap : row.Y,
		std::max(gap, right - 2 * (buttonW + gap)), h };
	// PathsFor owns the asynchronous refresh and project invalidation. Keep
	// absolute, engine-mounted and unsaved documents out of the project loop.
	const auto& assets = Editor::AssetCatalog::PathsFor(EditorAssetKind::Cloth);
	std::vector<std::string> cloths;
	for (const auto& path : assets)
		if (path.rfind("engine/", 0) != 0) cloths.push_back(path);
	const auto current = std::find(cloths.begin(), cloths.end(), Logical);
	const bool listed = current != cloths.end();
	int index = listed ? int(current - cloths.begin()) : -1;
	const bool hasOther = cloths.size() > size_t(listed);
	const auto choose = ClothText("choose_cloth", "Open cloth");
	const auto hint = hasOther ? ClothText("choose_cloth_tip", "Open another project cloth in its own tab. This draft stays open.")
		: ClothText("only_cloth", "No other project cloth found. Use Create Cloth in the hierarchy, then Save As and Bind.");
	const auto title = choose + " (" + std::to_string(cloths.size()) + ")   " + fs::u8path(Logical).stem().u8string();
	if (Wui::SearchableCombo(ctx, Wui::HashId("cloth.openCloth"), clothBox, choose, cloths, index, t, title)
		&& index >= 0 && size_t(index) < cloths.size() && cloths[index] != Logical)
		action.Open = cloths[index];
	Wui::Tooltip(ctx, clothBox, Logical + "\n" + hint);
	Buttons next(ctx, t, { row.X + left - nextW, row.Y, nextW, h }, 1);
	if (next.Add("cloth.nextCloth", ClothText("next_cloth", "Next cloth"), hint, hasOther))
		action.Open = cloths[(size_t(index + 1)) % cloths.size()];

	const std::string mannequin = "engine/models/characters/mannequin.wmodel";
	const auto label = ClothText("choose_character", "Character");
	const auto noModel = ClothText("no_model", "No character");
	const auto modelTip = ClothText("character_tip", "Choose a skinned .wmodel for this preview only. Changing it resets the simulation and recording. The garment mesh stays unchanged.");
	const std::string model = Preview ? Preview->Model() : std::string();
	const auto display = model.empty() ? noModel : fs::u8path(model).stem().u8string();
	const auto trigger = label + "   " + display;
	if (editable && Preview)
	{
		std::vector<std::string> models { noModel, mannequin };
		for (const auto& path : Editor::AssetCatalog::PathsFor(EditorAssetKind::Model))
			if (path != mannequin && path.rfind("engine/models/characters/mannequin_LOD", 0) != 0)
				models.push_back(path);
		int choice = 0;
		if (!model.empty())
		{
			const auto selected = std::find(models.begin() + 1, models.end(), model);
			choice = int(selected - models.begin());
			if (selected == models.end()) models.push_back(model);
		}
		if (Wui::SearchableCombo(ctx, Wui::HashId("cloth.previewCharacter"), characterBox, label, models, choice, t, trigger)
			&& choice >= 0 && size_t(choice) < models.size())
			action.Model = choice ? models[choice] : std::string();
	}
	else Caption(ctx, characterBox, trigger, t.TextMuted, t.FontSizeBody, "cloth.previewCharacter");
	Wui::Tooltip(ctx, characterBox, (model.empty() ? noModel : model) + "\n" + modelTip);
	Buttons rig(ctx, t, { characterBox.X + characterBox.W + gap, characterBox.Y, 2 * buttonW + gap, h }, 2);
	if (rig.Add("cloth.mannequin", model == mannequin ? ClothText("remove_character", "Remove") :
		ClothText("mannequin", "Mannequin"), modelTip, editable && Preview, model == mannequin))
		action.Model = model == mannequin ? std::string() : mannequin;
	action.Help = rig.Add("cloth.modelHelp", ClothText("model_help", "Model guide"),
		ClothText("model_help_tip", "Show how to import a character and turn a model into a cloth asset."), !!Preview);
	return action;
}

void ClothAssetEditorPanel::Document::Draw(Context& ctx, Rect area, PanelHost& host)
{
	const auto& t = host.Theme();
	const float gap = t.PadSmall, pad = t.Pad, h = t.ControlHeight;
	const bool compact = area.W < 680.f;
	const bool live = !Preview || Preview->IsLive();
	const bool editable = !host.IsReadOnlyMode() && live;
	const bool ready = Current && Preview && Pattern;
	const bool keyboard = !Editing && !ctx.IsTextInputActive() && !ctx.Modal() && !ctx.Input().Alt;
	const bool ctrl = keyboard && ctx.Input().Ctrl;
	const auto save = ClothText("save", "Save");
	const auto saveAs = ClothText("save_as", "Save As");
	const auto reload = ClothText("reload", "Reload");
	const auto readOnly = ClothText("read_only", "This source is read-only. Save a project copy in Edit mode.");
	const auto saveHint = ClothText("save_tip", "Save fabric, rig and weight maps. Grabs, tears, cuts and page quality stay in this preview. Ctrl+S");
	const auto copyHint = ClothText("save_as_tip", "Write a new file with a new ID and open it. Ctrl+Shift+S");
	const auto noEdit = live ? Wui::Tr("panel.properties.fabric.read_only", "Exit Play or Simulate to edit cloth.")
		: ClothText("return_live", "Return to Live to edit the cloth.");
	Rect toolbar { area.X + pad, area.Y + gap, std::max(h, area.W - pad * 2), h };
	const bool narrow = toolbar.W < 480.f;
	const float browserY = toolbar.Y + (narrow ? 2 : 1) * (h + gap);
	const float headerH = browserY - area.Y + (toolbar.W < 720.f ? 2 : 1) * (h + gap);
	Wui::BarSurface(ctx, { area.X, area.Y, area.W, headerH }, t.PanelHeader, t.Border);
	const float actionsW = std::min(680.f, toolbar.W);
	Buttons file(ctx, t, { toolbar.X, toolbar.Y, actionsW, h }, narrow ? 3 : 6);
	const bool canSave = ready && editable && Writable;
	const bool saveClick = file.Add("cloth.save", save, !editable ? noEdit : Writable ? saveHint : readOnly,
		canSave, canSave && Dirty());
	const bool asClick = file.Add("cloth.saveAs", saveAs, editable ? copyHint : noEdit, ready && editable);
	const bool reloadClick = file.Add("cloth.reload", reload, ClothText("read_tip", "Read the saved asset again and return to project quality. Unsaved edits need confirmation."));
	if (narrow)
	{
		file.Cell.X = toolbar.X;
		file.Cell.Y += h + gap;
	}
	const bool undoClick = file.Add("cloth.undo", ClothText("undo", "Undo"),
		ClothText("undo_tip", "Undo the last property, page quality or brush edit in this document. Ctrl+Z"), !Undo.empty() && editable);
	const bool redoClick = file.Add("cloth.redo", ClothText("redo", "Redo"),
		ClothText("redo_tip", "Restore the last undone edit in this document. Ctrl+Y"), !Redo.empty() && editable);
	const auto placeTip = Dirty() ? ClothText("place_save", "Save the draft before placing it in the level.")
		: ClothText("place_tip", "Select the existing instance or place this saved cloth in the active level.");
	const bool placeClick = file.Add("cloth.place", ClothText("place", "Place in level"), editable ? placeTip : noEdit,
		ready && editable && !Dirty() && !ChangedOnDisk && !!host.GetActiveScene());
	if (toolbar.W > actionsW + 2 * pad)
		Caption(ctx, { toolbar.X + actionsW + pad, toolbar.Y, toolbar.W - actionsW - pad, h },
			(Dirty() ? "*  " : "") + Logical, Dirty() ? t.Warning : t.TextMuted, t.FontSizeBody, "cloth.file");

	auto browse = DrawBrowser(ctx, { toolbar.X, browserY, toolbar.W, h }, t, editable);
	if (!ready)
	{
		if (!browse.Open.empty()) { host.OpenAsset(browse.Open); return; }
		if (reloadClick) Read();
		Caption(ctx, { toolbar.X, area.Y + headerH + pad, toolbar.W, h }, Error, t.Danger, t.FontSizeBody, "cloth.error");
		return;
	}

	const float width = compact ? toolbar.W : std::clamp(std::floor(area.W / 3.f / gap) * gap, 332.f, 424.f);
	const float bodyY = area.Y + headerH + pad;
	const float bodyH = std::max(h, area.Y + area.H - bodyY - pad);
	const Rect side { area.X + area.W - pad - width, bodyY, width, bodyH };
	const Rect left { toolbar.X, bodyY, compact ? toolbar.W : side.X - pad - toolbar.X, bodyH };
	const int controlRows = left.W < 584.f ? 2 : 1;
	const float half = controlRows == 2 ? left.W : (left.W - pad) * 0.5f;
	const float switchH = compact ? h + gap : 0.f;
	if (compact)
	{
		Buttons mode(ctx, t, { left.X, left.Y, left.W, h }, 2);
		if (mode.Add("cloth.showView", ClothText("view", "Viewport"), ClothText("view_tip", "Show the interactive preview."), true, !CompactFields))
			CompactFields = false;
		if (mode.Add("cloth.showFields", ClothText("fields", "Properties"), ClothText("fields_tip", "Show cloth settings and weight maps."), true, CompactFields))
			CompactFields = true;
	}
	auto& map = *Pattern;
	// The old inspector must still receive this frame's outside press.
	// Otherwise text typed just before a tab change would be left pending.
	AssetTab requestedTab = browse.Help ? AssetTab::Binding : Tab;
	const bool drawFields = !compact || CompactFields;
	using Layout = ClothPattern::View;
	const bool wide = left.W >= 544.f;
	const auto layout = [&]()
	{
		if (map.Layout == Layout::Auto) return left.W >= 1080.f ? Layout::Split : Layout::Scene;
		if (map.Layout == Layout::Split && !wide) return Layout::Scene;
		return map.Layout;
	};
	const auto owner = Preview->Owner();
	const bool available = owner.IsValid() && owner.HasComponent<ClothComponent>();
	const auto setTool = [&](Tool tool)
	{
		if (!available || !Preview->IsLive()) return;
		FinishStroke();
		auto& work = Preview->Tools();
		ClothAuthoring::SetTool(work, tool);
		work.Error.clear();
		map.Select3D = map.RampArmed = false;
		if (layout() == Layout::Pattern) map.Layout = wide ? Layout::Split : Layout::Scene;
		if (tool == Tool::Paint || tool == Tool::Smooth) requestedTab = AssetTab::Weights;
		else if (Tab == AssetTab::Weights) requestedTab = AssetTab::Preview;
	};
	const Tool tool = available ? Preview->Tools().Mode : Tool::Select;
	const bool brush = tool == Tool::Paint || tool == Tool::Smooth;
	const auto locked = ClothText("map_locked", "Return to Live and reset cuts to edit.");
	const auto liveTip = ClothText("return_live", "Return to Live to edit the cloth.");
	bool patternShown = false;
	if (!compact || !CompactFields)
	{
		const float top = left.Y + switchH;
		const bool shortRow = left.W < 408.f;
		const float groupW = shortRow ? left.W : (left.W - pad) * .5f;
		Buttons views(ctx, t, { left.X, top, groupW, h }, 3);
		if (views.Add("cloth.layout3d", ClothText("only_scene", "3D"), ClothText("only_3d", "Show the 3D viewport and recording controls."), true, layout() == Layout::Scene))
		{
			map.Layout = Layout::Scene;
			map.RampArmed = false;
		}
		if (views.Add("cloth.split", ClothText("split", "Split"), wide ? ClothText("split_tip", "Link the UV pattern to the 3D simulation.")
			: ClothText("widen", "Widen this window to show both views."), wide, layout() == Layout::Split))
		{
			map.Layout = Layout::Split;
			requestedTab = AssetTab::Weights;
			if (editable && Preview->CanEditPattern()) Preview->Tools().AutoWeights = true;
		}
		if (views.Add("cloth.layout2d", ClothText("only_uv", "2D pattern"), live ? ClothText("only_uv_tip", "Use the full canvas to edit rest mesh weights. Simulation waits while hidden.") : liveTip,
			live, layout() == Layout::Pattern))
		{
			FinishStroke();
			map.Layout = Layout::Pattern;
			requestedTab = AssetTab::Weights;
		}
		const bool canPick = editable && Preview->CanEditPattern();
		Buttons options(ctx, t, { shortRow ? left.X : left.X + groupW + pad, shortRow ? top + h + gap : top,
			shortRow ? groupW : left.W - groupW - pad, h }, 3);
		if (options.Add("cloth.pick", ClothText("pick", "Pick 3D"), canPick ? ClothText("pick_tip", "Pick on the cloth instead of grabbing. Shift adds, Ctrl toggles.") : locked,
			canPick, map.Select3D))
		{
			FinishStroke();
			map.Select3D = !map.Select3D;
			if (layout() == Layout::Pattern) map.Layout = wide ? Layout::Split : Layout::Scene;
			requestedTab = AssetTab::Weights;
		}
		patternShown = layout() != Layout::Scene;
		const auto showUV = ClothText("show_uv", "Open the UV pattern or split view first.");
		if (options.Add("cloth.uvWire", ClothText("uv_wire", "UV edges"), patternShown ? ClothText("uv_wire_tip", "Show triangle edges and individual control vertices.") : showUV,
			patternShown, patternShown && map.Wire))
		{
			map.Wire = !map.Wire;
			map.Dirty = true;
		}
		if (options.Add("cloth.uvFit", ClothText("uv_fit", "Fit UV"), patternShown ? ClothText("uv_fit_tip", "Reset pan and zoom on the UV pattern. F") : showUV,
			patternShown)) map.Fit();

		const bool sceneShown = layout() != Layout::Pattern;
		const float y = top + (shortRow ? 2 : 1) * (h + gap);
		const float viewY = y + (sceneShown ? controlRows * (h + gap) : 0) + gap;
		const float timelineH = sceneShown ? Preview->TimelineHeight(t, left.W) + pad : 0.f;
		const float viewH = left.Y + left.H - viewY - 2 * h - timelineH;
		if (sceneShown)
		{
			Buttons play(ctx, t, { left.X, y, half, h }, 4);
			if (play.Add("cloth.play", Preview->Playing() ? ClothText("pause", "Pause") : ClothText("play", "Play"),
				live ? ClothText("play_tip", "Pause or resume this simulation without changing the level.") : liveTip, available && live))
				Preview->SetPlaying(!Preview->Playing());
			if (play.Add("cloth.step", ClothText("step", "Step"), live ? ClothText("step_tip", "Pause and advance one fixed tick.") : liveTip, available && live))
				Preview->Step();
			if (play.Add("cloth.reset", ClothText("reset", "Reset"), live ? ClothText("reset_tip", "Restore the rest mesh and clear grabs and cuts. Keeps weight edits.") : liveTip, available && live))
			{
				FinishStroke();
				Preview->Reset();
			}
			if (play.Add("cloth.fit", ClothText("fit", "Frame"), ClothText("fit_tip", "Fit the whole cloth in the viewport. F"), available))
				Preview->Fit();

			Buttons tools(ctx, t, { controlRows == 1 ? left.X + half + pad : left.X,
				controlRows == 1 ? y : y + h + gap, half, h }, 4);
			if (tools.Add("cloth.grab", ClothText("grab", "Grab"), live ? ClothText("grab_tip", "Pull with the left mouse button. Release to let go.") : liveTip,
				available && live, !map.Select3D && (tool == Tool::Grab || tool == Tool::Select))) setTool(Tool::Grab);
			if (tools.Add("cloth.cut", ClothText("cut", "Test cut"), live ? ClothText("cut_tip", "Drag to cut. Right drag also cuts in any tool. Cuts are temporary.") : liveTip,
				available && live, !map.Select3D && tool == Tool::Cut)) setTool(Tool::Cut);
			if (tools.Add("cloth.paint", ClothText("paint", "Paint"), canPick ? ClothText("paint_tip", "Paint weights along the rest mesh. Reset test cuts first.") : locked,
				canPick, !map.Select3D && tool == Tool::Paint)) setTool(Tool::Paint);
			if (tools.Add("cloth.smooth", ClothText("smooth", "Smooth"), canPick ? ClothText("smooth_tip", "Average neighboring weights within the brush radius.") : locked,
				canPick, !map.Select3D && tool == Tool::Smooth)) setTool(Tool::Smooth);
			if (keyboard && ctx.WasKeyPressed(KeyCodes::Escape) && !map.RampArmed) setTool(Tool::Grab);
		}
		if (viewH > h)
		{
			const float sceneW = layout() == Layout::Split ? std::floor((left.W - pad) * .58f / gap) * gap : left.W;
			const Rect scene { left.X, viewY, sceneW, viewH };
			const Rect uv { sceneShown ? left.X + sceneW + pad : left.X, viewY, sceneShown ? left.W - sceneW - pad : left.W, viewH };
			const bool interactive = !Editing && !ctx.Modal() && !ctx.IsTextInputActive() && !Wui::WuiTextFocus::Get().Active();
			map.Hover = UINT32_MAX;
			if (patternShown)
			{
				map.Interact(ctx, ClothPattern::Canvas(uv, t), t, interactive, canPick);
				if (map.Gesture == ClothPattern::Drag::Box || map.Gesture == ClothPattern::Drag::Ramp)
					requestedTab = AssetTab::Weights;
			}
			static const std::vector<uint8_t> empty;
			Preview->SetSelection(map.Count && canPick ? map.Mask : empty, map.Hover, sceneShown && map.Select3D && canPick, map.MaskBrush);
			if (sceneShown)
			{
				if (auto stroke = Preview->Render(ctx, scene, interactive && (!live || editable || !brush)))
					Commit(std::move(stroke), {}, true);
				const auto pick = Preview->TakePickedVertex();
				if (pick < map.Mask.size() && canPick)
				{
					map.Pick(pick, ClothPattern::How(ctx.Input()));
					requestedTab = AssetTab::Weights;
				}
				Preview->DrawTimeline(ctx, { left.X, viewY + viewH + pad, left.W, timelineH - pad }, t);
			}
			if (patternShown)
				map.Draw(ctx, uv, t, Current, Preview->Tools().Channel,
					sceneShown ? Preview->HoveredVertex() : UINT32_MAX, editable && Preview->CanEditPattern());
			const auto hint = patternShown && (!sceneShown || ctx.IsHovered(uv))
				? ClothText("pattern_help", "Click or drag a box. Shift adds, Ctrl toggles, Alt removes. Middle drag pans, wheel zooms, F frames.")
				: map.Select3D ? ClothText("pick_tip", "Pick on the cloth instead of grabbing. Shift adds, Ctrl toggles.")
				: brush ? ClothText("brush_hint", "Left to paint  |  Shift to smooth  |  Ctrl to sample  |  [ ] radius  |  Right to test cut")
				: ClothText("controls", "Left drag uses tool  |  Right drag cuts  |  Alt + left orbits  |  Middle pans  |  Wheel zooms");
			Caption(ctx, { left.X, viewY + viewH + timelineH, left.W, h }, hint, t.TextMuted, t.FontSizeSmall, "cloth.controls");
		}
	}
	if (drawFields)
	{
		Buttons tabs(ctx, t, { side.X, side.Y + switchH, width, h }, 4);
		if (tabs.Add("cloth.fabric", ClothText("fabric", "Fabric"), ClothText("fabric_tip", "Edit physical values and surface material."), true, Tab == AssetTab::Fabric))
			requestedTab = AssetTab::Fabric;
		if (tabs.Add("cloth.weights", ClothText("weights", "Weights"), ClothText("weights_tip", "Choose a weight channel and brush settings."), true, Tab == AssetTab::Weights))
		{
			requestedTab = AssetTab::Weights;
			if (!brush && editable && !patternShown && !map.Select3D && Preview->CanEditPattern()) setTool(Tool::Paint);
		}
		if (tabs.Add("cloth.binding", ClothText("binding", "Binding"), ClothText("binding_tip", "Preview a character and edit anchor and capsules."), true, Tab == AssetTab::Binding))
			requestedTab = AssetTab::Binding;
		if (tabs.Add("cloth.settings", ClothText("preview", "Preview"), ClothText("preview_tip", "View solver statistics and change preview-only settings."), true, Tab == AssetTab::Preview))
			requestedTab = AssetTab::Preview;
		const float y = side.Y + switchH + h + pad;
		const Rect scroll { side.X, y, width, std::max(0.f, side.Y + side.H - y - h) };
		if (scroll.H > 0)
		{
			Wui::BeginScrollArea(ctx, scroll, ContentHeight, Scroll, t, Wui::HashId("cloth.scroll"));
			ClothAuthoring::AssetFields fields { Tab, Preview->Owner(), Current, Preview->Model() };
			fields.PreviewQuality = Preview->QualityOverride();
			fields.Live = Preview->IsLive();
			fields.Editable = editable && fields.Live && (Tab != AssetTab::Weights || Preview->CanEditPattern());
			if (Tab == AssetTab::Weights) fields.RampStart = &map.RampStart;
			Rect fieldsArea { side.X, scroll.Y - Scroll, width - pad - gap, scroll.H };
			if (Tab == AssetTab::Binding)
			{
				const auto guide = [&](const char* key, const char* fallback)
				{
					Caption(ctx, { fieldsArea.X, fieldsArea.Y, fieldsArea.W, h }, Wui::Tr(key, fallback),
						t.TextMuted, t.FontSizeSmall, key);
					fieldsArea.Y += h;
				};
				guide("cloth.guideRig", "The included mannequin has several detail levels (LODs).");
				guide("cloth.guideImport", "Import a skinned GLB, glTF or FBX in the Content Browser.");
				guide("cloth.guideTarget", "Choose its .wmodel above to preview the character.");
				guide("cloth.guideShape", "More shapes: Hierarchy > Create Cloth > choose a shape.");
				guide("cloth.guideMesh", "For custom cloth, select the model in the level.");
				guide("cloth.guideConvert", "Hierarchy > Create Cloth > Use selected model.");
				guide("cloth.guideSave", "Set the submesh, then Save As and Bind in Properties.");
				fieldsArea.Y += gap;
			}
			ContentHeight = fieldsArea.Y - scroll.Y + Scroll
				+ ClothAuthoring::DrawAssetFields(host, ctx, fieldsArea, scroll, fields);
			if (Tab == AssetTab::Weights)
			{
				ContentHeight += gap;
				ContentHeight += map.Controls(ctx, { side.X, scroll.Y - Scroll + ContentHeight, width - pad - gap, h },
					t, *Current, fields.Editable, keyboard && !ctx.IsTextInputActive());
				if (map.RampArmed && (!patternShown || CompactFields))
				{
					map.Layout = wide ? Layout::Split : Layout::Pattern;
					CompactFields = false;
				}
			}
			Wui::EndScrollArea(ctx);
			if (ContentHeight > scroll.H)
				Wui::ScrollBar(ctx, Wui::HashId("cloth.scrollbar"), { scroll.X + width - pad, y, pad, scroll.H },
					ContentHeight, scroll.H, Scroll, t, false);
			if (fields.PreviewModel != Preview->Model()) browse.Model = fields.PreviewModel;
			// Numeric widgets route their own edges. Keep the last edit on
			// release in the same undo record, then close the transaction.
			const bool held = ctx.Input().MouseDown[0];
			const auto drag = held || DragField == fields.Field ? fields.Field : std::string();
			if (fields.Editable && fields.PreviewQuality != Preview->QualityOverride())
			{
				Remember(drag, true);
				Preview->SetQualityOverride(fields.PreviewQuality);
			}
			if (fields.Edited && fields.Editable)
				Commit(fields.Edited, drag);
			if (!held) DragField.clear();
		}
	}

	if (requestedTab != Tab) SelectTab(requestedTab);
	if (browse.Help)
	{
		Scroll = 0;
		if (compact) CompactFields = true;
	}
	if (!browse.Open.empty())
	{
		FinishStroke();
		ctx.CloseAllPopups();
		ctx.SetFocus(0);
		host.OpenAsset(browse.Open);
		return;
	}
	if (browse.Model && *browse.Model != Preview->Model() && editable && Preview->IsLive())
	{
		FinishStroke();
		Error.clear();
		if (Preview->SetModel(*browse.Model))
		{
			if (layout() == Layout::Pattern) map.Layout = wide ? Layout::Split : Layout::Scene;
			CompactFields = false;
			Preview->Fit();
		}
		else host.Notify(Preview->Error());
	}
	if (map.Apply != ClothPattern::Operation::None)
	{
		if (editable && Preview->CanEditPattern())
		{
			FinishStroke();
			if (auto edited = map.Edit(*Current, Preview->Tools()))
			{
				// A pin gradient can move anchors far enough to tear a running
				// draft immediately. Publish weights on the current pose and let
				// the artist decide when to put them under load.
				Preview->SetPlaying(false);
				Commit(std::move(edited));
			}
		}
		else map.Apply = ClothPattern::Operation::None;
	}

	// Numeric and bone fields commit on an outside press. Resolve all file
	// and history commands afterwards so they see the value that just lost focus.
	if (reloadClick)
	{
		FinishStroke();
		if (Dirty()) Dialog = Prompt::Reload;
		else ReloadPending = true; // This frame still references the old preview texture.
		return;
	}
	const bool undoKey = ctrl && !ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::Z);
	const bool redoKey = ctrl && (ctx.WasKeyPressed(KeyCodes::Y) || (ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::Z)));
	if (editable && Preview->IsLive() && (undoClick || redoClick || undoKey || redoKey))
	{
		FinishStroke();
		MoveHistory(redoClick || redoKey);
	}
	if (editable && Preview->IsLive() && (asClick || saveClick || (ctrl && ctx.WasKeyPressed(KeyCodes::S))))
	{
		FinishStroke();
		if (asClick || (ctrl && ctx.Input().Shift) || !Writable) BeginCopy();
		else Save(host, false);
	}
	if (ctrl && ctx.WasKeyPressed(KeyCodes::W))
	{
		FinishStroke();
		if (Dirty()) Dialog = Prompt::Close;
		else Pending.Close = true;
	}
	if (Pending.Close || Dialog != Prompt::None) return;

	if (placeClick && Preview->IsLive())
	{
		FinishStroke();
		if (!Dirty() && !ChangedOnDisk) ClothAuthoring::Place(host, Logical);
		else Error = ClothText("place_save", "Save the draft before placing it in the level.");
	}
	std::string status = Error.empty() ? Preview->Error() : Error;
	if (status.empty() && ChangedOnDisk) status = ClothText("conflict", "Source changed on disk. Reload or save a copy to keep your edits.");
	if (status.empty() && !editable) status = noEdit;
	if (status.empty() && !Writable) status = readOnly;
	const bool warning = !status.empty();
	if (!warning)
	{
		status = Dirty() ? ClothText("dirty", "Unsaved") : ClothText("saved", "Saved");
		if (!Preview->Playing() && Tab == AssetTab::Weights)
			status += "   |   " + ClothText("weights_paused", "Paused for painting. Press Play to test.");
		if (const auto* frame = Preview->Frame())
		{
			char time[48] {};
			std::snprintf(time, sizeof(time), "   |   %.2f ms   |   ", frame->SolverMs);
			status += time + std::to_string(frame->Positions.size()) + " " + ClothText("vertices", "vertices")
				+ "   |   " + std::to_string(frame->CutSegments) + " " + ClothText("cuts", "cuts")
				+ "   |   " + std::to_string(frame->ActiveFragments) + " " + ClothText("pieces", "active pieces");
		}
	}
	Caption(ctx, { toolbar.X, bodyY + bodyH - h, toolbar.W, h }, status, warning || Dirty() ? t.Warning : t.Text,
		t.FontSizeSmall, "cloth.status");
}
