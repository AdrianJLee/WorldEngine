// Included in MaterialEditorPanel_Parameters.cpp inside namespace World.
namespace
{
	// The same names, ranges and texture members drive inspection, edits and validation.
	struct FieldBinding
	{
		const char* Key;
		MaterialField Field;
		std::string MaterialDesc::* Texture = nullptr;
		float MaterialDesc::* Scalar = nullptr;
		void (Material::* Set)(float) = nullptr;
		float Min = 0.0f, Max = 1.0f;
	};
	constexpr FieldBinding kFields[] = {
		{ "name", MaterialField::Name },
		{ "base", MaterialField::BaseColor },
		{ "metallic", MaterialField::Metallic, nullptr, &MaterialDesc::Metallic, &Material::SetMetallic },
		{ "roughness", MaterialField::Roughness, nullptr, &MaterialDesc::Roughness, &Material::SetRoughness, 0.02f, 1.0f },
		{ "emissive", MaterialField::Emissive },
		{ "albedo", MaterialField::AlbedoTexture, &MaterialDesc::AlbedoTexture },
		{ "normal", MaterialField::NormalTexture, &MaterialDesc::NormalTexture },
		{ "mr_tex", MaterialField::MetallicRoughnessTexture, &MaterialDesc::MetallicRoughnessTexture },
		{ "occ_tex", MaterialField::OcclusionTexture, &MaterialDesc::OcclusionTexture },
		{ "emissive_tex", MaterialField::EmissiveTexture, &MaterialDesc::EmissiveTexture },
		{ "height_tex", MaterialField::HeightTexture, &MaterialDesc::HeightTexture },
		{ "occ_strength", MaterialField::OcclusionStrength, nullptr, &MaterialDesc::OcclusionStrength, &Material::SetOcclusionStrength },
		{ "alpha_cutoff", MaterialField::AlphaCutoff, nullptr, &MaterialDesc::AlphaCutoff, &Material::SetAlphaCutoff },
		{ "height_scale", MaterialField::HeightScale, nullptr, &MaterialDesc::HeightScale, &Material::SetHeightScale, 0.0f, 0.25f },
		{ "subsurface", MaterialField::Subsurface, nullptr, &MaterialDesc::Subsurface, &Material::SetSubsurface },
		{ "subsurface_color", MaterialField::SubsurfaceColor },
		{ "anisotropy", MaterialField::Anisotropy, nullptr, &MaterialDesc::Anisotropy, &Material::SetAnisotropy, -0.95f, 0.95f },
		{ "sheen", MaterialField::Sheen, nullptr, &MaterialDesc::Sheen, &Material::SetSheen },
		{ "clearcoat", MaterialField::ClearCoat, nullptr, &MaterialDesc::ClearCoat, &Material::SetClearCoat },
		{ "clearcoat_roughness", MaterialField::ClearCoatRoughness, nullptr, &MaterialDesc::ClearCoatRoughness, &Material::SetClearCoatRoughness, 0.04f, 1.0f },
		{ "shading_model", MaterialField::ShadingModel },
		{ "blend", MaterialField::BlendMode },
		{ "doublesided", MaterialField::DoubleSided },
		{ "sss_scatter_radius", MaterialField::SssScatterRadius, nullptr, &MaterialDesc::SssScatterRadius, &Material::SetSssScatterRadius, 0.02f, 1.0f },
		{ "iris_refraction_depth", MaterialField::IrisRefractionDepth, nullptr, &MaterialDesc::IrisRefractionDepth, &Material::SetIrisRefractionDepth, 0.0f, 0.5f },
		{ "iris_limbus_darkening", MaterialField::IrisLimbusDarkening, nullptr, &MaterialDesc::IrisLimbusDarkening, &Material::SetIrisLimbusDarkening },
		{ "wrinkle_normal_tex", MaterialField::WrinkleNormalTexture, &MaterialDesc::WrinkleNormalTexture },
		{ "wrinkle_strength", MaterialField::WrinkleStrength, nullptr, &MaterialDesc::WrinkleStrength, &Material::SetWrinkleStrength, 0.0f, 2.0f }
	};
	static_assert(std::size(kFields) == kMaterialFieldCount, "Every material field needs a UI binding");

	const FieldBinding* BindingFor(const std::string& key)
	{
		for (const auto& binding : kFields)
			if (key == binding.Key) return &binding;
		return nullptr;
	}

	std::string BlendLabel(MaterialBlendMode mode)
	{
		switch (mode)
		{
			case MaterialBlendMode::Transparent: return Wui::Tr("material.blend.transparent", "Transparent");
			case MaterialBlendMode::Masked: return Wui::Tr("panel.material.fields.short_masked", "Masked");
			case MaterialBlendMode::Additive: return Wui::Tr("material.blend.additive", "Additive");
			default: return Wui::Tr("material.blend.opaque", "Opaque");
		}
	}

