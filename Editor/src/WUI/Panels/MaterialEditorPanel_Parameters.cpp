#include "MaterialEditorPanel_Internal.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/PanelTargets.h"
#include "World/WUI/WuiComponentRegistry.h"
#include "World/WUI/Widgets/WuiColorChannels.h"

#include <optional>
#include <set>

namespace World
{
using namespace MaterialEditorPanelDetail;

#include "MaterialEditorPanel_Validation.inl"

namespace
{
	// An empty string explicitly unbinds a texture. No override means inherit instead.
	void CommitTextureOverride(PanelHost& host, const Ref<Material>& material, MaterialField field,
		const std::string& param, const std::string& current, std::optional<std::string> next)
	{
		if (host.IsReadOnlyMode()) return;
		std::optional<std::string> before;
		if (param.empty() ? material->HasOverride(field) : material->HasParamOverride(param))
			before = current;
		if (before == next) return;
		if (!param.empty())
		{
			const auto* decl = FindParamDecl(material->Params(), param);
			if (!decl || decl->Type != ParamType::Texture2D) return;
			if (next) material->SetParamOverride(param, *next);
			else material->RevertParam(param);
		}
		else if (!next)
			material->RevertField(field);
		else
		{
			switch (field)
			{
				case MaterialField::AlbedoTexture: material->SetAlbedoTexture(*next); break;
				case MaterialField::NormalTexture: material->SetNormalTexture(*next); break;
				case MaterialField::MetallicRoughnessTexture: material->SetMetallicRoughnessTexture(*next); break;
				case MaterialField::OcclusionTexture: material->SetOcclusionTexture(*next); break;
				case MaterialField::EmissiveTexture: material->SetEmissiveTexture(*next); break;
				case MaterialField::HeightTexture: material->SetHeightTexture(*next); break;
				case MaterialField::WrinkleNormalTexture: material->SetWrinkleNormalTexture(*next); break;
				default: return;
			}
			material->OverrideField(field);
		}
		material->MarkDirty();
		Editor::InvalidateTextureRefCatalog();
	}

	RowControl RowControlForParam(const std::string& key)
	{
		if (key == "wrinkle_normal_tex")
			return RowControl::Asset;
		if (key == "sss_scatter_radius" || key == "wrinkle_strength"
			|| key == "iris_refraction_depth" || key == "iris_limbus_darkening")
			return RowControl::DragBar;
		return RowControlFor(key);
	}

