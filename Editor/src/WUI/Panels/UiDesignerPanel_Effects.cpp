#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/Panels/UiDesignerPanel_Effects.h"

#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
#include "World/Asset/AssetThumbnailCache.h"
#include "World/Renderer/UiMaterialCompiler.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiEffectStack.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace World
{
	void UiDesignerPanel::DrawEffectProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect,
		PanelHost& host, float& y)
	{
		using UiDesignerEffects::EffectDraft;
		using UiDesignerEffects::EffectSelection;
		using Kind = UI::UiEffectKind;
		using Layer = UI::UiEffectLayer;
		auto* node = MutableSelectedNode();
		if (!node || !m_HasDocument || BatchEditActive() || UI::IsUiComponentInstance(*node)) return;
		const auto& theme = host.Theme();
		const std::string owner = "ui.effects.editor." + LayoutIdentity() + "/" +
			(node->NodeKey.empty() ? node->Id : node->NodeKey) + "/";
		const auto id = [&](const std::string& key) { return Wui::HashId((owner + key).c_str()); };
		const auto tr = [](const char* key, const char* fallback)
		{
			return Wui::Tr(std::string("panel.ui_effects.") + key, fallback);
		};
		auto& state = ctx.Persist<EffectSelection>(id("selection"), {});
		const float x = rect.X + 4, width = std::max(8.0f, rect.W - 16);
		const auto row = [&](float height = 24.0f)
		{
			const Wui::WuiRect r { x, y, width, height };
			y += height + 4;
			return r;
		};
		const auto note = [&](const std::string& text, const Wui::WuiColor& color)
		{
			if (!text.empty()) y += Wui::LabelWrapped(ctx, { x, y + 4 }, text, width, color, theme.FontSizeSmall, theme) + 12;
		};
		Wui::PropertyGroupHeaderDesc header;
		header.Label = header.A11yLabel = tr("title", "Material effects");
		header.Open = state.Open;
		if (Wui::PropertyGroupHeader(ctx, id("group"), row(), header, theme).Toggled) state.Open = !state.Open;
		if (!state.Open) return;

		UI::UiEffectStack stack;
		std::string error;
		if (!UI::ReadUiEffects(*node, stack, &error)) { note(error, theme.Danger); return; }
		const bool editable = !m_ReadOnly && m_Session && m_Session->Valid() && !m_Session->HasConflicts() &&
			m_SessionRevision == m_Session->Revision();
		const std::vector<std::string> library {
			tr("frost", "Frosted glass"), tr("sweep", "Light sweep"), tr("tint", "Tint"),
			tr("gray", "Grayscale"), tr("texture", "Texture"), tr("custom", "Custom Slang")
		};
		const std::vector<std::string> layers {
			tr("background", "Background"), tr("content", "Content"), tr("foreground", "Foreground"), tr("group", "Group")
		};
		const auto apply = [&](const std::string& label, const std::vector<UI::UiBindingDecl>* bindings = nullptr)
		{
			if (!editable) return false;
			UI::UiNode candidate;
			candidate.Id = node->Id;
			candidate.Props = node->Props;
			candidate.Bind = bindings ? *bindings : node->Bind;
			if (!UI::WriteUiEffects(candidate, stack, &state.Error)) return false;
			NoteNodeEdit(label);
			node->Props.swap(candidate.Props);
			node->Bind.swap(candidate.Bind);
			m_ScreenDirty = true;
			m_Status = label;
			return true;
		};
		note(state.Error, theme.Danger);
		if (editable)
		{
			Wui::Combo(ctx, id("library"), row(), tr("library", "Material library"), library, state.Library, theme);
			const auto label = tr("add", "Add effect");
			if (Wui::ButtonEx(ctx, id("add"), row(), label, theme, stack.size() < 16, true,
				tr("add_tip", "Add up to 16 effects. Texture effects start disabled until a texture is chosen.")))
			{
				stack.push_back(UI::MakeUiEffect(static_cast<Kind>(state.Library)));
				if (apply(label)) state.Key = stack.back().Key;
				return;
			}
		}
		else note(tr("read_only", "Effects are read-only in this draft."), theme.TextMuted);
		if (stack.empty()) return;
		note(tr("order", "Each layer runs from top to bottom. Group includes child controls."), theme.TextMuted);
		size_t current = 0;
		for (size_t i = 0; i < stack.size(); ++i)
			if (stack[i].Key == state.Key) current = i;
		for (size_t layer = 0; layer < layers.size(); ++layer)
		{
			size_t ordinal = 0;
			for (size_t i = 0; i < stack.size(); ++i)
			{
				const auto& pass = stack[i];
				if (static_cast<size_t>(pass.Layer) != layer) continue;
				const auto label = layers[layer] + "  " + std::to_string(++ordinal) + "  " +
					library[static_cast<size_t>(pass.Kind)] + (pass.Enabled ? "" : tr("off", " (off)"));
				if (Wui::ButtonEx(ctx, id("select." + pass.Key), row(), label, theme, true, i == current, label))
				{
					current = i;
					state.Error.clear();
				}
			}
		}
		auto& pass = stack[current];
		state.Key = pass.Key;
		const auto fieldId = [&](const std::string& name) { return id(pass.Key + "/" + name); };
		if (!editable)
		{
			note(tr("strength", "Strength") + "  " + std::to_string(pass.Strength), theme.Text);
			note(pass.Texture, theme.TextMuted);
			return;
		}
		auto& holder = ctx.Persist<std::shared_ptr<EffectDraft>>(fieldId("draft"), {});
		if (!holder) holder = std::make_shared<EffectDraft>();
		auto& draft = *holder;
		const auto button = [&](const std::string& key, const std::string& label, const std::string& tip,
			bool enabled = true, bool primary = false)
		{
			return Wui::ButtonEx(ctx, fieldId(key), row(), label, theme, enabled, primary, tip);
		};
		const auto text = [&](const std::string& key, const std::string& tip, std::string& value)
		{
			const auto control = fieldId(key);
			const Wui::TextFieldA11y a11y { tip, tip };
			const auto box = row();
			Wui::TextFieldEx(ctx, control, box, value, theme, {}, &a11y);
			if (ctx.Focus() == control) ctx.SetTextInputActive(true);
			Wui::Tooltip(ctx, box, tip);
		};
		bool changed = false;
		const auto edit = tr("edit", "Edit material effect");
		const auto enabled = row();
		changed |= Wui::Checkbox(ctx, fieldId("enabled"), enabled, tr("enabled", "Enabled"), pass.Enabled, theme);
		Wui::Tooltip(ctx, enabled, tr("enabled_tip", "Bypass this pass without losing its settings."));
		int layer = static_cast<int>(pass.Layer);
		if (Wui::Combo(ctx, fieldId("layer"), row(), tr("layer", "Layer"), layers, layer, theme))
		{
			pass.Layer = static_cast<Layer>(layer);
			apply(edit);
			return;
		}
		size_t previous = current, next = current;
		for (size_t i = 0; i < current; ++i) if (stack[i].Layer == pass.Layer) previous = i;
		for (size_t i = current + 1; i < stack.size(); ++i) if (stack[i].Layer == pass.Layer) { next = i; break; }
		const auto move = [&](size_t to, const char* key, const std::string& label)
		{
			if (!button(key, label, tr("move_tip", "Change the processing order within this layer."), to != current))
				return false;
			std::swap(stack[current], stack[to]);
			apply(label);
			return true;
		};
		if (move(previous, "up", tr("up", "Move up")) || move(next, "down", tr("down", "Move down"))) return;
		if (button("remove", tr("remove", "Remove effect"), tr("remove_tip", "Remove this effect, bindings, transitions and animation tracks.")))
		{
			stack.erase(stack.begin() + current);
			if (apply(tr("remove", "Remove effect"))) state.Key.clear();
			return;
		}
		if (button("reset", tr("reset", "Reset parameters"), tr("reset_tip", "Keep the layer, bindings, texture and source.")))
		{
			const auto defaults = UI::MakeUiEffect(pass.Kind);
			pass.Strength = defaults.Strength;
			pass.Radius = defaults.Radius;
			pass.Speed = defaults.Speed;
			pass.Angle = defaults.Angle;
			pass.Width = defaults.Width;
			pass.Tint = defaults.Tint;
			pass.Frozen = defaults.Frozen;
			apply(tr("reset", "Reset parameters"));
			return;
		}
		std::vector<std::string> parameters, labels;
		const auto field = [&](const std::string& key, const std::string& label, const std::string& tip, const std::string& value)
		{
			parameters.push_back(key);
			labels.push_back(label);
			Wui::PropertyRowDesc desc;
			desc.Label = desc.A11yLabel = label;
			desc.A11yValue = value;
			desc.Tooltip = tip;
			const auto box = row();
			desc.LabelWidth = Wui::PropertyRowLabelWidth(box);
			return Wui::PropertyRow(ctx, fieldId(key + ".row"), box, desc, theme).FieldRect;
		};
		const auto number = [&](const std::string& key, const std::string& label, const std::string& tip,
			float& value, float low, float high, const char* unit, int precision)
		{
			const auto box = field(key, label, tip, std::to_string(value) + unit);
			const auto control = fieldId(key);
			const Wui::WuiNumberStyle style { unit, 72, precision, true };
			changed |= Wui::DragBarFloat(ctx, control, box, value, low, high, theme, style);
			if (ctx.Focus() == control) ctx.SetTextInputActive(true);
			Wui::Tooltip(ctx, box, tip);
		};
		number("strength", tr("strength", "Strength"), tr("strength_tip", "Mix with the input from 0 to 1. Default 0.65."),
			pass.Strength, 0, 1, "", 2);
		if (pass.Kind == Kind::Frost)
		{
			number("radius", tr("radius", "Radius"), tr("radius_tip", "Blur radius in design pixels, 0 to 32. Default 8."),
				pass.Radius, 0, 32, " px", 1);
			const auto box = row();
			changed |= Wui::Checkbox(ctx, fieldId("frozen"), box, tr("freeze", "Freeze input"), pass.Frozen, theme);
			Wui::Tooltip(ctx, box, tr("freeze_tip", "Hold the captured frame during exit. By default the background updates live."));
		}
		if (pass.Kind == Kind::Sweep || pass.Kind == Kind::Custom)
		{
			number("speed", tr("speed", "Speed"), tr("speed_tip", "Cycles per second from -4 to 4. Default 0.7. Negative reverses motion."),
				pass.Speed, -4, 4, " Hz", 2);
			number("width", tr("width", "Width"), tr("width_tip", "Fraction of local UV space, 0.01 to 1. Default 0.2."),
				pass.Width, 0.01f, 1, " UV", 2);
			if (pass.Kind == Kind::Sweep)
				number("angle", tr("angle", "Angle"), tr("angle_tip", "Direction in degrees, -180 to 180. Default 24."),
					pass.Angle, -180, 180, " deg", 1);
		}
		if (pass.Kind != Kind::Grayscale && pass.Kind != Kind::Frost)
		{
			const auto tip = tr("tint_tip", "Color and opacity. Default white, or blue for Tint.");
			const auto box = field("tint", tr("tint", "Tint"), tip, node->FindProp(UI::UiEffectProperty(pass.Key, "tint"))->Value);
			glm::vec4 color { pass.Tint.R, pass.Tint.G, pass.Tint.B, pass.Tint.A };
			if (Wui::ColorField(ctx, fieldId("tint"), box, color, theme))
			{
				pass.Tint = {color.r, color.g, color.b, color.a};
				changed = true;
			}
			Wui::Tooltip(ctx, box, tip);
		}
		if (pass.Kind == Kind::Texture)
		{
			if (draft.SavedTexture != pass.Texture) draft.Texture = draft.SavedTexture = pass.Texture;
			const auto choose = tr("choose", "Choose texture");
			Editor::AssetFieldOptions options;
			options.Owner = owner + pass.Key + "/texture";
			options.Extensions = ".wtex|.png|.jpg|.jpeg|.tga|.bmp";
			options.Tooltip = tr("texture_tip", "Preview a project texture before enabling it.");
			if (Editor::AssetReferenceField(ctx, fieldId("choose"), row(), choose, draft.Texture, options, host)
				&& draft.Texture.empty() && !pass.Texture.empty())
			{
				// An enabled texture pass cannot reference an empty texture.
				pass.Texture.clear();
				pass.Enabled = false;
				changed = true;
			}
			if (!draft.Texture.empty())
			{
				const float size = std::min(96.0f, width);
				Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, { x, y, size, size }, draft.Texture, AssetCategory::Texture, theme);
				y += size + 8;
			}
			if (button("use", tr("use", "Apply texture"), tr("use_tip", "Use this image and enable the effect."),
				!draft.Texture.empty() && (draft.Texture != pass.Texture || !pass.Enabled), true))
			{
				pass.Texture = draft.Texture;
				pass.Enabled = true;
				changed = true;
			}
		}
		if (pass.Kind == Kind::Custom && pass.Artifact.empty())
		{
			if (draft.SavedSource != pass.Source)
			{
				draft.Code.SetText(pass.Source);
				draft.SavedSource = pass.Source;
				draft.Diagnostic.clear();
			}
			note(tr("code", "Slang • UiEffect receives straight linear RGBA, local UV, tint and (strength, time, speed, width)."), theme.TextMuted);
			Wui::WuiCodeEditorOptions options;
			options.FontSize = theme.FontSizeSmall;
			options.LineHeight = 20;
			options.GetClipboard = ctx.GetClipboard;
			options.SetClipboard = ctx.SetClipboard;
			const auto editor = fieldId("code");
			const auto result = Wui::CodeEditor(ctx, editor, row(192), draft.Code, options);
			if (ctx.Focus() == editor) ctx.SetTextInputActive(true);
			if (result.Changed) draft.Diagnostic.clear();
			if (button("compile", tr("compile", "Compile and apply"), tr("compile_tip", "Check OpenGL and Vulkan. Keep the previous effect on failure."), true, true) ||
				result.SaveRequested)
			{
				std::shared_ptr<const UiMaterialProgram> program;
				if (UiMaterialCompiler::Compile(draft.Code.Text(), program, &draft.Diagnostic))
				{
					pass.Source = draft.Code.Text();
					draft.SavedSource = pass.Source;
					draft.Code.MarkSaved();
					changed = true;
				}
			}
			if (button("revert", tr("revert", "Restore applied source"), tr("revert_tip", "Discard local edits to this function."),
				draft.Code.Text() != pass.Source))
			{
				draft.Code.SetText(pass.Source);
				draft.Diagnostic.clear();
			}
			note(draft.Diagnostic, theme.Danger);
		}
		if (changed) { apply(edit); return; }

		const auto bind = tr("bind", "Bind parameter");
		if (static_cast<size_t>(draft.Parameter) >= parameters.size()) draft.Parameter = 0;
		Wui::Combo(ctx, fieldId("target"), row(), bind, labels, draft.Parameter, theme);
		const auto target = UI::UiEffectProperty(pass.Key, parameters[draft.Parameter]);
		const auto found = std::find_if(node->Bind.begin(), node->Bind.end(), [&](const auto& b) { return b.Target == target; });
		const std::string original = found == node->Bind.end() ? "" : found->Source;
		if (draft.Target != target || draft.SavedBinding != original)
		{
			draft.Target = target;
			draft.Binding = draft.SavedBinding = original;
		}
		const auto hint = tr("binding_tip", "Enter a binding source, such as const:0.5 or a registered script source.");
		note(hint, theme.TextMuted);
		text("source." + target, hint, draft.Binding);
		const bool add = button("bind", tr("apply_binding", "Apply binding"), hint,
			!draft.Binding.empty() && draft.Binding != original);
		const bool clear = button("unbind", tr("unbind", "Clear binding"), tr("unbind_tip", "Use the authored value again."),
			found != node->Bind.end());
		if (add || clear)
		{
			auto bindings = node->Bind;
			if (found != node->Bind.end()) bindings.erase(bindings.begin() + (found - node->Bind.begin()));
			if (add) bindings.push_back({target, draft.Binding});
			if (apply(add ? bind : tr("unbind", "Clear binding"), &bindings)) ++m_RowBufferGen;
		}
	}
}