	std::string ShadingLabel(MaterialShadingModel model)
	{
		switch (model)
		{
			case MaterialShadingModel::SubsurfaceSkin: return Wui::Tr("material.shading.skin", "Subsurface Skin");
			case MaterialShadingModel::Eye: return Wui::Tr("material.shading.eye", "Realistic Eye");
			case MaterialShadingModel::Hair: return Wui::Tr("material.shading.hair", "Hair Strands");
			case MaterialShadingModel::Unlit: return Wui::Tr("material.shading.unlit", "Unlit");
			default: return Wui::Tr("material.shading.default", "Default Lit");
		}
	}

	// Only the displayed value is localized. Searches, clipboard values and
	// serialized material fields retain their original identifiers.
	std::string FieldDisplayText(const MaterialDesc& desc, MaterialField field)
	{
		if (field == MaterialField::BlendMode) return BlendLabel(desc.BlendMode);
		if (field == MaterialField::ShadingModel) return ShadingLabel(desc.ShadingModel);
		if (field == MaterialField::DoubleSided)
			return desc.DoubleSided ? Wui::Tr("panel.properties.common.on", "On") : Wui::Tr("panel.properties.common.off", "Off");
		const auto text = MaterialIO::FormatFieldValue(desc, field);
		return field != MaterialField::Name && text == "(none)" ? Wui::Tr("panel.properties.asset_none", "(none)") : text;
	}

	std::string FieldSource(const Material* owner)
	{
		if (!owner) return Wui::Tr("panel.material.parent.engine", "Engine Default");
		return !owner->GetPath().empty() ? owner->GetPath() : owner->GetDesc().Name;
	}

	std::string ShaderDefaultSource(const Material& material)
	{
		return Wui::Tr("panel.material.fields.shader_default", "Shader default") + " " + material.ShaderPath();
	}

	std::string TextureState(bool overridden, const std::string& path)
	{
		if (!overridden) return Wui::Tr("panel.material.fields.follow", "Inherited");
		return path.empty() ? Wui::Tr("panel.material.fields.cleared", "Explicitly cleared")
			: Wui::Tr("panel.material.fields.assigned", "Assigned here");
	}

	std::string PublicKey(const std::string& name) { return "param." + name; }
}

bool MaterialEditorPanel::FieldForKey(const std::string& key, MaterialField* field)
{
	const auto* binding = BindingFor(key);
	if (binding && field) *field = binding->Field;
	return binding != nullptr;
}

MaterialEditorPanel::FieldState MaterialEditorPanel::StateOfField(MaterialField field) const
{
	const Material* owner = m_Material ? m_Material->FieldOwner(field) : nullptr;
	if (!owner) return FieldState::EngineDefault;
	return owner == m_Material.get() ? FieldState::Override : FieldState::Inherited;
}

const char* MaterialEditorPanel::FieldStateName(FieldState state)
{
	switch (state)
	{
		case FieldState::Override: return "override";
		case FieldState::Inherited: return "inherited";
		default: return "engine-default";
	}
}

std::string MaterialEditorPanel::FieldStateDoc(const RowPlan& row, FieldState state) const
{
	if (!m_Material) return {};
	const std::string value = FieldDisplayText(m_Material->GetDesc(), row.Field);
	const auto& parent = m_Material->ResolvedParent();
	if (state == FieldState::Override)
		return (IsLocalMaterial() ? Wui::Tr("panel.material.fields.slot_override", "Overridden on this slot")
			: Wui::Tr("panel.material.field.override.doc", "Overridden here:")) + " " + value
			+ "\n" + Wui::Tr("panel.material.field.override.revert", "Press the revert button to inherit from:")
			+ " " + FieldSource(parent ? parent->FieldOwner(row.Field) : nullptr);
	if (state == FieldState::Inherited)
		return Wui::Tr("panel.material.field.inherited.doc", "Inherited from:") + " "
			+ FieldSource(m_Material->FieldOwner(row.Field)) + " = " + value;
	return Wui::Tr("panel.material.field.engine.doc", "Engine default:") + " " + value;
}

int MaterialEditorPanel::GroupOverrideCount(const std::string& groupKey) const
{
	int count = 0;
	for (const auto& spec : kRowSpecs)
		if (groupKey == spec.Group && spec.HasReset &&
			FieldModified(spec.Key)) ++count;
	return count;
}

void MaterialEditorPanel::SetFieldToDefault(const std::string& key)
{
	MaterialField field;
	if (m_Material && FieldForKey(key, &field))
		m_Material->RevertField(field);
}

void MaterialEditorPanel::ResetAllMaterialFields()
{
	if (!m_Material || m_HistoryReadOnly) return;
	// Metadata, shader selection and quarantined overrides are not appearance parameters.
	for (const auto& item : kFields)
		if (item.Field != MaterialField::Name) m_Material->RevertField(item.Field);
	for (const auto& decl : m_Material->Params())
		if (m_Material->ParamOwner(decl.Name) == m_Material.get()) m_Material->RevertParam(decl.Name);
}

