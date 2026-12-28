// Included by PropertiesPanel_Inspectors.cpp to share the standard Inspector row widgets.
namespace
{
	struct FabricField
	{
		std::string Key;
		Wui::LocalizedLabel Label;
		std::string Hint;

		FabricField(const std::string& key, const char* label, const char* hint)
			: Key(key), Label(Wui::TrLabel("panel.properties.fabric." + key, label)),
			  Hint(Label.Text + "  " + Wui::Tr("panel.properties.fabric." + key + ".tip", hint)
				+ "  " + Wui::Tr("panel.properties.fabric.live", "Applies immediately.")) {}
	};

	struct FabricRows
	{
		PanelHost& Host;
		Wui::WuiContext& Ctx;
		Wui::WuiRect Bounds, Visible;
		const char* Prefix;
		std::vector<std::string>& Changes;
		float Y;
		bool Writable;
		const Wui::WuiTheme& Theme;
		std::string DisabledHint;
		bool MarkSceneDirty = true;

		FabricRows(PanelHost& host, Wui::WuiContext& ctx, Wui::WuiRect bounds, Wui::WuiRect visible,
			const char* prefix, std::vector<std::string>& changes)
			: Host(host), Ctx(ctx), Bounds(bounds), Visible(visible), Prefix(prefix), Changes(changes),
			  Y(bounds.Y), Writable(!host.IsReadOnlyMode()), Theme(host.Theme()) {}

		Wui::WuiId Id(const std::string& suffix) const
		{
			return Wui::HashId((std::string(Prefix) + "." + suffix).c_str());
		}
		Wui::WuiRect Row()
		{
			const Wui::WuiRect row { Bounds.X, Y, Bounds.W, Theme.ControlHeight };
			Y += row.H + Theme.PadSmall;
			return row;
		}
		bool Group(const FabricField& f, bool openDefault)
		{
			bool& open = Ctx.Persist<bool>(Id("expand." + f.Key), openDefault);
			Wui::PropertyGroupHeaderDesc desc;
			desc.Label = f.Label.Text;
			desc.Term = f.Label.Term;
			desc.A11yLabel = TermText(f.Label);
			desc.Tooltip = f.Hint;
			desc.Open = open;
			if (Wui::PropertyGroupHeader(Ctx, Id(f.Key), Row(), desc, Theme).Toggled) open = !open;
			return open;
		}
		Wui::WuiRect Field(const FabricField& f)
		{
			const auto row = Row();
			Wui::PropertyRowDesc desc;
			desc.Label = f.Label.Text;
			desc.Term = f.Label.Term;
			desc.A11yLabel = TermText(f.Label);
			desc.A11yEnabled = false;
			desc.LabelWidth = Wui::PropertyRowLabelWidth(row);
			desc.Tooltip = f.Hint;
			return Wui::PropertyRow(Ctx, Id("row." + f.Key), row, desc, Theme).FieldRect;
		}
		void Read(const FabricField& f, const std::string& value)
		{
			DrawInspectorReadOnlyRow(Host, Ctx, Row(), Prefix, f.Key.c_str(), f.Label.Text, value, f.Hint + "\n" + value);
		}
		// Keep the same field ID and saved value while a policy overrides it.
		void Disabled(const FabricField& f, const char* kind, const std::string& value, const std::string& display)
		{
			Wui::PropertyRowDesc desc;
			desc.Label = f.Label.Text;
			desc.Tooltip = f.Hint + "\n" + DisabledHint;
			desc.Enabled = desc.A11yEnabled = false;
			desc.A11yKind = kind;
			desc.A11yLabel = TermText(f.Label);
			desc.A11yValue = value;
			desc.InlineValue = true;
			desc.InlineValueText = display;
			Wui::PropertyRow(Ctx, Id(f.Key), Row(), desc, Theme);
		}
		void Node(const FabricField& f, const Wui::WuiRect& r, const char* kind, const std::string& text)
		{
			Wui::Tooltip(Ctx, r, f.Hint);
			const auto id = Id(f.Key);
			RegisterNode(id, kind, r, f.Label.Text, text, Ctx.HitTestRaw(Visible, { r.X + r.W * 0.5f, r.Y + r.H * 0.5f }),
				f.Hint, Ctx.Focus() == id);
		}
		void Toggle(const FabricField& f, uint8_t& value)
		{
			if (!DisabledHint.empty())
			{
				Disabled(f, "checkbox", value ? "true" : "false", value ? Wui::Tr("panel.properties.common.on", "On")
					: Wui::Tr("panel.properties.common.off", "Off"));
				return;
			}
			DrawInspectorToggleRow(Host, Ctx, Row(), Visible, Prefix, f.Key.c_str(), f.Label.Text, f.Hint,
				value, Writable, &Changes, MarkSceneDirty);
		}
		template<typename T>
		void Integer(const FabricField& f, T& value, int64_t lo, int64_t hi)
		{
			DrawInspectorIntRow(Host, Ctx, Row(), Visible, Prefix, f.Key.c_str(), f.Label.Text, f.Hint,
				value, lo, hi, Writable, &Changes, MarkSceneDirty);
		}
		bool Number(const FabricField& f, float& value, float lo, float hi, const char* unit, int digits,
			bool persistent = true, float scale = 1.0f)
		{
			auto format = [&]() { return FormatFloatText(value * scale, digits) + (*unit ? " " : "") + unit; };
			if (!DisabledHint.empty()) { Disabled(f, "slider", format(), format()); return false; }
			if (!Writable) { Read(f, format()); return false; }
			const auto r = Field(f);
			auto displayed = value * scale;
			Wui::WuiNumberStyle style;
			style.Unit = unit;
			style.ValueWidth = r.W * 0.45f;
			style.Decimals = digits;
			// Fractional micrometres need a relative drag. An absolute slider spanning
			// 10,000 µm/N cannot resolve the silk/denim preset values with a mouse.
			bool edited = false;
			auto number = r;
			if (scale >= 1.e6f)
			{
				const float unitWidth = Ctx.MeasureTextWidth(unit, Theme.FontSizeSmall);
				const bool room = r.W > unitWidth + Theme.ControlHeight * 2 + Theme.PadSmall;
				if (room) number.W -= unitWidth + Theme.PadSmall;
				const float step = hi > 0.01f ? 0.2f : 0.005f;
				edited = Wui::DragFloat(Ctx, Id(f.Key), number, displayed, step, lo * scale, hi * scale, Theme);
				if (room) Wui::Label(Ctx, { r.X + r.W - unitWidth, r.Y + (r.H - Theme.FontSizeSmall) * 0.5f },
					unit, Theme.Text, Theme.FontSizeSmall);
			}
			else edited = Wui::DragBarFloat(Ctx, Id(f.Key), r, displayed, lo * scale, hi * scale, Theme, style);
			const bool changed = edited && std::isfinite(displayed) && displayed != value * scale;
			if (changed)
			{
				value = std::clamp(displayed / scale, lo, hi);
				if (persistent) Changes.push_back(f.Key);
			}
			Node(f, number, scale >= 1.e6f ? "drag-float" : "slider", format());
			return changed;
		}
		bool Choice(const FabricField& f, const std::vector<std::string>& options, int& index, bool search = false,
			bool acceptReselect = false)
		{
			if (options.empty()) return false;
			index = std::clamp(index, 0, int(options.size()) - 1);
			if (!DisabledHint.empty()) { Disabled(f, "combo", options[index], options[index]); return false; }
			if (!Writable) { Read(f, options[index]); return false; }
			const auto r = Field(f);
			const int previous = index;
			const bool picked = search ? Wui::SearchableCombo(Ctx, Id(f.Key), r, "", options, index, Theme)
				: Wui::Combo(Ctx, Id(f.Key), r, "", options, index, Theme);
			index = std::clamp(index, 0, int(options.size()) - 1);
			Node(f, r, search ? "searchable-combo" : "combo", options[index]);
			return index != previous || (acceptReselect && picked);
		}
		bool Text(const FabricField& f, std::string& value, Entity owner)
		{
			if (!Writable) { Read(f, value); return false; }
			const auto r = Field(f);
			const auto id = Id(f.Key);
			struct Buffer { Entity Owner; std::string Text; bool Active = false; };
			auto& edit = Ctx.Persist<Buffer>(Id("edit." + f.Key), {});
			if (!edit.Active || edit.Owner != owner) edit = { owner, value, false };
			Wui::TextFieldA11y a11y;
			a11y.Label = f.Label.Text;
			bool cancelled = false;
			const bool submitted = Wui::TextField(Ctx, id, r, edit.Text, Theme, &cancelled, &a11y);
			const bool finish = submitted || (edit.Active && Ctx.Focus() != id);
			edit.Active = Ctx.Focus() == id && !cancelled && !submitted;
			if (edit.Active) Ctx.SetTextInputActive(true, true);
			Node(f, r, "text-field", edit.Text);
			if (finish && !cancelled && value != edit.Text)
			{
				value = edit.Text;
				return true;
			}
			return false;
		}
		bool AssetChoice(const FabricField& f, AssetRef& ref, EditorAssetKind kind, const std::string& fallback)
		{
			std::string path = ref.HasPath() ? StringPool::Get().PathOf(ref.Path) : std::string();
			Editor::AssetFieldOptions options;
			options.Extensions = kind == EditorAssetKind::Cloth ? ".wcloth" : ".wmat";
			options.Owner = std::string(Prefix) + "." + f.Key;
			options.Tooltip = f.Hint;
			options.EmptyLabel = fallback;
			if (!DisabledHint.empty()) options.Tooltip += "\n" + DisabledHint;
			options.Enabled = Writable && DisabledHint.empty();
			if (!Editor::AssetReferenceField(Ctx, Id(f.Key), Field(f), TermText(f.Label), path, options, Host)
				|| !options.Enabled) return false;
			ref = path.empty() ? AssetRef{} : AssetRef::FromPath(path);
			Changes.push_back(f.Key);
			return true;
		}
		bool Action(const Wui::WuiRect& row, int index, int count, const FabricField& f, bool enabled = true,
			bool primary = false, const std::string& disabledHint = {})
		{
			const float width = (row.W - (count - 1) * Theme.PadSmall) / count;
			const Wui::WuiRect button { row.X + index * (width + Theme.PadSmall), row.Y, width, row.H };
			const auto tip = !Writable ? Wui::Tr("panel.properties.fabric.read_only", "Exit Play or Simulate to edit cloth.")
				: !enabled ? disabledHint : f.Hint;
			const auto text = Wui::EllipsizeMiddleToWidth(Ctx, f.Label.Text, std::max(0.0f, width - Theme.Pad * 2), Theme.FontSizeBody);
			const bool clicked = Wui::ButtonEx(Ctx, Id(f.Key), button, text, Theme, Writable && enabled, primary, tip);
			RegisterNode(Id(f.Key), "button", button, f.Label.Text, "", Writable && enabled &&
				Ctx.HitTestRaw(Visible, { button.X + button.W * 0.5f, button.Y + button.H * 0.5f }), tip, Ctx.Focus() == Id(f.Key));
			return clicked && Writable && enabled;
		}
	};

