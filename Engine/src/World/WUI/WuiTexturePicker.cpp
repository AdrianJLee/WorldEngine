#include "wldpch.h"
#include "World/WUI/WuiTexturePicker.h"

#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <vector>

namespace World::Wui
{
	namespace
	{
		constexpr float kRevealWidth = 26.0f;
		constexpr float kSlotGap = 6.0f;
		constexpr float kBadgePadding = 10.0f;
		constexpr float kBadgeGap = 4.0f;
		constexpr float kMinComboWidth = 64.0f;
		constexpr size_t kMaxBadges = 3;

		enum class BadgeTone : uint8_t { Accent = 0, Success, Warning, Danger, Muted };

		struct BadgeSpec
		{
			const char* Token;
			const char* Key;
			const char* English;
			BadgeTone Tone;
		};

		const BadgeSpec kBadgeSpecs[] = {
			{ "asset", "wui.texture-picker.badge.asset", "Asset", BadgeTone::Accent },
			{ "source", "wui.texture-picker.badge.source", "Raw source (use .wtex)", BadgeTone::Warning },
			{ "container", "wui.texture-picker.badge.container", "Single file", BadgeTone::Accent },
			{ "baked", "wui.texture-picker.badge.baked", "Baked", BadgeTone::Success },
			{ "stale", "wui.texture-picker.badge.stale", "Needs rebake", BadgeTone::Warning },
			{ "needs-rebake", "wui.texture-picker.badge.stale", "Needs rebake", BadgeTone::Warning },
			{ "unbaked", "wui.texture-picker.badge.unbaked", "Not baked", BadgeTone::Muted },
			{ "legacy", "wui.texture-picker.badge.legacy", "Legacy settings", BadgeTone::Warning },
			{ "missing", "wui.texture-picker.badge.missing", "Missing", BadgeTone::Danger },
			{ "missing-source", "wui.texture-picker.badge.missing-source", "No source image", BadgeTone::Danger },
			{ "no-source", "wui.texture-picker.badge.missing-source", "No source image", BadgeTone::Danger },
			{ "unreadable", "wui.texture-picker.badge.unreadable", "Unreadable", BadgeTone::Danger },
		};

		std::string TrimmedLower(const std::string& text)
		{
			size_t begin = 0;
			size_t end = text.size();
			while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
				++begin;
			while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
				--end;
			std::string out = text.substr(begin, end - begin);
			for (char& ch : out)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return out;
		}

		std::vector<std::string> SplitTokens(const std::string& text)
		{
			std::vector<std::string> tokens;
			std::string current;
			const auto flush = [&]()
			{
				const std::string token = TrimmedLower(current);
				if (!token.empty())
					tokens.push_back(token);
				current.clear();
			};
			for (char ch : text)
			{
				const bool separator = ch == ',' || ch == '|' || ch == ';'
					|| std::isspace(static_cast<unsigned char>(ch)) != 0;
				if (separator)
					flush();
				else
					current.push_back(ch);
			}
			flush();
			return tokens;
		}

		const BadgeSpec* FindBadgeSpec(const std::string& token)
		{
			for (const BadgeSpec& spec : kBadgeSpecs)
				if (token == spec.Token)
					return &spec;
			return nullptr;
		}

		WuiColor ToneColor(const WuiTheme& theme, BadgeTone tone)
		{
			switch (tone)
			{
			case BadgeTone::Success: return theme.Success;
			case BadgeTone::Warning: return theme.Warning;
			case BadgeTone::Danger: return theme.Danger;
			case BadgeTone::Muted: return theme.TextMuted;
			case BadgeTone::Accent:
			default: return theme.Accent;
			}
		}

		const char* DefaultTokenForState(WuiTexturePickerState state)
		{
			switch (state)
			{
			case WuiTexturePickerState::Missing: return "missing";
			case WuiTexturePickerState::MissingSource: return "missing-source";
			case WuiTexturePickerState::Stale: return "stale";
			case WuiTexturePickerState::Unbaked: return "unbaked";
			case WuiTexturePickerState::Legacy: return "legacy";
			case WuiTexturePickerState::Container: return "container";
			case WuiTexturePickerState::Empty:
			case WuiTexturePickerState::Set:
			case WuiTexturePickerState::Auto:
			default:
				return nullptr;
			}
		}

