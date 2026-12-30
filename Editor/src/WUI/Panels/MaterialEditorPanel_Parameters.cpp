#include "MaterialEditorPanel_Internal.h"
#include "WUI/Common/PanelTargets.h"
#include "World/WUI/WuiComponentRegistry.h"

#include <optional>

namespace World
{

using namespace MaterialEditorPanelDetail;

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
		}
		// The document owns this change. It must not leak into the scene command history.
		material->MarkDirty();
		Editor::InvalidateTextureRefCatalog();
	}

	bool IsV4CharacterField(const std::string& key, MaterialField* outField = nullptr)
	{
		struct V4Entry { const char* Key; MaterialField Field; };
		static const V4Entry kV4Entries[] = {
			{ "sss_scatter_radius", MaterialField::SssScatterRadius },
			{ "wrinkle_normal_tex", MaterialField::WrinkleNormalTexture },
			{ "wrinkle_strength", MaterialField::WrinkleStrength },
			{ "iris_refraction_depth", MaterialField::IrisRefractionDepth },
			{ "iris_limbus_darkening", MaterialField::IrisLimbusDarkening },
		};
		for (const V4Entry& entry : kV4Entries)
		{
			if (key == entry.Key)
			{
				if (outField)
					*outField = entry.Field;
				return true;
			}
		}
		return false;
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

	const std::string& InheritedParamValue(const Material& material, const MaterialParamDecl& decl)
	{
		// Match ResolvedParamValue after RevertParam. If no ancestor overrides
		// this name, the shader declaration on the current material wins.
		for (const Material* parent = material.ResolvedParent().get(); parent; parent = parent->ResolvedParent().get())
			if (const auto* value = parent->FindParamOverride(decl.Name))
				return *value;
		return decl.Default;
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
		return MaterialIO::FormatFieldValue(desc, field);
	}
}


	//
float MaterialEditorPanel::ShaderParamSectionHeight(const Wui::WuiTheme& theme, float columnWidth) const{
		if (!m_Material)
			return 0.0f;
		const size_t rows = m_Material->Params().size();
		const size_t warnings = m_Material->ParamWarnings().size()
			+ (m_Material->ShaderWarning().empty() ? 0u : 1u);
		if (rows == 0 && warnings == 0)
			return 0.0f;
		float height = kShaderGroupHeaderHeight;
		if (m_ShaderParamsOpen)
		{
			const float inlineWidth = ShaderTextureInlineControlWidth(columnWidth, ShaderParamLabelWidth(columnWidth));
			const float stackedWidth = ShaderTextureStackedControlWidth(columnWidth);
			for (const MaterialParamDecl& decl : m_Material->Params())
			{
				if (decl.Type == ParamType::Texture2D)
				{
					const bool withError = !Editor::TextureInlineWarning(
						m_Material->ResolvedParamValue(decl.Name)).empty();
					height += TextureRowLayoutFor(theme, inlineWidth, stackedWidth, withError).Height;
					continue;
				}
				height += ShaderParamRowHeight(decl.Type, kShaderRowHeight);
				if (inlineWidth < kTexturePickerMinWidth)
					height += kTextureLabelLineHeight;
			}
		}
		if (warnings > 0)
			height += 6.0f + static_cast<float>(warnings) * 16.0f;
		return height + kGroupGap;
	}