	std::string ClothFullHint()
	{
		return PhysicsSettings::Get().Cloth.Mode == ClothQualityMode::Full
			? Wui::Tr("panel.properties.fabric.full_hint", "Full quality ignores this saved value. Choose Adaptive or Custom budget in Project Settings > Physics to edit it.")
			: std::string();
	}

	std::string ClothModeLabel(ClothQualityMode mode)
	{
		switch (mode)
		{
		case ClothQualityMode::Full: return Wui::Tr("settings.physics.cloth_quality.option.full", "Full quality");
		case ClothQualityMode::Budget: return Wui::Tr("settings.physics.cloth_quality.option.budget", "Custom budget");
		default: return Wui::Tr("settings.physics.cloth_quality.option.adaptive", "Adaptive");
		}
	}

	void CommitClothRows(FabricRows& rows, Entity entity, const ClothAuthoring::Snapshot& before)
	{
		auto& work = ClothAuthoring::For(entity);
		auto& drag = rows.Ctx.Persist<InspectorDrag>(rows.Id("drag-session"), {});
		const auto previous = drag.Field;
		const bool changed = !rows.Changes.empty();
		const auto field = changed ? rows.Id(rows.Changes.front()) : previous;
		const bool continued = drag.Update(rows.Ctx, field);
		if (changed)
		{
			if (!continued) work.DragEnd.reset();
			ClothAuthoring::Commit(rows.Host, entity, before, Wui::Tr("panel.properties.fabric.edit", "Edit cloth"),
				continued || drag.Field ? std::string(rows.Prefix) + "." + rows.Changes.front() : std::string());
		}
		// Several cards share the same cloth snapshot. Only the owning card
		// can finish the gesture, after applying its last sample.
		if (!drag.Field && previous && Wui::HashId(work.DragField.c_str()) == previous)
			work.DragEnd.reset();
	}

	void CopyFabricValues(ClothInteractionComponent& c, const ClothMaterial& fabric)
	{
		c.Density = fabric.Density;
		c.WarpCompliance = fabric.WarpCompliance;
		c.WeftCompliance = fabric.WeftCompliance;
		c.ShearCompliance = fabric.ShearCompliance;
		c.BendCompliance = fabric.BendCompliance;
		c.Damping = fabric.Damping;
		c.Friction = fabric.Friction;
		c.Thickness = fabric.Thickness;
		c.TearStrain = fabric.TearStrain;
		c.AirDrag = fabric.AirDrag;
	}