	std::string ShaderResetText(const MaterialParamDecl& decl, const std::string& value)
	{
		if (decl.Type == ParamType::Texture2D && value.empty())
			return Wui::Tr("panel.properties.asset_none", "(none)");
		if (decl.Type == ParamType::Color)
		{
			float rgba[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			if (ParseParamFloatComponents(value, decl.Type, rgba, 4))
				return Wui::FormatComponentColor({ rgba[0], rgba[1], rgba[2], rgba[3] });
		}
		return decl.Unit.empty() ? value : value + " " + decl.Unit;
	}

	std::string MaterialResetText(const MaterialDesc& desc, MaterialField field)
	{
		if (field == MaterialField::BaseColor)
		{
			const auto& color = desc.BaseColor;
			return Wui::FormatComponentColor({ color.r, color.g, color.b, color.a });
		}
		return FieldDisplayText(desc, field);
	}

	std::string FieldHelp(const std::string& label, const std::string& doc)
	{
		// Some localized descriptions already include the full title.
		if (doc.empty()) return label;
		if (label.empty() || doc == label || doc.compare(0, label.size() + 1, label + "\n") == 0) return doc;
		return label + "\n" + doc;
	}

	constexpr float kFieldLine = 32.0f;
	constexpr float kFieldHeight = 24.0f;
	constexpr float kFieldNote = 20.0f;
	constexpr float kFieldGap = 4.0f;
	constexpr float kFieldInset = 16.0f;
	constexpr float kSectionBar = 28.0f;
	constexpr float kChildIndent = 12.0f;
	// SplitResetField reserves at most half the box plus a 1 px separator.
	// A square field deliberately suppresses the selector's regular drop arrow.
	constexpr float kTextureButtonWidth = 2.f * (kFieldHeight + 1.f);

	// Measure once against the unfiltered column. Typing a query must never move a slider.
	float FieldLabelWidth(float width)
	{
		return std::clamp(std::round((width + 2.f * kFieldInset + 8.f) * .28f / 4.f) * 4.f, 92.f, 128.f);
	}

	// The keyboard step is 1% of the range. Keep binary round-off out of the
	// hint without changing the precision of stored or edited parameter values.
	std::string FieldStepText(float low, float high)
	{
		char text[32] {};
		std::snprintf(text, sizeof(text), "%.6g", (static_cast<double>(high) - low) * .01);
		return text;
	}

	std::string ShortFieldLabel(const std::string& key, const std::string& label)
	{
		if (key == "mr_tex") return Wui::Tr("panel.material.fields.short_mr", "Metal / Rough Map");
		if (key == "occ_tex") return Wui::Tr("panel.material.fields.short_ao", "Occlusion Map");
		if (key == "clearcoat") return Wui::Tr("panel.material.fields.short_coat", "Clear Coat");
		if (key == "height_tex") return Wui::Tr("panel.material.fields.short_height", "Height Map");
		if (key == "subsurface") return Wui::Tr("panel.material.fields.short_subsurface", "Subsurface");
		if (key == "sheen") return Wui::Tr("panel.material.fields.short_sheen", "Sheen");
		if (key == "alpha_cutoff") return Wui::Tr("panel.material.fields.short_cutoff", "Alpha Cutoff");
		return label;
	}

	// The links are also used to keep prerequisites visible in filtered results,
	// even after changing one of them makes its dependent field editable.
	const char* ParentField(const std::string& key)
	{
		if (key == "albedo") return "base";
		if (key == "emissive_tex") return "emissive";
		if (key == "alpha_cutoff") return "blend";
		if (key == "occ_strength") return "occ_tex";
		if (key == "height_scale") return "height_tex";
		if (key == "clearcoat_roughness") return "clearcoat";
		if (key == "iris_refraction_depth" || key == "iris_limbus_darkening") return "shading_model";
		if (key == "subsurface_color" || key == "sss_scatter_radius" || key == "wrinkle_normal_tex"
			|| key == "wrinkle_strength") return "subsurface";
		return nullptr;
	}

	bool RequiresLighting(const std::string& key, const std::string& group)
	{
		return (group == "detail" && key != "shading_model") || key == "metallic" || key == "roughness" ||
			key == "mr_tex" || key == "occ_tex" || key == "occ_strength";
	}

	void FieldMarker(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, float x, float y,
		bool overridden, bool inherited, bool warning)
	{
		if (!overridden && !inherited && !warning) return;
		const auto color = warning ? theme.Warning : overridden ? theme.Accent : theme.BorderStrong;
		Wui::PanelBackground(ctx, { x - theme.Pad, y + theme.PadSmall, 2.f,
			kFieldHeight - 2.f * theme.PadSmall }, color, 1.f);
	}

	std::string GroupTitle(const std::string& key)
	{
		if (const auto* group = FindGroup(key)) return GroupLabel(*group);
		return Wui::Tr("material.group.shader", "Shader Parameters");
	}

	// Optional project keys take precedence. Asset-authored text stays intact when
	// the project has no translation. Standard names share the built-in glossary.
	std::string ParameterLabel(const MaterialParamDecl& decl)
	{
		const auto key = "material.param." + decl.Name + ".label";
		const auto& text = decl.Label.empty() ? decl.Name : decl.Label;
		if (!Wui::LocalizationSource(key).empty()) return Wui::Tr(key, text);
		for (int i = 0; i < kRowSpecCount; ++i)
			if (text == kRowSpecs[i].LabelEn) return RowSpecText(i).Label;
		if (text == "UV Scale") return Wui::Tr("panel.material.fields.uv", "UV Scale");
		if (text == "Pattern Amount") return Wui::Tr("panel.material.fields.pattern_amount", "Pattern Amount");
		if (text == "Pattern Scale") return Wui::Tr("panel.material.fields.pattern_scale", "Pattern Scale");
		if (text == "Albedo") return Wui::Tr("panel.material.fields.albedo", "Albedo");
		if (text == "Normal") return Wui::Tr("panel.material.fields.normal", "Normal");
		if (text == "Tint") return Wui::Tr("panel.material.fields.tint", "Tint");
		if (text == "Sheen Tint") return Wui::Tr("panel.material.fields.sheen_tint", "Sheen Tint");
		if (text == "Shading Mode (0/1/2)") return Wui::Tr("panel.material.fields.mode", "Shading Mode (0/1/2)");
		if (text == "Use Normal Map") return Wui::Tr("panel.material.fields.use_normal", "Use Normal Map");
		if (text == "Emissive Power") return Wui::Tr("panel.material.fields.power", "Emissive Power");
		if (text == "Emissive Tint") return Wui::Tr("panel.material.fields.emissive_tint", "Emissive Tint");
		if (text == "Opacity") return Wui::Tr("panel.material.fields.opacity", "Opacity");
		if (text == "Ambient Occlusion") return Wui::Tr("panel.material.fields.ao", "Ambient Occlusion");
		if (text == "Vec4 Demo") return Wui::Tr("panel.material.fields.vec4", "Vec4 Demo");
		return Wui::LocalizeLiteral(text);
	}

	std::string InactiveCondition(const std::string& key, const std::string& group, const MaterialDesc& desc)
	{
		if (desc.ShadingModel == MaterialShadingModel::Unlit && RequiresLighting(key, group))
			return Wui::Tr("panel.material.fields.lit", "Requires a lit shading model");
		if (key == "alpha_cutoff" && desc.BlendMode != MaterialBlendMode::Masked)
			return Wui::Tr("panel.material.fields.masked", "Set Blend Mode to Masked");
		if (key == "occ_strength" && desc.OcclusionTexture.empty())
			return Wui::Tr("panel.material.fields.needs_ao", "Assign an occlusion map first");
		if (key == "height_scale" && desc.HeightTexture.empty())
			return Wui::Tr("panel.material.fields.needs_height", "Assign a height map first");
		if (key == "clearcoat_roughness" && desc.ClearCoat <= 0.0f && desc.ShadingModel != MaterialShadingModel::Eye)
			return Wui::Tr("panel.material.fields.needs_coat", "Requires Clear Coat above zero or the Eye model");
		if ((key == "iris_refraction_depth" || key == "iris_limbus_darkening") &&
			desc.ShadingModel != MaterialShadingModel::Eye)
			return Wui::Tr("panel.material.fields.needs_eye", "Select the Eye shading model");
		if ((key == "subsurface_color" || key == "sss_scatter_radius" || key == "wrinkle_normal_tex" || key == "wrinkle_strength") &&
			desc.ShadingModel != MaterialShadingModel::SubsurfaceSkin && desc.Subsurface <= 0.0f)
			return Wui::Tr("panel.material.fields.needs_sss", "Select Skin or raise Subsurface above zero");
		return {};
	}

	void DisabledValue(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect,
		const std::string& label, const std::string& value, const std::string& doc, const Wui::WuiTheme& theme)
	{
		Wui::LiteralLabel(ctx, rect, value.empty() ? Wui::Tr("panel.properties.asset_none", "(none)") : value,
			theme.TextDisabled, theme.FontSizeBody);
		if (!Wui::WuiAccessibility::Get().Enabled()) return;
		auto& tree = Wui::WuiAccessibility::Get();
		Wui::WuiAccessNode node;
		node.Id = id;
		node.Window = tree.CurrentWindow();
		node.Panel = tree.CurrentPanel();
		node.Kind = "text";
		node.Label = label;
		node.Value = value;
		node.Tooltip = doc;
		node.Rect = rect;
		node.Enabled = node.Interactive = false;
		node.Visible = true;
		tree.Register(node);
	}

	bool IsParameter(const std::string& key) { return key.compare(0, 6, "param.") == 0; }

	bool IsTextureRow(const Material& material, const std::string& key)
	{
		if (const auto* field = BindingFor(key)) return field->Texture != nullptr;
		const auto* decl = IsParameter(key) ? FindParamDecl(material.Params(), key.substr(6)) : nullptr;
		return decl && decl->Type == ParamType::Texture2D;
	}
}

std::vector<MaterialEditorPanel::RowPlan> MaterialEditorPanel::MaterialFields(PanelHost& host) const
{
	const auto& material = *m_Material;
	const auto& desc = material.GetDesc();
	std::vector<RowPlan> rows;
	rows.reserve(kRowSpecCount + material.Params().size() + 8);
	const bool locked = host.IsReadOnlyMode();
	const bool local = IsLocalMaterial();
	const auto finish = [&](RowPlan row)
	{
		if (row.ControlId.empty()) row.ControlId = "material." + row.Key;
		if (const auto* field = BindingFor(row.Key))
		{
			row.HasField = true;
			row.Field = field->Field;
			row.Override = row.Modified = material.HasOverride(row.Field);
			row.HasReset = true;
			row.InactiveReason = InactiveCondition(row.Key, row.Group, desc);
			row.Value = field->Texture ? desc.*field->Texture : MaterialIO::FormatFieldValue(desc, row.Field);
			if (local && row.Field == MaterialField::Name) row.ReadOnly = true;
		}
		if (locked && row.HasReset) row.ReadOnly = true;
		rows.push_back(std::move(row));
	};
	for (int i = 0; i < kRowSpecCount; ++i)
	{
		const RowSpec& spec = kRowSpecs[i];
		const auto& text = RowSpecText(i);
		RowPlan row;
		row.SpecIndex = i;
		row.Group = spec.Group;
		row.Key = spec.Key;
		row.Label = text.Label;
		row.Doc = text.Doc;
		row.ReadOnly = spec.ReadOnly;
		if (row.Key == "albedo" || row.Key == "normal")
			row.Doc += "\n" + (row.Key == "albedo"
				? Wui::Tr("material.prop.albedo.space.doc", "Albedo textures use hardware sRGB decoding.")
				: Wui::Tr("material.prop.normal.space.doc", "Normal maps use linear data without sRGB decoding."));
		if (row.Key == "name") row.ControlId = "material.prop.name";
		if (row.Key == "normal.space")
			row.Value = Wui::Tr("material.value.linear", "Linear (UNORM, no sRGB decode)");
		else if (row.Key == "albedo.space")
			row.Value = Wui::Tr("material.value.srgb", "sRGB (hardware decode)");
		else if (row.Key == "sampler")
		{
			char samplerText[128] {};
			std::snprintf(samplerText, sizeof(samplerText),
				Wui::Tr("panel.material.value.sampler.aniso", "%s, anisotropy %.0f").c_str(),
				Wui::Tr("material.value.sampler", "Linear filter, repeat wrap").c_str(),
				static_cast<double>(RenderSettings::Get().Anisotropy));
			row.Value = samplerText;
		}
		else if (row.Key == "format")
		{
			row.Value = std::to_string(material.FormatVersion());
			row.Doc = Wui::Tr("panel.material.fields.format", "Loaded file version. Version on next save")
				+ " " + std::to_string(kMaterialFormatVersion);
		}
		else if (row.Key == "revision") row.Value = std::to_string(material.GetRevision());
		else if (row.Key == "disk")
		{
			if (local) continue;
			row.Value = material.IsDirty()
				? Wui::Tr("material.value.dirty", "modified (unsaved edits in memory)")
				: Wui::Tr("material.value.clean", "clean (matches the file on disk)");
		}
		else if (row.Key == "reset_all")
		{
			row.ControlId = "material.prop.reset_all";
			row.Label = Wui::Tr("panel.material.fields.all_reset", "Revert all parameters");
			row.Doc = Wui::Tr("panel.material.fields.all_scope",
				"Revert appearance, textures, rendering options and public shader parameters in one undo step. Keep the name, shader, parent and incompatible values.");
		}
		finish(std::move(row));
	}
	const auto extra = [&](const char* key, const std::string& label, const std::string& doc)
	{
		RowPlan row;
		row.Group = "detail";
		row.Key = key;
		row.Label = label;
		row.Doc = doc;
		finish(std::move(row));
	};
	extra("iris_refraction_depth",
		Wui::Tr("material.prop.iris_refraction_depth", "Iris Refraction Depth"),
		Wui::Tr("material.prop.iris_refraction_depth.doc",
			"Optical cornea refraction parallax depth [0.0..0.5], driving iris recess depth. Default: 0.12."));
	extra("iris_limbus_darkening",
		Wui::Tr("material.prop.iris_limbus_darkening", "Iris Limbus Darkening"),
		Wui::Tr("material.prop.iris_limbus_darkening.doc",
			"Limbus ring outer iris edge darkening intensity [0.0..1.0]. Default: 0.45."));
	extra("sss_scatter_radius",
		Wui::Tr("material.prop.sss_scatter_radius", "SSSSS Scatter Radius"),
		Wui::Tr("material.prop.sss_scatter_radius.doc",
			"Screen-space separable subsurface scattering (SSSSS) diffusion radius multiplier [0.02..1.0]. Default: 0.35."));
	extra("wrinkle_normal_tex",
		Wui::Tr("material.prop.wrinkle_normal_tex", "Wrinkle Normal Map"),
		Wui::Tr("material.prop.wrinkle_normal_tex.doc",
			"Dynamic expression wrinkle normal map blended by active morph weights (linear .wtex or image). Default: none."));
	extra("wrinkle_strength",
		Wui::Tr("material.prop.wrinkle_strength", "Wrinkle Strength"),
		Wui::Tr("material.prop.wrinkle_strength.doc",
			"Dynamic wrinkle normal overlay blend strength multiplier [0.0..2.0]. Default: 0.0."));

	RowPlan asset;
	asset.Group = "advanced";
	asset.Key = "asset_id";
	asset.Label = Wui::Tr("panel.material.fields.asset_id", "Asset ID");
	asset.ReadOnly = true;
	asset.Value = material.Identity().IsValid() ? FormatAssetId(material.Identity())
		: Wui::Tr("panel.material.fields.unassigned", "Unassigned");
	asset.Doc = Wui::Tr("panel.material.fields.id_doc", "Persistent identity of the material asset");
	finish(std::move(asset));

	RowPlan shader;
	shader.Group = "advanced";
	shader.Key = "shader_path";
	shader.ControlId = "material.shader.path";
	shader.Label = Wui::Tr("material.shader.path.label", "Shader");
	shader.Value = material.ShaderPath();
	shader.HasReset = !local;
	shader.Modified = shader.Override = !local && material.HasShaderOverride();
	shader.ReadOnly = local || locked;
	shader.Doc = local ? Wui::Tr("panel.material.fields.extract", "Extract a variant to change the shader")
		: Wui::Tr("panel.material.fields.shader_doc",
			"Select a surface .slang file or clear to use the built-in shader. Revert to follow the parent.");
	if (local) shader.InactiveReason = shader.Doc;
	finish(std::move(shader));

	if (!material.ShaderPath().empty())
	{
		RowPlan pipeline;
		pipeline.Group = "advanced";
		pipeline.Key = "shader_version";
		pipeline.Label = Wui::Tr("panel.material.fields.pipeline", "Active shader version");
		pipeline.ReadOnly = true;
		const auto version = MaterialSurfaceRuntime::PublishedVersion(material.SurfaceKey());
		pipeline.Value = version ? std::to_string(version) : Wui::Tr("panel.material.fields.not_installed", "Not installed");
		pipeline.Doc = material.ShaderPath() + "\n" + Wui::Tr("panel.material.fields.pipeline_doc",
			"Version currently installed for rendering. A failed compile may leave the previous version active.");
		finish(std::move(pipeline));
	}

	for (const auto& decl : material.Params())
	{
		RowPlan row;
		row.Group = "shader";
		row.Key = PublicKey(decl.Name);
		row.ControlId = "material.shader.params." + decl.Name;
		row.Label = ParameterLabel(decl);
		row.Value = material.ResolvedParamValue(decl.Name);
		const auto docKey = "material.param." + decl.Name + ".doc";
		row.Doc = Wui::LocalizationSource(docKey).empty() ? Wui::LocalizeLiteral(decl.Doc) : Wui::Tr(docKey, decl.Doc);
		row.HasReset = true;
		row.Override = row.Modified = material.ParamOwner(decl.Name) == &material;
		finish(std::move(row));
	}
	for (const auto& param : material.ParamOverrides())
	{
		if (FindParamDecl(material.Params(), param.Name)) continue;
		RowPlan stored;
		stored.Group = "shader";
		stored.Key = PublicKey(param.Name);
		stored.ControlId = "material.shader.stored." + param.Name;
		stored.Label = param.Name;
		stored.ReadOnly = true;
		stored.Value = param.Value;
		stored.Doc = Wui::Tr("panel.material.fields.restore_decl",
			"Value retained. Restore the original shader declaration to use it again.");
		finish(std::move(stored));
	}
	return rows;
}

void MaterialEditorPanel::DrawPublicParameter(Wui::WuiContext& ctx, PanelHost& host,
	const RowPlan& row, const Wui::WuiRect& area, bool stacked)
{
	const auto& theme = host.Theme();
	const auto name = row.Key.substr(6);
	const auto* decl = FindParamDecl(m_Material->Params(), name);
	const auto id = PanelTargets::Id(row.ControlId);
	const bool texture = decl && decl->Type == ParamType::Texture2D;
	const auto* owner = decl ? m_Material->ParamOwner(name) : nullptr;
	const auto labelWidth = stacked ? area.W : FieldLabelWidth(area.W);
	const auto* retained = m_Material->FindParamOverride(name);
	const bool incompatible = retained && !row.Override;
	const bool toggle = decl && decl->Type == ParamType::Bool && !row.ReadOnly &&
		!incompatible && !host.IsReadOnlyMode() && !HasPanelModal();
	const auto offset = stacked || toggle ? 0.0f : labelWidth + 8.0f;
	const float available = std::max(0.0f, area.W - offset);
	const float width = toggle ? std::min(available, kFieldHeight + theme.Pad + Wui::ResetFieldWidth +
		std::ceil(ctx.MeasureTextWidth(row.Label, theme.FontSizeTitle))) : available;
	const auto field = Wui::SplitResetField({ area.X + offset, area.Y + (stacked ? kFieldNote : 0.0f),
		width, decl && decl->Type == ParamType::Vec4 ? 2.0f * kFieldHeight : kFieldHeight });
	std::string doc = FieldHelp(row.Label, row.Doc);
	if (decl)
	{
		doc += "\n" + name + " · " + ParamTypeName(decl->Type) + " · " + decl->Group;
		if (decl->Type == ParamType::Float || decl->Type == ParamType::Int)
			doc += " [" + FormatParamFloatText(decl->Min) + ", " + FormatParamFloatText(decl->Max) + "] "
				+ decl->Unit + "\n" + Wui::Tr("panel.material.fields.step", "Step") + " "
				+ (decl->Type == ParamType::Int ? std::string("1") : FieldStepText(decl->Min, decl->Max));
		doc += "\n" + Wui::Tr("panel.material.fields.default", "Default") + " " + ShaderResetText(*decl, decl->Default);
		doc += "\n" + (row.Override ? (IsLocalMaterial()
			? Wui::Tr("panel.material.fields.slot_override", "Overridden on this slot")
			: Wui::Tr("panel.material.field.override.doc", "Overridden here:"))
			: owner ? FieldSource(owner) : ShaderDefaultSource(*m_Material))
			+ (row.Override && !IsLocalMaterial() ? " " : " = ") + ShaderResetText(*decl, row.Value);
		if (texture) doc += "\n" + TextureState(row.Override, row.Value) + "\n" + Editor::TextureRefDoc(row.Value);
	}
	if (incompatible)
		doc += "\n" + Wui::Tr("panel.material.fields.retained", "Stored value kept") + " " + *retained
			+ "\n" + Wui::Tr("panel.material.fields.restore_decl", "Value retained. Restore the original shader declaration to use it again.");
	Wui::Tooltip(ctx, area, doc);
	const bool warning = incompatible || TextureFieldHasIssue(row.Key);
	FieldMarker(ctx, theme, area.X, area.Y, row.Override, owner != nullptr, warning);
	if (!toggle)
		Wui::LiteralLabel(ctx, { area.X, area.Y, labelWidth, stacked ? kFieldNote : kFieldHeight },
			EllipsizeToWidth(ctx, row.Label, labelWidth, theme.FontSizeBody),
			warning ? theme.Warning : row.ReadOnly ? theme.TextMuted : theme.Text, theme.FontSizeBody);
	if (!decl || row.ReadOnly || incompatible || host.IsReadOnlyMode() || HasPanelModal())
		DisabledValue(ctx, id, field.Field, row.Label, row.Value, doc, theme);
	else
	{
		NoteFocusOwningRect(field.Field);
		std::string edited;
		MaterialParamDecl display = *decl;
		display.Label = row.Label;
		display.Doc = row.Doc;
		if (DrawShaderParamControl(ctx, host, theme, display, field.Field, row.Value, &edited))
		{
			std::string normalized, error;
			if (NormalizeParamValue(decl->Type, edited, &normalized, &error))
			{
				if (texture)
					CommitTextureOverride(host, m_Material, MaterialField::Count, name, row.Value, normalized);
				else
					m_Material->SetParamOverride(name, normalized);
				if (!m_TextureChoiceNote.empty())
				{
					m_Status = std::move(m_TextureChoiceNote);
					m_TextureChoiceNote.clear();
					m_StatusIsError = false;
				}
			}
			else
			{
				m_Status = Wui::Tr("panel.material.status.param_override_invalid", "Parameter value rejected: ") + error;
				m_StatusIsError = true;
			}
		}
		if (decl->Type == ParamType::Color && ctx.IsPopupOpen(id)) m_FieldPopup = id;
		else if (ctx.IsPopupOpen(Editor::AssetFieldPopupId(id))) m_FieldPopup = Editor::AssetFieldPopupId(id);
		if (!ctx.IsTextInputActive()) Wui::FocusTooltip(ctx, id, field.Field, doc);
		// Vector controls publish their separate component IDs. Do not create a
		// synthetic editable node when there is no single widget for this field.
		if (Wui::WuiAccessibility::Get().Enabled() && Wui::WuiAccessibility::Get().Find(id))
			AnnotateNode(ctx, id, row.Label, doc);
		const bool reset = row.Override;
		const auto* targetOwner = m_Material->ParamOwner(name, true);
		const auto& target = targetOwner ? *targetOwner->FindParamOverride(name) : decl->Default;
		const auto resetDoc = Wui::Tr("panel.material.fields.revert_to", "Revert to") + " "
			+ ShaderResetText(*decl, target) + " — " + (targetOwner ? FieldSource(targetOwner) : ShaderDefaultSource(*m_Material));
		if (reset) NoteFocusOwningRect(field.Reset);
		if (Wui::ResetFieldEnd(ctx, PanelTargets::Id(row.ControlId + ".reset"), field.Reset, reset,
			reset, theme, row.Label, resetDoc, decl->Type != ParamType::Bool && decl->Type != ParamType::Vec4))
		{
			if (texture) CommitTextureOverride(host, m_Material, MaterialField::Count, name, row.Value, std::nullopt);
			else m_Material->RevertParam(name);
			ctx.DiscardNumericDrafts(ctx.CurrentEditBinding()[0], PanelTargets::Id(ViewId()), id);
			Wui::DiscardResetDraft(ctx, id);
		}
		else if (reset && ctx.IsHovered(field.Reset))
			Wui::ResetValueTooltip(ctx, field.Reset, row.Label + " · " +
				(targetOwner ? FieldSource(targetOwner) : ShaderDefaultSource(*m_Material)),
				ShaderResetText(*decl, row.Value), ShaderResetText(*decl, target), decl->Type == ParamType::Color);
	}
	if (Wui::WuiAccessibility::Get().Enabled())
	{
		const auto key = "material.param." + name;
		if (decl) RegisterShaderParamDocNode(*decl, row.Label, area);
		if (texture)
			RegisterReadOnlyNode(PanelTargets::Id(key + ".path"), row.Label, row.Value, field.Field, doc);
		RegisterReadOnlyNode(PanelTargets::Id(key + ".source"), row.Label,
			incompatible ? "incompatible" : row.Override ? "override" : owner ? "parent" : "shader-default",
			area, doc);
		RegisterReadOnlyNode(PanelTargets::Id(key + ".value"), row.Label, row.Value, field.Field, doc, "material-value");
	}
}

void MaterialEditorPanel::DrawParameterRow(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme,
	const RowPlan& row, float x, float y, float width, bool stacked, float labelWidthOverride, bool gridCell)
{
		const auto& desc = m_Material->GetDesc();
		const auto controlId = PanelTargets::Id(row.ControlId);
		const auto* binding = BindingFor(row.Key);
		const bool textureRow = binding && binding->Texture;
		const bool shader = row.Key == "shader_path";
		const bool locked = (host.IsReadOnlyMode() || HasPanelModal());
		const bool disabled = row.ReadOnly || locked || !row.InactiveReason.empty();
		const auto control = RowControlForParam(row.Key);
		const float labelWidth = labelWidthOverride > 0.0f ? labelWidthOverride :
			(stacked ? width : std::clamp(width * 0.36f, 84.0f, kLabelColumnMax));
		const bool headerToggle = row.Key == "doublesided";
		const bool unlabeled = headerToggle || row.TextureButton;
		const float controlX = stacked || unlabeled ? x : x + labelWidth + 8.0f;
		const float controlY = stacked ? y + kFieldNote : y;
		const float controlHeight = kFieldHeight;
		const float available = std::max(0.f, width - (controlX - x));
		const float fieldWidth = row.Key == "blend" ? std::min(available, 144.f + Wui::ResetFieldWidth + 1.f)
			: !headerToggle && control == RowControl::Checkbox && !disabled
				? std::min(available, 2.f * Wui::ResetFieldWidth) : available;
		const Wui::WuiRect outer { controlX, controlY, fieldWidth, controlHeight };
		const auto layout = row.HasReset || (gridCell && row.ReadOnly) ? Wui::SplitResetField(outer)
			: Wui::PropertyRowLayout { outer };
		const auto& controlRect = layout.Field;
		const Wui::WuiRect rowRect { x, y, width, row.Height };
		const bool a11yOn = Wui::WuiAccessibility::Get().Enabled();
		const auto state = row.HasField ? StateOfField(row.Field) : FieldState::Override;
		std::string rowDoc = row.TextureButton ? row.Doc : FieldHelp(row.Label, row.Doc);
		if (row.TextureButton)
			rowDoc = (row.Key == "albedo" ? Wui::Tr("panel.material.fields.add_albedo", "Choose an albedo texture")
				: Wui::Tr("panel.material.fields.add_emissive", "Choose an emissive texture")) + "\n" + rowDoc;
		if (row.HasField)
		{
			rowDoc += "\n" + FieldStateDoc(row, state);
			if (binding && binding->Scalar)
				rowDoc += "\n[" + FormatParamFloatText(binding->Min) + ", " + FormatParamFloatText(binding->Max)
					+ "] · " + Wui::Tr("panel.material.fields.step", "Step") + " "
					+ FieldStepText(binding->Min, binding->Max)
					+ "\n" + Wui::Tr("panel.material.numeric.tooltip",
						"Drag the bar or click the value to type. Enter commits, Esc cancels.");
			if (textureRow) rowDoc += "\n" + TextureState(row.Override, row.Value) + "\n" + Editor::TextureRefDoc(row.Value);
			if (!unlabeled)
				FieldMarker(ctx, theme, x, y, row.Override, state == FieldState::Inherited,
					textureRow && TextureFieldHasIssue(row.Key));
			if (a11yOn)
			{
				RegisterReadOnlyNode(PanelTargets::Id("material.prop." + row.Key + ".state"), row.Label,
					FieldStateName(state), rowRect, rowDoc, "material-field-state");
				if (textureRow) RegisterReadOnlyNode(PanelTargets::Id("material.texture." + row.Key + ".path"),
					row.Label, row.Value, controlRect, rowDoc);
			}
		}
		if (!row.InactiveReason.empty()) rowDoc += "\n" + row.InactiveReason;
		if (locked && row.HasReset) rowDoc += "\n" + Wui::Tr("panel.material.fields.read_only", "Read-only");
		Wui::Tooltip(ctx, rowRect, rowDoc);
		if (row.Key == "reset_all")
		{
			const Wui::WuiRect button { x, y, width, kFieldHeight };
			if (Wui::ButtonEx(ctx, controlId, button, row.Label, theme, !locked, false, row.Doc))
				OpenFieldMenu(ctx, {}, "*", { x, y + kFieldHeight });
			return;
		}
		if (!unlabeled)
		{
			const float indent = row.Nested ? kChildIndent : 0.f;
			const auto text = ShortFieldLabel(row.Key, row.Label);
			const float space = std::max(0.f, (stacked ? width : labelWidth) - indent);
			const Wui::WuiRect labelRect { x + indent, y, space, stacked ? kFieldNote : controlHeight };
			Wui::LiteralLabel(ctx, labelRect, EllipsizeToWidth(ctx, text, space, theme.FontSizeBody),
				textureRow && TextureFieldHasIssue(row.Key) ? theme.Warning
					: disabled || row.Nested ? theme.TextMuted : theme.Text, theme.FontSizeBody);
			if (ctx.MeasureTextWidth(text, theme.FontSizeBody) > space)
				Wui::Tooltip(ctx, labelRect, row.Label + "\n" + rowDoc);
		}
		if (!disabled) NoteFocusOwningRect(controlRect);
		const auto applyEdit = [&](auto&& setter)
		{
			if (disabled) return;
			const uint32_t revision = m_Material->GetRevision();
			setter();
			if (m_Material->GetRevision() != revision) m_Material->MarkDirty(true);
		};
		const bool canRevert = row.HasReset && row.Modified && !locked && !row.ReadOnly;
		const bool showResetValues = canRevert && ctx.IsHovered(layout.Reset);
		std::string currentText, targetText;
		if (disabled && headerToggle)
		{
			Wui::ToolbarGlyph(ctx, { controlRect.X, controlRect.Y, 16.f, controlRect.H },
				desc.DoubleSided ? "checked" : "unchecked", theme.TextDisabled);
			Wui::LiteralLabel(ctx, { controlRect.X + 24.f, controlRect.Y, std::max(0.f, controlRect.W - 24.f), controlRect.H },
				row.Label, theme.TextDisabled, theme.FontSizeTitle);
			RegisterReadOnlyNode(controlId, row.Label, desc.DoubleSided ? "true" : "false", controlRect, rowDoc, "checkbox");
		}
		else if (disabled && row.TextureButton)
		{
			Wui::ToolbarGlyph(ctx, controlRect, "image-add", theme.TextDisabled);
			RegisterReadOnlyNode(controlId, row.Label, row.Value, controlRect, rowDoc, "asset-reference");
		}
		else if (disabled)
		{
			if (row.HasReset || shader)
				DisabledValue(ctx, controlId, controlRect, row.Label, row.Value, rowDoc, theme);
			else
			{
				Wui::LiteralLabel(ctx, controlRect, row.Value, theme.Text, theme.FontSizeBody);
				RegisterReadOnlyNode(controlId, row.Label, row.Value, controlRect, rowDoc);
			}
		}
		else if (shader)
		{
			Editor::AssetFieldOptions options;
			options.Extensions = ".slang";
			options.Enabled = !IsLocalMaterial() && !locked;
			options.AcceptPath = [](const std::string& path) { return !IsMaterialLibraryShaderPath(path); };
			options.Owner = ViewId() + "/" + m_Path + "/" + std::to_string(m_Material->GetRevision());
			options.Tooltip = rowDoc;
			options.EmptyLabel = Wui::Tr("panel.material.fields.builtin", "Built-in");
			options.ValidateCommit = [&](const std::string& path)
			{
				if (IsLocalMaterial() || host.IsReadOnlyMode()) return false;
				if (path.empty()) return true;
				std::string source, error;
				std::vector<MaterialParamDecl> declarations;
				if (!IsMaterialLibraryShaderPath(path) && MaterialIO::ReadFileText(path, source)
					&& ParseMaterialParams(source, &declarations, &error)) return true;
				m_Status = Wui::Tr("panel.material.fields.shader_invalid", "Shader could not be loaded") + " " + path + " " + error;
				m_StatusIsError = true;
				return false;
			};
			std::string path = row.Value;
			if (Editor::AssetReferenceField(ctx, controlId, controlRect, row.Label, path, options, host) &&
				options.Enabled && !IsLocalMaterial() && path != row.Value)
				m_Material->SetShaderPath(path);
		}
		else if (binding && binding->Scalar)
		{
			float value = desc.*binding->Scalar;
			Wui::WuiNumberStyle style;
			style.Decimals = 3;
			style.ValueWidth = 64.0f;
			if (row.Key == "sss_scatter_radius" || row.Key == "wrinkle_strength") style.Unit = "x";
			if (Wui::DragBarFloat(ctx, controlId, controlRect, value, binding->Min, binding->Max, theme, style)
				&& std::isfinite(value))
				applyEdit([&] { (m_Material.get()->*binding->Set)(std::clamp(QuantizeMaterialValue(value), binding->Min, binding->Max)); });
		}
		else if (row.Key == "base")
		{
			glm::vec4 color = desc.BaseColor;
			if (Wui::ColorField(ctx, controlId, controlRect, color, theme))
				applyEdit([&] { m_Material->SetBaseColor(QuantizeMaterialValue(color)); });
		}
		else if (row.Key == "emissive" || row.Key == "subsurface_color")
		{
			const bool emissive = row.Key == "emissive";
			glm::vec3 value = emissive ? desc.Emissive : desc.SubsurfaceColor;
			if (Wui::ColorChannels(ctx, controlId, controlRect, value, emissive ? 0.02f : 0.01f,
				emissive ? 8.0f : 1.0f, theme))
				applyEdit([&]
				{
					if (emissive) m_Material->SetEmissive(QuantizeMaterialValue(value));
					else m_Material->SetSubsurfaceColor(QuantizeMaterialValue(value));
				});
		}
		else if (row.Key == std::string("shading_model"))
		{
			const std::vector<std::string> options {
				ShadingLabel(MaterialShadingModel::DefaultLit), ShadingLabel(MaterialShadingModel::SubsurfaceSkin),
				ShadingLabel(MaterialShadingModel::Eye), ShadingLabel(MaterialShadingModel::Hair),
				ShadingLabel(MaterialShadingModel::Unlit) };
			int selected = static_cast<int>(desc.ShadingModel);
			if (selected < 0 || selected > 4) selected = 0;
			if (Wui::Combo(ctx, controlId, controlRect, row.Label, options, selected, theme))
				applyEdit([&] { m_Material->SetShadingModel(static_cast<MaterialShadingModel>(selected)); });
		}
		else if (row.Key == std::string("blend"))
		{
			const std::vector<std::string> options {
				BlendLabel(MaterialBlendMode::Opaque), BlendLabel(MaterialBlendMode::Transparent),
				BlendLabel(MaterialBlendMode::Masked), BlendLabel(MaterialBlendMode::Additive) };
			int selected = 0;
			switch (desc.BlendMode)
			{
				case MaterialBlendMode::Transparent: selected = 1; break;
				case MaterialBlendMode::Masked: selected = 2; break;
				case MaterialBlendMode::Additive: selected = 3; break;
				case MaterialBlendMode::Opaque:
				default: selected = 0; break;
			}
			if (Wui::Combo(ctx, controlId, controlRect, row.Label, options, selected, theme))
				applyEdit([&]
				{
					MaterialBlendMode mode = MaterialBlendMode::Opaque;
					if (selected == 1) mode = MaterialBlendMode::Transparent;
					else if (selected == 2) mode = MaterialBlendMode::Masked;
					else if (selected == 3) mode = MaterialBlendMode::Additive;
					m_Material->SetBlendMode(mode);
				});
		}
		else if (headerToggle)
		{
			bool value = desc.DoubleSided;
			if (ctx.IsHovered(controlRect))
			{
				ctx.SetCursor(Wui::WuiCursor::Hand);
				Wui::HoverRow(ctx, controlRect, true, false, theme, theme.Radius);
			}
			if (Wui::CheckboxMixed(ctx, controlId, controlRect, row.Label, value, false, theme))
				applyEdit([&] { m_Material->SetDoubleSided(value); });
		}
		else if (textureRow)
		{
			std::string chosen;
			if (DrawTextureReference(ctx, host, controlId, controlRect, row.Label, rowDoc, row.Value, chosen))
			{
				CommitTextureOverride(host, m_Material, row.Field, {}, row.Value, chosen);
				if (!m_TextureChoiceNote.empty())
				{
					m_Status = std::move(m_TextureChoiceNote);
					m_TextureChoiceNote.clear();
					m_StatusIsError = false;
				}
			}
			if (row.TextureButton)
				Wui::ToolbarGlyph(ctx, controlRect, "image-add", ctx.IsHovered(controlRect) ||
					ctx.IsPopupOpen(Editor::AssetFieldPopupId(controlId)) ? theme.Accent : theme.Text);
		}
		else if (row.Key == "name" && !IsLocalMaterial())
		{
			if (!m_FieldNamePending && (m_SyncNameBuffer || m_NameBaseline != desc.Name || m_NameBuffer != desc.Name))
			{
				m_NameBaseline = m_NameBuffer = desc.Name;
				m_SyncNameBuffer = false;
			}
			Wui::TextFieldA11y a11y { row.Label, row.Label };
			bool cancelled = false;
			if (Wui::TextField(ctx, controlId, controlRect, m_NameBuffer, theme, &cancelled, &a11y))
			{
				if (m_NameBaseline != desc.Name && m_NameBuffer != desc.Name)
				{
					// Recheck on the next explicit submit. A second concurrent
					// change requires another decision, even after a comparison.
					m_NameBaseline = desc.Name;
					m_Status = Wui::Tr("panel.material.fields.name_conflict",
						"Name changed elsewhere. Enter again to replace it, or Esc to keep the current name.") + "  " + desc.Name;
					m_StatusIsError = true;
					ctx.SetFocus(controlId);
				}
				else
				{
					MaterialDesc updated = desc;
					updated.Name = m_NameBuffer;
					applyEdit([&] { m_Material->SetDesc(updated); });
				}
			}
			if (cancelled) m_NameBuffer = m_Material->GetDesc().Name;
			m_FieldNamePending = m_NameBuffer != m_Material->GetDesc().Name;
		}
		if (row.HasReset && !row.ReadOnly)
		{
			const auto& resetRect = layout.Reset;
			const auto resetId = PanelTargets::Id(ResetIdFor(row.Key));
			std::string resetLabel, resetDoc;
			if (canRevert) NoteFocusOwningRect(resetRect);
			if (canRevert && (row.HasField || shader))
			{
				const auto& parent = m_Material->ResolvedParent();
				const auto& source = parent ? parent->GetDesc() : MaterialIO::DefaultMaterialDesc();
				const Material* owner = parent.get();
				if (shader)
					while (owner && !owner->HasShaderOverride()) owner = owner->ResolvedParent().get();
				else if (owner) owner = owner->FieldOwner(row.Field);
				currentText = shader ? desc.ShaderPath : MaterialResetText(desc, row.Field);
				targetText = shader ? source.ShaderPath : MaterialResetText(source, row.Field);
				if (targetText.empty()) targetText = shader ? Wui::Tr("panel.material.fields.builtin", "Built-in")
					: Wui::Tr("panel.properties.asset_none", "(none)");
				resetLabel = Wui::Tr("panel.material.fields.revert_to", "Revert to") + " " + FieldSource(owner);
				resetDoc = resetLabel + " · " + row.Label + " = " + targetText;
			}
			// Disabled values render as text. A framed suffix next to that text
			// would look like a separate empty button even with nothing to reset.
			const bool framed = !disabled && !row.TextureButton &&
				control != RowControl::Checkbox && control != RowControl::Segmented;
			if (Wui::ResetFieldEnd(ctx, resetId, resetRect, canRevert, canRevert, theme, resetLabel, resetDoc, framed))
			{
				if (shader) m_Material->RevertShader();
				else if (textureRow) CommitTextureOverride(host, m_Material, row.Field, {}, row.Value, std::nullopt);
				else SetFieldToDefault(row.Key);
				if (row.Key == "name") { m_SyncNameBuffer = true; m_FieldNamePending = false; }
				ctx.DiscardNumericDrafts(ctx.CurrentEditBinding()[0], PanelTargets::Id(ViewId()), controlId);
				Wui::DiscardResetDraft(ctx, controlId);
			}
			else if (showResetValues && !targetText.empty())
				Wui::ResetValueTooltip(ctx, resetRect, row.Label + " · " + resetLabel, currentText, targetText,
					control == RowControl::Color);
		}
		if (!disabled)
		{
			if (ctx.IsPopupOpen(controlId)) m_FieldPopup = controlId;
			else if (textureRow && ctx.IsPopupOpen(Editor::AssetFieldPopupId(controlId)))
				m_FieldPopup = Editor::AssetFieldPopupId(controlId);
			if (!ctx.IsTextInputActive()) Wui::FocusTooltip(ctx, controlId, controlRect, rowDoc);
		}
		if (!disabled && a11yOn && Wui::WuiAccessibility::Get().Find(controlId))
			AnnotateNode(ctx, controlId, row.Label, rowDoc);
}

void MaterialEditorPanel::OpenFieldMenu(Wui::WuiContext& ctx, const std::string& key,
	const std::string& group, const glm::vec2& position)
{
	m_FieldMenuTarget = m_Material;
	m_FieldMenuPanel = ViewId();
	m_FieldMenuRevision = m_Material->GetRevision();
	m_FieldMenuKey = key;
	m_FieldMenuGroup = group;
	m_FieldMenuPoint = position;
	ctx.OpenPopup(PanelTargets::Id("material.fields.menu/" + ViewId()));
}

void MaterialEditorPanel::RevertParameterGroup(Wui::WuiContext& ctx, const std::string& group,
	const std::vector<RowPlan>& fields)
{
	if (m_HistoryReadOnly || !m_Material) return;
	const uint32_t revision = m_Material->GetRevision();
	if (group == "*") ResetAllMaterialFields();
	for (const auto& row : fields)
	{
		if (group != "*" && row.Group != group) continue;
		if (row.Key == "name" || row.Key == "shader_path" || !row.Modified || row.ReadOnly) continue;
		if (group != "*")
		{
			if (row.HasField) m_Material->RevertField(row.Field);
			else if (IsParameter(row.Key)) m_Material->RevertParam(row.Key.substr(6));
		}
		ctx.DiscardNumericDrafts(ctx.CurrentEditBinding()[0], PanelTargets::Id(ViewId()), PanelTargets::Id(row.ControlId));
	}
	if (revision == m_Material->GetRevision()) return;
	// RecordMaterialChange (or the local scene command) consumes the whole frame as one edit.
	Editor::InvalidateTextureRefCatalog();
	m_Status = Wui::Tr("panel.material.fields.reverted", "Parameters reverted. Undo restores the previous values.");
	m_StatusIsError = false;
}

void MaterialEditorPanel::DrawFieldMenu(Wui::WuiContext& ctx, PanelHost& host, const std::vector<RowPlan>& fields)
{
	const auto popup = PanelTargets::Id("material.fields.menu/" + ViewId());
	if (!ctx.IsPopupOpen(popup)) return;
	const auto found = std::find_if(fields.begin(), fields.end(),
		[&](const RowPlan& row) { return row.Key == m_FieldMenuKey; });
	if (m_FieldMenuPanel != ViewId() || m_FieldMenuTarget.lock() != m_Material ||
		m_FieldMenuRevision != m_Material->GetRevision() || HasPanelModal() ||
		(!m_FieldMenuKey.empty() && found == fields.end()))
	{
		ctx.ClosePopup(popup);
		return;
	}
	const auto& theme = host.Theme();
	const bool writable = !host.IsReadOnlyMode();
	const bool groupMenu = m_FieldMenuKey.empty();
	Wui::WuiRect panel;
	const float width = std::min(320.0f, std::max(96.0f, ctx.ViewportSize().x - 16.0f));
	if (!Wui::BeginContextMenu(ctx, popup, m_FieldMenuPoint, width, groupMenu ? 3 : 4, &panel, theme)) return;
	const auto item = [&](const char* key, const std::string& text, bool enabled, const std::string& help = {})
	{
		const auto rect = Wui::ContextMenuNextItem(ctx, kFieldHeight);
		const auto id = PanelTargets::Id(std::string("material.fields.menu.") + key);
		const bool activated = Wui::ContextMenuItem(ctx, id, rect, text, theme, enabled);
		if (!help.empty()) Wui::Tooltip(ctx, rect, help);
		if (activated) ctx.ClosePopup(popup);
		return activated && enabled;
	};
	if (groupMenu)
	{
		std::string names;
		size_t count = 0;
		for (const auto& row : fields)
		{
			if (m_FieldMenuGroup != "*" && row.Group != m_FieldMenuGroup) continue;
			if (!row.Modified || row.ReadOnly || row.Key == "name" || row.Key == "shader_path") continue;
			if (count++) names += ", ";
			names += row.Label;
		}
		const auto title = m_FieldMenuGroup == "*" ?
			Wui::Tr("panel.material.fields.all_reset", "Revert all parameters") : GroupTitle(m_FieldMenuGroup);
		const auto scope = Wui::Tr("panel.material.fields.scope", "Includes hidden overrides. Keeps the shader, name, parent and incompatible values.");
		item("scope", title + " (" + std::to_string(count) + ")", false, names + "\n" + scope);
		if (item("confirm", Wui::Tr("panel.material.fields.confirm", "Revert listed overrides") +
			" (" + std::to_string(count) + ")", writable && count != 0, names + "\n" + scope))
			RevertParameterGroup(ctx, m_FieldMenuGroup, fields);
		item("cancel", Wui::Tr("panel.material.fields.cancel", "Cancel"), true);
	}
	else
	{
		const auto& row = *found;
		const bool param = IsParameter(row.Key);
		const bool shader = row.Key == "shader_path";
		const std::string name = param ? row.Key.substr(6) : std::string();
		const bool texture = IsTextureRow(*m_Material, row.Key);
		const auto* retained = param ? m_Material->FindParamOverride(name) : nullptr;
		const bool incompatible = retained && !row.Override;
		const bool allow = writable && !row.ReadOnly && !incompatible && !(IsLocalMaterial() && (shader || row.Key == "name"));
		const auto copyValue = incompatible ? *retained : row.Value;
		if (item("copy", Wui::Tr("panel.material.fields.copy_value", "Copy value"), !!ctx.SetClipboard, copyValue))
			ctx.SetClipboard(copyValue);
		if (item("pin", Wui::Tr("panel.material.fields.pin", "Override with current value"),
			allow && !row.Override && row.InactiveReason.empty()))
		{
			if (param) m_Material->SetParamOverride(name, row.Value);
			else if (shader) m_Material->SetShaderPath(row.Value);
			else if (row.HasField) m_Material->OverrideField(row.Field);
		}
		if (texture && item("clear", Wui::Tr("panel.material.fields.clear_texture", "Clear texture explicitly"),
			allow && (!row.Override || !row.Value.empty())))
			CommitTextureOverride(host, m_Material, row.Field, name, row.Value, std::string());
		if (item("revert", Wui::Tr("panel.material.fields.remove", "Revert override"), allow && row.Override))
		{
			if (texture) CommitTextureOverride(host, m_Material, row.Field, name, row.Value, std::nullopt);
			else if (param) m_Material->RevertParam(name);
			else if (shader) m_Material->RevertShader();
			else if (row.HasField) m_Material->RevertField(row.Field);
			if (row.Key == "name") { m_SyncNameBuffer = true; m_FieldNamePending = false; }
			ctx.DiscardNumericDrafts(ctx.CurrentEditBinding()[0], PanelTargets::Id(ViewId()), PanelTargets::Id(row.ControlId));
		}
	}
	Wui::EndContextMenu(ctx, popup, panel, theme);
	if (ctx.IsPopupOpen(popup)) m_FieldPopup = popup;
}

void MaterialEditorPanel::DrawFieldIssues(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme)
{
	const float line = std::max(16.0f, std::ceil(theme.FontSizeCaption / 4.0f) * 4.0f + 4.0f);
	const float textWidth = std::max(8.0f, rect.W - 24.0f);
	std::vector<std::vector<std::string>> lines;
	float height = 0.0f;
	for (const auto& issue : m_Validation)
	{
		lines.push_back(Wui::WrapTextLines(issue.Text, theme.FontSizeCaption, textWidth, Wui::WuiFontFamily::Ui));
		height += 8.0f + line * static_cast<float>(lines.back().size());
	}
	Wui::BeginScrollArea(ctx, rect, height, m_FieldIssueScroll, theme, Wui::HashId("material.validation.scroll"));
	float y = rect.Y - m_FieldIssueScroll;
	for (size_t index = 0; index < m_Validation.size(); ++index)
	{
		const auto& entry = m_Validation[index];
		const Wui::WuiRect row { rect.X, y, std::max(4.0f, rect.W - 8.0f),
			8.0f + line * static_cast<float>(lines[index].size()) };
		y += row.H;
		if (row.Y >= rect.Y + rect.H || y <= rect.Y) continue;
		const auto visible = Wui::IntersectRect(row, rect);
		Wui::HoverRow(ctx, visible, ctx.IsHovered(visible), false, theme, 4.0f);
		float lineY = row.Y + 4.0f;
		for (const auto& part : lines[index])
		{
			Wui::LiteralLabel(ctx, { row.X + 8.0f, lineY, textWidth, line }, part, theme.Warning, theme.FontSizeCaption);
			lineY += line;
		}
		const auto id = PanelTargets::Id("material.validation." + std::to_string(index));
		PanelTargets::Access(id, visible, "validation-item", entry.Text, true, entry.Severity);
		Wui::Tooltip(ctx, visible, entry.Text + "\n" +
			Wui::Tr("panel.material.validation.item.tooltip", "Click to jump to this parameter."));
		if (PanelTargets::Existing(ctx, id, visible, "validation-item", theme, true,
			PanelTargets::Id(ViewId() + "/" + entry.Field + "/" + entry.Text)).Activated)
		{
			m_Search.clear();
			m_FieldFilter = 0;
			m_FieldIssuesOpen = false;
			m_FieldJumpGroup.clear();
			m_RevealField = entry.Field;
			m_RevealFrames = 1;
		}
	}
	Wui::EndScrollArea(ctx);
}

float MaterialEditorPanel::DrawParameters(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
{
	if (!m_Material || rect.W < 32.0f || rect.H < kFieldHeight) return rect.H;
	if (m_DiscardFieldDrafts)
	{
		ctx.DiscardNumericDrafts(ctx.CurrentEditBinding()[0], PanelTargets::Id(ViewId()));
		m_DiscardFieldDrafts = false;
	}
	const auto& theme = host.Theme();

	// Keep the toolbar geometry constant when history, validation or inherited values change.
	const bool compact = rect.W < 440.f;
	const float issueWidth = compact ? 48.f : 88.f;
	const float filterWidth = std::clamp(std::floor(rect.W / 16.f) * 4.f, 72.f, 124.f);
	const Wui::WuiRect issues { rect.X + rect.W - issueWidth, rect.Y, issueWidth, kFieldHeight };
	const Wui::WuiRect filter { issues.X - theme.Pad - filterWidth, rect.Y, filterWidth, kFieldHeight };
	const float searchWidth = std::max(8.f, filter.X - theme.Pad - rect.X);
	const bool showClear = !m_Search.empty() && searchWidth >= 104.f;
	const Wui::WuiRect search { rect.X, rect.Y, searchWidth - (showClear ? kFieldHeight + kFieldGap : 0.f), kFieldHeight };
	const bool wasFiltering = !m_Search.empty() || m_FieldFilter != 0;
	const auto resetFilterView = [&]
	{
		if (!wasFiltering) m_UnfilteredScrollY = m_ScrollY;
		m_RevealField.clear();
		m_FieldJumpGroup.clear();
		m_RevealFrames = 0;
		m_FieldIssuesOpen = false;
		m_ScrollY = m_Search.empty() && m_FieldFilter == 0 ? m_UnfilteredScrollY : 0.0f;
	};
	const auto oldSearch = m_Search;
	Wui::TextFieldA11y searchAccess;
	searchAccess.Label = Wui::Tr("panel.material.search", "Search parameters");
	searchAccess.Placeholder = Wui::Tr("panel.material.search.hint", "Search parameters...");
	const auto searchId = Wui::HashId("material.search");
	bool cancelSearch = false;
	NoteFocusOwningRect(search);
	Wui::TextField(ctx, searchId, search, m_Search, theme, &cancelSearch, &searchAccess);
	if (cancelSearch) m_Search.clear();
	if (showClear)
	{
		const auto clear = Wui::Tr("panel.material.fields.clear_search", "Clear search");
		const Wui::WuiRect clearBox { search.X + search.W + kFieldGap, search.Y, kFieldHeight, kFieldHeight };
		if (Wui::ToolbarCommand(ctx, Wui::HashId("material.search.clear"), clearBox, "clear", clear, clear + " (Esc)", theme))
		{
			m_Search.clear();
			ctx.SetFocus(searchId);
		}
	}
	if (oldSearch != m_Search) resetFilterView();
	if (m_Search.empty() && ctx.Focus() != searchId)
	{
		Wui::ToolbarGlyph(ctx, { search.X, search.Y, kFieldHeight, kFieldHeight }, "search", theme.TextMuted);
		Wui::LiteralLabel(ctx, { search.X + kFieldHeight, search.Y, search.W - kFieldHeight - kFieldGap, kFieldHeight },
			searchAccess.Placeholder, theme.TextMuted, theme.FontSizeSmall);
	}
	const auto searchDoc = Wui::Tr("panel.material.fields.search_doc",
		"Search names, groups, descriptions, values, paths and issues. Esc clears the search.");
	Wui::Tooltip(ctx, search, searchDoc);
	AnnotateNode(ctx, searchId, searchAccess.Label, searchDoc);
	const std::vector<std::string> filters {
		Wui::Tr("panel.material.fields.all", "All"),
		Wui::Tr("panel.material.fields.overrides", "Overrides"),
		Wui::Tr("panel.material.fields.follow", "Inherited"),
		Wui::Tr("panel.material.fields.textures", "Textures"),
		Wui::Tr("panel.material.fields.issues", "Issues")
	};
	const auto filterId = Wui::HashId("material.fields.filter");
	if (Wui::Combo(ctx, filterId, filter,
		Wui::Tr("panel.material.fields.filter", "Filter parameters"), filters, m_FieldFilter, theme))
		resetFilterView();
	if (ctx.IsPopupOpen(filterId)) m_FieldPopup = filterId;
	const auto issueTitle = std::to_string(m_Validation.size()) + " " + Wui::Tr("panel.material.validation.issues", "issue(s)");
	const auto issueHelp = Wui::Tr("panel.material.validation.tooltip", "Click an entry to jump to the parameter that causes it.");
	const auto ok = Wui::Tr("panel.material.validation.ok", "No issues");
	const auto back = Wui::Tr("panel.material.fields.back", "Back");
	const bool hasIssues = !m_Validation.empty();
	const auto caption = m_FieldIssuesOpen ? back : hasIssues ? issueTitle : ok;
	const auto statusId = Wui::HashId("material.validation.toggle");
	const auto help = hasIssues ? caption + "\n" + issueHelp : ok;
	const bool hover = hasIssues && ctx.IsHovered(issues);
	if (hover) ctx.SetCursor(Wui::WuiCursor::Hand);
	Wui::HoverRow(ctx, issues, hover, m_FieldIssuesOpen, theme, theme.Radius);
	const bool glyphOnly = compact && (!hasIssues || m_FieldIssuesOpen);
	const auto ink = m_FieldIssuesOpen ? theme.Accent : hasIssues ? theme.Warning : theme.Success;
	Wui::ToolbarGlyph(ctx, { issues.X, issues.Y, glyphOnly ? issues.W : kFieldHeight, issues.H },
		m_FieldIssuesOpen ? "undo" : hasIssues ? "warning" : "checked", ink);
	if (!glyphOnly)
		Wui::LiteralLabel(ctx, { issues.X + kFieldHeight, issues.Y, issues.W - kFieldHeight, issues.H },
			compact ? std::to_string(m_Validation.size()) : caption, hasIssues ? theme.Text : theme.TextMuted, theme.FontSizeSmall);
	Wui::Tooltip(ctx, issues, help);
	PanelTargets::Access(statusId, issues, "button", caption, hasIssues, std::to_string(m_Validation.size()));
	AnnotateNode(ctx, statusId, caption, help);
	if (PanelTargets::Existing(ctx, statusId, issues, "button", theme, hasIssues).Activated)
		m_FieldIssuesOpen = !m_FieldIssuesOpen;
	if (Wui::WuiAccessibility::Get().Enabled())
	{
		std::string report;
		for (const auto& issue : m_Validation)
			report += (report.empty() ? "" : "\n") + issue.Text;
		RegisterReadOnlyNode(Wui::HashId("material.validation"), Wui::Tr("panel.material.validation", "Validation"),
			report.empty() ? issueTitle : report, issues, issueHelp, "status");
	}

	const std::string shaderGroup = "shader";
	std::vector<std::string> groups;
	if (!m_Material->ShaderPath().empty() || !m_Material->ParamOverrides().empty()) groups.push_back(shaderGroup);
	for (const auto& group : kGroups) groups.emplace_back(group.Key);
	const auto isOpen = [&](const std::string& key) -> bool&
	{
		if (key == shaderGroup) return m_ShaderParamsOpen;
		return m_SectionOpen[FindGroup(key)->Index];
	};
	const auto navigate = [&](const std::string& group)
	{
		resetFilterView();
		m_Search.clear();
		m_FieldFilter = 0;
		isOpen(group) = true;
		m_FieldJumpGroup = group;
	};
	const bool navigation = m_AssetNavigationOpen && !m_FieldIssuesOpen;
	const float top = kFieldLine + (navigation && rect.H >= 88.0f ? kFieldLine : 0.0f);
	const bool showRefs = !IsLocalMaterial() && rect.H >= top + kFieldLine + kRefsRowHeight;
	const float refsHeight = !showRefs ? 0.0f : kRefsRowHeight + (m_RefsOpen && !m_FieldIssuesOpen
		? std::min(static_cast<float>(std::min(m_Refs.size(), kRefsMaxShown)) * kRefsItemHeight,
			std::max(0.0f, rect.H - top - kRefsRowHeight - kFieldLine)) : 0.0f);
	const Wui::WuiRect content { rect.X, rect.Y + top, rect.W,
		std::max(0.0f, rect.H - top - refsHeight) };
	if (navigation && top > kFieldLine)
	{
		std::vector<std::string> names;
		for (const auto& group : groups) names.emplace_back(GroupTitle(group));
		const auto label = Wui::Tr("panel.material.fields.navigate", "Jump to group");
		int index = -1;
		const auto navId = Wui::HashId("material.fields.nav");
		if (Wui::Combo(ctx, navId, { rect.X, rect.Y + kFieldLine, rect.W, kFieldHeight },
			label, names, index, theme, label) && index >= 0 && static_cast<size_t>(index) < groups.size())
			navigate(groups[index]);
		if (ctx.IsPopupOpen(navId)) m_FieldPopup = navId;
	}
	if (showRefs)
		DrawReferences(ctx, { rect.X, rect.Y + rect.H - refsHeight, rect.W, refsHeight }, host);
	if (content.H <= 0.0f) return rect.H;
	if (m_FieldIssuesOpen)
	{
		DrawFieldIssues(ctx, content, theme);
		return rect.H;
	}

	auto fields = MaterialFields(host);
	const auto needle = ToLowerAscii(m_Search);
	const bool searching = !needle.empty() || m_FieldFilter != 0;
	const float workWidth = std::max(24.0f, content.W - 2.0f * kFieldInset - 8.0f);
	const float labelWidth = FieldLabelWidth(workWidth);
	std::set<std::string> included;
	std::map<std::string, const RowPlan*> textureButtons;
	std::map<std::string, std::vector<const RowPlan*>> visible;
	std::map<std::string, size_t> overrides;
	const RowPlan* headerToggle = nullptr;
	size_t matches = 0;
	for (auto& row : fields)
	{
		if (row.Modified && !row.ReadOnly && row.Key != "name" && row.Key != "shader_path")
			++overrides[row.Group];
		if (m_RevealFrames && row.Key == m_RevealField) isOpen(row.Group) = true;
		const bool param = IsParameter(row.Key);
		const auto* decl = param ? FindParamDecl(m_Material->Params(), row.Key.substr(6)) : nullptr;
		const bool issue = std::any_of(m_Validation.begin(), m_Validation.end(),
			[&](const auto& item) { return item.Field == row.Key; });
		if (m_FieldFilter == 1 && !row.Override) continue;
		if (m_FieldFilter == 2 && (!row.HasReset || row.Override)) continue;
		if (m_FieldFilter == 3 && !IsTextureRow(*m_Material, row.Key)) continue;
		if (m_FieldFilter == 4 && !issue) continue;
		// The ordinary view explains colour space on the corresponding texture.
		// Keep the standalone information searchable and reachable from diagnostics.
		if (!searching && row.Key != m_RevealField && (row.Key == "albedo.space" || row.Key == "normal.space"))
			continue;
		if (!row.InactiveReason.empty() && row.Key != "shader_path" && !searching && row.Key != m_RevealField)
			continue;
		if (!needle.empty())
		{
			std::string text = row.Key + " " + row.Label + " " + ShortFieldLabel(row.Key, row.Label) + " " + row.Doc + " " + row.Value + " "
				+ row.InactiveReason + " " + row.Group + " " + GroupTitle(row.Group);
			if (row.HasField) text += " " + std::string(MaterialIO::FieldKey(row.Field));
			if (row.SpecIndex >= 0) text += " " + RowSpecText(row.SpecIndex).SearchBase;
			if (decl)
				text += " " + decl->Name + " " + decl->Label + " " + decl->Group + " "
					+ decl->Doc + " " + decl->Unit + " " + ParamTypeName(decl->Type);
			if (issue)
				for (const auto& diagnosis : m_Validation)
					if (diagnosis.Field == row.Key) text += " " + diagnosis.Text;
			if (ToLowerAscii(text).find(needle) == std::string::npos) continue;
		}
		if (row.Key != "reset_all") ++matches;
		included.insert(row.Key);
		if (searching || row.Key == m_RevealField)
		{
			// Keep the prerequisite editable, but don't count it as another search match.
			if (const char* parent = ParentField(row.Key); parent && row.Key != "albedo" && row.Key != "emissive_tex")
				included.insert(parent);
			if (m_Material->GetDesc().ShadingModel == MaterialShadingModel::Unlit &&
				RequiresLighting(row.Key, row.Group))
				included.insert("shading_model");
		}
		else if ((row.Key == "albedo" || row.Key == "emissive_tex") && row.Value.empty() && !issue)
		{
			row.TextureButton = true;
			row.Height = kFieldHeight;
			textureButtons.emplace(ParentField(row.Key), &row);
		}
	}
	for (auto& row : fields)
	{
		if (row.TextureButton || !included.count(row.Key)) continue;
		if (row.Key == "doublesided")
		{
			row.Height = kFieldHeight;
			headerToggle = &row;
			continue;
		}
		const auto* decl = IsParameter(row.Key) ? FindParamDecl(m_Material->Params(), row.Key.substr(6)) : nullptr;
		const char* parent = ParentField(row.Key);
		row.Nested = parent && included.count(parent) != 0;
		const bool rgb = row.Key == "emissive" || row.Key == "subsurface_color" ||
			(decl && decl->Type == ParamType::Vec3);
		const float required = rgb ? 188.f : (row.Key == "base" ? 92.f : 120.f);
		const float rowWidth = workWidth - (textureButtons.count(row.Key) ? kTextureButtonWidth + theme.Pad : 0.f);
		const float available = rowWidth - labelWidth - theme.Pad - Wui::ResetFieldWidth - 1.f;
		const auto label = ShortFieldLabel(row.Key, row.Label);
		row.Stacked = row.Key != "reset_all" && !(decl && decl->Type == ParamType::Bool) && (available < required ||
			ctx.MeasureTextWidth(label, theme.FontSizeBody) > labelWidth - (row.Nested ? kChildIndent : 0.f));
		row.Height = kFieldLine + (row.Stacked ? kFieldNote : 0.0f);
		if (!row.InactiveReason.empty()) row.Height += kFieldNote;
		if (decl && decl->Type == ParamType::Vec4) row.Height += kFieldHeight;
		if (decl && decl->Type == ParamType::Texture2D && !Editor::TextureInlineWarning(row.Value).empty())
			row.Height += kFieldNote;
		visible[row.Group].push_back(&row);
	}
	if (Wui::WuiAccessibility::Get().Enabled())
		RegisterReadOnlyNode(Wui::HashId("material.fields.matches"), searchAccess.Label,
			std::to_string(matches), search, searchDoc, "status");

	// Compute scroll offsets from the very same rows, including conditional rows and
	// shader diagnostics, before clipping. No stale previous-frame geometry is used.
	struct Section
	{
		std::string Key;
		bool Expanded;
		float Top, Height;
		const std::vector<const RowPlan*>* Rows;
		const RowPlan* Toggle;
	};
	std::vector<Section> sections;
	float total = kFieldGap;
	float childHeight = 0.f;
	for (const auto& group : groups)
	{
		const auto& rows = visible[group];
		const auto* toggle = headerToggle && group == headerToggle->Group ? headerToggle : nullptr;
		if (rows.empty() && !toggle) continue;
		const bool expanded = !rows.empty() && (isOpen(group) || searching);
		Section section { group, expanded, total, kSectionBar + (expanded ? theme.Pad : 0.f), &rows, toggle };
		if (m_FieldJumpGroup == group) m_ScrollY = total - kFieldGap;
		if (toggle && m_RevealFrames && m_RevealField == toggle->Key) m_ScrollY = total - kFieldGap;
		if (expanded)
		{
			for (const auto* row : rows)
			{
				if (m_RevealFrames && row->Key == m_RevealField)
					m_ScrollY = total + section.Height - kFieldGap;
				section.Height += row->Height;
				if (row->Nested) childHeight += row->Height;
			}
		}
		total += section.Height + kFieldGap;
		sections.push_back(std::move(section));
	}
	// At the bottom the natural maximum can shrink as the user turns off a
	// dependent row. Keep only the vacated space needed to anchor the parent.
	// It disappears as the user scrolls up and cannot be scrolled back into.
	if (!searching)
	{
		const float lost = std::max(0.f, m_FieldChildExtent - childHeight);
		const float tail = m_RevealFrames || !m_FieldJumpGroup.empty() || m_ScrollY <= 0.f ? 0.f
			: std::clamp(m_ScrollY + content.H - total, 0.f, lost);
		m_FieldChildExtent = childHeight + tail;
		total += tail;
	}
	m_RevealFrames = 0;
	m_FieldJumpGroup.clear();
	const auto fieldContext = [&](const RowPlan& row, Wui::WuiRect target)
	{
		const auto context = PanelTargets::Press(ctx, row.ControlId + ".menu", target,
			PanelTargets::Id(ViewId()), 1);
		const bool keyboard = ctx.Focus() == PanelTargets::Id(row.ControlId) && !ctx.IsTextInputActive() &&
			(ctx.WasKeyPressed(KeyCodes::Menu) || (ctx.Input().Shift && ctx.WasKeyPressed(KeyCodes::F10)));
		if (context.Pressed || keyboard)
			OpenFieldMenu(ctx, row.Key, row.Group, keyboard ? glm::vec2(target.X, target.Y + kFieldHeight) : context.PressPosition);
	};
	// The popup consumes its own wheel input. Do not scroll its anchor away
	// when the pointer is over the exposed portion of the inspector.
	const bool popupOpen = ctx.HasOpenPopup();
	if (popupOpen) ctx.PushHoverBlocker(content);
	Wui::BeginScrollArea(ctx, content, total, m_ScrollY, theme, Wui::HashId("material.fields.scroll"));
	if (popupOpen) ctx.PopHoverBlocker();
	for (const auto& section : sections)
	{
		const auto& group = section.Key;
		float y = content.Y + section.Top - m_ScrollY;
		if (y >= content.Y + content.H || y + section.Height <= content.Y) continue;
		const Wui::WuiRect block { content.X, y, content.W - theme.Pad, section.Height };
		Wui::PanelBackground(ctx, block, theme.ContentBg, theme.Radius);
		const auto title = GroupTitle(group);
		const size_t count = section.Rows->size() + (section.Toggle ? 1 : 0);
		const auto countText = std::to_string(count) + Wui::Tr("panel.material.a11y.items", " items, ")
			+ std::to_string(overrides[group]) + Wui::Tr("panel.material.a11y.modified", " modified");
		RegisterReadOnlyNode(PanelTargets::Id("material.group." + group), title, countText, block, title, "group");
		if (y + kSectionBar > content.Y)
		{
			const Wui::WuiRect bar { block.X, y, block.W, kSectionBar };
			Wui::PanelBackground(ctx, bar, theme.PanelHeader, theme.Radius);
			Wui::WuiRect header = bar;
			const auto actionBox = [&] {
				header.W = std::max(0.f, header.W - kFieldLine);
				return Wui::WuiRect { header.X + header.W + kFieldGap, y + (kSectionBar - kFieldHeight) * .5f,
					kFieldHeight, kFieldHeight };
			};
			// Reserve the action slot so the fold target stays fixed on first edit.
			if (group != "sampling" && group != "advanced")
			{
				const auto reset = actionBox();
				const auto resetLabel = Wui::Tr("panel.material.fields.revert_group", "Revert group") + " · " + title;
				const auto hint = resetLabel + "\n" + std::to_string(overrides[group])
					+ Wui::Tr("panel.material.a11y.modified", " modified") + "\n"
					+ Wui::Tr("panel.material.fields.scope", "Includes hidden overrides. Keeps the shader, name, parent and incompatible values.");
				if (overrides[group] && Wui::ResetDefaultButton(ctx, PanelTargets::Id("material.fields.revert." + group),
					reset, !host.IsReadOnlyMode(), theme, resetLabel, hint))
					OpenFieldMenu(ctx, {}, group, { reset.X, reset.Y + reset.H });
				if (ctx.IsPopupOpen(PanelTargets::Id("material.fields.menu/" + ViewId())) && ctx.Tooltip() == hint)
					ctx.SetTooltip({});
			}
			if (group == shaderGroup && !m_Material->ShaderPath().empty() && !IsLocalMaterial())
			{
				const auto open = Wui::Tr("material.group.shader.open", "Edit Shader");
				if (Wui::ToolbarCommand(ctx, Wui::HashId("material.shader.open"), actionBox(), "edit", open,
					open + "\n" + m_Material->ShaderPath(), theme, !host.IsReadOnlyMode()))
					host.OpenMaterialEditor(m_Material->ShaderPath());
			}
			if (section.Toggle)
			{
				// A separate target on the header keeps the switch accessible even when folded.
				const auto& toggle = *section.Toggle;
				const float textWidth = std::ceil(ctx.MeasureTextWidth(toggle.Label, theme.FontSizeTitle) / 4.f) * 4.f;
				// Leave an extra gap between the per-field and whole-group reset actions.
				header.W = std::max(0.f, header.W - theme.Pad);
				const float w = std::min(std::max(0.f, header.W - kSectionBar - theme.Pad),
					kFieldHeight + textWidth + theme.Pad + Wui::ResetFieldWidth + 1.f);
				const Wui::WuiRect box { header.X + header.W - w, y + (kSectionBar - kFieldHeight) * .5f, w, kFieldHeight };
				header.W = std::max(0.f, header.W - w - theme.Pad);
				const auto previous = ctx.SetEditBinding(ctx.CurrentEditBinding()[0], PanelTargets::Id(ViewId()), 0);
				DrawParameterRow(ctx, host, theme, toggle, box.X, box.Y, box.W, false);
				fieldContext(toggle, box);
				ctx.SetEditBinding(previous);
			}
			const auto id = PanelTargets::Id("material.section." + group);
			const bool hover = !searching && ctx.IsHovered(header);
			if (hover) ctx.SetCursor(Wui::WuiCursor::Hand);
			Wui::HoverRow(ctx, header, hover, false, theme, theme.Radius);
			if (!section.Rows->empty())
				Wui::ToolbarGlyph(ctx, { header.X, y, kSectionBar, header.H },
					section.Expanded ? "down" : "right", hover ? theme.Text : theme.TextMuted);
			const auto countLabel = std::to_string(count);
			const float countWidth = ctx.MeasureTextWidth(countLabel, theme.FontSizeSmall);
			const float titleWidth = std::max(0.f, std::min(std::ceil(ctx.MeasureTextWidth(title, theme.FontSizeTitle)),
				header.W - kSectionBar - countWidth - 2.f * theme.Pad));
			const float titleX = header.X + kSectionBar;
			Wui::LiteralLabel(ctx, { titleX, y, titleWidth, header.H },
				EllipsizeToWidth(ctx, title, titleWidth, theme.FontSizeTitle), theme.Text, theme.FontSizeTitle);
			Wui::LiteralLabel(ctx, { titleX + titleWidth + theme.Pad, y, countWidth + kFieldGap, header.H },
				countLabel, theme.TextMuted, theme.FontSizeSmall);
			Wui::Tooltip(ctx, header, title + "\n" + countText);
			PanelTargets::Access(id, header, "section", title, !searching,
				std::string(section.Expanded ? "expanded, " : "collapsed, ") + countText);
			if (PanelTargets::Existing(ctx, id, header, "section", theme, !searching, PanelTargets::Id(ViewId())).Activated)
			{
				m_FieldChildExtent = 0.f;
				isOpen(group) = !isOpen(group);
			}
		}
		if (!section.Expanded) continue;
		y += kSectionBar + theme.Pad;
		for (const auto* item : *section.Rows)
		{
			const auto& row = *item;
			const float height = row.Height;
			if (y >= content.Y + content.H) break;
			if (y + height > content.Y)
			{
				const auto accessory = textureButtons.find(row.Key);
				const bool hasTextureButton = accessory != textureButtons.end();
				const Wui::WuiRect area { content.X + kFieldInset, y,
					workWidth - (hasTextureButton ? kTextureButtonWidth + theme.Pad : 0.f), row.Height };
				const auto id = PanelTargets::Id(row.ControlId);
				const bool param = IsParameter(row.Key);
				const auto* decl = param ? FindParamDecl(m_Material->Params(), row.Key.substr(6)) : nullptr;
				// A shader declaration change must not submit text from its old type, units or range.
				const uint64_t range = decl ? PanelTargets::Id(m_Material->ShaderPath() + "/" + FormatMaterialParamAnnotation(*decl)) : 0;
				// Keep the scene/prefab document key so its save guard sees incomplete slot edits.
				const auto previous = ctx.SetEditBinding(ctx.CurrentEditBinding()[0], PanelTargets::Id(ViewId()), range);
				const Wui::WuiRect highlight { area.X - kFieldInset, area.Y - kFieldGap,
					workWidth + 2.f * kFieldInset, area.H };
				if (ctx.IsHovered(highlight) || ctx.Focus() == id)
					Wui::PanelBackground(ctx, highlight, theme.PanelBg, theme.Radius);
				if (row.Key == m_RevealField) Wui::HighlightOutline(ctx, highlight, theme.Accent, theme.Radius, 1.f);
				if (param) DrawPublicParameter(ctx, host, row, area, row.Stacked);
				else DrawParameterRow(ctx, host, theme, row, area.X, area.Y, area.W, row.Stacked, labelWidth);
				if (hasTextureButton)
				{
					// Keep the original asset field alive every frame, including while its popup
					// owns input. Only its presentation and position differ from the bound row.
					DrawParameterRow(ctx, host, theme, *accessory->second, area.X + area.W + theme.Pad,
						area.Y + (row.Stacked ? kFieldNote : 0.f), kTextureButtonWidth, false);
				}
				if (!row.InactiveReason.empty())
				{
					const Wui::WuiRect note { area.X, y + row.Height - kFieldNote, area.W, kFieldNote };
					Wui::LiteralLabel(ctx, note, row.InactiveReason, theme.Warning, theme.FontSizeCaption);
					Wui::Tooltip(ctx, note, row.InactiveReason);
					RegisterReadOnlyNode(PanelTargets::Id(row.ControlId + ".inactive"), row.Label, row.InactiveReason, note, row.Doc);
				}
				if (row.HasField || param || row.Key == "shader_path")
				{
					auto target = area;
					if (IsTextureRow(*m_Material, row.Key) || row.Key == "shader_path")
					{
						// Leave the asset selector's own menu and drag/drop surface intact.
						if (row.Stacked) target.H = kFieldNote;
						else target.W = labelWidth;
					}
					fieldContext(row, target);
				}
				ctx.SetEditBinding(previous);
			}
			y += height;
		}
	}
	if (sections.empty())
	{
		const auto message = Wui::Tr("panel.material.empty.filtered", "No parameter matches the search");
		Wui::LiteralLabel(ctx, content, message, theme.TextMuted, theme.FontSizeBody);
		RegisterReadOnlyNode(Wui::HashId("material.fields.empty"), searchAccess.Label, message, content, searchDoc);
	}
	Wui::EndScrollArea(ctx);
	if (total > content.H && content.H >= kFieldHeight)
	{
		const float thumb = std::max(20.0f, content.H * content.H / total);
		const float offset = (content.H - thumb) * m_ScrollY / (total - content.H);
		Wui::PanelBackground(ctx, { content.X + content.W - 4.0f, content.Y + offset, 4.0f, thumb }, theme.Selection, 2.0f);
	}
	DrawFieldMenu(ctx, host, fields);
	m_FieldNumberPending = ctx.PendingNumericDrafts(ctx.CurrentEditBinding()[0], PanelTargets::Id(ViewId())) != 0;
	if (HasPendingFieldInput())
	{
		const auto pending = Wui::Tr("panel.material.fields.pending",
			"Unfinished input was not saved. Press Enter to commit or Esc to discard it.");
		Wui::Tooltip(ctx, search, pending);
		RegisterReadOnlyNode(Wui::HashId("material.fields.pending"), searchAccess.Label, pending, search, pending);
	}
	return rect.H;
}

}