		bool HasToken(const std::vector<std::string>& tokens, const char* token)
		{
			for (const std::string& candidate : tokens)
				if (candidate == token)
					return true;
			return false;
		}

		class ScopedInputMute
		{
		public:
			explicit ScopedInputMute(WuiContext& ctx) : m_Context(ctx), m_Saved(ctx.Input())
			{
				WuiInputState& input = ctx.Input();
				for (int button = 0; button < 3; ++button)
				{
					input.MouseDown[button] = false;
					input.MouseClicked[button] = false;
					input.MouseReleased[button] = false;
					input.MouseDoubleClicked[button] = false;
				}
				input.Wheel = 0.0f;
				input.KeyDown.clear();
				input.KeyPressed.clear();
				input.KeyRepeated.clear();
				input.TextInput.clear();
			}
			~ScopedInputMute() { m_Context.Input() = m_Saved; }

			ScopedInputMute(const ScopedInputMute&) = delete;
			ScopedInputMute& operator=(const ScopedInputMute&) = delete;

		private:
			WuiContext& m_Context;
			WuiInputState m_Saved;
		};

		WuiTheme ReadOnlyTheme(const WuiTheme& theme)
		{
			WuiTheme out = theme;
			out.Text = theme.TextDisabled;
			out.TextMuted = theme.TextDisabled;
			out.ButtonBg = theme.ContentBg;
			out.ButtonHover = theme.ContentBg;
			out.ActiveBg = theme.ContentBg;
			out.HoverBg = theme.ContentBg;
			out.Accent = theme.TextDisabled;
			out.FocusRing = theme.TextDisabled;
			out.Border = { theme.Border.R, theme.Border.G, theme.Border.B, 0.6f };
			return out;
		}

		std::string DisplayValue(const std::string& value, const std::string& importSourceName)
		{
			if (value.empty() || importSourceName.empty())
				return value;
			return value + " (" + importSourceName + ")";
		}

	}

	const char* WuiTexturePickerStateToken(WuiTexturePickerState state)
	{
		switch (state)
		{
		case WuiTexturePickerState::Empty: return "empty";
		case WuiTexturePickerState::Set: return "set";
		case WuiTexturePickerState::Missing: return "missing";
		case WuiTexturePickerState::MissingSource: return "missing-source";
		case WuiTexturePickerState::Stale: return "stale";
		case WuiTexturePickerState::Unbaked: return "unbaked";
		case WuiTexturePickerState::Legacy: return "legacy";
		case WuiTexturePickerState::Container: return "container";
		case WuiTexturePickerState::Auto:
		default:
			return "auto";
		}
	}

	WuiTexturePickerState WuiTexturePickerDeriveState(const std::string& value, const std::string& badges)
	{
		if (value.empty())
			return WuiTexturePickerState::Empty;
		const std::vector<std::string> tokens = SplitTokens(badges);
		if (HasToken(tokens, "missing") || HasToken(tokens, "unreadable"))
			return WuiTexturePickerState::Missing;
		if (HasToken(tokens, "missing-source") || HasToken(tokens, "no-source"))
			return WuiTexturePickerState::MissingSource;
		if (HasToken(tokens, "stale") || HasToken(tokens, "needs-rebake"))
			return WuiTexturePickerState::Stale;
		if (HasToken(tokens, "unbaked"))
			return WuiTexturePickerState::Unbaked;
		if (HasToken(tokens, "legacy"))
			return WuiTexturePickerState::Legacy;
		if (HasToken(tokens, "container"))
			return WuiTexturePickerState::Container;
		return WuiTexturePickerState::Set;
	}

	std::string WuiTexturePickerBadgeText(const std::string& token)
	{
		const std::string normalized = TrimmedLower(token);
		const BadgeSpec* spec = FindBadgeSpec(normalized);
		if (spec == nullptr)
			return token;
		return Tr(spec->Key, spec->English);
	}