float MaterialEditorPanel::DrawShaderParamSection(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme, const Wui::WuiRect& contentRect, float y){
		if (!m_Material)
			return y;
		const std::vector<MaterialParamDecl>& decls = m_Material->Params();
		const std::vector<std::string>& paramWarnings = m_Material->ParamWarnings();
		const std::string shaderWarning = m_Material->ShaderWarning();
		const std::string shaderPath = m_Material->ShaderPath();
		if (decls.empty() && paramWarnings.empty() && shaderWarning.empty())
			return y;

		int overridden = 0;
		for (const MaterialParamDecl& decl : decls)
			if (m_Material->HasParamOverride(decl.Name))
				++overridden;
		const size_t warningCount = paramWarnings.size() + (shaderWarning.empty() ? 0u : 1u);

		const float blockHeight = ShaderParamSectionHeight(theme, contentRect.W) - kGroupGap;
		const Wui::WuiRect blockRect { contentRect.X + 2.0f, y - 3.0f,
			std::max(40.0f, contentRect.W - 12.0f), blockHeight + 4.0f };
		const bool blockVisible = (blockRect.Y + blockRect.H > contentRect.Y)
			&& (blockRect.Y < contentRect.Y + contentRect.H);
		if (!blockVisible)
			return y + blockHeight + kGroupGap;
		Wui::PanelBackground(ctx, blockRect, theme.ContentBg, 6.0f);
		Wui::HighlightOutline(ctx, blockRect, theme.Border, 6.0f, 1.0f);
		Wui::PanelBackground(ctx,
			{ blockRect.X + 1.0f, blockRect.Y + 5.0f, 2.0f, std::max(6.0f, blockRect.H - 10.0f) },
			overridden > 0 ? theme.Warning : theme.BorderStrong, 1.0f);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.group.shader");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "group";
			node.Label = Wui::Tr("material.group.shader", "Shader Parameters");
			node.Value = std::to_string(decls.size())
				+ Wui::Tr("panel.material.a11y.items", " items, ")
				+ std::to_string(overridden) + Wui::Tr("panel.material.a11y.modified", " modified");
			node.Tooltip = Wui::Tr("material.group.shader.tooltip",
				"Parameters declared by the shader this material references (Shader: <path>). "
				"Each row shows whether the value is overridden here, inherited from the parent "
				"material, or the shader default.");
			node.Rect = blockRect;
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}

		const Wui::WuiRect headerRect { blockRect.X + 4.0f, y, std::max(40.0f, blockRect.W - 8.0f),
			kShaderGroupHeaderHeight - 4.0f };
		const bool headerHovered = ctx.IsHovered(headerRect);
		Wui::HoverRow(ctx, headerRect, headerHovered, false, theme, 4.0f);
		Wui::Label(ctx, { headerRect.X + 8.0f, y + 3.0f }, m_ShaderParamsOpen ? "v" : ">",
			theme.TextMuted, 12.0f);
		const std::string countText = std::to_string(decls.size()) + " "
			+ Wui::Tr("panel.material.group.items", "items")
			+ (overridden > 0
				? std::string(" | ") + std::to_string(overridden) + " "
					+ Wui::Tr("panel.material.group.overridden", "overridden")
				: std::string(" | ") + Wui::Tr("material.group.shader.inherited", "none overridden"));
		Wui::WuiRect toggleRect { headerRect.X, headerRect.Y, std::max(40.0f, headerRect.W), headerRect.H };
		if (!shaderPath.empty())
		{
			const float buttonWidth = std::min(std::max(0.0f, headerRect.W - 48.0f),
				std::ceil(ctx.MeasureTextWidth(Wui::Tr("material.group.shader.open", "Edit Shader"),
					theme.FontSizeTitle)) + 2.0f * theme.Pad);
			const Wui::WuiRect buttonRect { headerRect.X + headerRect.W - buttonWidth, y - 2.0f,
				buttonWidth, kShaderGroupHeaderHeight };
			toggleRect.W = std::max(40.0f, buttonRect.X - headerRect.X - 4.0f);
			if (Wui::Button(ctx, Wui::HashId("material.shader.open"), buttonRect,
				Wui::Tr("material.group.shader.open", "Edit Shader"), theme))
				host.OpenMaterialEditor(shaderPath);
			Wui::Tooltip(ctx, buttonRect, Wui::Tr("material.group.shader.open.tooltip",
				"Open this material's shader (.slang) in the material editor's code form: "
				"preview | code | annotated parameters."));
		}
		const auto groupTitle = Wui::Tr("material.group.shader", "Shader Parameters");
		const float titleBudget = std::max(0.0f, toggleRect.W - 28.0f);
		Wui::LiteralLabel(ctx, { toggleRect.X + 22.0f, y, titleBudget, toggleRect.H }, groupTitle, theme.Text, 13.0f);
		const float countWidth = ctx.MeasureTextWidth(countText, theme.FontSizeCaption);
		if (ctx.MeasureTextWidth(groupTitle, 13.0f) + theme.Pad + countWidth <= titleBudget)
			Wui::Label(ctx, { toggleRect.X + toggleRect.W - countWidth - 4.0f, y + 3.0f },
				countText, overridden > 0 ? theme.Warning : theme.TextDisabled, theme.FontSizeCaption);
		Wui::Tooltip(ctx, toggleRect, groupTitle + "  " + countText);
		if (headerHovered)
			ctx.SetCursor(Wui::WuiCursor::Hand);
		if (PanelTargets::Existing(ctx, Wui::HashId("material.section.shader"), toggleRect, "section", theme, true,
			PanelTargets::Id(m_Path)).Activated)
			m_ShaderParamsOpen = !m_ShaderParamsOpen;
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.section.shader");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "section";
			node.Label = Wui::Tr("material.group.shader", "Shader Parameters");
			node.Value = (m_ShaderParamsOpen ? std::string("expanded") : std::string("collapsed"))
				+ ", " + std::to_string(decls.size())
				+ Wui::Tr("panel.material.a11y.items", " items, ")
				+ std::to_string(overridden) + Wui::Tr("panel.material.a11y.modified", " modified");
			node.Tooltip = Wui::Tr("panel.material.section.tooltip",
				"Click to expand or collapse this group.");
			node.Rect = toggleRect;
			node.Enabled = true;
			node.Interactive = true;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		if (!shaderPath.empty())
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.path");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("material.shader.path.label", "Shader");
			node.Value = shaderPath;
			node.Tooltip = Wui::Tr("material.shader.path.tooltip", "Shader referenced by this material: ")
				+ shaderPath;
			node.Rect = { headerRect.X, headerRect.Y, std::max(40.0f, headerRect.W), headerRect.H };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		y += kShaderGroupHeaderHeight;
		if (m_ShaderParamsOpen)
		{
			const float labelWidthIn = ShaderParamLabelWidth(contentRect.W);
			const float rowX = contentRect.X + kGroupIndent;
			const float rowWidth = ShaderParamRowWidth(contentRect.W);
			const float inlineControlWidth = ShaderTextureInlineControlWidth(contentRect.W, labelWidthIn);
			const float stackedControlWidth = ShaderTextureStackedControlWidth(contentRect.W);
			const bool stackValues = inlineControlWidth < kTexturePickerMinWidth;
			for (const MaterialParamDecl& decl : decls)
			{
				const MaterialParamSource source = m_Material->ParamSource(decl.Name);
				const bool isOverride = m_Material->HasParamOverride(decl.Name);
				const std::string resolved = m_Material->ResolvedParamValue(decl.Name);
				const bool textureDecl = decl.Type == ParamType::Texture2D;
				const TextureRowLayout layout = textureDecl
					? TextureRowLayoutFor(theme, inlineControlWidth, stackedControlWidth,
						!Editor::TextureInlineWarning(resolved).empty())
					: TextureRowLayout { stackValues, ShaderParamRowHeight(decl.Type, kShaderRowHeight)
						+ (stackValues ? kTextureLabelLineHeight : 0.0f) };
				const float labelWidth = layout.StackLabel ? rowWidth : labelWidthIn;
				const float controlX = layout.StackLabel ? rowX : rowX + labelWidth + 8.0f;
				const float labelHeight = layout.StackLabel ? kTextureLabelLineHeight : 0.0f;
				const float rowHeight = layout.Height;
				const Wui::WuiRect rowRect { rowX, y, rowWidth, rowHeight };
				const auto field = Wui::SplitResetField({ controlX, y + labelHeight, rowWidth - (controlX - rowX),
					textureDecl ? 20.0f : rowHeight - labelHeight - 4.0f });
				const auto& controlRect = field.Field;
				NoteFocusOwningRect(controlRect);
				const std::string label = decl.Label.empty() ? decl.Name : decl.Label;
				const Wui::WuiColor stateColor = isOverride ? theme.Accent
					: (source == MaterialParamSource::Parent ? theme.BorderStrong : theme.Border);
				Wui::PanelBackground(ctx, { rowX - 6.0f, y + 3.0f, 2.0f, rowHeight - 6.0f },
					stateColor, 1.0f);
				Wui::Label(ctx, { rowX, layout.StackLabel ? y : y + 4.0f },
					EllipsizeToWidth(ctx, label, labelWidth, 12.0f),
					isOverride ? theme.Text : theme.TextMuted, 12.0f);
				std::string edited = resolved;
				if (DrawShaderParamControl(ctx, host, theme, decl, controlRect, resolved, &edited)
					&& edited != resolved)
				{
					std::string normalized = edited;
					std::string valueError;
					if (NormalizeParamValue(decl.Type, normalized, &normalized, &valueError))
					{
						const uint32_t revision = m_Material->GetRevision();
						if (textureDecl)
							CommitTextureOverride(host, m_Material, MaterialField::Count, decl.Name, resolved, normalized);
						else
							m_Material->SetParamOverride(decl.Name, normalized);
						if (m_Material->GetRevision() != revision)
							m_Material->MarkDirty(true);
						m_Status = m_TextureChoiceNote.empty()
							? Wui::Tr("panel.material.status.param_override",
								"Parameter override written (press Save to keep it): ") + decl.Name
							: m_TextureChoiceNote;
						m_TextureChoiceNote.clear();
						m_StatusIsError = false;
					}
					else
					{
						m_Status = Wui::Tr("panel.material.status.param_override_invalid",
							"Parameter value rejected: ") + (valueError.empty() ? edited : valueError);
						m_StatusIsError = true;
					}
				}
				std::string doc = Wui::Tr("panel.material.shader.param.type", "Type: ")
					+ ParamTypeName(decl.Type);
				if (decl.Type == ParamType::Float || decl.Type == ParamType::Int)
					doc += "\n" + Wui::Tr("panel.material.shader.param.range", "Range: ")
						+ FormatParamFloatText(decl.Min) + " .. " + FormatParamFloatText(decl.Max);
				if (!decl.Unit.empty())
					doc += "\n" + Wui::Tr("panel.material.shader.param.unit", "Unit: ") + decl.Unit;
				doc += "\n" + (source == MaterialParamSource::Local
					? Wui::Tr("panel.material.shader.param.source.local", "Overridden in this file: ")
					: (source == MaterialParamSource::Parent
						? Wui::Tr("panel.material.shader.param.source.parent", "From parent override: ")
						: Wui::Tr("panel.material.shader.param.source.shader_default", "From shader default: ")))
					+ resolved;
				if (decl.Type == ParamType::Texture2D)
				{
					const std::string textureDoc = Editor::TextureRefDoc(resolved);
					if (!textureDoc.empty())
						doc += "\n" + textureDoc;
				}
				const std::string rowDoc = ShaderParamRowTooltip(decl, doc);
				Wui::Tooltip(ctx, rowRect, rowDoc);
				const bool canRevert = isOverride && !host.IsReadOnlyMode();
				const bool framed = decl.Type != ParamType::Bool && decl.Type != ParamType::Vec4;
				if (canRevert)
					NoteFocusOwningRect(field.Reset);
				if (Wui::ResetFieldEnd(ctx, Wui::HashId(("material.shader.params." + decl.Name + ".reset").c_str()),
					field.Reset, canRevert, canRevert, theme, label, Wui::Tr("panel.material.shader.param.reset.tooltip",
						"Remove the local override to inherit the parent or shader preset."), framed))
				{
					const uint32_t revision = m_Material->GetRevision();
					if (textureDecl)
						CommitTextureOverride(host, m_Material, MaterialField::Count, decl.Name, resolved, std::nullopt);
					else
						m_Material->RevertParam(decl.Name);
					Wui::DiscardResetDraft(ctx, Wui::HashId(("material.shader.params." + decl.Name).c_str()));
					if (m_Material->GetRevision() != revision)
						m_Material->MarkDirty(true);
				}
				else if (canRevert && ctx.IsHovered(field.Reset))
				{
					const auto& target = InheritedParamValue(*m_Material, decl);
					Wui::ResetValueTooltip(ctx, field.Reset, label, ShaderResetText(decl, resolved),
						ShaderResetText(decl, target), decl.Type == ParamType::Color);
				}
				RegisterShaderParamDocNode(decl, label, rowRect);
				if (decl.Type == ParamType::Texture2D && !resolved.empty())
				{
					Wui::WuiAccessNode node;
					node.Id = Wui::HashId(("material.param." + decl.Name + ".path").c_str());
					node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					node.Kind = "text";
					node.Label = label + Wui::Tr("panel.material.texture.ref.path_label", " - path");
					node.Value = resolved;
					node.Tooltip = Editor::TextureRefDoc(resolved);
					node.Rect = { rowX, y + rowHeight - 2.0f, std::max(20.0f, rowWidth), 2.0f };
					node.Enabled = true;
					node.Interactive = false;
					node.Visible = true;
					Wui::WuiAccessibility::Get().Register(node);
				}
				{
					Wui::WuiAccessNode node;
					node.Id = Wui::HashId(("material.param." + decl.Name + ".source").c_str());
					node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					node.Kind = "text";
					node.Label = label + Wui::Tr("panel.material.shader.param.source.label", " - source");
					node.Value = isOverride ? "override"
						: (source == MaterialParamSource::Parent ? "parent" : "shader-default");
					node.Tooltip = rowDoc;
					node.Rect = { rowX, y, 2.0f, rowHeight };
					node.Enabled = true;
					node.Interactive = false;
					node.Visible = true;
					Wui::WuiAccessibility::Get().Register(node);
				}
				y += rowHeight;
			}
		}
		if (warningCount > 0)
		{
			std::string joined;
			float warningY = y + 2.0f;
			if (!shaderWarning.empty())
			{
				Wui::Label(ctx, { contentRect.X + kGroupIndent, warningY },
					EllipsizeToWidth(ctx, Wui::Tr("panel.material.shader.warning", "Shader warning: ")
						+ shaderWarning, std::max(40.0f, contentRect.W - kGroupIndent - 8.0f), 11.0f),
					theme.Danger, 11.0f);
				joined = shaderWarning;
				warningY += 16.0f;
			}
			for (const std::string& warning : paramWarnings)
			{
				Wui::Label(ctx, { contentRect.X + kGroupIndent, warningY },
					EllipsizeToWidth(ctx, warning, std::max(40.0f, contentRect.W - kGroupIndent - 8.0f), 11.0f),
					theme.Warning, 11.0f);
				if (!joined.empty())
					joined += " | ";
				joined += warning;
				warningY += 16.0f;
			}
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.shader.warning");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.material.shader.warning.label", "Shader parameter warnings");
			node.Value = joined;
			node.Tooltip = joined;
			node.Rect = { contentRect.X + kGroupIndent, y, std::max(40.0f, contentRect.W - kGroupIndent - 8.0f),
				warningCount * 16.0f + 4.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			y = warningY;
		}
		y += kGroupGap;
		return y;
	}