	void MarkFabricValues(std::vector<std::string>& changed)
	{
		for (const auto* key : { "Density", "WarpCompliance", "WeftCompliance", "ShearCompliance", "BendCompliance",
			"Damping", "Friction", "Thickness", "TearStrain", "AirDrag", "OverrideMaterial" })
			if (std::find(changed.begin(), changed.end(), key) == changed.end()) changed.push_back(key);
	}

	void DiscardFabricEdits(Entity entity, ClothComponent& c, const ClothAuthoring::Snapshot& before,
		std::vector<std::string>& changed)
	{
		const auto& base = before.Base;
		if (base && base->Cloth.Fabric.HasPath() && base->Cloth.Fabric.Path == before.Cloth->Fabric.Path &&
			base->Cloth.Fabric.Identity == before.Cloth->Fabric.Identity)
		{
			// Keep instance-only edits (wind, gravity, collision switches, etc.).
			c.Material = base->Cloth.Material;
			c.Preset = base->Cloth.Preset;
			if (entity.HasComponent<ClothInteractionComponent>())
			{
				auto& settings = entity.GetComponent<ClothInteractionComponent>();
				const auto original = base->Interaction.value_or(ClothInteractionComponent {});
				CopyFabricValues(settings, Asset::ClothAssetIO::MaterialOf(original));
				settings.OverrideMaterial = original.OverrideMaterial;
				MarkFabricValues(changed);
			}
			changed.emplace_back("Material");
			changed.emplace_back("Preset");
		}
		ClothAuthoring::ApplyDraft(entity, nullptr);
	}

	void DrawGripFields(FabricRows& ui, Entity entity, ClothDamageComponent& c)
	{
		ui.Number({ "GrabResistance", "Grab resistance", "Higher values make the cloth harder to pull. Relative to the fabric response, 0.10-5.00x. Default 1.00x." },
			c.GrabResistance, 0.1f, 5.0f, "x", 2);
		ui.Number({ "GrabRadius", "Grab radius", "Spreads the pull along connected fabric. Range 0.010-0.300 m. Default 0.065 m." },
			c.GrabRadius, 0.01f, 0.3f, "m", 3);
		ui.Number({ "LocalTearLimit", "Tear length limit", "Local tear mode only. Maximum total rest length of torn edges since reset, excluding cuts. Range 0.010-5.000 m. Default 0.160 m." },
			c.LocalTearLimit, 0.01f, 5.0f, "m", 3);
		if (const auto* frame = ClothSystem::GetFrame(*entity.GetScene(), entity))
			ui.Read({ "TornLength", "Torn length", "Total rest length of stress tears since reset. Cuts are excluded. Changing modes does not repair damage." },
				FormatFloatText(frame->TornLength, 3) + " m");
	}

	float DrawFabricDamage(PanelHost& host, Wui::WuiContext& ctx, Wui::WuiRect rect, Wui::WuiRect visible,
		Entity entity, ClothDamageComponent& c, std::vector<std::string>& changed)
	{
		const auto before = ClothAuthoring::Capture(entity);
		FabricRows ui(host, ctx, rect, visible, "inspect.fabric.damage", changed);
		// The original stress toggle remains authoritative. Switching it off and
		// back on must restore the artist's previous local/unlimited choice.
		const bool tearing = before.Interaction && before.Interaction->Tearing;
		int mode = !tearing ? 0 : c.LimitedTearing ? 1 : 2;
		if (ui.Choice({ "TearMode", "Tear mode", "Sets Stress tearing on this instance. Off by default, full on new curtains. Cutting stays independent. Save the scene to keep these settings." },
			{ Wui::Tr("panel.properties.fabric.tear_off", "No tearing"),
			  Wui::Tr("panel.properties.fabric.tear_local", "Local tear"),
			  Wui::Tr("panel.properties.fabric.tear_full", "Full tear") }, mode))
		{
			if (!before.Interaction)
			{
				auto& interaction = entity.AddComponent<ClothInteractionComponent>();
				if (before.Cloth) Asset::ClothAssetIO::ApplyPreset(interaction, before.Cloth->Preset);
			}
			if (tearing != (mode != 0))
			{
				entity.GetComponent<ClothInteractionComponent>().Tearing = mode != 0;
				changed.emplace_back("Tearing");
			}
			if (mode != 0 && c.LimitedTearing != (mode == 1))
			{
				c.LimitedTearing = mode == 1;
				changed.emplace_back("LimitedTearing");
			}
		}
		DrawGripFields(ui, entity, c);
		if (ui.Group({ "FragmentSettings", "Fragment performance", "These settings apply to this cloth only. Save the scene to keep them." }, true))
		{
			const auto fullHint = ClothFullHint();
			ui.DisabledHint = fullHint;
			ui.Toggle({ "AutoPerformance", "Auto budget", "Adapt simulation work to the scene budget. On by default." }, c.AutoPerformance);
			ui.Number({ "InteractionPriority", "Priority", "Relative priority in the automatic budget. Larger values give this cloth more simulation time. Range 0.25–4.00x. Default 1.00x." },
				c.InteractionPriority, 0.25f, 4.0f, "x", 2);
			ui.DisabledHint.clear();
			ui.Toggle({ "FragmentSleep", "Sleep fragments", "Let supported, settled fragments rest independently. Grabs, impacts, wind and moving supports can wake them. On by default." }, c.FragmentSleep);
			ui.Number({ "WakeSensitivity", "Wake sensitivity", "Higher values let gentler disturbances wake resting fragments. Range 0.10–5.00x. Default 1.00x." },
				c.WakeSensitivity, 0.1f, 5.0f, "x", 2);
			ui.DisabledHint = fullHint;
			ui.Toggle({ "SimplifyMesh", "Simplify mesh", "Reduce interior geometry while keeping visible cut edges. On by default." }, c.SimplifyMesh);
			ui.Number({ "MinCutDetail", "Cut spacing", "Nearby cuts within this distance may share geometry. Range 0–20 mm. Default 2 mm." },
				c.MinCutDetail, 0.0f, 0.02f, "mm", 2, true, 1000.0f);
			ui.Toggle({ "RecycleDust", "Fade tiny scraps", "Fade scraps only when both their physical size and their screen coverage are negligible. On by default." }, c.RecycleDust);
			ui.Number({ "DustDelay", "Fade delay", "Wait this long before eligible scraps start to fade. Range 0–60 s. Default 5 s." },
				c.DustDelay, 0.0f, 60.0f, "s", 2);
			ui.DisabledHint.clear();
		}
		CommitClothRows(ui, entity, before);
		return ui.Y - rect.Y;
	}