void MaterialEditorPanel::RefreshValidation(double now)
{
	m_Validation.clear();
	if (!m_Material) return;
	const auto& desc = m_Material->GetDesc();
	const auto checkTexture = [&](const std::string& key, const std::string& label, const std::string& path)
	{
		if (path.empty()) return;
		const auto info = Editor::TextureRefFactsFor(path);
		std::string problem, severity = "missing";
		if (!info.InContentRoot)
		{
			problem = Wui::Tr("panel.material.fields.outside", "Texture outside the content root");
			severity = "unreferenced";
		}
		else if (info.IsAsset && !info.AssetExists)
			problem = Wui::Tr("panel.material.fields.asset_missing", "Texture asset not found");
		else if (!info.IsAsset && !info.SourceExists)
			problem = Wui::Tr("panel.material.fields.image_missing", "Texture image not found");
		else if (info.IsAsset && (!info.Error.empty() || (!info.Embedded && !info.SourceExists)))
		{
			problem = Wui::Tr("panel.material.fields.invalid_texture", "Unreadable texture or missing source");
			if (!info.Source.empty()) problem += " (" + info.Source + ")";
			if (!info.Error.empty()) problem += " " + info.Error;
			severity = "missing-source";
		}
		if (!problem.empty()) m_Validation.push_back({ key, label + " — " + problem + " — " + path, severity });
	};
	const auto checkRange = [&](const std::string& key, const std::string& label, float value, float lo, float hi)
	{
		if (std::isfinite(value) && value >= lo && value <= hi) return;
		m_Validation.push_back({ key, label + " — " + Wui::Tr("panel.material.fields.range", "Out of range")
			+ " [" + FormatParamFloatText(lo) + ", " + FormatParamFloatText(hi) + "]  "
			+ FormatParamFloatText(value), "range" });
	};
	for (const auto& field : kFields)
	{
		const auto label = Wui::Tr(std::string("material.prop.") + field.Key, MaterialIO::FieldKey(field.Field));
		if (field.Texture) checkTexture(field.Key, label, desc.*field.Texture);
		if (field.Scalar) checkRange(field.Key, label, desc.*field.Scalar, field.Min, field.Max);
		if (field.Field == MaterialField::BaseColor || field.Field == MaterialField::SubsurfaceColor ||
			field.Field == MaterialField::Emissive)
		{
			const bool base = field.Field == MaterialField::BaseColor;
			const bool emissive = field.Field == MaterialField::Emissive;
			for (int i = 0; i < (base ? 4 : 3); ++i)
				checkRange(field.Key, label + " " + "RGBA"[i], base ? desc.BaseColor[i]
					: (emissive ? desc.Emissive[i] : desc.SubsurfaceColor[i]), 0.0f, emissive ? 8.0f : 1.0f);
		}
	}
	if (!m_Material->ShaderWarning().empty())
		m_Validation.push_back({ "shader_path", m_Material->ShaderWarning(), "shader" });
	for (const auto& decl : m_Material->Params())
	{
		const auto key = PublicKey(decl.Name);
		const auto value = m_Material->ResolvedParamValue(decl.Name);
		if (decl.Type == ParamType::Texture2D) checkTexture(key, decl.Name, value);
		if (decl.Type == ParamType::Float || decl.Type == ParamType::Int)
		{
			float parsed = 0;
			if (ParseParamFloat(value, &parsed)) checkRange(key, decl.Name, parsed, decl.Min, decl.Max);
			else m_Validation.push_back({ key, decl.Name + " — " + value, "type" });
		}
	}
	// Do not parse translated warning prose to identify the target. A missing declaration
	// gets a recoverable row of its own. A changed type still links to the declared field.
	for (const auto& param : m_Material->ParamOverrides())
	{
		if (m_Material->ParamOwner(param.Name) == m_Material.get()) continue;
		const auto* decl = FindParamDecl(m_Material->Params(), param.Name);
		std::string reason = decl ? Wui::Tr("panel.material.fields.incompatible", "Incompatible declaration")
			+ " (" + ParamTypeName(decl->Type) + ")"
			: Wui::Tr("panel.material.fields.undeclared", "Declaration no longer exists");
		m_Validation.push_back({ PublicKey(param.Name), param.Name + " — " + reason + " — "
			+ Wui::Tr("panel.material.fields.retained", "Stored value kept") + " " + param.Value
			+ " — " + m_Material->ShaderPath(), "incompatible" });
	}
	m_ValidationRevision = m_Material->GetRevision();
	m_ValidationPath = m_Path;
	m_ValidationTime = now;
	m_FieldLocale = Wui::LocalizationGeneration();
}