void MaterialEditorPanel::DrawParameterRow(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme, const RowPlan& row, float x, float y, float width, bool stacked, float labelWidthOverride, bool gridCell){
		const MaterialDesc& desc = m_Material->GetDesc();
		const Wui::WuiId controlId = Wui::HashId(row.ControlId.c_str());
		const float labelWidth = labelWidthOverride > 0.0f ? labelWidthOverride
			: (stacked ? width - 8.0f
				: std::min(kLabelColumnMax, std::max(84.0f, width * 0.36f)));
		const float labelY = stacked ? y + 1.0f : y + 4.0f;
		const float controlY = stacked ? y + 20.0f : y;
		const RowControl control = RowControlForParam(row.Key);
		const bool hasResetSlot = row.HasReset && !row.ReadOnly && control != RowControl::Button;
		const bool reserveResetSlot = hasResetSlot || (gridCell && row.ReadOnly);
		const bool textureRow = row.Key == std::string("albedo") || row.Key == std::string("normal")
			|| row.Key == std::string("mr_tex") || row.Key == std::string("occ_tex")
			|| row.Key == std::string("emissive_tex") || row.Key == std::string("height_tex")
			|| row.Key == std::string("wrinkle_normal_tex");
		const float controlHeight = stacked || textureRow ? 20.0f : 22.0f;
		const float controlX = stacked ? x : x + labelWidth + 8.0f;
		const Wui::WuiRect outer { controlX, controlY, std::max(0.0f, width - (controlX - x)), controlHeight };
		const auto layout = reserveResetSlot ? Wui::SplitResetField(outer) : Wui::PropertyRowLayout { outer };
		const auto& controlRect = layout.Field;
		const float controlWidth = controlRect.W;
		if (!row.ReadOnly)
			NoteFocusOwningRect(controlRect);
		const Wui::WuiRect rowRect { x, y, width, row.Height };
		const FieldState fieldState = row.HasField ? StateOfField(row.Field) : FieldState::Override;
		const bool inheritedField = row.HasField && fieldState != FieldState::Override;
		const auto resolveTexSlot = [&](const std::string& k) -> const std::string&
		{
			if (k == "normal") return desc.NormalTexture;
			if (k == "mr_tex") return desc.MetallicRoughnessTexture;
			if (k == "occ_tex") return desc.OcclusionTexture;
			if (k == "emissive_tex") return desc.EmissiveTexture;
			if (k == "height_tex") return desc.HeightTexture;
			if (k == "wrinkle_normal_tex") return desc.WrinkleNormalTexture;
			return desc.AlbedoTexture;
		};
		const bool a11yOn = Wui::WuiAccessibility::Get().Enabled();
		const bool needRowDoc = a11yOn || ctx.IsHovered(rowRect);
		std::string stateDoc;
		std::string rowDoc;
		if (needRowDoc)
		{
			const std::string& baseDoc = (row.SpecIndex >= 0 && row.Doc.empty())
				? RowSpecText(row.SpecIndex).Doc : row.Doc;
			stateDoc = row.HasField ? FieldStateDoc(row, fieldState) : std::string();
			rowDoc = control == RowControl::DragBar
				? baseDoc + "\n" + Wui::Tr("panel.material.numeric.tooltip",
					"Drag the bar to change the value, or click the value box to type it "
					"(Enter commits, Esc cancels); Up/Down step by 1% of the range.")
				: baseDoc;
			if (!stateDoc.empty())
				rowDoc += "\n" + stateDoc;
			if (textureRow)
			{
				const std::string& referenced = resolveTexSlot(row.Key);
				const std::string textureDoc = Editor::TextureRefDoc(referenced);
				if (!textureDoc.empty())
					rowDoc += "\n" + textureDoc;
			}
			Wui::Tooltip(ctx, rowRect, rowDoc);
		}

		if (row.HasField)
		{
			const Wui::WuiColor barColor = fieldState == FieldState::Override ? theme.Accent
				: (fieldState == FieldState::Inherited ? theme.BorderStrong : theme.Border);
			Wui::PanelBackground(ctx,
				{ x - 6.0f, y + 3.0f, 2.0f, std::max(4.0f, row.Height - 6.0f) }, barColor, 1.0f);
		}

		const auto applyEdit = [this](auto&& setter)
		{
			const uint32_t revision = m_Material->GetRevision();
			setter();
			if (m_Material->GetRevision() != revision)
				m_Material->MarkDirty(true);
		};

		if (row.ReadOnly)
		{
			Wui::Label(ctx, { x, labelY }, EllipsizeToWidth(ctx, row.Label, labelWidth, 12.0f),
				theme.TextMuted, 12.0f);
			Wui::Label(ctx, { controlX, controlY + 3.0f },
				EllipsizeToWidth(ctx, row.Value, controlWidth, 12.0f), theme.Text, 12.0f);
			RegisterReadOnlyNode(controlId, row.Label, row.Value,
				{ controlX, controlY, controlWidth, controlHeight }, row.Doc);
			return;
		}
		Wui::Label(ctx, { x, labelY }, EllipsizeToWidth(ctx, row.Label, labelWidth, 12.0f),
			(textureRow && TextureFieldHasIssue(row.Key)) ? theme.Warning
				: (inheritedField ? theme.TextMuted : theme.Text),
			12.0f);

		if (row.Key == std::string("reset_all"))
		{
			const Wui::WuiRect buttonRect { controlX, controlY, std::min(controlWidth, 220.0f), controlHeight };
			if (Wui::Button(ctx, controlId, buttonRect, row.Label, theme))
				ResetAllMaterialFields();
			Wui::Tooltip(ctx, buttonRect, row.Doc);
			AnnotateNode(ctx, controlId, row.Label, row.Doc);
			return;
		}

		const bool canRevert = hasResetSlot && row.Modified && !host.IsReadOnlyMode();
		const bool showResetValues = canRevert && ctx.IsHovered(layout.Reset);
		std::string currentText, targetText;
		const auto previewToggle = [&](bool& value)
		{
			Wui::Checkbox(ctx, controlId, controlRect, row.Label, value, theme);
			if (showResetValues)
			{
				targetText = Wui::Tr("panel.properties.common.off", "Off");
				currentText = value ? Wui::Tr("panel.properties.common.on", "On") : targetText;
			}
		};
		if (row.Key == std::string("base"))
		{
			glm::vec4 color = desc.BaseColor;
			if (Wui::ColorField(ctx, controlId, controlRect, color, theme))
				applyEdit([&] { m_Material->SetBaseColor(QuantizeMaterialValue(color)); });
		}
		else if (row.Key == std::string("metallic"))
		{
			float value = desc.Metallic;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 1.0f, theme);
			if (value != desc.Metallic)
				applyEdit([&] { m_Material->SetMetallic(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("roughness"))
		{
			float value = desc.Roughness;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.02f, 1.0f, theme);
			if (value != desc.Roughness)
				applyEdit([&] { m_Material->SetRoughness(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("emissive"))
		{
			glm::vec3 value = desc.Emissive;
			if (Wui::Vec3Field(ctx, controlId, controlRect, value, 0.02f, 0.0f, 8.0f, theme, 0))
				applyEdit([&] { m_Material->SetEmissive(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("occ_strength"))
		{
			float value = desc.OcclusionStrength;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 1.0f, theme);
			if (value != desc.OcclusionStrength)
				applyEdit([&] { m_Material->SetOcclusionStrength(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("alpha_cutoff"))
		{
			float value = desc.AlphaCutoff;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 1.0f, theme);
			if (value != desc.AlphaCutoff)
				applyEdit([&] { m_Material->SetAlphaCutoff(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("height_scale"))
		{
			float value = desc.HeightScale;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 0.25f, theme);
			if (value != desc.HeightScale)
				applyEdit([&] { m_Material->SetHeightScale(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("subsurface"))
		{
			float value = desc.Subsurface;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 1.0f, theme);
			if (value != desc.Subsurface)
				applyEdit([&] { m_Material->SetSubsurface(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("subsurface_color"))
		{
			glm::vec3 value = desc.SubsurfaceColor;
			if (Wui::Vec3Field(ctx, controlId, controlRect, value, 0.01f, 0.0f, 1.0f, theme, 0))
				applyEdit([&] { m_Material->SetSubsurfaceColor(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("anisotropy"))
		{
			float value = desc.Anisotropy;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, -0.95f, 0.95f, theme);
			if (value != desc.Anisotropy)
				applyEdit([&] { m_Material->SetAnisotropy(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("sheen"))
		{
			float value = desc.Sheen;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 1.0f, theme);
			if (value != desc.Sheen)
				applyEdit([&] { m_Material->SetSheen(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("clearcoat"))
		{
			float value = desc.ClearCoat;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 1.0f, theme);
			if (value != desc.ClearCoat)
				applyEdit([&] { m_Material->SetClearCoat(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("clearcoat_roughness"))
		{
			float value = desc.ClearCoatRoughness;
			Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.04f, 1.0f, theme);
			if (value != desc.ClearCoatRoughness)
				applyEdit([&] { m_Material->SetClearCoatRoughness(QuantizeMaterialValue(value)); });
		}
		else if (row.Key == std::string("shading_model"))
		{
			std::vector<std::string> options {
				Wui::Tr("material.shading.default", "Default Lit"),
				Wui::Tr("material.shading.skin", "Subsurface Skin"),
				Wui::Tr("material.shading.eye", "Realistic Eye"),
				Wui::Tr("material.shading.hair", "Hair Strands"),
				Wui::Tr("material.shading.unlit", "Unlit") };
			int selected = static_cast<int>(desc.ShadingModel);
			if (selected < 0 || selected > 4) selected = 0;
			if (Wui::Combo(ctx, controlId, controlRect, row.Label, options, selected, theme))
				applyEdit([&] { m_Material->SetShadingModel(static_cast<MaterialShadingModel>(selected)); });
		}
		else if (row.Key == std::string("sss_scatter_radius"))
		{
			float value = std::clamp(desc.SssScatterRadius, 0.02f, 1.0f);
			Wui::WuiNumberStyle style;
			style.Unit = "x";
			style.Decimals = 2;
			style.ValueWidth = 64.0f;
			if (Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.02f, 1.0f, theme, style))
			{
				value = std::clamp(QuantizeMaterialValue(value), 0.02f, 1.0f);
				if (value != desc.SssScatterRadius)
					applyEdit([&] { m_Material->SetSssScatterRadius(value); });
			}
		}
		else if (row.Key == std::string("wrinkle_strength"))
		{
			float value = std::clamp(desc.WrinkleStrength, 0.0f, 2.0f);
			Wui::WuiNumberStyle style;
			style.Unit = "x";
			style.Decimals = 2;
			style.ValueWidth = 64.0f;
			if (Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 2.0f, theme, style))
			{
				value = std::clamp(QuantizeMaterialValue(value), 0.0f, 2.0f);
				if (value != desc.WrinkleStrength)
					applyEdit([&] { m_Material->SetWrinkleStrength(value); });
			}
		}
		else if (row.Key == std::string("iris_refraction_depth"))
		{
			float value = std::clamp(desc.IrisRefractionDepth, 0.0f, 0.5f);
			Wui::WuiNumberStyle style;
			style.Unit = "x";
			style.Decimals = 2;
			style.ValueWidth = 64.0f;
			if (Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 0.5f, theme, style))
			{
				value = std::clamp(QuantizeMaterialValue(value), 0.0f, 0.5f);
				if (value != desc.IrisRefractionDepth)
					applyEdit([&] { m_Material->SetIrisRefractionDepth(value); });
			}
		}
		else if (row.Key == std::string("iris_limbus_darkening"))
		{
			float value = std::clamp(desc.IrisLimbusDarkening, 0.0f, 1.0f);
			Wui::WuiNumberStyle style;
			style.Unit = "x";
			style.Decimals = 2;
			style.ValueWidth = 64.0f;
			if (Wui::DragBarFloat(ctx, controlId, controlRect, value, 0.0f, 1.0f, theme, style))
			{
				value = std::clamp(QuantizeMaterialValue(value), 0.0f, 1.0f);
				if (value != desc.IrisLimbusDarkening)
					applyEdit([&] { m_Material->SetIrisLimbusDarkening(value); });
			}
		}
		else if (row.Key == std::string("blend"))
		{
			std::vector<std::string> options {
				Wui::Tr("material.blend.opaque", "Opaque"),
				Wui::Tr("material.blend.transparent", "Transparent"),
				Wui::Tr("material.blend.masked", "Masked (Alpha Cutoff)"),
				Wui::Tr("material.blend.additive", "Additive") };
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
		else if (row.Key == std::string("doublesided"))
		{
			bool value = desc.DoubleSided;
			if (Wui::Checkbox(ctx, controlId, controlRect, row.Label, value, theme))
				applyEdit([&] { m_Material->SetDoubleSided(value); });
		}
		else if (textureRow)
		{
			const std::string current = resolveTexSlot(row.Key);
			std::string chosen;
			if (DrawTextureReference(ctx, host, controlId, controlRect, row.Label, rowDoc, current, chosen))
			{
				CommitTextureOverride(host, m_Material, row.Field, {}, current, chosen);
				if (!m_TextureChoiceNote.empty())
				{
					m_Status = std::move(m_TextureChoiceNote);
					m_TextureChoiceNote.clear();
					m_StatusIsError = false;
				}
			}
			const std::string& shown = resolveTexSlot(row.Key);
			if (!shown.empty() && a11yOn)
			{
				Wui::WuiAccessNode node;
				node.Id = Wui::HashId(("material.texture." + row.Key + ".path").c_str());
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				node.Kind = "text";
				node.Label = row.Label + Wui::Tr("panel.material.texture.ref.path_label", " - path");
				node.Value = shown;
				node.Tooltip = Editor::TextureRefDoc(shown);
				node.Rect = { controlRect.X, controlRect.Y + controlRect.H, controlRect.W, 2.0f };
				node.Enabled = true;
				node.Interactive = false;
				node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node);
			}
		}
		else if (row.Key == std::string("name"))
		{
			if (m_SyncNameBuffer)
			{
				m_NameBuffer = desc.Name;
				m_SyncNameBuffer = false;
			}
			Wui::TextFieldA11y a11y;
			a11y.Label = row.Label;
			a11y.Placeholder = row.Label;
			if (Wui::TextField(ctx, controlId, controlRect, m_NameBuffer, theme, nullptr, &a11y))
			{
				MaterialDesc updated = desc;
				updated.Name = m_NameBuffer;
				m_Material->SetDesc(updated);
				m_Material->MarkDirty(true);
			}
		}
		else if (row.Key == std::string("preview.mesh"))
		{
			std::vector<std::string> options { Wui::Tr("material.mesh.sphere", "Sphere"),
				Wui::Tr("material.mesh.cube", "Cube"), Wui::Tr("material.mesh.plane", "Plane") };
			int selected = static_cast<int>(m_PreviewMesh);
			if (Wui::Segmented(ctx, controlId, controlRect, options, selected, theme))
			{
				m_PreviewMesh = static_cast<PreviewMesh>(selected);
				FramePreview();
			}
			if (showResetValues)
			{
				currentText = options[selected];
				targetText = options[static_cast<size_t>(PreviewMesh::Sphere)];
			}
		}
		else if (row.Key == std::string("preview.bg"))
		{
			std::vector<std::string> options { Wui::Tr("material.bg.solid", "Solid"),
				Wui::Tr("material.bg.gradient", "Gradient") };
			int selected = static_cast<int>(m_PreviewBackground);
			if (Wui::Segmented(ctx, controlId, controlRect, options, selected, theme))
				m_PreviewBackground = static_cast<PreviewBackground>(selected);
			if (showResetValues)
			{
				currentText = options[selected];
				targetText = options[static_cast<size_t>(PreviewBackground::Solid)];
			}
		}
		else if (row.Key == std::string("preview.light"))
		{
			std::vector<std::string> options { Wui::Tr("material.light.three_point", "Three-Point"),
				Wui::Tr("material.light.single", "Single"), Wui::Tr("material.light.none", "None") };
			int selected = static_cast<int>(m_PreviewLighting);
			if (Wui::Segmented(ctx, controlId, controlRect, options, selected, theme))
				m_PreviewLighting = static_cast<PreviewLighting>(selected);
			if (showResetValues)
			{
				currentText = options[selected];
				targetText = options[static_cast<size_t>(PreviewLighting::ThreePoint)];
			}
		}
		else if (row.Key == std::string("preview.light.intensity"))
		{
			Wui::WuiNumberStyle style;
			style.Decimals = 2;
			Wui::DragBarFloat(ctx, controlId, controlRect, m_LightIntensity, 0.0f, 4.0f, theme, style);
		}
		else if (row.Key == std::string("preview.light.azimuth"))
		{
			Wui::WuiNumberStyle style;
			style.Decimals = 1;
			style.Unit = "deg";
			style.ValueWidth = 68.0f;
			Wui::DragBarFloat(ctx, controlId, controlRect, m_LightAzimuth, -180.0f, 180.0f, theme, style);
		}
		else if (row.Key == std::string("preview.light.elevation"))
		{
			Wui::WuiNumberStyle style;
			style.Decimals = 1;
			style.Unit = "deg";
			style.ValueWidth = 68.0f;
			Wui::DragBarFloat(ctx, controlId, controlRect, m_LightElevation, -85.0f, 85.0f, theme, style);
		}
		else if (row.Key == std::string("preview.wireframe"))
		{
			previewToggle(m_ShowWireframe);
		}
		else if (row.Key == std::string("preview.normals"))
		{
			previewToggle(m_ShowNormals);
		}
		else if (row.Key == std::string("preview.uvchecker"))
		{
			previewToggle(m_ShowUvChecker);
		}

		if (hasResetSlot)
		{
			const auto& resetRect = layout.Reset;
			if (canRevert)
				NoteFocusOwningRect(resetRect);
			const std::string resetId = canRevert ? ResetIdFor(row.Key) : std::string();
			const bool needResetText = canRevert && (a11yOn || showResetValues);
			std::string resetLabel;
			std::string resetDoc;
			if (needResetText && row.HasField)
			{
				const bool hasParentFile = m_Material->ResolvedParent() != nullptr;
				resetLabel = hasParentFile
					? Wui::Tr("panel.material.revert_row", "Revert to parent")
					: Wui::Tr("panel.material.revert_row.engine", "Revert to engine default");
				resetDoc = (hasParentFile
					? Wui::Tr("panel.material.revert.tooltip_row",
						"Revert to parent: drop this file's value so the field inherits again from") + " "
						+ m_Material->ParentPath() + "."
					: Wui::Tr("panel.material.revert.tooltip_engine",
						"Revert to engine default: drop this file's value (this material has no parent)."));
				if (showResetValues)
				{
					const auto& inherited = hasParentFile ? m_Material->ResolvedParent()->GetDesc()
						: MaterialIO::DefaultMaterialDesc();
					currentText = MaterialResetText(desc, row.Field);
					targetText = MaterialResetText(inherited, row.Field);
				}
			}
			else if (needResetText)
			{
				// Preview options belong to this panel and never inherit from a material.
				resetLabel = Wui::Tr("wui.prop.reset.name", "Reset") + "  " + row.Label;
				resetDoc = rowDoc;
				if (showResetValues && row.Key == "preview.light.intensity")
				{
					currentText = FormatParamFloatText(m_LightIntensity);
					targetText = FormatParamFloatText(1.0f);
				}
				else if (showResetValues && row.Key == "preview.light.azimuth")
				{
					currentText = FormatParamFloatText(m_LightAzimuth) + " deg";
					targetText = "35 deg";
				}
				else if (showResetValues && row.Key == "preview.light.elevation")
				{
					currentText = FormatParamFloatText(m_LightElevation) + " deg";
					targetText = "45 deg";
				}
			}
			const Wui::WuiId resetWuiId = canRevert ? Wui::HashId(resetId.c_str()) : 0;
			const bool framed = control != RowControl::Checkbox && control != RowControl::Segmented;
			if (Wui::ResetFieldEnd(ctx, resetWuiId, resetRect, canRevert, canRevert,
				theme, resetLabel, resetDoc, framed))
			{
				if (textureRow)
					CommitTextureOverride(host, m_Material, row.Field, {}, resolveTexSlot(row.Key), std::nullopt);
				else if (row.HasField)
					m_Material->RevertField(row.Field);
				else
					SetFieldToDefault(row.Key);
				Wui::DiscardResetDraft(ctx, controlId);
			}
			else if (showResetValues && !targetText.empty())
				Wui::ResetValueTooltip(ctx, resetRect, row.Label, currentText, targetText, control == RowControl::Color);
			if (canRevert)
				AnnotateNode(ctx, resetWuiId, resetLabel, resetDoc);
			// Keep the existing right-click reset on the label, leaving the asset field's menu exclusive.
			Wui::WuiRect resetTarget = rowRect;
			if (textureRow)
			{
				if (stacked) resetTarget.H = controlY - y;
				else resetTarget.W = controlX - x;
			}
			if (canRevert && row.HasField && PanelTargets::Press(ctx, resetId, resetTarget, PanelTargets::Id(m_Path), 1).Pressed)
			{
				if (textureRow)
					CommitTextureOverride(host, m_Material, row.Field, {}, resolveTexSlot(row.Key), std::nullopt);
				else
					m_Material->RevertField(row.Field);
				Wui::DiscardResetDraft(ctx, controlId);
			}
		}
		if (inheritedField && !ctx.IsHovered(controlRect) && ctx.Focus() != controlId)
		{
			Wui::WuiColor dim = theme.PanelBg;
			dim.A = 0.22f;
			Wui::PanelBackground(ctx, outer, dim, 2.0f);
		}
		AnnotateNode(ctx, controlId, row.Label, rowDoc);
		if (row.HasField)
		{
			RegisterReadOnlyNode(Wui::HashId(("material.prop." + row.Key + ".state").c_str()),
				row.Label, FieldStateName(fieldState), rowRect, stateDoc, "material-field-state");
		}
	}


	//
bool MaterialEditorPanel::RowSpansFullWidth(const RowPlan& row){
		return row.Key == "albedo"
			|| row.Key == "normal"
			|| row.Key == "mr_tex"
			|| row.Key == "occ_tex"
			|| row.Key == "emissive_tex"
			|| row.Key == "height_tex"
			|| row.Key == "wrinkle_normal_tex"
			|| row.Key == "emissive"
			|| row.Key == "subsurface_color"
			|| row.Key == "name"
			|| row.Key == "reset_all";
	}


int MaterialEditorPanel::GridColumnCount(float width, const Wui::WuiTheme& theme){
		int columns = 1;
		for (int candidate = 2; candidate <= kGridMaxColumns; ++candidate)
		{
			const float needed = kGridCellMinWidth * static_cast<float>(candidate)
				+ theme.PadSmall * static_cast<float>(candidate - 1);
			if (width + 0.5f >= needed)
				columns = candidate;
		}
		return columns;
	}


std::vector<std::vector<const MaterialEditorPanel::RowPlan*>> MaterialEditorPanel::BuildGridLines( const std::vector<const RowPlan*>& rows, int columns){
		std::vector<std::vector<const RowPlan*>> lines;
		std::vector<const RowPlan*> pending;
		const auto flush = [&lines, &pending]()
		{
			if (!pending.empty())
			{
				lines.push_back(pending);
				pending.clear();
			}
		};
		for (const RowPlan* plan : rows)
		{
			if (columns <= 1 || RowSpansFullWidth(*plan))
			{
				flush();
				lines.push_back({ plan });
				continue;
			}
			pending.push_back(plan);
			if (static_cast<int>(pending.size()) >= columns)
				flush();
		}
		flush();
		return lines;
	}


float MaterialEditorPanel::DrawParameters(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		const Wui::WuiTheme& theme = host.Theme();
		if (!m_Material)
		{
			Wui::Label(ctx, { rect.X + 8.0f, rect.Y + 8.0f },
				Wui::Tr("panel.material.none_open",
					"No material open: double-click a .wmat file in the Content Browser"),
				theme.TextMuted, 13.0f);
			return rect.H;
		}
		const double now = std::chrono::duration<double>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		if (!m_Orbiting && (m_ValidationPath != m_Path || m_ValidationRevision != m_Material->GetRevision()
			|| now - m_ValidationTime > 1.0))
			RefreshValidation(now);

		Wui::TextFieldA11y searchA11y;
		searchA11y.Label = Wui::Tr("panel.material.search", "Search parameters");
		searchA11y.Placeholder = Wui::Tr("panel.material.search.hint", "Search parameters...");
		const float searchHeight = theme.ControlHeight;
		const Wui::WuiRect searchRect { rect.X, rect.Y, rect.W, searchHeight };
		NoteFocusOwningRect(searchRect);
		if (Wui::TextField(ctx, Wui::HashId("material.search"), searchRect, m_Search, theme,
			nullptr, &searchA11y))
			m_ScrollY = 0.0f;
		if (m_Search.empty())
			Wui::Label(ctx, { searchRect.X + 8.0f, searchRect.Y + 5.0f }, searchA11y.Placeholder,
				theme.TextDisabled, 12.0f);
		const bool searchHovered = ctx.IsHovered(searchRect);
		if (searchHovered || Wui::WuiAccessibility::Get().Enabled())
		{
			const std::string searchDoc = Wui::Tr("panel.material.search.tooltip",
				"Filter parameters by name, group or description. Clear the field to show everything again.");
			if (searchHovered)
				Wui::Tooltip(ctx, searchRect, searchDoc);
			AnnotateNode(ctx, Wui::HashId("material.search"), searchA11y.Label, searchDoc);
		}

		if (!m_Orbiting && (m_RefsPath != m_Path || now - m_RefsTime > kRefsTtlSeconds))
			RefreshReferences(now, false);
		const float contentTop = searchHeight + theme.PadSmall;
		const float footerBudget = std::max(0.0f, rect.H - contentTop - theme.ControlHeight - kRefsRowHeight);
		const size_t shownIssues = std::min<size_t>({ m_Validation.size(), 3,
			static_cast<size_t>(std::max(0.0f, footerBudget - 20.0f) / 18.0f) });
		const float validationHeight = shownIssues ? 20.0f + static_cast<float>(shownIssues) * 18.0f : 0.0f;
		const float expandedHeight = static_cast<float>(std::min(m_Refs.size(), kRefsMaxShown)) * kRefsItemHeight;
		const float refsHeight = kRefsRowHeight + (m_RefsOpen
			? std::min(expandedHeight, std::max(0.0f, footerBudget - validationHeight)) : 0.0f);
		const Wui::WuiRect contentRect { rect.X, rect.Y + contentTop, rect.W,
			std::max(0.0f, rect.H - contentTop - validationHeight - refsHeight) };

		const bool stacked = rect.W < kStackedThreshold;
		const std::string needle = ToLowerAscii(m_Search);
		const MaterialDesc& desc = m_Material->GetDesc();
		std::vector<RowPlan> plans;
		const auto appendV4Row = [&](const char* key, MaterialField field, const std::string& label,
			const std::string& doc, const char* searchEn)
		{
			RowPlan extra;
			extra.Group = "detail";
			extra.Key = key;
			extra.ControlId = std::string("material.") + key;
			extra.Label = label;
			extra.Doc = doc;
			extra.ReadOnly = false;
			extra.HasReset = true;
			extra.HasField = true;
			extra.Field = field;
			extra.Override = m_Material->HasOverride(field);
			extra.Modified = extra.Override;
			if (!needle.empty())
			{
				const GroupDesc* group = FindGroup("detail");
				const std::string haystack = ToLowerAscii(std::string(key) + " " + searchEn + " "
					+ extra.Label + " " + extra.Doc + " "
					+ (group ? group->Key : "") + " " + (group ? GroupLabel(*group) : std::string()));
				if (haystack.find(needle) == std::string::npos)
					return;
			}
			extra.Height = stacked ? kRowHeightStacked : kRowHeight;
			plans.push_back(std::move(extra));
		};
		for (int index = 0; index < kRowSpecCount; ++index)
		{
			const RowSpec& spec = kRowSpecs[index];
			if (std::string(spec.Group) == std::string("preview"))
				continue;
			RowPlan plan;
			plan.Group = spec.Group;
			plan.Key = spec.Key;
			plan.SpecIndex = index;
			plan.ControlId = std::string("material.") + spec.Key;
			if (plan.Key == std::string("name"))
				plan.ControlId = "material.prop.name";
			else if (plan.Key == std::string("reset_all"))
				plan.ControlId = "material.prop.reset_all";
			const CachedRowSpecText& specText = RowSpecText(index);
			plan.Label = specText.Label;
			if (plan.Key == std::string("reset_all"))
				plan.Label = m_Material->ParentPath().empty()
					? Wui::Tr("material.prop.reset_all.engine", "Revert All to Engine Default")
					: Wui::Tr("material.prop.reset_all.parent", "Revert All to Parent");
			plan.ReadOnly = spec.ReadOnly != 0;
			plan.HasReset = spec.HasReset != 0;
			plan.Modified = plan.HasReset && !plan.ReadOnly && FieldModified(plan.Key);
			MaterialField field;
			if (FieldForKey(plan.Key, &field))
			{
				plan.HasField = true;
				plan.Field = field;
				plan.Override = m_Material->HasOverride(field);
			}
			if (plan.Key == std::string("normal.space"))
				plan.Value = Wui::Tr("material.value.linear", "Linear (UNORM, no sRGB decode)");
			else if (plan.Key == std::string("albedo.space"))
				plan.Value = Wui::Tr("material.value.srgb", "sRGB (hardware decode)");
			else if (plan.Key == std::string("sampler"))
			{
				char samplerText[128] = {};
				std::snprintf(samplerText, sizeof(samplerText),
					Wui::Tr("panel.material.value.sampler.aniso", "%s, anisotropy %.0f").c_str(),
					Wui::Tr("material.value.sampler", "Linear filter, repeat wrap").c_str(),
					static_cast<double>(RenderSettings::Get().Anisotropy));
				plan.Value = samplerText;
			}
			else if (plan.Key == std::string("format"))
				plan.Value = Wui::Tr("panel.material.value.format", "FormatVersion ")
					+ (m_Material->Identity().IsValid() ? FormatAssetId(m_Material->Identity()) : std::string("(unassigned)"));
			else if (plan.Key == std::string("revision"))
				plan.Value = Wui::Tr("panel.material.value.revision", "Revision ")
					+ std::to_string(m_Material->GetRevision());
			else if (plan.Key == std::string("disk"))
				plan.Value = m_Material->IsDirty()
					? Wui::Tr("material.value.dirty", "modified (unsaved edits in memory)")
					: Wui::Tr("material.value.clean", "clean (matches the file on disk)");
			bool keepSpec = true;
			if (needle.empty())
			{
				const std::string keyStr(spec.Key);
				if (desc.ShadingModel == MaterialShadingModel::Unlit)
				{
					if (keyStr == "metallic" || keyStr == "roughness" || keyStr == "mr_tex"
						|| keyStr == "occ_tex" || keyStr == "occ_strength")
						keepSpec = false;
					else if (std::string(spec.Group) == "detail" && keyStr != "shading_model")
						keepSpec = false;
				}
				else
				{
					if (keyStr == "occ_strength" && desc.OcclusionTexture.empty())
						keepSpec = false;
					else if (keyStr == "height_scale" && desc.HeightTexture.empty())
						keepSpec = false;
					else if (keyStr == "clearcoat_roughness"
						&& desc.ClearCoat <= 0.0f && desc.ShadingModel != MaterialShadingModel::Eye)
						keepSpec = false;
				}
				if (keyStr == "alpha_cutoff" && desc.BlendMode != MaterialBlendMode::Masked)
					keepSpec = false;
			}
			else
			{
				const std::string haystack = plan.Value.empty()
					? specText.SearchBase
					: (specText.SearchBase + " " + ToLowerAscii(plan.Value));
				if (haystack.find(needle) == std::string::npos)
					keepSpec = false;
			}
			if (keepSpec)
			{
				plan.Height = stacked ? (plan.ReadOnly ? 34.0f : kRowHeightStacked) : (plan.ReadOnly ? 20.0f : kRowHeight);
				plans.push_back(std::move(plan));
			}
			if (std::string(spec.Key) == std::string("shading_model")
				&& desc.ShadingModel == MaterialShadingModel::Eye)
			{
				appendV4Row("iris_refraction_depth", MaterialField::IrisRefractionDepth,
					Wui::Tr("material.prop.iris_refraction_depth", "Iris Refraction Depth"),
					Wui::Tr("material.prop.iris_refraction_depth.doc",
						"Optical cornea refraction parallax depth [0.0..0.5], driving iris recess depth. Default: 0.12."),
					"IrisRefractionDepth Cornea Parallax");
				appendV4Row("iris_limbus_darkening", MaterialField::IrisLimbusDarkening,
					Wui::Tr("material.prop.iris_limbus_darkening", "Iris Limbus Darkening"),
					Wui::Tr("material.prop.iris_limbus_darkening.doc",
						"Limbus ring outer iris edge darkening intensity [0.0..1.0]. Default: 0.45."),
					"IrisLimbusDarkening Eye Limbus");
			}
			else if (std::string(spec.Key) == std::string("subsurface_color")
				&& desc.ShadingModel != MaterialShadingModel::Unlit
				&& (desc.ShadingModel == MaterialShadingModel::SubsurfaceSkin || desc.Subsurface > 0.0f))
			{
				appendV4Row("sss_scatter_radius", MaterialField::SssScatterRadius,
					Wui::Tr("material.prop.sss_scatter_radius", "SSSSS Scatter Radius"),
					Wui::Tr("material.prop.sss_scatter_radius.doc",
						"Screen-space separable subsurface scattering (SSSSS) diffusion radius multiplier [0.02..1.0]. Default: 0.35."),
					"SssScatterRadius SSSSS Subsurface Scatter");
				appendV4Row("wrinkle_normal_tex", MaterialField::WrinkleNormalTexture,
					Wui::Tr("material.prop.wrinkle_normal_tex", "Wrinkle Normal Map"),
					Wui::Tr("material.prop.wrinkle_normal_tex.doc",
						"Dynamic expression wrinkle normal map blended by active morph weights (linear .wtex or image). Default: none."),
					"WrinkleNormalTexture Wrinkle Normal");
				appendV4Row("wrinkle_strength", MaterialField::WrinkleStrength,
					Wui::Tr("material.prop.wrinkle_strength", "Wrinkle Strength"),
					Wui::Tr("material.prop.wrinkle_strength.doc",
						"Dynamic wrinkle normal overlay blend strength multiplier [0.0..2.0]. Default: 0.0."),
					"WrinkleStrength Wrinkle");
			}
		}

		const float gridAreaWidth = std::max(80.0f, contentRect.W - kGroupIndent - 10.0f);
		const int gridColumns = GridColumnCount(gridAreaWidth, theme);
		const float gridGap = theme.PadSmall;
		const float gridCellWidth = std::max(80.0f, (gridAreaWidth
			- gridGap * static_cast<float>(gridColumns - 1)) / static_cast<float>(gridColumns));
		const float gridLabelWidth = gridColumns >= 2
			? std::clamp(gridCellWidth * 0.42f, 64.0f, 110.0f) : -1.0f;
		const auto rowsOfGroup = [&plans](const std::string& key)
		{
			std::vector<const RowPlan*> rows;
			for (const RowPlan& plan : plans)
				if (plan.Group == key)
					rows.push_back(&plan);
			return rows;
		};
		const auto lineHeightOf = [](const std::vector<const RowPlan*>& line)
		{
			float height = 0.0f;
			for (const RowPlan* plan : line)
				height = std::max(height, plan->Height);
			return height;
		};

		float contentHeight = 6.0f;
		for (const GroupDesc& group : kGroups)
		{
			const std::vector<const RowPlan*> rows = rowsOfGroup(group.Key);
			if (rows.empty())
				continue;
			contentHeight += kGroupHeaderHeight + kGroupGap;
			if (!m_SectionOpen[group.Index] && needle.empty())
				continue;
			for (const std::vector<const RowPlan*>& line : BuildGridLines(rows, gridColumns))
				contentHeight += lineHeightOf(line);
		}
		contentHeight += ShaderParamSectionHeight(theme, contentRect.W);
		const float maxScroll = std::max(0.0f, contentHeight - contentRect.H);
		m_ScrollY = std::clamp(m_ScrollY, 0.0f, maxScroll);

		Wui::BeginScrollArea(ctx, contentRect, contentHeight, m_ScrollY, theme);
		float y = contentRect.Y + 4.0f - m_ScrollY;
		int drawnRows = 0;
		if (!m_Material->Params().empty() || !m_Material->ShaderWarning().empty()
			|| !m_Material->ParamWarnings().empty())
			y = DrawShaderParamSection(ctx, host, theme, contentRect, y);
		for (const GroupDesc& group : kGroups)
		{
			const std::vector<const RowPlan*> rows = rowsOfGroup(group.Key);
			if (rows.empty())
				continue;
			const std::vector<std::vector<const RowPlan*>> lines = BuildGridLines(rows, gridColumns);
			const bool open = m_SectionOpen[group.Index] || !needle.empty();
			int modified = GroupOverrideCount(group.Key);
			for (const RowPlan* plan : rows)
			{
				if (plan->HasField && IsV4CharacterField(plan->Key) && plan->Modified)
					++modified;
			}
			const int rowCount = static_cast<int>(rows.size());
			float blockHeight = kGroupHeaderHeight;
			if (open)
			{
				for (const std::vector<const RowPlan*>& line : lines)
					blockHeight += lineHeightOf(line);
			}
			const Wui::WuiRect blockRect { contentRect.X + 2.0f, y - 3.0f,
				std::max(40.0f, contentRect.W - 12.0f), blockHeight + 4.0f };
			const bool blockVisible = (blockRect.Y + blockRect.H > contentRect.Y)
				&& (blockRect.Y < contentRect.Y + contentRect.H);
			if (blockVisible)
			{
				Wui::PanelBackground(ctx, blockRect, theme.ContentBg, 6.0f);
				Wui::HighlightOutline(ctx, blockRect, theme.Border, 6.0f, 1.0f);
				Wui::PanelBackground(ctx,
					{ blockRect.X + 1.0f, blockRect.Y + 5.0f, 2.0f, std::max(6.0f, blockRect.H - 10.0f) },
					modified > 0 ? theme.Warning : theme.BorderStrong, 1.0f);
				if (Wui::WuiAccessibility::Get().Enabled())
				{
					Wui::WuiAccessNode groupNode;
					groupNode.Id = Wui::HashId((std::string("material.group.") + group.Key).c_str());
					groupNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					groupNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					groupNode.Kind = "group";
					groupNode.Label = GroupLabel(group);
					groupNode.Value = std::to_string(rowCount)
						+ Wui::Tr("panel.material.a11y.items", " items, ")
						+ std::to_string(modified) + Wui::Tr("panel.material.a11y.modified", " modified");
					groupNode.Tooltip = Wui::Tr("panel.material.group.tooltip",
						"Group container: its header and every parameter row of this group are drawn "
						"inside this rectangle (rows are indented to show ownership).");
					groupNode.Rect = blockRect;
					groupNode.Enabled = true;
					groupNode.Interactive = false;
					groupNode.Visible = true;
					Wui::WuiAccessibility::Get().Register(groupNode);
				}
			}
			const std::string headerId = std::string("material.section.") + group.Key;
			const Wui::WuiRect headerRect { blockRect.X + 4.0f, y, std::max(40.0f, blockRect.W - 8.0f),
				kGroupHeaderHeight - 4.0f };
			const bool headerVisible = (headerRect.Y + headerRect.H > contentRect.Y)
				&& (headerRect.Y < contentRect.Y + contentRect.H);
			if (headerVisible)
			{
				const bool hovered = ctx.IsHovered(headerRect);
				Wui::HoverRow(ctx, headerRect, hovered, false, theme, 4.0f);
				Wui::Label(ctx, { headerRect.X + 8.0f, headerRect.Y + 4.0f }, open ? "v" : ">",
					theme.TextMuted, 12.0f);
				const float titleBudget = std::max(0.0f, headerRect.W - 32.0f);
				Wui::LiteralLabel(ctx, { headerRect.X + 22.0f, headerRect.Y, titleBudget, headerRect.H },
					GroupLabel(group), theme.Text, 13.0f);
				const std::string countText = std::to_string(rowCount) + " "
					+ Wui::Tr("panel.material.group.items", "items")
					+ (modified > 0
						? std::string(" | ") + std::to_string(modified) + " "
							+ Wui::Tr("panel.material.group.overridden", "overridden")
						: std::string(" | ") + Wui::Tr("panel.material.group.inherited",
							"all inherited"));
				const float countWidth = ctx.MeasureTextWidth(countText, 11.0f);
				if (ctx.MeasureTextWidth(GroupLabel(group), 13.0f) + theme.Pad + countWidth <= titleBudget)
					Wui::Label(ctx, { headerRect.X + headerRect.W - countWidth - theme.Pad,
						headerRect.Y + 6.0f }, countText,
						modified > 0 ? theme.Warning : theme.TextDisabled, 11.0f);
				if (hovered)
					ctx.SetCursor(Wui::WuiCursor::Hand);
				if (PanelTargets::Existing(ctx, PanelTargets::Id(headerId), headerRect, "section", theme,
					true, PanelTargets::Id(m_Path)).Activated)
					m_SectionOpen[group.Index] = !m_SectionOpen[group.Index];
				const bool needHeaderDoc = hovered || Wui::WuiAccessibility::Get().Enabled();
				std::string sectionDoc;
				if (needHeaderDoc)
					sectionDoc = GroupLabel(group) + "  " + countText + "\n" + Wui::Tr("panel.material.section.tooltip",
						"Click to expand or collapse this group.");
				if (Wui::WuiAccessibility::Get().Enabled())
				{
					Wui::WuiAccessNode node;
					node.Id = Wui::HashId(headerId.c_str());
					node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
					node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
					node.Kind = "section";
					node.Label = GroupLabel(group);
					node.Value = (open ? std::string("expanded") : std::string("collapsed")) + ", "
						+ std::to_string(rowCount)
						+ Wui::Tr("panel.material.a11y.items", " items, ")
						+ std::to_string(modified) + Wui::Tr("panel.material.a11y.modified", " modified");
					node.Tooltip = sectionDoc;
					node.Rect = headerRect;
					node.Enabled = true;
					node.Interactive = true;
					node.Visible = true;
					Wui::WuiAccessibility::Get().Register(node);
				}
				if (hovered)
					Wui::Tooltip(ctx, headerRect, sectionDoc);
			}
			y += kGroupHeaderHeight;
			if (!open)
			{
				y += kGroupGap;
				continue;
			}
			for (const std::vector<const RowPlan*>& line : lines)
			{
				const float lineHeight = lineHeightOf(line);
				for (const RowPlan* plan : line)
				{
					if (m_RevealField.empty() || plan->Key != m_RevealField)
						continue;
					if (y < contentRect.Y + 2.0f)
						m_ScrollY = std::max(0.0f, m_ScrollY - (contentRect.Y + 2.0f - y));
					else if (y + lineHeight > contentRect.Y + contentRect.H - 2.0f)
						m_ScrollY = std::min(maxScroll,
							m_ScrollY + (y + lineHeight - (contentRect.Y + contentRect.H - 2.0f)));
					if (--m_RevealFrames <= 0)
						m_RevealField.clear();
				}
				const bool visible = (y + lineHeight > contentRect.Y)
					&& (y < contentRect.Y + contentRect.H);
				if (!visible)
				{
					y += lineHeight;
					continue;
				}
				for (size_t cell = 0; cell < line.size(); ++cell)
				{
					++drawnRows;
					const float cellX = contentRect.X + kGroupIndent
						+ static_cast<float>(cell) * (gridCellWidth + gridGap);
					DrawParameterRow(ctx, host, theme, *line[cell], cellX, y, gridCellWidth,
						gridColumns == 1 ? stacked : false, gridLabelWidth, gridColumns >= 2);
				}
				y += lineHeight;
			}
			y += kGroupGap;
		}
		Wui::EndScrollArea(ctx);
		if (contentHeight > contentRect.H + 1.0f)
		{
			const float trackHeight = contentRect.H - 8.0f;
			const float thumbHeight = std::max(24.0f, trackHeight * (contentRect.H / contentHeight));
			const float offset = maxScroll > 0.0f ? (m_ScrollY / maxScroll) * (trackHeight - thumbHeight) : 0.0f;
			const Wui::WuiRect track { contentRect.X + contentRect.W - 3.0f, contentRect.Y + 4.0f,
				2.0f, trackHeight };
			Wui::PanelBackground(ctx, track, theme.TrackBg, 1.0f);
			Wui::PanelBackground(ctx, { track.X, track.Y + offset, 2.0f, thumbHeight },
				theme.Selection, 1.0f);
		}
		if (drawnRows == 0 && plans.empty())
		{
			const std::string message = m_Search.empty()
				? Wui::Tr("panel.material.empty", "No parameters in this material.")
				: Wui::Tr("panel.material.empty.filtered", "No parameter matches the search");
			Wui::Label(ctx, { contentRect.X + 8.0f, contentRect.Y + 12.0f },
				EllipsizeToWidth(ctx, message, contentRect.W - 16.0f, 13.0f), theme.TextMuted, 13.0f);
		}
		if (shownIssues > 0)
		{
			const float blockY = rect.Y + rect.H - validationHeight - refsHeight;
			const Wui::WuiRect blockRect { rect.X, blockY, rect.W, validationHeight };
			Wui::PanelBackground(ctx, blockRect, theme.CardBg, 4.0f);
			const std::string summary = std::to_string(m_Validation.size()) + " "
				+ Wui::Tr("panel.material.validation.issues", "issue(s)");
			Wui::Label(ctx, { blockRect.X + 6.0f, blockRect.Y + 3.0f }, summary, theme.Warning, 12.0f);
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.validation");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "status";
			node.Label = Wui::Tr("panel.material.validation", "Validation");
			for (const ValidationEntry& entry : m_Validation)
				node.Value += (node.Value.empty() ? "" : "; ") + entry.Text;
			node.Tooltip = Wui::Tr("panel.material.validation.tooltip",
				"Click an entry to jump to the parameter that causes it.");
			node.Rect = blockRect;
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			for (size_t index = 0; index < shownIssues; ++index)
			{
				const ValidationEntry& entry = m_Validation[index];
				const Wui::WuiRect rowRect { blockRect.X + 4.0f,
					blockRect.Y + 18.0f + static_cast<float>(index) * 18.0f, blockRect.W - 8.0f, 17.0f };
				const bool hovered = ctx.IsHovered(rowRect);
				Wui::HoverRow(ctx, rowRect, hovered, false, theme, 2.0f);
				Wui::Label(ctx, { rowRect.X + 4.0f, rowRect.Y + 2.0f },
					EllipsizeToWidth(ctx, entry.Text, rowRect.W - 8.0f, 11.0f), theme.Warning, 11.0f);
				const std::string itemId = "material.validation." + std::to_string(index);
				const std::string itemDoc = Wui::Tr("panel.material.validation.item.tooltip",
					"Click to jump to this parameter.");
				Wui::WuiAccessNode entryNode;
				entryNode.Id = Wui::HashId(itemId.c_str());
				entryNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				entryNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				entryNode.Kind = "validation-item";
				entryNode.Label = entry.Text;
				entryNode.Value = entry.Severity;
				entryNode.Tooltip = itemDoc;
				entryNode.Rect = rowRect;
				entryNode.Enabled = true;
				entryNode.Interactive = true;
				entryNode.Visible = true;
				Wui::WuiAccessibility::Get().Register(entryNode);
				if (hovered)
				{
					ctx.SetCursor(Wui::WuiCursor::Hand);
					Wui::Tooltip(ctx, rowRect, entry.Text + "\n" + itemDoc);
				}
				if (PanelTargets::Existing(ctx, entryNode.Id, rowRect, "validation-item", theme, true,
					PanelTargets::Id(m_Path + "/" + entry.Field + "/" + entry.Text)).Activated)
				{
					m_Search.clear();
					for (int specIndex = 0; specIndex < kRowSpecCount; ++specIndex)
					{
						if (entry.Field != kRowSpecs[specIndex].Key)
							continue;
						const GroupDesc* target = FindGroup(kRowSpecs[specIndex].Group);
						if (target)
							m_SectionOpen[target->Index] = true;
						if (std::string(kRowSpecs[specIndex].Group) == std::string("preview"))
							m_PreviewTab = PreviewTabFor(kRowSpecs[specIndex].Key);
					}
					m_RevealField = entry.Field;
					m_RevealFrames = 6;
				}
			}
		}
		DrawReferences(ctx, { rect.X, rect.Y + rect.H - refsHeight, rect.W, refsHeight }, host);
		return rect.H;
	}

}