	template<class Material>
	void DrawFabricValues(FabricRows& ui, Material& displayed)
	{
		ui.Number({ "Density", "Surface density", "Mass per area from the selected fabric." }, displayed.Density, 0.01f, 5, "kg/m²", 3);
		ui.Number({ "WarpCompliance", "Warp compliance", "Stretch along the warp. Larger values soften the fabric. Inherited by default." },
			displayed.WarpCompliance, 0, 0.01f, "μm/N", 3, true, 1.e6f);
		ui.Number({ "WeftCompliance", "Weft compliance", "Stretch along the weft. Larger values soften the fabric. Inherited by default." },
			displayed.WeftCompliance, 0, 0.01f, "μm/N", 3, true, 1.e6f);
		ui.Number({ "ShearCompliance", "Shear compliance", "In-plane shearing compliance from the selected fabric." },
			displayed.ShearCompliance, 0, 0.1f, "μm/N", 2, true, 1.e6f);
		ui.Number({ "BendCompliance", "Bend compliance", "Angular compliance across folds from the selected fabric." },
			displayed.BendCompliance, 0, 1, "", 6);
		ui.Number({ "Damping", "Damping", "Rate of velocity loss from the selected fabric." }, displayed.Damping, 0, 30, "/s", 2);
		ui.Number({ "Friction", "Friction", "Surface contact friction from the selected fabric." }, displayed.Friction, 0, 2, "", 3);
		ui.Number({ "Thickness", "Thickness", "Contact thickness from the selected fabric." }, displayed.Thickness, 0.0001f, 0.1f, "mm", 2, true, 1000.0f);
		ui.Number({ "TearStrain", "Tear strain", "Tensile strain that starts a tear. Inherited by default." }, displayed.TearStrain, 0.01f, 5, "%", 1, true, 100.0f);
		ui.Number({ "AirDrag", "Air drag", "Aerodynamic drag from the selected fabric." }, displayed.AirDrag, 0, 5, "", 2);
	}

	float DrawFabricPhysics(PanelHost& host, Wui::WuiContext& ctx, Wui::WuiRect rect, Wui::WuiRect visible,
		Entity entity, ClothInteractionComponent& c, std::vector<std::string>& changed)
	{
		const auto before = ClothAuthoring::Capture(entity);
		FabricRows ui(host, ctx, rect, visible, "inspect.fabric.physics", changed);
		FabricField interaction { "Interactions", "Interaction", "Enable contacts and pointer interaction. On by default." };
		interaction.Key = "Enabled";
		ui.Toggle(interaction, c.Enabled);
		ui.Toggle({ "AllowGrab", "Allow grab", "Pull the cloth around a free vertex. Release after a slip to grab again. On by default." }, c.AllowGrab);
		ui.Toggle({ "Cutting", "Allow cutting", "Allow freehand cuts independently of stress tears and their length limit. Off by default, on for new cloth presets." }, c.Cutting);
		ui.Toggle({ "Tearing", "Stress tearing", "Split edges above the tear strain. Re-enabling restores the previous tear mode. Off by default, on for new curtains." }, c.Tearing);
		ui.Toggle({ "TwoWay", "Transfer load", "Apply contact impulses to dynamic bodies. Off by default." }, c.TwoWay);
		ui.Toggle({ "CollideWorld", "World contacts", "Collide with terrain and rigid bodies. On by default." }, c.CollideWorld);
		ui.Toggle({ "CollideSkeleton", "Bone contacts", "Use skeletal collision capsules. On by default." }, c.CollideSkeleton);
		ui.Toggle({ "SelfCollision", "Self collision", "Keep folds of this cloth apart. On by default." }, c.SelfCollision);
		ui.Toggle({ "InterCollision", "Layer collision", "Collide with cloth in matching groups. On by default." }, c.InterCollision);
		ui.Integer({ "CollisionGroup", "Group mask", "A shared bit permits contact between layers. Default 1." }, c.CollisionGroup, 0, UINT32_MAX);
		ui.Number({ "CapsuleRadius", "Bone radius", "Default skeletal capsule radius, 0.09 m." }, c.CapsuleRadius, 0.005f, 1, "m", 3);
		ui.Number({ "GravityScale", "Gravity", "Multiplier for scene gravity. Default 1." }, c.GravityScale, 0, 5, "x", 2);
		ui.Integer({ "Substeps", "Substeps", "Fixed tick subdivisions. Default 4." }, c.Substeps, 1, 12);
		ui.Integer({ "Iterations", "Iterations", "Constraint iterations in each substep. Default 2." }, c.Iterations, 1, 16);
		if (ui.Group({ "FabricValues", "Physical properties", "Inherited from the asset or preset until edited." }, true))
		{
			const auto* mesh = ClothSystem::PeekAsset(*entity.GetScene(), entity);
			const auto preset = before.Cloth ? before.Cloth->Preset : uint8_t(2);
			const auto inherited = mesh && before.Cloth && (before.Cloth->Fabric.HasPath() || before.Preview)
				? mesh->Fabric : Asset::ClothAssetIO::Preset(preset);
			ui.Toggle({ "OverrideMaterial", "Override fabric", "Off by default. Editing a value copies the effective fabric into this instance." }, c.OverrideMaterial);
			auto displayed = c;
			if (!before.Interaction->OverrideMaterial || !c.OverrideMaterial) CopyFabricValues(displayed, inherited);
			const size_t count = changed.size();
			DrawFabricValues(ui, displayed);
			if (changed.size() != count || (!before.Interaction->OverrideMaterial && c.OverrideMaterial))
			{
				ClothAuthoring::BeginOverride(entity, before);
				CopyFabricValues(c, Asset::ClothAssetIO::MaterialOf(displayed));
				if (!before.Interaction->OverrideMaterial)
				{
					MarkFabricValues(changed);
					if (mesh && before.Cloth && before.Cloth->Fabric.HasPath() && before.Cloth->Preset != mesh->Preset)
					{
						entity.GetComponent<ClothComponent>().Preset = mesh->Preset;
						changed.emplace_back("Preset");
					}
				}
				c.OverrideMaterial = 1;
			}
		}
		CommitClothRows(ui, entity, before);
		return ui.Y - rect.Y;
	}

