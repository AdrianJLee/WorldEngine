#include "wldpch.h"
#include "World/UI/UiPainter.h"
#include "World/UI/UiResources.h"
#include "World/UI/UiEffectStack.h"
#include "World/UI/UiTimeline.h"
#include "World/UI/UiThemeResolver.h"
#include "World/Renderer/TextureAtlas.h"

#include "World/Core/Log.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace World::UI
{
	void UiMotionState::Reset()
	{
		m_Animator.Clear();
		m_Targets.clear();
	}

	void UiMotionState::Advance(float seconds)
	{
		if (std::isfinite(seconds) && seconds > 0) m_Animator.Update(seconds);
	}

	float UiMotionState::Sample(const std::string& node, const std::string& property, float target,
		float durationMs, std::string_view curve)
	{
		auto& props = m_Targets[node];
		auto [entry, created] = props.try_emplace(property, MotionTarget { target, false });
		auto& state = entry->second;
		// Stable channels need no animator track. An interruption must sample
		// the live value before retargeting, including a switch to reduced motion.
		if (created || (!state.Active && state.Value == target)) return target;
		float current = state.Value;
		if (state.Active)
		{
			m_Animator.Current(node, property, current);
			if (state.Value == target && durationMs > 0)
			{
				// A registered curve may touch the endpoint before it finishes.
				if (current == target) state.Active = m_Animator.IsAnimating(node, property);
				return current;
			}
		}
		state.Value = target;
		if (durationMs > 0 || state.Active)
		{
			if (!state.Active) m_Animator.RegisterNode(node);
			if (!UiAnimator::FindCurve(curve)) curve = kUiCurveEaseInOut;
			const auto duration = std::clamp(durationMs, 0.0f, 2000.0f) / 1000;
			state.Active = m_Animator.Tween(node, property, current, target, duration, curve) && duration > 0;
		}
		return state.Active ? current : target;
	}

	namespace
	{
		using Wui::WuiColor;
		using Wui::WuiRect;


		const std::string* FindProp(const UiNodeInstance& node, std::string_view name)
		{
			if (node.Source == nullptr)
				return nullptr;
			const UiProp* prop = node.Source->FindProp(name);
			return prop != nullptr ? &prop->Value : nullptr;
		}

		float NumberProp(const UiNodeInstance& node, std::string_view name, float fallback)
		{
			const std::string* value = FindProp(node, name);
			if (value == nullptr || value->empty())
				return fallback;
			char* end = nullptr;
			const float parsed = std::strtof(value->c_str(), &end);
			return end != value->c_str() && std::isfinite(parsed) ? parsed : fallback;
		}

		//
		const std::string* ResolvedProp(const UiNodePaintContext& ctx, std::string_view name,
			std::string& scratch)
		{
			const std::string* raw = ctx.Options.Overrides != nullptr
				? ctx.Options.Overrides->Find(ctx.Node.Id, name) : nullptr;
			if (raw == nullptr)
				raw = FindProp(ctx.Node, name);
			if (raw == nullptr || raw->empty() || !IsUiTokenRef(*raw))
				return raw;
			if (ctx.ResolveTokenValue(name, *raw, scratch))
				return &scratch;
			return nullptr;
		}

		std::string TokenText(const UiNodePaintContext& ctx, std::string_view name,
			std::string fallback = std::string())
		{
			std::string scratch;
			const std::string* value = ResolvedProp(ctx, name, scratch);
			return value != nullptr ? *value : std::move(fallback);
		}

		bool TokenBool(const UiNodePaintContext& ctx, std::string_view name, bool fallback)
		{
			std::string scratch;
			const std::string* value = ResolvedProp(ctx, name, scratch);
			if (value == nullptr || value->empty())
				return fallback;
			return *value == "1" || *value == "true" || *value == "True" || *value == "yes" || *value == "on";
		}

		float TokenNumber(const UiNodePaintContext& ctx, std::string_view name, float fallback)
		{
			std::string scratch;
			const std::string* value = ResolvedProp(ctx, name, scratch);
			if (value == nullptr || value->empty())
				return fallback;
			char* end = nullptr;
			const float parsed = std::strtof(value->c_str(), &end);
			return end != value->c_str() && std::isfinite(parsed) ? parsed : fallback;
		}

		WuiColor TokenColor(const UiNodePaintContext& ctx, std::string_view name, const WuiColor& fallback)
		{
			std::string scratch;
			const std::string* value = ResolvedProp(ctx, name, scratch);
			WuiColor parsed = fallback;
			if (value != nullptr && Wui::ParseComponentColor(*value, parsed))
				return parsed;
			return fallback;
		}

		//
		std::string Localized(std::string_view text)
		{
			if (!text.empty() && text.front() == '@')
			{
				const std::size_t separator = text.find('|');
				if (separator == std::string_view::npos)
				{
					const std::string key(text.substr(1));
					return Wui::Tr(key, key);
				}
				const std::string key(text.substr(1, separator - 1));
				const std::string fallback(text.substr(separator + 1));
				if (key.empty() || fallback.empty())
					return std::string(text);
				return Wui::Tr(key, fallback);
			}
			return std::string(text);
		}

		float ScaledProp(const UiNodePaintContext& ctx, std::string_view name, float designFallback)
		{
			return TokenNumber(ctx, name, designFallback) * ctx.Scale *
				(name == "fontSize" ? ctx.Screen.Viewport().TextScale : 1.0f);
		}


		void AddRect(const UiNodePaintContext& ctx, const WuiRect& rect, const WuiColor& color, float radius)
		{
			Wui::WuiDrawCommand command;
			command.Kind = Wui::WuiDrawKind::Rect;
			command.Rect = rect;
			command.Color = color;
			command.Rounding = radius;
			ctx.Context.Commands().push_back(std::move(command));
		}

		bool FlatSurfaces(const UiNodePaintContext& ctx)
		{
			const auto* value = FindUiToken(ctx.Screen.Document(), "ui.appearance.flatSurfaces", "enabled");
			return value && (*value == "true" || *value == "1");
		}

		void AddStyledRect(const UiNodePaintContext& ctx, const WuiRect& rect, const WuiColor& color,
			float radius, float bevelStrength, float shadowSize = 0.0f,
			glm::vec2 shadowOffset = { 0.0f, 0.0f },
			const WuiColor& shadowColor = { 0.0f, 0.0f, 0.0f, 0.0f })
		{
			Wui::WuiDrawCommand command;
			command.Kind = Wui::WuiDrawKind::Rect;
			command.Rect = rect;
			command.Color = color;
			command.Rounding = radius;
			command.BevelStrength = bevelStrength;
			command.ShadowSize = shadowSize;
			command.ShadowOffset = shadowOffset;
			command.ShadowColor = shadowColor;
			// Toggle knobs, slider tracks and input frames have built-in depth.
			// Flatten those defaults too, preserving explicitly styled surfaces.
			if (FlatSurfaces(ctx))
			{
				if (!ctx.Node.Source || !ctx.Node.Source->FindProp("shadowSize")) command.ShadowSize = 0;
				if (!ctx.Node.Source || !ctx.Node.Source->FindProp("bevel")
					|| (ctx.Node.Type == "ProgressBar" && shadowSize > 0)) command.BevelStrength = 0;
			}
			ctx.Context.Commands().push_back(std::move(command));
		}

		void AddRectOutline(const UiNodePaintContext& ctx, const WuiRect& rect, const WuiColor& color,
			float radius, float thickness)
		{
			Wui::WuiDrawCommand command;
			command.Kind = Wui::WuiDrawKind::RectOutline;
			command.Rect = rect;
			command.Color = color;
			command.Rounding = radius;
			command.Thickness = thickness;
			ctx.Context.Commands().push_back(std::move(command));
		}

		void AddLineQuad(const UiNodePaintContext& ctx, glm::vec2 from, glm::vec2 to, float thickness, const WuiColor& color)
		{
			const glm::vec2 delta = to - from;
			const float len = glm::length(delta);
			if (len <= 0.001f)
				return;
			const glm::vec2 normal { -delta.y / len * thickness * 0.5f, delta.x / len * thickness * 0.5f };
			Wui::WuiDrawCommand command;
			command.Kind = Wui::WuiDrawKind::Quad;
			command.Color = color;
			command.Vertices = { from + normal, to + normal, to - normal, from - normal };
			ctx.Context.Commands().push_back(std::move(command));
		}

		void AddStyledText(const UiNodePaintContext& ctx, float x, float y, const std::string& text,
			const WuiColor& color, float fontSize, bool bold,
			glm::vec2 shadowOffset = { 0.0f, 0.0f },
			const WuiColor& shadowColor = { 0.0f, 0.0f, 0.0f, 0.0f },
			float outlineSize = 0.0f,
			const WuiColor& outlineColor = { 0.0f, 0.0f, 0.0f, 0.0f })
		{
			if (text.empty())
				return;
			Wui::WuiDrawCommand command;
			command.Kind = Wui::WuiDrawKind::Text;
			command.Rect = WuiRect { x, y, 0, 0 };
			command.Color = color;
			command.Text = text;
			command.FontSize = fontSize;
			command.Bold = bold;
			command.Family = Wui::WuiFontFamily::Game;
			command.TextShadowOffset = shadowOffset;
			command.TextShadowColor = shadowColor;
			command.TextOutlineSize = outlineSize;
			command.TextOutlineColor = outlineColor;
			if (UiHighContrast(ctx.Screen.Document()) && color.A > 0.0f)
			{
				// Keep project text and artwork. Pick the more legible of a
				// black or white backing using relative luminance in linear RGB.
				const auto linear = [](float c)
				{
					return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
				};
				const float luminance = 0.2126f * linear(color.R) + 0.7152f * linear(color.G) + 0.0722f * linear(color.B);
				const float tint = luminance >= 0.179f ? 0.0f : 1.0f;
				const WuiColor backing { tint, tint, tint, color.A };
				const float width = Wui::MeasureTextWithHook(text, fontSize, command.Family, bold);
				const float inset = 2.0f * ctx.Scale;
				const auto patch = Wui::IntersectRect(ctx.Rect, { x - inset, y - inset, width + 2 * inset, fontSize + 2 * inset });
				if (patch.W > 0 && patch.H > 0)
					AddRect(ctx, patch, backing, inset);
				command.TextOutlineSize = std::max(outlineSize, ctx.Scale);
				command.TextOutlineColor = backing;
			}
			ctx.Context.Commands().push_back(std::move(command));
		}

		void AddText(const UiNodePaintContext& ctx, float x, float y, const std::string& text,
			const WuiColor& color, float fontSize, bool bold)
		{
			if (FlatSurfaces(ctx))
			{
				AddStyledText(ctx, x, y, text, color, fontSize, bold);
				return;
			}
			AddStyledText(ctx, x, y, text, color, fontSize, bold,
				{ 1.0f * ctx.Scale, 1.0f * ctx.Scale },
				{ 0.0f, 0.0f, 0.0f, 0.45f * color.A });
		}

		WuiColor TintColor(const WuiColor& c, float rgbScale, float rgbAdd = 0.0f)
		{
			return WuiColor {
				std::clamp(c.R * rgbScale + rgbAdd, 0.0f, 1.0f),
				std::clamp(c.G * rgbScale + rgbAdd, 0.0f, 1.0f),
				std::clamp(c.B * rgbScale + rgbAdd, 0.0f, 1.0f),
				c.A
			};
		}

		std::string NodePath(const UiScreen& screen, const UiNodeInstance& node)
		{
			if (node.Parent < 0) return node.Id;
			const auto& nodes = screen.Nodes();
			std::size_t length = node.Id.size();
			for (int parent = node.Parent; parent >= 0; parent = nodes[parent].Parent)
				length += nodes[parent].Id.size() + 1;
			// Fill backwards so a deep path needs only its final allocation.
			std::string path(length, '\0');
			for (const auto* current = &node;; current = &nodes[current->Parent])
			{
				length -= current->Id.size();
				std::memcpy(path.data() + length, current->Id.data(), current->Id.size());
				if (current->Parent < 0) break;
				path[--length] = '.';
			}
			return path;
		}


		bool DrawSkin(const UiNodePaintContext& ctx, std::string path, const std::string& sprite, float radius,
			WuiColor tint, uint64_t handle = 0)
		{
			Wui::WuiDrawCommand command;
			command.Kind = Wui::WuiDrawKind::Image;
			command.Rect = ctx.Rect;
			command.Color = tint;
			command.Rounding = radius;
			command.Uv = WuiRect { 0, 0, 1, 1 };
			glm::vec4 edge{};
			if (!sprite.empty())
			{
				const auto atlas = TextureAtlas::GetOrLoad(path);
				const auto* sub = atlas ? atlas->FindSubTexture(sprite) : nullptr;
				if (!sub) { ctx.Warn("missing atlas sprite: " + path + "#" + sprite); return false; }
				const auto& p = sub->PixelRect;
				const float width = float(atlas->GetWidth()), height = float(atlas->GetHeight());
				if (p.x < 0 || p.y < 0 || p.z <= 0 || p.w <= 0 || p.x + p.z > width || p.y + p.w > height)
				{ ctx.Warn("invalid sprite bounds: " + path + "#" + sprite); return false; }
				command.Uv = { p.x / width, p.y / height, p.z / width, p.w / height };
				edge = { sub->Border.x, sub->Border.z, sub->Border.y, sub->Border.w };
				path = atlas->GetTexturePath();
			}
			if (!path.empty()) handle = ResolveUiTexture(path);
			if (!handle) { if (!path.empty()) ctx.Warn("missing texture: " + path); return false; }
			command.Image = handle;
			const glm::vec4 dest { TokenNumber(ctx, "sliceLeft", edge.x), TokenNumber(ctx, "sliceTop", edge.y),
				TokenNumber(ctx, "sliceRight", edge.z), TokenNumber(ctx, "sliceBottom", edge.w) };
			command.SourceSlice = { TokenNumber(ctx, "sourceLeft", sprite.empty() ? dest.x : edge.x),
				TokenNumber(ctx, "sourceTop", sprite.empty() ? dest.y : edge.y),
				TokenNumber(ctx, "sourceRight", sprite.empty() ? dest.z : edge.z),
				TokenNumber(ctx, "sourceBottom", sprite.empty() ? dest.w : edge.w) };
			command.NineSlice = dest * ctx.Scale;
			ctx.Context.Commands().push_back(std::move(command));
			return true;
		}

		void AddSkin(const UiNodePaintContext& ctx, float radius)
		{
			const auto path = TokenText(ctx, "skin");
			if (!path.empty()) DrawSkin(ctx, path, TokenText(ctx, "sprite"), radius, {1,1,1,1});
		}

		void PaintPanel(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const float radius = ScaledProp(ctx, "radius", theme.Radius);
			const WuiColor bg = TokenColor(ctx, "bg", theme.PanelBg);
			const WuiColor border = TokenColor(ctx, "border", theme.Border);
			const float shadowSize = ScaledProp(ctx, "shadowSize", 8.0f);
			const WuiColor shadowColor = TokenColor(ctx, "shadowColor", WuiColor { 0.0f, 0.0f, 0.0f, 0.45f });
			const float bevel = std::clamp(TokenNumber(ctx, "bevel", 0.35f), 0.0f, 1.0f);

			AddStyledRect(ctx, ctx.Rect, bg, radius, bevel,
				shadowSize, { 0.0f, 3.0f * ctx.Scale }, shadowColor);
			AddRectOutline(ctx, ctx.Rect, border, radius, 1.0f);
			AddSkin(ctx, radius);

			const std::string title = Localized(TokenText(ctx, "title"));
			if (!title.empty())
			{
				const float titleFont = theme.FontSizeTitle * ctx.Scale;
				AddText(ctx, ctx.Rect.X + theme.Pad * ctx.Scale, ctx.Rect.Y + 4.0f * ctx.Scale,
					title, theme.Text, titleFont, true);
				const float sepY = ctx.Rect.Y + titleFont + 8.0f * ctx.Scale;
				if (ctx.Rect.H > titleFont + 14.0f * ctx.Scale && ctx.Rect.W > 16.0f * ctx.Scale)
				{
					AddRect(ctx, WuiRect { ctx.Rect.X + 1.0f * ctx.Scale, sepY,
						ctx.Rect.W - 2.0f * ctx.Scale, 1.0f },
						WuiColor { border.R, border.G, border.B, border.A * 0.65f }, 0.0f);
				}
			}
			ctx.Label = title;
		}

		float AlignedTextX(const UiNodePaintContext& ctx, const std::string& line, float font, float width)
		{
			if (width <= 0.0f)
				return ctx.Rect.X;
			const std::string align = TokenText(ctx, "align");
			if (align == "center" || align == "Center" || align == "middle")
				return ctx.Rect.X + std::max(0.0f, (ctx.Rect.W - width) * 0.5f);
			if (align == "right" || align == "Right" || align == "end")
				return ctx.Rect.X + std::max(0.0f, (ctx.Rect.W - width));
			return ctx.Rect.X;
		}

		void PaintLabel(UiNodePaintContext& ctx)
		{
			const std::string text = Localized(TokenText(ctx, "text", TokenText(ctx, "label")));
			const float font = ScaledProp(ctx, "fontSize", 15.0f);
			const WuiColor color = TokenColor(ctx, "color", ctx.Theme.Text);
			const bool bold = TokenBool(ctx, "bold", false);
			const bool wrap = TokenBool(ctx, "wrap", false);
			const float lineStep = font * std::max(1.0f, TokenNumber(ctx, "lineHeight", 1.25f));
			const bool shadow = TokenBool(ctx, "shadow", true);
			const WuiColor shadowColor = TokenColor(ctx, "shadowColor", WuiColor { 0.0f, 0.0f, 0.0f, 0.55f });
			const float outlineSize = ScaledProp(ctx, "outlineSize", 0.0f);
			const WuiColor outlineColor = TokenColor(ctx, "outlineColor", WuiColor { 0.0f, 0.0f, 0.0f, 0.85f });
			const glm::vec2 shadowOff = shadow ? glm::vec2 { 1.0f * ctx.Scale, 1.0f * ctx.Scale } : glm::vec2 { 0.0f, 0.0f };
			const WuiColor effShadowCol = shadow ? shadowColor : WuiColor { 0.0f, 0.0f, 0.0f, 0.0f };

			if (!wrap && text.find('\n') == std::string::npos && text.find('\r') == std::string::npos)
			{
				const float y = ctx.Rect.Y + std::max(0.0f, (ctx.Rect.H - font) * 0.5f);
				const float width = Wui::MeasureTextWithHook(text, font, Wui::WuiFontFamily::Game, bold);
				AddStyledText(ctx, AlignedTextX(ctx, text, font, width), y, text, color, font, bold,
					shadowOff, effShadowCol, outlineSize, outlineColor);
				ctx.Label = text;
				ctx.Value = text;
				return;
			}

			std::vector<std::string> fallback;
			const bool useLayout = !ctx.Node.TextLines.empty() && (!ctx.Options.Overrides ||
				(!ctx.Options.Overrides->Find(ctx.Node.Id, "text") && !ctx.Options.Overrides->Find(ctx.Node.Id, "fontSize")));
			if (!useLayout) fallback = Wui::WrapTextLines(text, font,
				wrap ? ctx.Rect.W : 0.0f, Wui::WuiFontFamily::Game, /*keepEmptyLines*/ true, bold);
			const auto& lines = useLayout ? ctx.Node.TextLines : fallback;
			const float blockH = static_cast<float>(lines.size()) * lineStep;
			float y = ctx.Rect.Y + std::max(0.0f, (ctx.Rect.H - blockH) * 0.5f);
			for (const std::string& line : lines)
			{
				if (!line.empty())
				{
					const float width = Wui::MeasureTextWithHook(line, font, Wui::WuiFontFamily::Game, bold);
					AddStyledText(ctx, AlignedTextX(ctx, line, font, width), y, line, color, font, bold,
						shadowOff, effShadowCol, outlineSize, outlineColor);
				}
				y += lineStep;
			}
			ctx.Label = text;
			ctx.Value = text;
		}

		// Resolve shared timing settings once per control. Timeline ownership
		// applies to the whole RGBA property, independent of its channel.
		struct PaintMotion
		{
			const UiNodePaintContext& Context;
			bool Enabled = false;
			bool HasTimeline = false;
			bool Ready = false;
			float Duration = 0;
			std::string Curve;

			explicit PaintMotion(const UiNodePaintContext& ctx) : Context(ctx)
			{
				const auto* source = ctx.Node.Source;
				Enabled = ctx.Options.Motion && (ctx.Document->FormatVersion != 1 ||
					(source && source->FindProp("durationMs")));
				HasTimeline = Enabled && source && std::any_of(source->Props.begin(), source->Props.end(),
					[](const UiProp& prop) { return IsUiTimelineMetadata(prop.Name); });
			}

			bool Prepare(std::string_view property)
			{
				if (!Enabled || (HasTimeline && UiTimelineOwnsProperty(*Context.Node.Source, property))) return false;
				if (!Ready)
				{
					Duration = Context.Options.ReducedMotion || TokenBool(Context, "reducedMotion", false)
						? 0 : TokenNumber(Context, "durationMs", Context.Theme.AnimFastMs);
					Curve = TokenText(Context, "curve", kUiCurveEaseInOut);
					Ready = true;
				}
				return true;
			}

			float Sample(const std::string& property, float target) const
			{
				return Context.Options.Motion->Sample(Context.Node.Id, property, target, Duration, Curve);
			}

			WuiColor Color(const std::string& key, WuiColor color)
			{
				if (!Prepare(key)) return color;
				return { Sample(key + ".r", color.R), Sample(key + ".g", color.G),
					Sample(key + ".b", color.B), Sample(key + ".a", color.A) };
			}

			float Scalar(const std::string& property, float target)
			{
				return Prepare(property) ? Sample(property, target) : target;
			}
		};

		void PaintButton(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const bool disabled = TokenBool(ctx, "disabled", false);
			const bool hovered = !disabled && !ctx.Node.Id.empty() && ctx.Options.HoveredNodeId == ctx.Node.Id;
			const bool pressed = !disabled && !ctx.Node.Id.empty() && ctx.Options.PressedNodeId == ctx.Node.Id;
			const bool focused = !disabled && !ctx.Node.Id.empty() && ctx.Options.FocusedNodeId == ctx.Node.Id;

			const WuiColor bgDef = TokenColor(ctx, "bg.default", theme.ButtonBg);
			const WuiColor bgHov = TokenColor(ctx, "bg.hover", theme.ButtonHover);
			const WuiColor bgPrs = TokenColor(ctx, "bg.pressed", theme.ActiveBg);
			const WuiColor bgFoc = TokenColor(ctx, "bg.focus", bgDef);
			const WuiColor bgDis = TokenColor(ctx, "bg.disabled", theme.ContentBg);

			const WuiColor bdDef = TokenColor(ctx, "border.default", theme.Border);
			const WuiColor bdHov = TokenColor(ctx, "border.hover", theme.BorderStrong);
			const WuiColor bdPrs = TokenColor(ctx, "border.pressed", theme.Accent);
			const WuiColor bdFoc = TokenColor(ctx, "border.focus", theme.FocusRing);
			const WuiColor bdDis = TokenColor(ctx, "border.disabled", WuiColor { theme.Border.R, theme.Border.G, theme.Border.B, 0.6f });

			const WuiColor txDef = TokenColor(ctx, "text.default", theme.Text);
			const WuiColor txHov = TokenColor(ctx, "text.hover", theme.TextBright);
			const WuiColor txPrs = TokenColor(ctx, "text.pressed", theme.TextBright);
			const WuiColor txFoc = TokenColor(ctx, "text.focus", txDef);
			const WuiColor txDis = TokenColor(ctx, "text.disabled", theme.TextDisabled);

			WuiColor stateBg = disabled ? bgDis : (pressed ? bgPrs : (hovered ? bgHov : (focused ? bgFoc : bgDef)));
			WuiColor stateBd = disabled ? bdDis : (pressed ? bdPrs : (hovered ? bdHov : (focused ? bdFoc : bdDef)));
			WuiColor stateTx = disabled ? txDis : (pressed ? txPrs : (hovered ? txHov : (focused ? txFoc : txDef)));

			std::string scratch;
			const std::string state = disabled ? "disabled" : pressed ? "pressed" : hovered ? "hover" : focused ? "focus" : "default";
			if (!disabled && !ResolvedProp(ctx, "bg." + state, scratch) && ResolvedProp(ctx, "bg", scratch))
			{
				const auto base = TokenColor(ctx, "bg", stateBg);
				stateBg = pressed ? TintColor(base, 0.84f) : (hovered ? TintColor(base, 1.14f, 0.02f) : base);
			}
			if (!disabled && !ResolvedProp(ctx, "border." + state, scratch)) stateBd = TokenColor(ctx, "border", stateBd);
			if (!disabled && !ResolvedProp(ctx, "text." + state, scratch)) stateTx = TokenColor(ctx, "text", stateTx);

			PaintMotion motion(ctx);
			stateBg = motion.Color("background", stateBg);
			stateBd = motion.Color("border", stateBd);
			stateTx = motion.Color("text", stateTx);
			const float radius = ScaledProp(ctx, "radius", theme.Radius);
			const float shadowSize = disabled ? 0.0f : ScaledProp(ctx, "shadowSize", 5.0f);
			const float bevel = disabled ? 0.15f : std::clamp(TokenNumber(ctx, "bevel", 0.55f), 0.0f, 1.0f);
			const float effShadow = pressed ? shadowSize * 0.35f : (hovered ? shadowSize * 1.15f : shadowSize);
			const float effBevel = pressed ? bevel * 0.25f : (hovered ? std::min(1.0f, bevel * 1.15f) : bevel);
			const float pressOffsetY = motion.Scalar("pressOffset", pressed ? ctx.Scale : 0.0f);

			AddStyledRect(ctx, ctx.Rect, stateBg, radius, effBevel,
				effShadow, { 0.0f, (pressed ? 1.0f : 2.0f) * ctx.Scale },
				{ 0.0f, 0.0f, 0.0f, 0.38f });
			AddRectOutline(ctx, ctx.Rect, stateBd, radius, hovered || focused ? 1.25f : 1.0f);
			AddSkin(ctx, radius);

			const std::string label = Localized(TokenText(ctx, "label"));
			const float font = ScaledProp(ctx, "fontSize", 15.0f);
			const float padding = ScaledProp(ctx, "padding", 8.0f);
			const auto& lines = ctx.Node.TextLines;
			const bool useLayout = !lines.empty() && (!ctx.Options.Overrides || !ctx.Options.Overrides->Find(ctx.Node.Id, "label"));
			const size_t count = useLayout ? lines.size() : 1;
			const float step = font * std::max(1.0f, TokenNumber(ctx, "lineHeight", 1.25f));
			float y = ctx.Rect.Y + std::max(0.0f, (ctx.Rect.H - font - (count - 1) * step) * 0.5f) + pressOffsetY;
			for (size_t i = 0; i < count; ++i, y += step)
			{
				const auto& line = useLayout ? lines[i] : label;
				const bool bold = TokenBool(ctx, "bold", false);
				const float width = Wui::MeasureTextWithHook(line, font, Wui::WuiFontFamily::Game, bold);
				AddText(ctx, ctx.Rect.X + std::max(padding, (ctx.Rect.W - width) * 0.5f), y, line, stateTx, font, bold);
			}

			if (focused)
			{
				const Wui::WuiId fid = Wui::HashId(ctx.Node.Id.c_str());
				ctx.Context.SetFocus(fid);
				if (!UiHighContrast(ctx.Screen.Document()))
					Wui::DrawFocusRing(ctx.Context, ctx.Rect, fid, theme, &bdFoc);
			}

			ctx.Label = label;
			ctx.Value = disabled ? std::string("disabled") : std::string();
			ctx.Disabled = disabled;
			if (disabled)
				ctx.States = "disabled";
		}

		void PaintImage(UiNodePaintContext& ctx)
		{
			const auto path = TokenText(ctx, "texture", TokenText(ctx, "atlas"));
			const auto sprite = TokenText(ctx, "sprite");
			const float radius = ScaledProp(ctx, "radius", 0);
			const auto handle = std::strtoull(TokenText(ctx, "textureId").c_str(), nullptr, 10);
			if (!DrawSkin(ctx, path, sprite, radius, TokenColor(ctx, "tint", {1,1,1,1}), handle))
			{
				AddStyledRect(ctx, ctx.Rect, ctx.Theme.ContentBg, radius, 0.2f);
				AddRectOutline(ctx, ctx.Rect, ctx.Theme.Border, radius, 1);
			}
			ctx.Label = Localized(TokenText(ctx, "label"));
			ctx.Value = path.empty() ? (handle ? std::to_string(handle) : std::string()) : path;
		}

		void PaintProgressBar(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const bool disabled = TokenBool(ctx, "disabled", false);
			const float value = std::clamp(TokenNumber(ctx, "value", 0.0f), 0.0f, 1.0f);
			const float radius = ScaledProp(ctx, "radius", 4.0f);
			const WuiColor trackCol = TokenColor(ctx, "trackColor", theme.ContentBg);
			const WuiColor borderCol = TokenColor(ctx, "border", theme.Border);
			const float bevel = std::clamp(TokenNumber(ctx, "bevel", 0.65f), 0.0f, 1.0f);

			AddStyledRect(ctx, ctx.Rect, trackCol, radius, 0.2f,
				3.0f * ctx.Scale, { 0.0f, 1.5f * ctx.Scale }, { 0.0f, 0.0f, 0.0f, 0.35f });
			const float shown = PaintMotion(ctx).Scalar("value", value);
			if (shown > 0.0f)
			{
				const WuiColor fill = disabled ? theme.TextDisabled
					: TokenColor(ctx, "fillColor", theme.Accent);
				const float fillW = ctx.Rect.W * shown;
				AddStyledRect(ctx, WuiRect { ctx.Rect.X, ctx.Rect.Y, fillW, ctx.Rect.H }, fill, radius, bevel);
				if (!disabled && !FlatSurfaces(ctx) && shown > 0.02f && shown < 0.99f && fillW > 3.0f * ctx.Scale)
				{
					const float edgeW = std::min(2.0f * ctx.Scale, fillW);
					AddRect(ctx, WuiRect { ctx.Rect.X + fillW - edgeW, ctx.Rect.Y + 1.0f,
						edgeW, std::max(0.0f, ctx.Rect.H - 2.0f) },
						WuiColor { 1.0f, 1.0f, 1.0f, 0.38f * fill.A }, radius * 0.5f);
				}
			}
			AddRectOutline(ctx, ctx.Rect, borderCol, radius, 1.0f);

			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.3f", value);
			ctx.Label = Localized(TokenText(ctx, "label"));
			ctx.Value = buffer;
			ctx.Disabled = disabled;
			if (disabled)
				ctx.States = "disabled";
		}

		void PaintToggle(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const bool disabled = TokenBool(ctx, "disabled", false);
			const bool on = TokenBool(ctx, "value", false);
			const bool hovered = !disabled && !ctx.Node.Id.empty() && ctx.Options.HoveredNodeId == ctx.Node.Id;
			const bool focused = !disabled && !ctx.Node.Id.empty() && ctx.Options.FocusedNodeId == ctx.Node.Id;

			const float box = ScaledProp(ctx, "boxSize", 16.0f);
			const float pillH = std::max(10.0f * ctx.Scale, box);
			const float pillW = std::round(pillH * 1.85f);
			const float pillRadius = pillH * 0.5f;
			const WuiRect pillRect { ctx.Rect.X,
				ctx.Rect.Y + std::max(0.0f, (ctx.Rect.H - pillH) * 0.5f), pillW, pillH };

			WuiColor trackFill = disabled ? theme.ContentBg : (on ? theme.Accent : theme.ButtonBg);
			if (hovered)
				trackFill = TintColor(trackFill, 1.12f, 0.02f);
			AddStyledRect(ctx, pillRect, trackFill, pillRadius, on ? 0.5f : 0.25f,
				2.5f * ctx.Scale, { 0.0f, 1.0f * ctx.Scale }, { 0.0f, 0.0f, 0.0f, 0.30f });
			AddRectOutline(ctx, pillRect, on && !disabled ? TintColor(theme.Accent, 1.15f) : theme.Border, pillRadius, 1.0f);

			const float pad = std::max(2.0f * ctx.Scale, pillH * 0.14f);
			const float knobD = std::max(4.0f, pillH - pad * 2.0f);
			const float knobX = on ? (pillRect.X + pillW - knobD - pad) : (pillRect.X + pad);
			const WuiRect knobRect { knobX, pillRect.Y + pad, knobD, knobD };
			const WuiColor knobCol = disabled ? theme.TextDisabled : (on ? theme.TextBright : theme.Text);
			AddStyledRect(ctx, knobRect, knobCol, knobD * 0.5f, 0.45f,
				2.0f * ctx.Scale, { 0.0f, 1.0f * ctx.Scale }, { 0.0f, 0.0f, 0.0f, 0.35f });

			const std::string label = Localized(TokenText(ctx, "label"));
			const float font = ScaledProp(ctx, "fontSize", 15.0f);
			const WuiColor color = disabled ? theme.TextDisabled : TokenColor(ctx, "color", theme.Text);
			AddText(ctx, pillRect.X + pillW + 8.0f * ctx.Scale,
				ctx.Rect.Y + std::max(0.0f, (ctx.Rect.H - font) * 0.5f), label, color, font, false);

			if (focused)
			{
				const Wui::WuiId fid = Wui::HashId(ctx.Node.Id.c_str());
				ctx.Context.SetFocus(fid);
				if (!UiHighContrast(ctx.Screen.Document()))
					Wui::DrawFocusRing(ctx.Context, pillRect, fid, theme);
			}

			ctx.Label = label;
			ctx.Value = on ? std::string("on") : std::string("off");
			ctx.Disabled = disabled;
			ctx.States = std::string(on ? "checked" : "unchecked") + (disabled ? ",disabled" : "");
		}


		void PaintSlider(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const bool disabled = TokenBool(ctx, "disabled", false);
			const bool hovered = !disabled && !ctx.Node.Id.empty() && ctx.Options.HoveredNodeId == ctx.Node.Id;
			const bool dragging = !disabled && !ctx.Node.Id.empty() && ctx.Options.DraggingNodeId == ctx.Node.Id;
			const bool focused = !disabled && !ctx.Node.Id.empty() && ctx.Options.FocusedNodeId == ctx.Node.Id;

			const float minValue = TokenNumber(ctx, "min", 0.0f);
			const float maxValue = TokenNumber(ctx, "max", 1.0f);
			const float raw = TokenNumber(ctx, "value", 0.0f);
			const float span = maxValue - minValue;
			const float fraction = std::fabs(span) > 1.0e-6f
				? std::clamp((raw - minValue) / span, 0.0f, 1.0f) : 0.0f;
			const float radius = ScaledProp(ctx, "radius", 4.0f);
			const float trackH = std::min(ctx.Rect.H, ScaledProp(ctx, "trackHeight", 5.0f));
			const float baseKnob = std::min(ctx.Rect.H, ScaledProp(ctx, "knobSize", 14.0f));
			const float knob = (hovered || dragging) ? std::min(ctx.Rect.H, baseKnob * 1.14f) : baseKnob;

			const WuiRect track { ctx.Rect.X, ctx.Rect.Y + (ctx.Rect.H - trackH) * 0.5f, ctx.Rect.W, trackH };
			const float trackRadius = std::max(radius, trackH * 0.5f);
			AddStyledRect(ctx, track, TokenColor(ctx, "trackColor", theme.ContentBg), trackRadius, 0.2f);
			AddRectOutline(ctx, track, theme.Border, trackRadius, 1.0f);
			if (fraction > 0.0f)
			{
				AddStyledRect(ctx, WuiRect { track.X, track.Y, track.W * fraction, track.H },
					disabled ? theme.TextDisabled : TokenColor(ctx, "fillColor", theme.Accent), trackRadius, 0.55f);
			}
			const float knobX = ctx.Rect.X + std::clamp(ctx.Rect.W * fraction - knob * 0.5f, 0.0f, std::max(0.0f, ctx.Rect.W - knob));
			const WuiRect knobRect { knobX, ctx.Rect.Y + (ctx.Rect.H - knob) * 0.5f, knob, knob };
			const WuiColor knobFill = disabled ? theme.TextDisabled
				: TokenColor(ctx, "knobColor", (hovered || dragging) ? theme.TextBright : theme.Text);
			AddStyledRect(ctx, knobRect, knobFill, knob * 0.5f, 0.5f,
				3.5f * ctx.Scale, { 0.0f, 1.5f * ctx.Scale }, { 0.0f, 0.0f, 0.0f, 0.42f });
			AddRectOutline(ctx, knobRect, (hovered || dragging) ? theme.Accent : theme.BorderStrong, knob * 0.5f, 1.2f);

			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%.3f", raw);
			const std::string label = Localized(TokenText(ctx, "label"));
			const float font = ScaledProp(ctx, "fontSize", 13.0f);
			if (ctx.Rect.H >= font * 1.8f)
			{
				AddText(ctx, ctx.Rect.X, ctx.Rect.Y, label, theme.Text, font, false);
				const float valueWidth =
					ctx.Context.MeasureTextWidth(std::string(buffer), font, Wui::WuiFontFamily::Game);
				AddText(ctx, ctx.Rect.X + std::max(ctx.Rect.W - valueWidth, 0.0f), ctx.Rect.Y,
					buffer, theme.Text, font, false);
			}

			if (focused)
			{
				const Wui::WuiId fid = Wui::HashId(ctx.Node.Id.c_str());
				ctx.Context.SetFocus(fid);
				if (!UiHighContrast(ctx.Screen.Document()))
					Wui::DrawFocusRing(ctx.Context, ctx.Rect, fid, theme);
			}

			ctx.Label = label;
			ctx.Value = buffer;
			ctx.Disabled = disabled;
			ctx.States = disabled ? "disabled" : std::string();
		}

		void PaintCheckbox(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const bool disabled = TokenBool(ctx, "disabled", false);
			const bool on = TokenBool(ctx, "checked", TokenBool(ctx, "value", false));
			const bool hovered = !disabled && !ctx.Node.Id.empty() && ctx.Options.HoveredNodeId == ctx.Node.Id;
			const bool focused = !disabled && !ctx.Node.Id.empty() && ctx.Options.FocusedNodeId == ctx.Node.Id;

			const float box = ScaledProp(ctx, "boxSize", 16.0f);
			const float radius = 3.5f * ctx.Scale;
			const WuiRect boxRect { ctx.Rect.X,
				ctx.Rect.Y + std::max(0.0f, (ctx.Rect.H - box) * 0.5f), box, box };
			WuiColor fillCol = disabled ? theme.ContentBg : (on ? theme.Accent : theme.ButtonBg);
			if (hovered)
				fillCol = TintColor(fillCol, 1.12f, 0.02f);
			AddStyledRect(ctx, boxRect, fillCol, radius, on ? 0.5f : 0.25f,
				2.5f * ctx.Scale, { 0.0f, 1.0f * ctx.Scale }, { 0.0f, 0.0f, 0.0f, 0.30f });
			AddRectOutline(ctx, boxRect, on && !disabled ? TintColor(theme.Accent, 1.15f) : theme.Border, radius, 1.0f);
			if (on)
			{
				const WuiColor checkCol = disabled ? theme.TextDisabled : theme.TextBright;
				const float stroke = std::max(1.6f * ctx.Scale, box * 0.12f);
				const glm::vec2 p0 { boxRect.X + box * 0.22f, boxRect.Y + box * 0.52f };
				const glm::vec2 p1 { boxRect.X + box * 0.43f, boxRect.Y + box * 0.74f };
				const glm::vec2 p2 { boxRect.X + box * 0.79f, boxRect.Y + box * 0.27f };
				AddLineQuad(ctx, p0, p1, stroke, checkCol);
				AddLineQuad(ctx, p1, p2, stroke, checkCol);
			}

			const std::string label = Localized(TokenText(ctx, "label"));
			const float font = ScaledProp(ctx, "fontSize", 15.0f);
			const WuiColor color = disabled ? theme.TextDisabled : TokenColor(ctx, "color", theme.Text);
			AddText(ctx, boxRect.X + box + 8.0f * ctx.Scale,
				ctx.Rect.Y + std::max(0.0f, (ctx.Rect.H - font) * 0.5f), label, color, font, false);

			if (focused)
			{
				const Wui::WuiId fid = Wui::HashId(ctx.Node.Id.c_str());
				ctx.Context.SetFocus(fid);
				if (!UiHighContrast(ctx.Screen.Document()))
					Wui::DrawFocusRing(ctx.Context, boxRect, fid, theme);
			}

			ctx.Label = label;
			ctx.Value = on ? std::string("true") : std::string("false");
			ctx.Disabled = disabled;
			ctx.States = std::string(on ? "checked" : "unchecked") + (disabled ? ",disabled" : "");
		}

		void PaintTextField(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const bool disabled = TokenBool(ctx, "disabled", false);
			const bool editing = !disabled && !ctx.Node.Id.empty() && ctx.Options.EditingNodeId == ctx.Node.Id;
			const bool focused = editing || (!disabled && !ctx.Node.Id.empty() && ctx.Options.FocusedNodeId == ctx.Node.Id);
			const bool hovered = !disabled && !ctx.Node.Id.empty() && ctx.Options.HoveredNodeId == ctx.Node.Id;

			const float radius = ScaledProp(ctx, "radius", theme.Radius);
			const WuiColor bgCol = disabled ? theme.ContentBg : TokenColor(ctx, "bg", theme.ContentBg);
			const WuiColor borderCol = focused ? theme.FocusRing
				: (hovered ? theme.BorderStrong : TokenColor(ctx, "border", theme.Border));

			AddStyledRect(ctx, ctx.Rect, bgCol, radius, 0.25f,
				3.0f * ctx.Scale, { 0.0f, 1.5f * ctx.Scale }, { 0.0f, 0.0f, 0.0f, 0.30f });
			AddRectOutline(ctx, ctx.Rect, borderCol, radius, focused ? 1.5f : 1.0f);

			const std::string label = Localized(TokenText(ctx, "label"));
			const std::string value = editing ? ctx.Options.EditingText : TokenText(ctx, "value");
			const std::string placeholder = Localized(TokenText(ctx, "placeholder"));
			const bool empty = value.empty();
			const std::string shown = empty ? placeholder : value;
			const float font = ScaledProp(ctx, "fontSize", 15.0f);
			const float padding = ScaledProp(ctx, "padding", 8.0f);
			const WuiColor color = disabled ? theme.TextDisabled
				: (empty ? theme.TextDisabled : TokenColor(ctx, "color", theme.Text));
			const float y = ctx.Rect.Y + std::max(0.0f, (ctx.Rect.H - font) * 0.5f);

			float x = ctx.Rect.X + padding;
			if (!label.empty())
			{
				AddText(ctx, x, y, label, theme.TextDisabled, font, false);
				x += Wui::MeasureTextWithHook(label, font, Wui::WuiFontFamily::Game, TokenBool(ctx, "bold", false)) + 6.0f * ctx.Scale;
			}
			AddText(ctx, x, y, shown, color, font, false);
			if (!empty || editing)
			{
				const float textW = empty ? 0.0f : ctx.Context.MeasureTextWidth(shown, font, Wui::WuiFontFamily::Game);
				const float caretX = x + textW + 1.0f * ctx.Scale;
				AddRect(ctx, WuiRect { caretX, ctx.Rect.Y + 4.0f * ctx.Scale, 1.5f * ctx.Scale,
					std::max(ctx.Rect.H - 8.0f * ctx.Scale, 0.0f) },
					editing ? theme.Accent : theme.Text, 0.0f);
			}

			if (focused)
			{
				const Wui::WuiId fid = Wui::HashId(ctx.Node.Id.c_str());
				ctx.Context.SetFocus(fid);
				if (!UiHighContrast(ctx.Screen.Document()))
					Wui::DrawFocusRing(ctx.Context, ctx.Rect, fid, theme);
			}

			ctx.Label = label;
			ctx.Value = value;
			ctx.Disabled = disabled;
			ctx.States = disabled ? "disabled" : std::string();
		}

		void PaintList(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const bool disabled = TokenBool(ctx, "disabled", false);
			const float radius = ScaledProp(ctx, "radius", theme.Radius);
			AddRect(ctx, ctx.Rect, TokenColor(ctx, "bg", theme.ContentBg), radius);
			AddRectOutline(ctx, ctx.Rect, theme.Border, radius, 1.0f);

			const int rows = std::max(0, static_cast<int>(TokenNumber(ctx, "rowCount", 0.0f)));
			const float rowHeight = TokenNumber(ctx, "rowHeight", 24.0f) * ctx.Scale;
			int drawn = 0;
			if (rows > 0 && rowHeight > 0.0f)
			{
				const float offsetY = ctx.Screen.ScrollOffset(ctx.Node.Id).y * ctx.Scale;
				const int first = std::max(static_cast<int>(std::floor(offsetY / rowHeight)) - 1, 0);
				const int last = std::min(
					static_cast<int>(std::ceil((offsetY + ctx.Rect.H) / rowHeight)) + 1, rows - 1);
				const float font = ScaledProp(ctx, "fontSize", 14.0f);
				const float padding = ScaledProp(ctx, "padding", 6.0f);
				const std::string prefix = Localized(TokenText(ctx, "rowPrefix"));
				const WuiColor rowColorA = TokenColor(ctx, "rowColor", theme.PanelBg);
				const WuiColor rowColorB = TokenColor(ctx, "rowColorAlt", theme.ContentBg);
				for (int row = first; row <= last; ++row)
				{
					const float y = ctx.Rect.Y + static_cast<float>(row) * rowHeight - offsetY;
					const WuiRect rowRect { ctx.Rect.X + 1.0f * ctx.Scale, y,
						std::max(ctx.Rect.W - 2.0f * ctx.Scale, 0.0f), rowHeight };
					AddRect(ctx, rowRect, (row % 2 == 0) ? rowColorA : rowColorB, 0.0f);
					AddText(ctx, rowRect.X + padding, y + std::max(0.0f, (rowHeight - font) * 0.5f),
						prefix + std::to_string(row), theme.Text, font, false);
					++drawn;
				}
			}

			ctx.Label = Localized(TokenText(ctx, "label"));
			ctx.Value = "items=" + std::to_string(rows) + " visible=" + std::to_string(drawn);
			ctx.Disabled = disabled;
			ctx.States = disabled ? "disabled" : std::string();
		}

		void PaintGrid(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const bool disabled = TokenBool(ctx, "disabled", false);
			const float radius = ScaledProp(ctx, "radius", theme.Radius);
			AddRect(ctx, ctx.Rect, TokenColor(ctx, "bg", theme.ContentBg), radius);
			AddRectOutline(ctx, ctx.Rect, theme.Border, radius, 1.0f);

			const int columns = std::max(1, static_cast<int>(TokenNumber(ctx, "columns", 4.0f)));
			const int rows = std::max(0, static_cast<int>(TokenNumber(ctx, "rowCount", 0.0f)));
			const float cellW = TokenNumber(ctx, "cellW",
				(ctx.Rect.W / ctx.Scale) / static_cast<float>(columns)) * ctx.Scale;
			const float cellH = TokenNumber(ctx, "cellH", 24.0f) * ctx.Scale;
			int drawn = 0;
			if (rows > 0 && cellW > 0.0f && cellH > 0.0f)
			{
				const float offsetY = ctx.Screen.ScrollOffset(ctx.Node.Id).y * ctx.Scale;
				const int first = std::max(static_cast<int>(std::floor(offsetY / cellH)) - 1, 0);
				const int last = std::min(
					static_cast<int>(std::ceil((offsetY + ctx.Rect.H) / cellH)) + 1, rows - 1);
				const float font = ScaledProp(ctx, "fontSize", 13.0f);
				const float gap = ScaledProp(ctx, "gap", 2.0f);
				const WuiColor cellColor = TokenColor(ctx, "cellColor", theme.PanelBg);
				for (int row = first; row <= last; ++row)
				{
					const float y = ctx.Rect.Y + static_cast<float>(row) * cellH - offsetY;
					for (int column = 0; column < columns; ++column)
					{
						const WuiRect cell { ctx.Rect.X + static_cast<float>(column) * cellW, y,
							std::max(cellW - gap, 0.0f), std::max(cellH - gap, 0.0f) };
						AddRect(ctx, cell, cellColor, 0.0f);
						AddText(ctx, cell.X + 4.0f * ctx.Scale, cell.Y + std::max(0.0f, (cell.H - font) * 0.5f),
							std::to_string(row * columns + column), theme.Text, font, false);
						++drawn;
					}
				}
			}

			ctx.Label = Localized(TokenText(ctx, "label"));
			ctx.Value = "cells=" + std::to_string(rows * columns) + " visible=" + std::to_string(drawn);
			ctx.Disabled = disabled;
			ctx.States = disabled ? "disabled" : std::string();
		}


		bool ListContentSize(const UiNodeInstance& node, glm::vec2& outSize)
		{
			const int rows = static_cast<int>(NumberProp(node, "rowCount", 0.0f));
			const float rowHeight = NumberProp(node, "rowHeight", 24.0f);
			if (rows <= 0 || !(rowHeight > 0.0f))
				return false;
			outSize = glm::vec2 { node.Rect.W, static_cast<float>(rows) * rowHeight };
			return true;
		}

		bool GridContentSize(const UiNodeInstance& node, glm::vec2& outSize)
		{
			const int columns = std::max(1, static_cast<int>(NumberProp(node, "columns", 4.0f)));
			const int rows = static_cast<int>(NumberProp(node, "rowCount", 0.0f));
			if (rows <= 0)
				return false;
			const float cellW = NumberProp(node, "cellW", node.Rect.W / static_cast<float>(columns));
			const float cellH = NumberProp(node, "cellH", 24.0f);
			if (!(cellW > 0.0f) || !(cellH > 0.0f))
				return false;
			outSize = glm::vec2 { cellW * static_cast<float>(columns), cellH * static_cast<float>(rows) };
			return true;
		}
		//
		void PaintContainerSurface(UiNodePaintContext& ctx, bool drawTitle)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const float radius = ScaledProp(ctx, "radius", theme.Radius);
			Wui::PanelBackground(ctx.Context, ctx.Rect, TokenColor(ctx, "bg", theme.PanelBg), radius);
			Wui::HighlightOutline(ctx.Context, ctx.Rect, TokenColor(ctx, "border", theme.Border), radius, 1.0f);

			const std::string title = drawTitle ? Localized(TokenText(ctx, "title")) : std::string();
			if (!title.empty())
				AddText(ctx, ctx.Rect.X + theme.Pad * ctx.Scale, ctx.Rect.Y + 3.0f * ctx.Scale,
					title, theme.Text, theme.FontSizeTitle * ctx.Scale, false);
			ctx.Label = title;
		}

		void PaintContainer(UiNodePaintContext& ctx)
		{
			PaintContainerSurface(ctx, true);
		}

		void PaintSplitter(UiNodePaintContext& ctx)
		{
			const Wui::WuiTheme& theme = ctx.Theme;
			const float thickness = std::max(ScaledProp(ctx, "thickness", 2.0f), 1.0f);
			const WuiColor color = TokenColor(ctx, "color", theme.Border);
			WuiRect band;
			if (ctx.Rect.W >= ctx.Rect.H)
			{
				band = WuiRect { ctx.Rect.X,
					ctx.Rect.Y + std::max((ctx.Rect.H - thickness) * 0.5f, 0.0f),
					ctx.Rect.W, thickness };
			}
			else
			{
				band = WuiRect { ctx.Rect.X + std::max((ctx.Rect.W - thickness) * 0.5f, 0.0f),
					ctx.Rect.Y, thickness, ctx.Rect.H };
			}
			Wui::PanelBackground(ctx.Context, band, color, 0.0f);
			ctx.Label = Localized(TokenText(ctx, "label"));
		}

		void PaintTabs(UiNodePaintContext& ctx)
		{
			PaintContainerSurface(ctx, false);

			const std::string names = TokenText(ctx, "tabs");
			if (names.empty())
				return;

			const Wui::WuiTheme& theme = ctx.Theme;
			const float font = ScaledProp(ctx, "fontSize", 14.0f);
			const float pad = ScaledProp(ctx, "padding", 8.0f);
			const int active = static_cast<int>(TokenNumber(ctx, "active", 0.0f));

			auto trim = [](std::string text) {
				while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
					text.erase(text.begin());
				while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
					text.pop_back();
				return text;
			};

			std::size_t index = 0;
			float x = ctx.Rect.X;
			std::string current;
			auto flush = [&]() {
				const std::string label = trim(current);
				current.clear();
				if (label.empty())
					return;
				const float width = Wui::MeasureTextWithHook(label, font, Wui::WuiFontFamily::Game, TokenBool(ctx, "bold", false)) + pad * 2.0f;
				if (static_cast<int>(index) == active)
				{
					Wui::PanelBackground(ctx.Context, WuiRect { x, ctx.Rect.Y, width, font + pad },
						theme.ActiveBg, theme.Radius * ctx.Scale);
					Wui::HighlightOutline(ctx.Context,
						WuiRect { x, ctx.Rect.Y + font + pad - 2.0f, width, 2.0f }, theme.Accent, 0.0f, 2.0f);
					ctx.Label = label;
					ctx.Value = std::to_string(active);
				}
				AddText(ctx, x + pad, ctx.Rect.Y + pad * 0.5f, label, theme.Text, font, false);
				x += width;
				++index;
			};

			for (const char c : names)
			{
				if (c == ',')
					flush();
				else
					current.push_back(c);
			}
			flush();
		}

		void PaintCollapsible(UiNodePaintContext& ctx)
		{
			PaintContainerSurface(ctx, false);

			const Wui::WuiTheme& theme = ctx.Theme;
			const std::string title = Localized(TokenText(ctx, "title"));
			const bool open = TokenBool(ctx, "open", true);
			const float font = ScaledProp(ctx, "fontSize", 14.0f);
			const float y = ctx.Rect.Y + 3.0f * ctx.Scale;
			AddText(ctx, ctx.Rect.X + theme.Pad * ctx.Scale, y, open ? "-" : "+", theme.Text, font, true);
			AddText(ctx, ctx.Rect.X + theme.Pad * ctx.Scale + font, y, title, theme.Text, font, false);
			ctx.Label = title;
			ctx.Value = open ? std::string("open") : std::string("closed");
		}
	}

	void RegisterBuiltinUiNodeTypes()
	{
		auto add = [](UiNodeTypeDesc desc, const char* doc) {
			for (const char* scrollProp : { "scrollable", "scroll", "overflow", "basis", "grow", "style", "durationMs", "curve", "reducedMotion", "allowOverlap", "artRole", "skin", "sprite", "atlas", "sliceLeft", "sliceRight", "sliceTop", "sliceBottom", "sourceLeft", "sourceRight", "sourceTop", "sourceBottom" })
				desc.ExtraProps.emplace_back(scrollProp);
			desc.Doc = doc != nullptr ? doc : "";
			glm::vec2 preferred { 0.0f, 0.0f };
			if (Wui::PreferredComponentSize(desc.ComponentId, preferred))
				desc.DefaultSize = preferred;
			std::string error;
			if (!UiNodeRegistry::RegisterType(std::move(desc), &error))
				WLD_CORE_ERROR("[ui] builtin node type registration failed: {0}", error);
		};

		add({ "Panel", "box", "group", { "WuiBox" }, false, &PaintPanel,
			{ "bg", "border", "radius", "title" } },
			"Container surface with a themed background, border and optional title that lays out child "
			"nodes inside; use it for cards, dialogs and toolbars.");
		add({ "Label", "label", "text", { "WuiLabel" }, false, &PaintLabel, { "color" } },
			"Read-only text block: one line by default, and a real multi-line block when the text "
			"contains '\\n' or when 'wrap' is on. Use it for captions, field labels, status readouts "
			"and long descriptions; 'align' and 'lineHeight' control the block layout.");
		add({ "Button", "button", "button", { "WuiButton" }, true, &PaintButton,
			{ "bg", "border", "text", "radius" } },
			"Clickable push button with a label and hover/pressed/focus/disabled states; use it as the "
			"main action in a dialog, toolbar or form.");
		add({ "Image", "image", "img", { "WuiImage" }, false, &PaintImage, { "radius" } },
			"Draws a texture (icon, thumbnail or preview) into the node rectangle, with optional "
			"rounding and tint.");
		add({ "ProgressBar", "progress", "progressbar", { "progress", "WuiProgress" }, false,
			&PaintProgressBar, { "fillColor", "trackColor", "radius", "label" } },
			"Horizontal bar that fills a track from a 0..1 value; use it for loading, health and "
			"task-progress readouts.");
		add({ "Toggle", "toggle", "checkbox", { "WuiToggle" }, true, &PaintToggle,
			{ "color", "boxSize" } },
			"On/off switch with a square indicator and a label; use it for options that apply "
			"immediately.");

		add({ "Slider", "slider.float", "slider", { "SliderFloat", "WuiSlider" }, true, &PaintSlider,
			{ "label", "radius", "trackColor", "fillColor", "knobColor", "trackHeight", "knobSize" } },
			"Drag or arrow-key control that picks a number within a min..max range; use it for "
			"volume, intensity and similar values.");
		add({ "Checkbox", "checkbox", "checkbox", { "WuiCheckbox", "CheckboxEx" }, true, &PaintCheckbox,
			{ "boxSize", "color", "fontSize" } },
			"Checkbox with a label for one yes/no choice; pairs with an Apply/OK button in forms.");
		add({ "TextField", "textfield", "text-field", { "WuiTextField", "Input" }, true, &PaintTextField,
			{ "radius", "bg", "border", "fontSize", "padding", "color" } },
			"Single-line editable text input with placeholder support; use it for names, paths and "
			"other short values.");
		add({ "List", "listview", "list", { "ListView", "WuiList" }, true, &PaintList,
			{ "rowCount", "rowHeight", "radius", "bg", "fontSize", "rowPrefix", "padding",
				"rowColor", "rowColorAlt" }, &ListContentSize },
			"Scrollable list of rows that reports the clicked row; use it for item pickers and "
			"asset browsers.");
		add({ "Grid", "listview", "grid", { "GridView", "WuiGrid" }, true, &PaintGrid,
			{ "columns", "cellW", "cellH", "rowCount", "radius", "bg", "fontSize", "cellColor", "gap" },
			&GridContentSize },
			"Scrollable grid of equal cells with a fixed column count; use it for tile pickers and "
			"icon galleries.");
		//
		add({ "ScrollArea", "scrollarea", "group", { "ScrollView" }, false, &PaintContainer,
			{ "bg", "border", "radius", "title", "padding" } },
			"Scrollable container that clips and offsets its children when they overflow; use it for "
			"long lists, logs and detail panes.");
		add({ "Row", "box", "group", { "HBox", "StackRow" }, false, &PaintContainer,
			{ "padding" } },
			"Stack container that lays its children out left to right; use it for toolbars and "
			"button rows.");
		add({ "Column", "box", "group", { "VBox", "StackColumn" }, false, &PaintContainer,
			{ "padding" } },
			"Stack container that lays its children out top to bottom; use it for forms and "
			"vertical groups.");
		add({ "Flex", "box", "group", { "FlexBox" }, false, &PaintContainer,
			{ "padding", "rowMajor" } },
			"Flex container that shares space among its children along one main axis; use it for "
			"proportional toolbars and split content.");
		add({ "GridContainer", "box", "group", { "GridLayout", "GridPanel" }, false, &PaintContainer,
			{ "padding", "columns" } },
			"Child-driven grid container that arranges its children into cells by column count; "
			"use it for tiles and icon layouts.");
		add({ "Splitter", "splitter", "splitter", { "Divider" }, false, &PaintSplitter,
			{ "thickness", "color", "label" } },
			"Draggable divider bar between two regions; use it to resize side panels and editors.");
		add({ "Tabs", "tabs", "tab-bar", { "TabBar" }, false, &PaintTabs,
			{ "bg", "border", "radius", "fontSize", "padding" } },
			"Tab container that shows one labelled tab per entry and marks the active one; use it "
			"for settings and multi-page panels.");
		add({ "Collapsible", "collapsible", "group", { "Section", "Foldout" }, false, &PaintCollapsible,
			{ "bg", "border", "radius", "fontSize", "padding" } },
			"Collapsible group with a header that hides or shows its children; use it for optional "
			"and advanced settings.");
	}

	//

	void UiPropertyOverrideTable::Set(std::string nodeId, std::string property, std::string value)
	{
		if (nodeId.empty() || property.empty())
			return;
		for (UiPropertyOverride& entry : m_Entries)
		{
			if (entry.NodeId == nodeId && entry.Property == property)
			{
				entry.Value = std::move(value);
				return;
			}
		}
		m_Entries.push_back(UiPropertyOverride { std::move(nodeId), std::move(property), std::move(value) });
	}

	const std::string* UiPropertyOverrideTable::Find(std::string_view nodeId, std::string_view property) const
	{
		for (const UiPropertyOverride& entry : m_Entries)
		{
			if (entry.NodeId == nodeId && entry.Property == property)
				return &entry.Value;
		}
		return nullptr;
	}

	UiPaintResult UiPainter::Paint(Wui::WuiContext& ctx, const UiScreen& screen, const UiPaintOptions& options)
	{
		UiPaintResult result;

		const Wui::WuiTheme& theme = screen.GameTheme();
		if (!screen.ThemeDiagnostic().empty()) result.Warnings.push_back({screen.Document().Screen, screen.ThemeDiagnostic()});
		const UiViewport& viewport = screen.Viewport();
		const UiDocument& document = screen.Document();

		const auto& page = options.Page.empty() ? document.Screen : options.Page;
		std::string panel = options.PanelId;
		if (panel.empty())
			panel = Wui::WuiAccessibility::Get().CurrentPanel();
		if (panel.empty())
			panel = page;

		const bool registerAccessibility =
			options.RegisterAccessibility && Wui::WuiAccessibility::Get().Enabled();
		std::string accessKey;
		if (registerAccessibility && options.PageInstance)
			accessKey = std::to_string(options.PageInstance) + "/";
		const auto prefixLength = accessKey.size();
		const bool highContrast = UiHighContrast(document);

		const std::vector<UiNodeInstance>& nodes = screen.Nodes();

		// UiScreen flattens each subtree in preorder. The next sibling or
		// ancestor closes its clips and effects without a separate tree pass.
		struct ClipFrame
		{
			int Depth = 0;
			Wui::WuiRect Rect { 0, 0, 0, 0 };
		};
		std::vector<ClipFrame> clips;
		struct GroupEnd { int Depth; size_t ClipDepth; };
		std::vector<GroupEnd> groups;
		const auto pushClip = [&](int depth, const Wui::WuiRect& rect) {
			ctx.Commands().push_back(Wui::WuiDrawCommand { Wui::WuiDrawKind::ClipPush, rect });
			ctx.PushClipRect(rect);
			clips.push_back({ depth, clips.empty() ? rect : Wui::IntersectRect(clips.back().Rect, rect) });
		};
		const auto popClip = [&] {
			ctx.Commands().push_back(Wui::WuiDrawCommand { Wui::WuiDrawKind::ClipPop });
			ctx.PopClipRect();
			clips.pop_back();
			++result.Commands;
		};
		const auto closeSubtrees = [&](int depth) {
			while (!groups.empty() && groups.back().Depth >= depth)
			{
				while (clips.size() > groups.back().ClipDepth) popClip();
				ctx.Commands().push_back(Wui::WuiDrawCommand { Wui::WuiDrawKind::EffectEnd });
				groups.pop_back();
				++result.Commands;
			}
			while (!clips.empty() && clips.back().Depth >= depth) popClip();
		};
		const auto overlaps = [](const Wui::WuiRect& a, const Wui::WuiRect& b) {
			return a.X + a.W > b.X && a.X < b.X + b.W && a.Y + a.H > b.Y && a.Y < b.Y + b.H;
		};

		for (std::size_t i = 0; i < nodes.size(); ++i)
		{
			const UiNodeInstance& node = nodes[i];
			closeSubtrees(node.Depth);
			if (!node.LayoutVisible)
			{
				const auto first = i;
				while (i + 1 < nodes.size() && nodes[i + 1].Depth > node.Depth) ++i;
				result.ClippedNodes += i - first + 1;
				continue;
			}
			const UiNodeTypeDesc* type = UiNodeRegistry::Find(node.Type);
			const Wui::WuiRect physical = viewport.DesignRectToPhysical(node.Rect);
			const std::size_t before = ctx.Commands().size();

			if (node.HasLayoutClip)
				pushClip(node.Depth, viewport.DesignRectToPhysical(node.LayoutClip));
			if (screen.IsScrollContainer(node))
				pushClip(node.Depth, physical);

			if (type == nullptr)
			{
				const auto path = NodePath(screen, node);
				result.SkippedNodes++;
				result.Errors.push_back(UiPaintError { path, node.Type,
					"unknown UI node type '" + node.Type + "' at '" + path +
					"': not registered in UiNodeRegistry (node skipped, nothing drawn)" });
				result.Commands += ctx.Commands().size() - before;
				continue;
			}

			if (!clips.empty() && !overlaps(clips.back().Rect, physical))
			{
				result.ClippedNodes++;
				result.Commands += ctx.Commands().size() - before;
				continue;
			}

			auto path = NodePath(screen, node);
			UiNodePaintContext paint {
				ctx, screen, node, *type, physical, viewport.Scale * node.LocalScale,
				theme, options, path,
				std::string(), std::string(), std::string(), false, &result.Warnings,
				&document, nullptr };

			UiEffectStack effects;
			std::string diagnostic;
			// A failed effect still paints the control, with the last complete
			// stack if available. Only a failure of the control itself should
			// invalidate the host's presentation and input receipt.
			if (!ResolveUiEffects(paint, effects, &diagnostic))
				paint.Warn("UI effect: " + diagnostic);
			paint.TokenErrors = &result.Errors;
			const auto begin = [&](UiEffectLayer layer) {
				if (effects.empty()) return false;
				std::shared_ptr<UiEffectStack> passes;
				for (const auto& pass : effects)
				{
					if (!pass.Enabled || pass.Layer != layer) continue;
					if (!passes) passes = std::make_shared<UiEffectStack>();
					passes->push_back(pass);
				}
				if (!passes) return false;
				Wui::WuiDrawCommand command {Wui::WuiDrawKind::EffectBegin, physical};
				command.Effects = std::move(passes);
				command.Text = options.WindowKey + "/" + std::to_string(options.PageInstance) + "/" +
					document.DocumentKey + "/" + (node.Source->NodeKey.empty() ? node.Id : node.Source->NodeKey);
				ctx.Commands().push_back(std::move(command));
				return true;
			};
			const auto end = [&] { ctx.Commands().push_back(Wui::WuiDrawCommand {Wui::WuiDrawKind::EffectEnd}); };
			if (begin(UiEffectLayer::Background)) end();
			if (begin(UiEffectLayer::Group)) groups.push_back({node.Depth, clips.size()});
			const bool content = begin(UiEffectLayer::Content);
			type->Paint(paint);
			if (content) end();
			if (begin(UiEffectLayer::Foreground)) end();
			if (highContrast)
			{
				// Paint after the skin and inside the active scroll clip. These
				// indicators do not alter the physical hit or accessibility rect.
				const float stroke = std::min(2.0f * viewport.Scale, std::min(physical.W, physical.H) / 6.0f);
				if (!paint.Disabled && stroke > 0 && !node.Id.empty() &&
					(options.FocusedNodeId == node.Id || options.EditingNodeId == node.Id))
				{
					AddRectOutline(paint, physical, { 0, 0, 0, 1 }, 0, stroke * 2);
					AddRectOutline(paint, { physical.X + stroke, physical.Y + stroke,
						physical.W - 2 * stroke, physical.H - 2 * stroke }, { 1, 1, 1, 1 }, 0, stroke);
				}
				if (stroke > 0 && (paint.States.rfind("checked", 0) == 0 || paint.States.rfind("selected", 0) == 0))
				{
					const float size = std::min({ 16.0f * viewport.Scale, physical.W * 0.5f, physical.H * 0.8f });
					const float x = physical.X + physical.W - size - stroke, y = physical.Y + (physical.H - size) * 0.5f;
					AddRect(paint, { x, y, size, size }, { 0, 0, 0, 1 }, stroke);
					const glm::vec2 knee { x + size * 0.4f, y + size * 0.72f };
					AddLineQuad(paint, { x + size * 0.16f, y + size * 0.48f }, knee, stroke, { 1, 1, 1, 1 });
					AddLineQuad(paint, knee, { x + size * 0.85f, y + size * 0.23f }, stroke, { 1, 1, 1, 1 });
				}
			}
			const std::size_t emitted = ctx.Commands().size() - before;
			if (emitted > 0)
				result.DrawnNodes++;
			result.Commands += emitted;

			if (node.Source != nullptr)
			{
				for (const UiProp& prop : node.Source->Props)
				{
					if (prop.Name != "uiScript" && !IsUiEffectProperty(prop.Name) && !IsUiTimelineMetadata(prop.Name) && !UiNodeRegistry::DeclaresProperty(*type, prop.Name))
					{
						result.Warnings.push_back(UiPaintWarning { path,
							"unknown property '" + prop.Name + "' on type '" + type->Type +
							"' (declared properties come from WuiComponentRegistry id '" +
							type->ComponentId + "')" });
					}
				}
			}

			if (registerAccessibility)
			{
				Wui::WuiAccessNode access;
				const auto& key = node.Source && !node.Source->NodeKey.empty() ? node.Source->NodeKey : node.Id;
				if (options.PageInstance)
				{
					accessKey.resize(prefixLength);
					accessKey += key;
					access.Id = Wui::HashId(accessKey.c_str());
				}
				else access.Id = Wui::HashId(node.Id.c_str());
				access.Window = options.WindowKey;
				access.Panel = panel;
				access.Kind = type->ComponentId;
				access.Label = std::move(paint.Label);
				access.Value = std::move(paint.Value);
				access.Rect = paint.Rect;
				access.Enabled = options.InteractivePage && !paint.Disabled;
				access.Interactive = type->Interactive && access.Enabled;
				access.Focused = access.Enabled && !options.FocusedNodeId.empty() && node.Id == options.FocusedNodeId;
				access.Role = type->Role;
				access.States = std::move(paint.States);
				access.Actions = access.Interactive ? std::string("click") : std::string();
				access.Path = std::move(path);
				access.Page = page;
				access.Layer = options.Layer;
				Wui::WuiAccessibility::Get().Register(access);
				result.AccessNodes++;
			}
		}

		closeSubtrees(0);

		return result;
	}
}
