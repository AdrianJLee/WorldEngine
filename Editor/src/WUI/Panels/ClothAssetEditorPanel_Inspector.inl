// Included next to the level inspector so the two surfaces use the same
// controls, ranges, conversions and rig picker. No level commands here.
float ClothAuthoring::DrawAssetFields(PanelHost& host, Wui::WuiContext& ctx, Wui::WuiRect bounds,
	Wui::WuiRect visible, AssetFields& fields)
{
	std::vector<std::string> changes;
	// Docked documents share one WUI context. Scope every edit buffer,
	// picker and group by the logical asset path, including inactive tabs.
	const std::string prefix = ctx.PanelId();
	FabricRows ui(host, ctx, bounds, visible, prefix.c_str(), changes);
	// These rows own a document draft or a private preview entity. Neither
	// edits the level, even when both panels share the same host.
	ui.MarkSceneDirty = false;
	ui.Writable = ui.Writable && fields.Editable;
	const auto& asset = *fields.Current;
	Entity owner = fields.Owner;
	auto* component = owner.IsValid() && owner.HasComponent<ClothComponent>()
		? &owner.GetComponent<ClothComponent>() : nullptr;
	if (fields.Tab == AssetTab::Fabric)
	{
		int preset = asset.Preset;
		auto material = asset.Fabric;
		FabricField presetField { "AssetPreset", "Fabric preset", "Choose a starting point for all ten physical values. Default linen." };
		presetField.Key = "Preset";
		if (ui.Choice(presetField,
			{ Wui::Tr("panel.properties.fabric.silk", "Silk"), Wui::Tr("panel.properties.fabric.cotton", "Cotton"),
			  Wui::Tr("panel.properties.fabric.linen", "Linen"), Wui::Tr("panel.properties.fabric.denim", "Denim"),
			  Wui::Tr("panel.properties.fabric.leather", "Leather"), Wui::Tr("panel.properties.fabric.canvas", "Canvas") }, preset, false, true))
		{
			material = Asset::ClothAssetIO::Preset(static_cast<uint8_t>(preset));
			changes.emplace_back("Preset");
		}
		AssetRef surface = asset.Material.empty() ? AssetRef {} : AssetRef::FromPath(asset.Material);
		ui.AssetChoice({ "AssetMaterial", "Surface material", "Surface used by every instance without an override. Empty uses the default cloth material." },
			surface, EditorAssetKind::Material, Wui::Tr("panel.cloth.default", "Default"));
		if (ui.Group({ "FabricValues", "Physical properties", "Inherited from the asset or preset until edited." }, true))
			DrawFabricValues(ui, material);
		if (!changes.empty())
		{
			auto next = std::make_shared<Fabric>(asset);
			next->Fabric = material;
			next->Preset = static_cast<uint8_t>(preset);
			if (std::find(changes.begin(), changes.end(), "AssetMaterial") != changes.end())
				next->Material = surface.HasPath() ? std::string(StringPool::Get().PathOf(surface.Path)) : "";
			fields.Edited = std::move(next);
		}
		ui.Read({ "Shape", "Shape", "Shape of the stored rest mesh." }, ShapeNames()[asset.Shape]);
		ui.Read({ "RestMesh", "Vertices / faces", "Rest mesh counts. Test cuts never change the asset." },
			std::to_string(asset.Vertices.size()) + " / " + std::to_string(asset.Indices.size() / 3));
		ui.Read({ "Identity", "Asset ID", "Unique file identity. Save As creates a new ID." }, std::to_string(asset.Id));
	}
	else if (fields.Tab == AssetTab::Binding)
	{
		AssetRef model = fields.PreviewModel.empty() ? AssetRef {} : AssetRef::FromPath(fields.PreviewModel);
		if (ui.AssetChoice({ "PreviewModel", "Preview character", "Pose the cloth on a model in this window only. Defaults to the source model or a mannequin for garments." },
			model, EditorAssetKind::Model, Wui::Tr("panel.cloth.no_model", "No character")))
			fields.PreviewModel = model.HasPath() ? std::string(StringPool::Get().PathOf(model.Path)) : "";
		if (!asset.Model.empty())
		{
			ui.Read({ "SourceModel", "Source model", "Original garment mesh and skin weights. Changing the preview character keeps this mapping." }, asset.Model);
			ui.Read({ "MeshRange", "Mesh / submesh", "Original binding range. A submesh of -1 includes the whole mesh." },
				std::to_string(asset.SourceMeshIndex) + " / " + std::to_string(asset.TargetSubmesh));
		}
		if (component)
		{
			// A free-standing cloth has no physical bone target until the artist
			// chooses one. Offer joints from the separate reference character
			// without changing the solver's target or the document.
			auto rig = *component;
			if (!rig.TargetEntityUuid && !fields.PreviewModel.empty() && !owner.HasComponent<SkinnedMeshRendererComponent>())
			{
				const auto& registry = static_cast<const Scene&>(*owner.GetScene()).GetRegistry();
				for (auto e : registry.view<SkinnedMeshRendererComponent, UUIDComponent>())
				{
					rig.TargetEntityUuid = uint64_t(registry.get<UUIDComponent>(e).ID);
					break;
				}
			}
			DrawClothBones(ui, owner, rig, &fields);
		}
	}
	else if (component)
	{
		// These controls are strictly local to the preview entity.
		auto& tools = For(owner);
		if (fields.Tab == AssetTab::Weights)
		{
			DrawBrushSettings(ui, owner, *component, fields.RampStart);
			if (fields.RampStart || tools.Mode == Tool::Paint || tools.Mode == Tool::Smooth)
			{
				uint8_t show = tools.AutoWeights;
				ui.Toggle({ "Heatmap", "Weight colors", "Display the selected channel from blue to red. On when entering paint mode." }, show);
				tools.AutoWeights = show != 0;
			}
			if (!tools.Error.empty()) ui.Read({ "Warning", "Cloth warning", "Correct the input and try again." }, tools.Error);
		}
		else
		{
			// No document draft or level command is created by a preview policy.
			// Inherited pages keep reading the project instead of caching a copy.
			const auto project = PhysicsSettings::Get().Cloth;
			if (!fields.Live)
				if (const auto* recorded = ClothSystem::GetFrame(*owner.GetScene(), owner))
					fields.PreviewQuality = recorded->Quality; // Read-only copy, never sent to the live stage.
			const auto readOnly = !fields.Live ? Wui::Tr("panel.cloth.quality_recorded", "Recorded frame. Return to Live to change the page quality.")
				: !ui.Writable ? Wui::Tr("panel.properties.fabric.read_only", "Exit Play or Simulate to edit cloth.") : std::string();
			ui.DisabledHint = readOnly;
			int mode = fields.PreviewQuality ? 1 + static_cast<int>(fields.PreviewQuality->Mode) : 0;
			if (ui.Choice({ "PreviewQuality", "Page quality", "Inherit the project by default. Override only this page until reload or close. Changing character keeps the override. Ctrl+Z undoes a change." },
				{ Wui::Tr("panel.properties.fabric.quality_inherit", "Inherit project"), ClothModeLabel(ClothQualityMode::Adaptive),
				  ClothModeLabel(ClothQualityMode::Full), ClothModeLabel(ClothQualityMode::Budget) }, mode))
			{
				if (mode == 0) fields.PreviewQuality.reset();
				else
				{
					if (!fields.PreviewQuality) fields.PreviewQuality = project;
					fields.PreviewQuality->Mode = static_cast<ClothQualityMode>(mode - 1);
				}
				changes.emplace_back("PreviewQuality");
			}
			if (readOnly.empty() && (!fields.PreviewQuality || fields.PreviewQuality->Mode != ClothQualityMode::Budget))
				ui.DisabledHint = Wui::Tr("panel.properties.fabric.preview_budget_disabled", "Choose Custom budget on this page to edit this value. Inherit project follows Project Settings > Physics.");
			float budget = fields.PreviewQuality.value_or(project).BudgetMs;
			if (ui.Number({ "PreviewBudget", "Page budget", "Target time for this preview only. Initially copied from the project (default 6 ms). Range 0.5–16 ms. Saved cloth and project settings stay unchanged." },
				budget, .5f, 16.f, "ms", 2, false) && fields.PreviewQuality)
			{
				fields.PreviewQuality->BudgetMs = budget;
				changes.emplace_back("PreviewBudget");
			}
			ui.DisabledHint.clear();
			const bool showChannel = component->DebugView == 6 && tools.Mode != Tool::Paint && tools.Mode != Tool::Smooth;
			if (!showChannel || tools.Mode != Tool::Cut)
				ui.Number({ "CutRadius", "Cut radius", "Distance from the cut path. Default 12 mm." },
					tools.CutRadius, 0.001f, 0.25f, "mm", 1, false, 1000);
			ui.Integer({ "Detail", "Render detail", "Subdivisions per triangle edge. Default 4." }, component->Detail, 1, MaxClothDetail);
			if (owner.HasComponent<ClothInteractionComponent>())
			{
				auto& interaction = owner.GetComponent<ClothInteractionComponent>();
				if (owner.HasComponent<ClothDamageComponent>())
				{
					auto& damage = owner.GetComponent<ClothDamageComponent>();
					int tearMode = !interaction.Tearing ? 0 : damage.LimitedTearing ? 1 : 2;
					FabricField tearing { "PreviewTear", "Tear mode", "Preview only. Curtains start with full tearing. Test cuts work in all three modes." };
					tearing.Key = "TearMode";
					if (ui.Choice(tearing, { Wui::Tr("panel.properties.fabric.tear_off", "No tearing"),
						Wui::Tr("panel.properties.fabric.tear_local", "Local tear"),
						Wui::Tr("panel.properties.fabric.tear_full", "Full tear") }, tearMode))
					{
						interaction.Tearing = tearMode != 0;
						damage.LimitedTearing = tearMode == 1;
					}
					DrawGripFields(ui, owner, damage);
				}
				ui.Toggle({ "SelfCollision", "Self collision", "Keep folds of this cloth apart. On by default." }, interaction.SelfCollision);
				ui.Toggle({ "CollideSkeleton", "Bone contacts", "Use skeletal collision capsules. On by default." }, interaction.CollideSkeleton);
				ui.Number({ "GravityScale", "Gravity", "Multiplier for scene gravity. Default 1." }, interaction.GravityScale, 0, 5, "x", 2);
			}
			if (showChannel)
				DrawBrushSettings(ui, owner, *component);
			DrawClothDiagnostics(ui, owner, *component);
		}
	}
	if (!changes.empty()) fields.Field = changes.front();
	return ui.Y - bounds.Y;
}