	void DrawBrushSettings(FabricRows& ui, Entity entity, const ClothComponent& c, std::array<float, 5>* rampStart = nullptr)
	{
		using namespace ClothAuthoring;
		auto& work = For(entity);
		Scene& scene = *entity.GetScene();
		if (work.Mode == Tool::Cut)
			ui.Number({ "CutRadius", "Cut radius", "Distance from the cut path. Use [ ] in the viewport. Default 12 mm." },
				work.CutRadius, 0.001f, 0.25f, "mm", 1, false, 1000);
		const bool painting = work.Mode == Tool::Paint || work.Mode == Tool::Smooth;
		if (painting || rampStart || c.DebugView == 6)
		{
			if (ui.Choice({ "Channel", "Weight map", "Blue to red represents low to high weights. Default Pin." },
				{ Wui::Tr("panel.properties.fabric.pin", "Pin"), Wui::Tr("panel.properties.fabric.distance", "Max distance"),
				  Wui::Tr("panel.properties.fabric.stiffness", "Stiffness"), Wui::Tr("panel.properties.fabric.thick", "Thickness"),
				  Wui::Tr("panel.properties.fabric.strength", "Strength") }, work.Channel))
				ClothSystem::SetWeightChannel(scene, entity, static_cast<uint8_t>(work.Channel));
		}
		if (painting || rampStart)
		{
			ui.Number({ "Radius", "Brush radius", "Distance along the surface. Use [ ] in the viewport. Default 0.12 m." },
				work.Radius, 0.005f, 5, "m", 3, false);
			ui.Number({ "Opacity", "Brush strength", "Blend per dab. Hold Shift to smooth. Default 50%." },
				work.Strength, 0.01f, 1, "%", 1, false, 100);
			if (work.Mode == Tool::Paint || rampStart)
			{
				const float lo = work.Channel >= 3 ? 0.01f : 0;
				const float hi = work.Channel == 0 ? 1.0f : work.Channel == 1 ? 100.0f : 4.0f;
				ui.Number({ "Weight", "Target value", "Pin 1 locks a vertex. Distance is in metres. Other maps default to a multiplier of 1." },
					work.Values[work.Channel], lo, hi, work.Channel == 1 ? "m" : work.Channel ? "x" : "", 3, false);
				if (rampStart)
					ui.Number({ "RampStart", "Gradient start", "Value at the start of the UV drag. Defaults to this channel's minimum." },
						(*rampStart)[work.Channel], lo, hi, work.Channel == 1 ? "m" : work.Channel ? "x" : "", 3, false);
			}
		}
	}

	void DrawClothQuality(FabricRows& ui, const ClothFrame& frame)
	{
		const auto missing = Wui::Tr("panel.properties.fabric.unavailable", "Unavailable");
		auto policy = ClothModeLabel(frame.Quality.Mode);
		if (frame.Quality.Mode != ClothQualityMode::Full)
			policy += "  " + FormatFloatText(frame.Quality.TargetMs(), 2) + " ms";
		ui.Read({ "EffectiveQuality", "Active quality", "Mode and scene budget used by this frame. Full quality has no time target. The project defaults to Adaptive at 6 ms." }, policy);
		ui.Read({ "EffectiveSolver", "Substeps / iterations", "Actual substeps per physics tick and constraint iterations per substep. Unavailable until the first step." },
			frame.EffectiveSubsteps && frame.EffectiveIterations
				? std::to_string(frame.EffectiveSubsteps) + " / " + std::to_string(frame.EffectiveIterations) : missing);
		ui.Read({ "EffectiveDetail", "Detail / drawn", "Requested subdivisions per edge after simulation adjustments and the actual render subdivisions. The second value needs a rendered sample." },
			std::to_string(frame.Detail) + "x / " + (frame.RenderDetail ? std::to_string(frame.RenderDetail) + "x" : missing));

		std::string reasons;
		const auto reason = [&](uint32_t mask, const char* key, const char* label)
		{
			if (!(frame.QualityReasons & mask)) return;
			if (!reasons.empty()) reasons += " / ";
			reasons += Wui::Tr(key, label);
		};
		reason(ClothQualityPressure, "panel.properties.fabric.quality_pressure", "Budget pressure");
		reason(ClothQualityDistance, "panel.properties.fabric.quality_distance", "Distance");
		reason(ClothQualityInteraction, "panel.properties.fabric.quality_interaction", "Interaction");
		reason(ClothQualitySafety, "panel.properties.fabric.quality_safety", "Stability");
		reason(ClothQualitySleeping, "panel.properties.fabric.quality_sleeping", "Sleep");
		reason(ClothQualityHardware, "panel.properties.fabric.quality_hardware", "Hardware limit");
		ui.Read({ "QualityReasons", "Quality factors", "Distance and budget pressure can reduce detail. Interaction and stability can require more work. Settled fragments may sleep. Hardware can limit rendering." },
			reasons.empty() ? Wui::Tr("panel.properties.fabric.quality_unchanged", "No adjustment") : reasons);
	}