	bool WuiTexturePicker(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& value,
		const WuiTexturePickerOptions& options, const WuiTheme& theme)
	{
		const bool interactive = !options.ReadOnly;
		const bool pickable = interactive && options.AllowPick;
		const std::string label = options.Label.empty()
			? Tr("wui.texture-picker.label", "Texture") : options.Label;

		const std::string noneLabel = options.NoneLabel.empty()
			? Tr("wui.texture-picker.none", "(none)") : options.NoneLabel;
		std::vector<std::string> optionLabels;
		std::vector<const WuiTexturePickerEntry*> optionEntries;
		if (options.AllowClear)
			optionLabels.push_back(noneLabel);
		for (const WuiTexturePickerEntry& entry : options.Entries)
		{
			optionLabels.push_back(entry.Label.empty() ? entry.Value : entry.Label);
			optionEntries.push_back(&entry);
		}
		const size_t firstEntryIndex = options.AllowClear ? 1u : 0u;

		int fallbackIndex = -1;
		if (!value.empty())
		{
			bool found = false;
			for (size_t i = 0; i < optionEntries.size(); ++i)
			{
				if (optionEntries[i]->Value == value)
				{
					found = true;
					break;
				}
			}
			if (!found)
			{
				optionLabels.push_back(DisplayValue(value, options.ImportSourceName));
				fallbackIndex = static_cast<int>(optionLabels.size()) - 1;
			}
		}

		std::string badgeTokens = options.Badges;
		const WuiTexturePickerState state = options.State != WuiTexturePickerState::Auto
			? options.State
			: WuiTexturePickerDeriveState(value, badgeTokens);
		if (badgeTokens.empty())
			if (const char* token = DefaultTokenForState(state))
				badgeTokens = token;

		const float badgeFontSize = std::min(16.0f, std::max(8.0f, options.BadgeFontSize));
		const float badgeFillAlpha = std::min(1.0f, std::max(0.0f, options.BadgeFillAlpha));
		const float badgeHeight = std::max(14.0f, badgeFontSize + 5.0f);
		const std::vector<std::string> tokens = SplitTokens(badgeTokens);
		struct Chip { std::string Text; float Width = 0.0f; const BadgeSpec* Spec = nullptr; };
		std::vector<Chip> chips;
		float chipsWidth = 0.0f;
		const bool showReveal = options.AllowReveal && rect.W >= kRevealWidth + kSlotGap + 24.f;
		const float revealReserve = showReveal ? kRevealWidth + kSlotGap : 0.0f;
		const float badgeBudget = std::max(0.0f, rect.W - revealReserve - kMinComboWidth - kSlotGap);
		for (const std::string& token : tokens)
		{
			if (chips.size() >= kMaxBadges)
				break;
			Chip chip;
			chip.Text = WuiTexturePickerBadgeText(token);
			if (chip.Text.empty())
				continue;
			chip.Spec = FindBadgeSpec(token);
			chip.Width = ctx.MeasureTextWidth(chip.Text, badgeFontSize) + kBadgePadding;
			const float needed = chipsWidth + (chips.empty() ? 0.0f : kBadgeGap) + chip.Width;
			if (needed > badgeBudget)
				break;
			chipsWidth = needed;
			chips.push_back(std::move(chip));
		}

		const float badgeReserve = chips.empty() ? 0.0f : chipsWidth + kSlotGap;
		const WuiRect comboRect = SelectorRect({rect.X, rect.Y, rect.W - revealReserve - badgeReserve, rect.H},
			SelectorUse::Reference);
		const float groupWidth = comboRect.W + badgeReserve + revealReserve;

		int& selected = ctx.Persist<int>(id ^ 0x5A1Du, 0);
		{
			int index = -1;
			if (value.empty())
				index = options.AllowClear ? 0 : -1;
			else
				for (size_t i = 0; i < optionEntries.size(); ++i)
					if (optionEntries[i]->Value == value)
					{
						index = static_cast<int>(firstEntryIndex) + static_cast<int>(i);
						break;
					}
			if (index < 0 && !value.empty())
				index = fallbackIndex;
			selected = index;
		}

		if (options.ReadOnly && ctx.IsPopupOpen(id))
			ctx.ClosePopup(id);

		const WuiTheme& fieldTheme = options.ReadOnly ? ReadOnlyTheme(theme) : theme;
		bool changed = false;
		std::unique_ptr<ScopedInputMute> mute;
		if (!pickable)
			mute = std::make_unique<ScopedInputMute>(ctx);
		{
			if (SearchableCombo(ctx, id, comboRect, label, optionLabels, selected, fieldTheme))
			{
				std::string next = value;
				if (options.AllowClear && selected == 0)
					next.clear();
				else if (selected >= static_cast<int>(firstEntryIndex)
					&& selected - static_cast<int>(firstEntryIndex) < static_cast<int>(optionEntries.size()))
					next = optionEntries[static_cast<size_t>(selected - static_cast<int>(firstEntryIndex))]->Value;
				else if (selected == fallbackIndex)
					next = value;
				if (next != value)
				{
					value = next;
					changed = true;
				}
			}
		}
		mute.reset();

		if ((!pickable || options.ReadOnly) && WuiAccessibility::Get().Enabled())
		{
			WuiAccessNode node;
			node.Id = id;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "search-combo";
			node.Label = label;
			node.Value = selected >= 0 && selected < static_cast<int>(optionLabels.size())
				? optionLabels[static_cast<size_t>(selected)] : std::string();
			node.Tooltip = options.ReadOnly
				? Tr("wui.texture-picker.readonly", "Read-only: this reference cannot be changed here")
				: Tr("wui.texture-picker.no-pick", "This reference is shown as-is; picking is disabled");
			node.Rect = comboRect;
			node.Enabled = interactive;
			node.Interactive = false;
			node.Focused = ctx.Focus() == id;
			node.Visible = true;
			WuiAccessibility::Get().Register(node);
		}

		float chipCursor = comboRect.X + comboRect.W + (chips.empty() ? 0.0f : kSlotGap);
		for (const Chip& chip : chips)
		{
			const WuiRect chipRect { chipCursor, rect.Y + (rect.H - badgeHeight) * 0.5f,
				chip.Width, badgeHeight };
			const WuiColor tone = chip.Spec != nullptr ? ToneColor(fieldTheme, chip.Spec->Tone)
				: fieldTheme.TextMuted;
			Badge(ctx, chipRect, chip.Text, WuiColor { tone.R, tone.G, tone.B, badgeFillAlpha }, tone,
				fieldTheme, badgeFontSize, true, -1.0f);
			chipCursor += chip.Width + kBadgeGap;
		}

		if (showReveal)
		{
			const WuiRect revealRect { rect.X + groupWidth - kRevealWidth, rect.Y, kRevealWidth, rect.H };
			const std::string revealKey = options.IdPrefix.empty()
				? std::string() : options.IdPrefix + ".locate";
			const WuiId revealId = revealKey.empty() ? HashId("wui.texture-picker.locate")
				: HashId(revealKey.c_str());
			const std::string revealLabel = Tr("wui.texture-picker.reveal", "Locate");
			const std::string revealDoc = value.empty()
				? Tr("wui.texture-picker.reveal.none", "No texture reference to locate yet")
				: Tr("wui.texture-picker.reveal.tooltip",
					"Select this texture in the Content Browser and navigate to its folder. Image "
					"sources and .wtex texture assets both work.");
			const bool clicked = ButtonEx(ctx, revealId, revealRect, revealLabel, fieldTheme,
				interactive && !value.empty(), false, revealDoc);
			if (clicked && options.RevealRequested != nullptr)
				*options.RevealRequested = true;
		}

		if (WuiAccessibility::Get().Enabled() && !options.IdPrefix.empty())
		{
			const std::string stateKey = options.IdPrefix + ".state";
			WuiAccessNode node;
			node.Id = HashId(stateKey.c_str());
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Kind = "texture-ref";
			node.Label = label;
			node.Value = WuiTexturePickerStateToken(state);
			std::string doc = DisplayValue(value, options.ImportSourceName);
			for (const std::string& token : tokens)
			{
				if (!doc.empty())
					doc += " · ";
				doc += WuiTexturePickerBadgeText(token);
			}
			node.Tooltip = doc;
			node.Rect = { rect.X, rect.Y, groupWidth, rect.H };
			node.Enabled = interactive;
			node.Interactive = false;
			node.Visible = true;
			WuiAccessibility::Get().Register(node);
		}

		if (interactive && !options.DroppedValue.empty() && options.DroppedValue != value)
		{
			value = options.DroppedValue;
			changed = true;
		}
		if (interactive)
		{
			ctx.DropTarget(comboRect, "file:");
			std::string payload;
			if (ctx.AcceptDrop(&payload, "file:") && payload.rfind("file:", 0) == 0
				&& payload.size() > 5)
			{
				const std::string dropped = payload.substr(5);
				if (dropped != value)
				{
					value = dropped;
					changed = true;
				}
			}
		}
		return changed;
	}
}