	void DrawClothDiagnostics(FabricRows& ui, Entity entity, ClothComponent& c)
	{
		auto& work = ClothAuthoring::For(entity);
		Scene& scene = *entity.GetScene();
		// The brush's automatic heat map lives on the preview frame only. Picking
		// Weights explicitly (even if already shown) makes it the artist's choice.
		const auto* preview = ClothSystem::GetFrame(scene, entity);
		const bool automatic = work.AutoWeights && preview && preview->WeightPreview && ui.Writable;
		int debug = automatic ? 6 : c.DebugView;
		if (ui.Choice({ "DebugView", "Debug overlay", "Off by default. The brush previews weights temporarily. Choose an overlay to keep it after painting." },
			{ Wui::Tr("panel.properties.common.off", "Off"), Wui::Tr("panel.properties.fabric.wire", "Topology"),
			  Wui::Tr("panel.properties.fabric.pins", "Pins"), Wui::Tr("panel.properties.fabric.stress", "Stress"),
			  Wui::Tr("panel.properties.fabric.collision", "Collision"), Wui::Tr("panel.properties.fabric.contacts", "Contacts"),
			  Wui::Tr("panel.properties.fabric.weights", "Weights") }, debug, false, automatic))
		{
			work.AutoWeights = false;
			ClothSystem::SetWeightPreview(scene, entity, false);
			if (c.DebugView != debug)
			{
				c.DebugView = static_cast<uint8_t>(debug);
				ui.Changes.emplace_back("DebugView");
			}
		}
		if (const auto* frame = ClothSystem::GetFrame(scene, entity))
		{
			if (!frame->Error.empty()) ui.Read({ "Problem", "Simulation error", "Check the source model, asset and binding." }, frame->Error);
			DrawClothQuality(ui, *frame);
			ui.Read({ "Timing", "Solver / vertices", "Scene cloth solver time and total simulation vertices on this cloth, including sleeping fragments." },
				FormatFloatText(frame->SolverMs, 3) + " ms  /  " + std::to_string(frame->Positions.size()));
			ui.Read({ "Contact", "Depth / speed", "Peak penetration and vertex speed in the last step." },
				FormatFloatText(frame->MaxPenetration * 1000, 2) + " mm  /  " + FormatFloatText(frame->MaxSpeed, 2) + " m/s");
			ui.Read({ "Breaks", "Tears / cuts", "Torn edges and cut segments since reset." },
				std::to_string(frame->TornEdges) + "  /  " + std::to_string(frame->CutSegments));
			if (ui.Group({ "FragmentStats", "Fragments and timings", "Latest simulation and rendering samples. CPU and GPU work may overlap." }, false))
			{
				ui.Read({ "ActiveFragments", "Active pieces", "Connected pieces currently being simulated." }, std::to_string(frame->ActiveFragments));
				ui.Read({ "SleepingFragments", "Sleeping pieces", "Settled pieces that can wake when disturbed." }, std::to_string(frame->SleepingFragments));
				ui.Read({ "ActiveVertices", "Active vertices", "Vertices in active pieces." }, std::to_string(frame->ActiveVertices));
				ui.Read({ "ContactConstraints", "Contacts", "Contact constraints in the latest physics step." }, std::to_string(frame->ContactConstraints));
				ui.Read({ "RecycledFragments", "Scraps removed", "Tiny scraps retired since reset." }, std::to_string(frame->RecycledFragments));
				ui.Read({ "PerformancePressure", "Budget pressure", "How strongly the automatic budget is reducing work, from zero to full pressure." },
					FormatFloatText(frame->PerformancePressure * 100.0f, 1) + " %");
				const auto duration = [&](const FabricField& field, float ms) {
					ui.Read(field, ms >= 0.0f && std::isfinite(ms) ? FormatFloatText(ms, 3) + " ms" :
						Wui::Tr("panel.properties.fabric.unavailable", "Unavailable"));
				};
				duration({ "SolveMs", "Scene solve", "Constraint solve time for all cloth in the scene." }, frame->SolveMs);
				duration({ "CollisionMs", "Scene collision", "Contact processing time for all cloth in the scene." }, frame->CollisionMs);
				duration({ "CutMs", "Cutting", "CPU time spent processing cuts in the latest sample. Some work can overlap topology updates." }, frame->CutMs);
				duration({ "TopologyMs", "Topology", "Time spent updating this mesh after cuts and tears." }, frame->TopologyMs);
				duration({ "PublishMs", "Publish", "Time spent preparing this cloth for display." }, frame->PublishMs);
				duration({ "GpuMs", "Scene cloth GPU", "Last valid GPU timing for all cloth in the scene. Unavailable until a sample arrives." }, frame->GpuMs);
			}
		}
		if (!work.Error.empty()) ui.Read({ "Warning", "Cloth warning", "Correct the input and try again." }, work.Error);
	}

	void DrawClothTools(FabricRows& ui, Entity entity, ClothComponent& c)
	{
		using namespace ClothAuthoring;
		auto& work = For(entity);
		Scene& scene = *entity.GetScene();
		const bool paused = ClothSystem::IsPaused(scene, entity);
		const auto buttons = ui.Row();
		FabricField pause = paused
			? FabricField("Resume", "Resume", "Resume the simulation from this frame.")
			: FabricField("Pause", "Pause", "Freeze the preview. Running by default.");
		pause.Key = "Pause";
		if (ui.Action(buttons, 0, 3, pause, c.Enabled != 0, paused, Wui::Tr("panel.properties.fabric.enable_first", "Enable cloth first.")))
			ClothSystem::SetPaused(scene, entity, !paused);
		if (ui.Action(buttons, 1, 3, { "Step", "Step", "Pause and advance one fixed tick." }, c.Enabled != 0, false,
			Wui::Tr("panel.properties.fabric.enable_first", "Enable cloth first.")))
		{
			ClothSystem::SetPaused(scene, entity, true);
			ClothSystem::SingleStep(scene, entity);
		}
		if (ui.Action(buttons, 2, 3, { "Reset", "Reset", "Restore rest geometry and clear transient cuts and grabs. Painted weights are retained." }))
		{
			ClothSystem::Release(scene, entity);
			ClothSystem::Reset(scene, entity);
			work.Error.clear();
		}
		int tool = static_cast<int>(work.Mode);
		if (ui.Choice({ "Tool", "Viewport tool", "Use the left mouse button. Esc exits. Default Select." },
			{ Wui::Tr("panel.properties.fabric.select", "Select"), Wui::Tr("panel.properties.fabric.grab", "Grab"),
			  Wui::Tr("panel.properties.fabric.cut", "Cut"), Wui::Tr("panel.properties.fabric.brush", "Paint"),
			  Wui::Tr("panel.properties.fabric.smooth", "Smooth") }, tool))
		{
			SetTool(work, static_cast<Tool>(tool));
			work.Error.clear();
			// Re-selecting the viewport mode also activates the hierarchy tab. Keep the
			// artist's brush and weight controls in view when the two panels share a dock.
			if (work.Mode != Tool::Select && ui.Host.GetEditorToolMode() != EditorToolMode::Select)
			{
				ui.Host.SetEditorToolMode(EditorToolMode::Select);
				ui.Host.ActivatePanel("properties");
			}
		}
		DrawBrushSettings(ui, entity, c);
		DrawClothDiagnostics(ui, entity, c);
	}

	void DrawClothBinding(FabricRows& ui, Entity owner, ClothComponent& c)
	{
		const auto& registry = std::as_const(*owner.GetScene()).GetRegistry();
		std::vector<uint64_t> ids { 0 };
		std::vector<std::string> targets { Wui::Tr("panel.properties.fabric.self", "Owner") };
		for (const auto handle : registry.view<UUIDComponent, SkinnedMeshRendererComponent>())
		{
			if (handle == static_cast<entt::entity>(owner)) continue;
			const auto id = static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID);
			const auto* name = registry.try_get<TagComponent>(handle);
			const auto label = name ? std::string(StringPool::Get().NameOf(name->Tag)) : std::string();
			ids.push_back(id);
			targets.push_back(label + "  #" + std::to_string(id));
		}
		int selected = int(std::find(ids.begin(), ids.end(), c.TargetEntityUuid) - ids.begin());
		if (selected == int(ids.size()))
		{
			targets.push_back(Wui::Tr("panel.properties.fabric.missing", "Missing") + "  #" + std::to_string(c.TargetEntityUuid));
			ids.push_back(c.TargetEntityUuid);
		}
		if (ui.Choice({ "TargetEntityUuid", "Binding target", "Follow a skinned entity by UUID with a local transform offset. Defaults to the owner." },
			targets, selected, true))
		{
			c.TargetEntityUuid = ids[selected];
			ui.Changes.emplace_back("TargetEntityUuid");
		}
	}

	void DrawClothBones(FabricRows& ui, Entity owner, const ClothComponent& c, ClothAuthoring::AssetFields* fields = nullptr)
	{
		using namespace ClothAuthoring;
		const Fabric* current = fields ? fields->Current.get() : ClothSystem::PeekAsset(*owner.GetScene(), owner);
		if (!current) return;
		Entity target = c.TargetEntityUuid ? owner.GetScene()->GetEntityByUUID(c.TargetEntityUuid) : owner;
		std::vector<std::string> bones;
		if (target.IsValid() && target.HasComponent<SkinnedMeshRendererComponent>())
		{
			const auto& model = target.GetComponent<SkinnedMeshRendererComponent>().Mesh;
			if (model.HasPath())
			{
				if (auto mesh = Mesh::LoadWModel(model.Path))
				{
					if (const auto* src = mesh->GetSkinSourceData())
					{
						std::unordered_set<std::string> seen;
						for (const auto& skin : src->Skins)
							for (const auto joint : skin.JointNodes)
								if (joint < src->Nodes.size() && !src->Nodes[joint].Name.empty() &&
									seen.insert(src->Nodes[joint].Name).second) bones.push_back(src->Nodes[joint].Name);
					}
				}
			}
		}
		const auto bone = [&](FabricField field, const std::string& suffix, std::string& name, bool optional)
		{
			field.Key += suffix;
			if (bones.empty()) return ui.Text(field, name, owner);
			auto items = bones;
			if (optional) items.insert(items.begin(), Wui::Tr("panel.properties.fabric.automatic", "Automatic"));
			int idx = optional && name.empty() ? 0 : int(std::find(items.begin(), items.end(), name) - items.begin());
			if (idx == int(items.size())) items.push_back(name);
			if (!ui.Choice(field, items, idx, true)) return false;
			name = optional && idx == 0 ? std::string() : items[idx];
			return true;
		};
		std::string anchor = current->AnchorBone;
		auto colliders = current->Colliders;
		bool edited = bone({ "AnchorBone", "Anchor bone", "Move attachment points with this joint. Empty uses automatic binding." }, "", anchor, true);
		for (size_t i = 0; i < colliders.size(); ++i)
		{
			auto& collider = colliders[i];
			const std::string suffix = "." + std::to_string(i);
			edited |= bone({ "StartBone", "Start bone", "First capsule endpoint. Defaults to the first joint." }, suffix, collider.StartBone, false);
			edited |= bone({ "EndBone", "End bone", "Second endpoint. Pick the same bone to create a sphere." }, suffix, collider.EndBone, false);
			FabricField radius { "BoneRadius", "Contact radius", "Capsule radius. Defaults to the instance bone radius." };
			radius.Key += suffix;
			edited |= ui.Number(radius, collider.Radius, 0.001f, 10, "m", 3, false);
			FabricField remove { "RemoveBone", "Remove capsule", "Remove this joint pair from the working copy." };
			remove.Key += suffix;
			if (ui.Action(ui.Row(), 0, 1, remove))
			{
				colliders.erase(colliders.begin() + i);
				edited = true;
				break;
			}
		}
		const auto hint = bones.empty() ? Wui::Tr("panel.properties.fabric.need_bones", "Bind a skinned model with named joints first.")
			: Wui::Tr("panel.properties.fabric.bone_limit", "A cloth asset supports up to 256 capsules.");
		if (ui.Action(ui.Row(), 0, 1, { "AddBone", "Add capsule", "Add a joint pair and set the radius. Save the cloth to persist it." },
			!bones.empty() && colliders.size() < 256, false, hint))
		{
			const float radius = owner.HasComponent<ClothInteractionComponent>()
				? owner.GetComponent<ClothInteractionComponent>().CapsuleRadius : ClothInteractionComponent {}.CapsuleRadius;
			colliders.push_back({ bones.front(), bones.size() > 1 ? bones[1] : bones.front(), radius });
			edited = true;
		}
		if (edited)
		{
			auto draft = std::make_shared<Fabric>(*current);
			draft->AnchorBone = std::move(anchor);
			draft->Colliders = std::move(colliders);
			if (fields) fields->Edited = std::move(draft);
			else if (ApplyDraft(owner, draft)) ui.Changes.emplace_back("Fabric");
		}
	}

	float DrawFabricInspector(PanelHost& host, Wui::WuiContext& ctx, Wui::WuiRect rect, Wui::WuiRect visible,
		Entity entity, ClothComponent& c, std::vector<std::string>& changed)
	{
		using namespace ClothAuthoring;
		FabricRows ui(host, ctx, rect, visible, "inspect.fabric", changed);
		const auto before = Capture(entity);
		auto& work = For(entity);
		ui.Toggle({ "Enabled", "Simulate cloth", "Run the cloth solver in the scene. On by default." }, c.Enabled);
		DrawClothTools(ui, entity, c);
		const bool bindingChanged = ui.AssetChoice({ "Fabric", "Cloth asset", "Bind a .wcloth file or use the shape settings. Switching drops pending asset edits. Ctrl+Z restores them." },
			c.Fabric, EditorAssetKind::Cloth, Wui::Tr("panel.properties.fabric.procedural", "Procedural"));
		if (bindingChanged) DiscardFabricEdits(entity, c, before, changed);
		if (c.Fabric.HasPath() && ui.Action(ui.Row(), 0, 1, { "OpenEditor", "Open cloth editor", "Edit the saved asset separately. Instance overrides stay in the level." }))
			host.OpenAsset(std::string(StringPool::Get().PathOf(c.Fabric.Path)));
		if (ui.AssetChoice({ "Material", "Surface material", "Use a .wmat for this instance. Empty inherits the asset material." },
			c.Material, EditorAssetKind::Material, Wui::Tr("panel.properties.fabric.inherit", "From asset")))
			BeginOverride(entity, before);

		auto* settings = entity.HasComponent<ClothInteractionComponent>() ? &entity.GetComponent<ClothInteractionComponent>() : nullptr;
		const auto* current = ClothSystem::PeekAsset(*entity.GetScene(), entity);
		int preset = c.Fabric.HasPath() && current && (!settings || !settings->OverrideMaterial) ? current->Preset : c.Preset;
		if (ui.Choice({ "Preset", "Fabric preset", "Start from a fabric recipe. Default linen. On an asset, use the instance override." },
			{ Wui::Tr("panel.properties.fabric.silk", "Silk"), Wui::Tr("panel.properties.fabric.cotton", "Cotton"),
			  Wui::Tr("panel.properties.fabric.linen", "Linen"), Wui::Tr("panel.properties.fabric.denim", "Denim"),
			  Wui::Tr("panel.properties.fabric.leather", "Leather"), Wui::Tr("panel.properties.fabric.canvas", "Canvas") }, preset))
		{
			BeginOverride(entity, before);
			c.Preset = static_cast<uint8_t>(preset);
			if (!settings && c.Fabric.HasPath()) settings = &entity.AddComponent<ClothInteractionComponent>();
			if (settings)
			{
				Asset::ClothAssetIO::ApplyPreset(*settings, c.Preset);
				settings->OverrideMaterial = (c.Fabric.HasPath() || work.Preview) ? 1 : 0;
				MarkFabricValues(changed);
			}
			changed.emplace_back("Preset");
		}
		if (!before.Damage && ui.Action(ui.Row(), 0, 1, { "AddDamage", "Add grip, tearing and fragments", "Add grip, tear limits and fragment settings to this instance. Keep current tearing and cutting permissions." }))
		{
			entity.AddComponent<ClothDamageComponent>();
			changed.emplace_back("ClothDamageComponent");
			if (!settings)
			{
				settings = &entity.AddComponent<ClothInteractionComponent>();
				Asset::ClothAssetIO::ApplyPreset(*settings, c.Preset);
				changed.emplace_back("ClothInteractionComponent");
			}
		}
		if (!settings && ui.Action(ui.Row(), 0, 1, { "AddInteraction", "Add cloth interaction", "Expose collisions, fabric tuning and destruction controls." }))
		{
			auto& added = entity.AddComponent<ClothInteractionComponent>();
			Asset::ClothAssetIO::ApplyPreset(added, c.Preset);
			changed.emplace_back("Preset");
		}
		ui.Number({ "WindScale", "Wind response", "Coupling to weather and local wind. Default 1." }, c.WindScale, 0, 5, "x", 2);
		ui.Integer({ "Detail", "Render detail", "Subdivisions per triangle edge (1–6). Default 4. Higher levels smooth the surface without increasing simulation density." }, c.Detail, 1, MaxClothDetail);
		ui.DisabledHint = ClothFullHint();
		ui.Toggle({ "AutoLod", "Automatic LOD", "Reduce detail at distance. On by default." }, c.AutoLod);
		ui.DisabledHint.clear();
		if (ui.Group({ "Source", "Mesh and binding", "Generated meshes use local dimensions before entity scale." }, true))
		{
			DrawClothBinding(ui, entity, c);
			const bool procedural = !c.Fabric.HasPath() && !work.Preview;
			if (!procedural)
				ui.Read({ "SourceHint", "Mesh source", "Clear the cloth asset or discard pending edits to change the generated mesh." },
					work.Preview ? Wui::Tr("panel.properties.fabric.unsaved", "Unsaved copy") : Wui::Tr("panel.properties.fabric.inherit", "From asset"));
			const bool editable = ui.Writable;
			ui.Writable = editable && procedural;
			int shape = !procedural && current ? current->Shape : c.Shape;
			if (ui.Choice({ "Shape", "Shape", "Procedural geometry. Default curtain. Custom uses the owner's model." }, ShapeNames(), shape))
			{
				c.Shape = static_cast<uint8_t>(shape);
				changed.emplace_back("Shape");
			}
			int32_t submesh = !procedural && current ? current->TargetSubmesh : c.TargetSubmesh;
			ui.Integer({ "TargetSubmesh", "Submesh", "Global submesh index within the selected mesh range. Default -1 uses all submeshes in that range." },
				submesh, -1, 65535);
			if (ui.Writable) c.TargetSubmesh = submesh;
			ui.Writable = editable && procedural && c.Shape != 6;
			ui.Number({ "Width", "Width", "Generated width or skirt circumference. Default 1.6 m before scaling." }, c.Width, 0.05f, 100, "m", 2);
			ui.Number({ "Length", "Length", "Generated drop or depth. Default 1.2 m before scaling." }, c.Length, 0.05f, 100, "m", 2);
			ui.Integer({ "Columns", "Columns", "Simulation vertices across. Default 33." }, c.Columns, 3, 128);
			ui.Integer({ "Rows", "Rows", "Simulation vertices along the length. Default 33." }, c.Rows, 3, 128);
			ui.Writable = editable;
		}
		if (ui.Group({ "Rig", "Anchor and capsules", "Edit the working copy. Save the cloth to share these settings." }, false))
			DrawClothBones(ui, entity, c);

		CommitClothRows(ui, entity, before);
		if (work.Base)
		{
			ui.Read({ "Pending", "Asset edits", "Save these edits separately before closing the scene." },
				Wui::Tr("panel.properties.fabric.unsaved", "Unsaved copy"));
			if (ui.Action(ui.Row(), 0, 1, { "Discard", "Discard asset edits", "Reload the mesh, weights and rig. Revert material overrides edited on this asset. Ctrl+Z restores the working copy." }))
			{
				const auto draftBefore = Capture(entity);
				DiscardFabricEdits(entity, c, draftBefore, changed);
				Commit(host, entity, draftBefore, Wui::Tr("panel.properties.fabric.discard_cmd", "Discard cloth edits"));
			}
		}
		ui.Text({ "Path", "Save as path", "New project-relative path ending in .wcloth. Existing files are protected." }, work.SaveAs, entity);
		const std::string path = c.Fabric.HasPath() ? std::string(StringPool::Get().PathOf(c.Fabric.Path)) : "";
		const auto saveRow = ui.Row();
		const bool hasProjectFile = !path.empty() && path.rfind("engine/", 0) != 0;
		const auto save = [&](const std::string& destination, bool copy)
		{
			if (!Save(host, entity, destination, copy)) { host.Notify(work.Error); return; }
			changed.emplace_back("Fabric");
			if (before.Cloth->Material.HasPath()) changed.emplace_back("Material");
			if (before.Interaction && before.Interaction->OverrideMaterial) changed.emplace_back("OverrideMaterial");
		};
		if (ui.Action(saveRow, 0, 2, { "Save", "Save cloth", "Save mesh edits and material overrides to the shared file. This instance then inherits the saved values. Ctrl+Z undoes both." },
			hasProjectFile && !bindingChanged, hasProjectFile && bool(work.Preview),
			Wui::Tr("panel.properties.fabric.copy_first", "Save a project copy first.")))
			save(path, false);
		if (ui.Action(saveRow, 1, 2, { "SaveAs", "Save as and bind", "Create a new asset UUID, bind this instance and inherit the saved material overrides. Ctrl+Z undoes all three." },
			!work.SaveAs.empty() && !bindingChanged, !hasProjectFile, Wui::Tr("panel.properties.fabric.enter_path", "Enter a relative project path.")))
			save(work.SaveAs, true);
		return ui.Y - rect.Y;
	}
}

#include "WUI/Panels/ClothAssetEditorPanel_Inspector.inl"
