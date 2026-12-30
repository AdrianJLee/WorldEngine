#include "wldpch.h"
#include "WUI/Shell/SettingsUi.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/EditorPanel.h"
#include "World/Utils/Paths.h"
#include "World/Gameplay/Framework/InputMap.h"

#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiResetField.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace World::Editor
{
	namespace
	{
		using Settings::SettingApply;
		using Settings::SettingDescriptor;
		using Settings::SettingsRegistry;
		using Settings::SettingScope;
		using Settings::SettingType;

		constexpr float kLabelColumn = 290.0f;
		constexpr float kControlWidth = 180.0f;
		constexpr float kRowHeight = 30.0f;
		constexpr float kGroupHeaderHeight = 24.0f;
		constexpr float kToolbarHeight = 32.0f;

		std::string SettingKey(const SettingDescriptor& descriptor)
		{
			return "settings." + descriptor.Id;
		}

		Wui::WuiId SettingAccessId(const SettingDescriptor& descriptor)
		{
			return Wui::HashId(("settings." + descriptor.Id).c_str());
		}

		int OptionIndex(const SettingDescriptor& descriptor, const std::string& value)
		{
			for (size_t i = 0; i < descriptor.Options.size(); ++i)
				if (descriptor.Options[i].Value == value)
					return static_cast<int>(i);
			return 0;
		}

		const char* AccessKind(SettingType type)
		{
			switch (type)
			{
				case SettingType::Bool: return "checkbox";
				case SettingType::Int:
				case SettingType::Float: return "drag-number";
				case SettingType::Enum: return "combo";
				case SettingType::Path:
				case SettingType::Text:
				default: return "text-field";
			}
		}

		std::string AccessLabel(const Wui::LocalizedLabel& label)
		{
			if (label.Term.empty())
				return label.Text;
			return label.Text + " (" + label.Term + ")";
		}

		std::string ApplyBadgeText(SettingApply apply)
		{
			switch (apply)
			{
				case SettingApply::Restart: return Wui::Tr("settings.apply.restart", "Restart");
				case SettingApply::NextPlay: return Wui::Tr("settings.apply.next_play", "Next Play");
				case SettingApply::Immediate:
				default: return {};
			}
		}

		bool IsUiEntry(const SettingDescriptor& descriptor)
		{
			return descriptor.Id == "world.ui_entry" || descriptor.Id == "project.ui_entry";
		}

		const char* AssetExtensions(const SettingDescriptor& descriptor)
		{
			if (IsUiEntry(descriptor)) return ".wui|.ui.luau";
			if (descriptor.Id == "project.start_scene") return ".wlevel";
			if (descriptor.Id == "input.map_path") return ".weinput";
			if (descriptor.Id == "world.scripting.level_script") return ".luau|.lua";
			return nullptr;
		}

		bool CanResetScope(SettingScope scope, PanelHost* host)
		{
			return scope != SettingScope::World || !host || (!host->IsReadOnlyMode() && host->GetActiveScene());
		}

		bool ResetScope(SettingScope scope, std::string* error, SettingsPageState* state)
		{
			if (!CanResetScope(scope, state ? state->Host : nullptr)) return false;
			auto& registry = SettingsRegistry::Get();
			bool changed = false;
			for (const auto* row : registry.OfScope(scope))
			{
				if (!row->Reset || (row->IsDefault && row->IsDefault())) continue;
				if (scope == SettingScope::World && row->IsEnabled && !row->IsEnabled()) continue;
				std::string reason;
				if (!registry.Reset(row->Id, &reason))
				{
					if (error && !reason.empty()) *error = reason;
					continue;
				}
				changed = true;
				if (state && row->Apply == SettingApply::Restart) state->ChangedRestart = true;
			}
			return changed;
		}

		bool DrawSettingRow(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const SettingDescriptor& descriptor,
			float x, float y, float width, PanelHost* host, std::string* error, bool narrow = false)
		{
			const char* extensions = host ? AssetExtensions(descriptor) : nullptr;
			const bool uiEntry = extensions && IsUiEntry(descriptor);
			const std::string key = SettingKey(descriptor);
			const Wui::WuiId id = SettingAccessId(descriptor);
			const Wui::LocalizedLabel label = Wui::TrLabel(key, descriptor.Label);
			std::string tooltip = Wui::Tr(key + ".tooltip", descriptor.Tooltip);
			const std::string current = descriptor.Read ? descriptor.Read() : std::string();
			const bool isDefault = !descriptor.IsDefault || descriptor.IsDefault();
			const std::string badge = ApplyBadgeText(descriptor.Apply);
			const float badgeWidth = badge.empty() ? 0.0f : ctx.MeasureTextWidth(badge, 11.0f);
			const float badgeSpace = badge.empty() ? 0.0f : badgeWidth + theme.Pad;
			const float labelWidth = std::max(0.0f, narrow ? width - badgeSpace : kLabelColumn - theme.Pad);
			const float labelY = narrow ? y + 1.0f : y + 3.0f;
			const bool enabled = !descriptor.IsEnabled || descriptor.IsEnabled();
			const bool checkbox = enabled && !extensions && descriptor.Type == SettingType::Bool;
			const bool resettable = descriptor.Reset && descriptor.IsDefault;
			const float available = std::max(0.0f, width - (narrow ? 0.0f : kLabelColumn + badgeSpace));
			const float unitSpace = descriptor.Unit.empty() ? 0.0f
				: std::min(ctx.MeasureTextWidth(descriptor.Unit, 12.0f) + theme.PadSmall, available * 0.5f);
			const float controlWidth = std::min(kControlWidth + (resettable ? Wui::ResetFieldWidth : 0.0f),
				available - unitSpace);
			Wui::WuiRect outer { narrow ? x : x + kLabelColumn, narrow ? y + 22.0f : y, controlWidth, 22.0f };
			// The checkbox owns its caption, including on a narrow page.
			if (checkbox)
				outer = { x, labelY, narrow ? labelWidth : kLabelColumn + controlWidth, 20.0f };
			const auto layout = resettable ? Wui::SplitResetField(outer) : Wui::PropertyRowLayout { outer };
			const auto& controlRect = layout.Field;
			if (!enabled && !descriptor.DisabledReason.empty())
				tooltip += "\n" + (descriptor.Scope == SettingScope::World && host &&
					(host->IsReadOnlyMode() || !host->GetActiveScene())
					? Wui::Tr("settings.world.stop_first", "Stop Play or Simulate and open an editable level.")
					: Wui::Tr(key + ".disabled", descriptor.DisabledReason));

			Wui::Tooltip(ctx, { x, y, width, outer.Y + outer.H - y }, tooltip);

			if (!enabled && !extensions)
			{
				Wui::LabelWithTerm(ctx, { x, labelY }, label.Text, label.Term, theme.TextDisabled, 13.0f, theme,
					labelWidth);
				const auto value = descriptor.Unit.empty() ? current : current + " " + descriptor.Unit;
				const auto display = Wui::EllipsizeMiddleToWidth(ctx, value, controlRect.W, theme.FontSizeBody);
				Wui::Label(ctx, { controlRect.X, controlRect.Y + (controlRect.H - theme.FontSizeBody) * .5f },
					display, theme.TextDisabled, theme.FontSizeBody);
				Wui::Tooltip(ctx, controlRect, display == value ? tooltip : value + "\n" + tooltip);
				Wui::WuiAccessNode disabledNode;
				disabledNode.Id = id;
				disabledNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				disabledNode.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
				disabledNode.Kind = AccessKind(descriptor.Type);
				disabledNode.Label = AccessLabel(label);
				disabledNode.Value = current;
				disabledNode.Rect = controlRect;
				disabledNode.Tooltip = tooltip;
				disabledNode.Enabled = false;
				disabledNode.Interactive = false;
				disabledNode.Visible = true;
				Wui::WuiAccessibility::Get().Register(disabledNode);
				return false;
			}

			bool changed = false;
			bool referenceWritten = false;
			const auto write = [&](const std::string& value) {
				std::string writeError;
				if (SettingsRegistry::Get().Set(descriptor.Id, value, &writeError)) return true;
				if (error) *error = writeError;
				if (extensions && !writeError.empty()) host->Notify(writeError);
				return false;
			};
			std::string newValue = current;
			Wui::WuiRect assetRect = controlRect;
			if (extensions)
			{
				Wui::LabelWithTerm(ctx, { x, labelY }, label.Text, label.Term,
					enabled ? theme.Text : theme.TextDisabled, 13.0f, theme, labelWidth);
				AssetFieldOptions options;
				options.Extensions = extensions;
				options.AllowEngine = false;
				options.AllowClear = uiEntry || descriptor.Id == "world.scripting.level_script";
				options.Enabled = enabled;
				options.Tooltip = tooltip;
				options.Owner = key + "/" + Paths::AssetRoot().generic_u8string();
				if (descriptor.Id == "world.scripting.level_script")
					options.AcceptPath = [](const std::string& path) {
						// A .ui.luau document describes a layout, not a level script.
						if (path.size() < 8) return true;
						auto suffix = path.substr(path.size() - 8);
						std::transform(suffix.begin(), suffix.end(), suffix.begin(),
							[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						return suffix != ".ui.luau";
					};
				// Reject invalid layouts before the picker records recent usage.
				options.ValidateCommit = [&](const std::string& path) {
					if (descriptor.Id == "input.map_path")
					{
						Gameplay::InputMap map;
						std::string reason;
						if (!Gameplay::InputMap::Load(Paths::AssetRoot() / std::filesystem::u8path(path), &map, &reason))
						{
							host->Notify(reason.empty() ? Wui::Tr("settings.input.map_path.invalid", "Could not load this input map.") : reason);
							return false;
						}
					}
					referenceWritten = write(path);
					return referenceWritten;
				};
				if (descriptor.Scope == SettingScope::World)
					options.Owner += "/" + std::to_string(reinterpret_cast<uintptr_t>(host->GetActiveScene().get()));
				std::string asset = current;
				std::string assetLabel = AccessLabel(label);
				if (uiEntry)
				{
					// Only persisted modes belong to the enum. Picking a document
					// below switches mode atomically, so cancel never clears an entry.
					const bool document = !current.empty() && current != "script";
					std::vector<std::string> modes;
					for (const auto& option : descriptor.Options) modes.push_back(option.Label);
					if (document) modes.push_back(Wui::Tr("settings.ui_entry.document", "UI document"));
					int mode = document ? static_cast<int>(modes.size()) - 1 : OptionIndex(descriptor, current);
					if (enabled)
					{
						if (Wui::Combo(ctx, Wui::HashId((key + ".mode").c_str()), controlRect, label.Text, modes, mode, theme)
							&& mode >= 0 && static_cast<size_t>(mode) < descriptor.Options.size())
						{
							newValue = descriptor.Options[static_cast<size_t>(mode)].Value;
							changed = newValue != current;
						}
					}
					else if (mode >= 0 && static_cast<size_t>(mode) < modes.size())
						Wui::Label(ctx, { controlRect.X, controlRect.Y + 4.0f },
							Wui::EllipsizeMiddleToWidth(ctx, modes[mode], controlRect.W, theme.FontSizeBody),
							theme.TextDisabled, theme.FontSizeBody);
					options.Owner += document ? "/document" : "/" + current;
					options.Enabled = enabled && !changed;
					if (!document) asset.clear();
					// The mode and document share one setting. Only the mode line owns the reset.
					assetRect = outer;
					assetRect.Y += kRowHeight;
					assetLabel = Wui::Tr("settings.ui_entry.document", "UI document");
					options.EmptyLabel = Wui::Tr("settings.ui_entry.choose", "Choose a UI document");
					if (!narrow)
						Wui::Label(ctx, { x, labelY + kRowHeight }, assetLabel, theme.TextMuted, theme.FontSizeBody);
				}
				if (AssetReferenceField(ctx, id, assetRect, assetLabel, asset, options, *host) && options.Enabled)
				{
					newValue = asset;
					changed = newValue != current;
				}
			}
			else switch (descriptor.Type)
			{
				case SettingType::Bool:
				{
					bool value = current == "true";
					if (Wui::Checkbox(ctx, id, controlRect, label.Text, label.Term, value, theme))
					{
						newValue = value ? "true" : "false";
						changed = true;
					}
					break;
				}
				case SettingType::Enum:
				{
					Wui::LabelWithTerm(ctx, { x, labelY }, label.Text, label.Term, theme.Text, 13.0f, theme,
						labelWidth);
					std::vector<std::string> options;
					options.reserve(descriptor.Options.size());
					for (const Settings::SettingOption& option : descriptor.Options)
						options.push_back(Wui::Tr(key + ".option." + option.Value, option.Label));
					int selected = OptionIndex(descriptor, current);
					const bool picked = descriptor.Searchable
						? Wui::SearchableCombo(ctx, id, controlRect, label.Text, options, selected, theme)
						: Wui::Combo(ctx, id, controlRect, label.Text, options, selected, theme);
					if (picked && selected >= 0 && selected < static_cast<int>(descriptor.Options.size()))
					{
						newValue = descriptor.Options[static_cast<size_t>(selected)].Value;
						changed = true;
					}
					break;
				}
				case SettingType::Int:
				{
					Wui::LabelWithTerm(ctx, { x, labelY }, label.Text, label.Term, theme.Text, 13.0f, theme,
						labelWidth);
					int64_t value = std::atoll(current.c_str());
					const int64_t minValue = static_cast<int64_t>(descriptor.Min);
					const int64_t maxValue = static_cast<int64_t>(descriptor.Max > descriptor.Min ? descriptor.Max : 2147483647.0);
					if (Wui::DragInt(ctx, id, controlRect, value, minValue, maxValue, theme))
					{
						newValue = std::to_string(value);
						changed = true;
					}
					break;
				}
				case SettingType::Float:
				{
					Wui::LabelWithTerm(ctx, { x, labelY }, label.Text, label.Term, theme.Text, 13.0f, theme,
						labelWidth);
					float value = static_cast<float>(std::atof(current.c_str()));
					const float speed = static_cast<float>(descriptor.Step > 0.0 ? descriptor.Step : 0.01);
					const float minValue = static_cast<float>(descriptor.Min);
					const float maxValue = static_cast<float>(descriptor.Max > descriptor.Min ? descriptor.Max : 1.0e9);
					if (Wui::DragFloat(ctx, id, controlRect, value, speed, minValue, maxValue, theme))
					{
						char buffer[32] = {};
						std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(value));
						newValue = buffer;
						changed = true;
					}
					break;
				}
				case SettingType::Path:
				case SettingType::Text:
				default:
				{
					Wui::LabelWithTerm(ctx, { x, labelY }, label.Text, label.Term, theme.Text, 13.0f, theme,
						labelWidth);
					std::string& buffer = ctx.Persist<std::string>(
						Wui::HashId((key + ".buffer").c_str()), current);
					if (ctx.Focus() != id && buffer != current)
						buffer = current;
					if (Wui::TextField(ctx, id, controlRect, buffer, theme))
					{
						newValue = buffer;
						changed = true;
					}
					break;
				}
			}

			if (changed && !referenceWritten)
				changed = write(newValue);

			if (unitSpace > theme.PadSmall)
				Wui::Label(ctx, { outer.X + outer.W + theme.PadSmall, outer.Y + 4.0f },
					Wui::EllipsizeMiddleToWidth(ctx, descriptor.Unit, unitSpace - theme.PadSmall, 12.0f),
					theme.TextMuted, 12.0f);

			if (enabled && resettable)
			{
				const bool modified = !isDefault && CanResetScope(descriptor.Scope, host);
				const auto resetLabel = Wui::Tr("settings.reset_row", "Reset") + "  " + label.Text;
				if (Wui::ResetFieldEnd(ctx, Wui::HashId((key + ".reset").c_str()), layout.Reset,
					modified, enabled, theme, resetLabel, resetLabel, !checkbox))
				{
					std::string resetError;
					changed = SettingsRegistry::Get().Reset(descriptor.Id, &resetError);
					if (changed) Wui::DiscardResetDraft(ctx, id);
					if (!changed)
					{
						if (error) *error = resetError;
					}
					else if (!extensions && descriptor.Read &&
						(descriptor.Type == SettingType::Path || descriptor.Type == SettingType::Text))
						ctx.Persist<std::string>(Wui::HashId((key + ".buffer").c_str()), current) = descriptor.Read();
				}
			}

			if (!badge.empty())
			{
				Wui::Label(ctx, { x + width - badgeWidth, y + 5.0f }, badge, theme.Warning, 11.0f);
			}

			const std::string finalValue = descriptor.Read ? descriptor.Read() : current;
			const Wui::WuiAccessNode* live = Wui::WuiAccessibility::Get().Find(id);
			if (extensions)
			{
				// Keep the reference widget's geometry and kind while exposing
				// the accepted registry value (including the "script" sentinel).
				if (live)
				{
					auto node = *live;
					node.Value = finalValue;
					node.Label = AccessLabel(label);
					node.Tooltip = tooltip;
					Wui::WuiAccessibility::Get().Register(node);
				}
				return changed;
			}
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = (descriptor.Type == SettingType::Enum && descriptor.Searchable)
				? "search-combo" : AccessKind(descriptor.Type);
			node.Label = AccessLabel(label);
			if (changed || finalValue != current || !live)
				node.Value = finalValue;
			else if (ctx.Focus() == id && (descriptor.Type == SettingType::Text || descriptor.Type == SettingType::Path))
				node.Value = live->Value;
			else
				node.Value = finalValue;
			node.Rect = controlRect;
			node.Tooltip = tooltip;
			node.Enabled = true;
			node.Interactive = true;
			node.Focused = ctx.Focus() == id;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			return changed;
		}
	}

	bool DrawSettingsPage(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme,
		SettingScope scope, const std::vector<std::string>& groups, SettingsPageState& state)
	{
		SettingsRegistry& registry = SettingsRegistry::Get();
		state.ChangedRestart = false;
		bool changed = false;
		std::string error;

		const bool narrowToolbar = rect.W < 560.0f;
		const bool narrowRows = rect.W < (kLabelColumn + kControlWidth + 80.0f);
		const auto heightOf = [&](const SettingDescriptor& row) {
			return (narrowRows ? 52.0f : kRowHeight) + (state.Host && IsUiEntry(row) ? kRowHeight : 0.0f);
		};
		const float toolbarHeight = narrowToolbar ? kToolbarHeight * 2.0f : kToolbarHeight;
		const float toolbarY = rect.Y;
		const float secondRowY = toolbarY + kToolbarHeight;
		const float searchWidth = narrowToolbar ? rect.W : 220.0f;
		Wui::TextFieldA11y searchA11y;
		searchA11y.Label = Wui::Tr("settings.search.a11y", "Search settings");
		searchA11y.Placeholder = Wui::Tr("settings.search.hint", "Search settings…");
		if (Wui::TextField(ctx, Wui::HashId("settings.search"), { rect.X, toolbarY, searchWidth, 24.0f },
			state.Search, theme, nullptr, &searchA11y))
			state.ScrollY = 0.0f;
		if (state.Search.empty())
		{
			Wui::Label(ctx, { rect.X + 8.0f, toolbarY + 5.0f },
				Wui::Tr("settings.search.hint", "Search settings…"), theme.TextDisabled, 12.0f);
		}
		{
			bool onlyModified = state.OnlyModified;
			const Wui::LocalizedLabel onlyModifiedLabel = Wui::TrLabel("settings.only_modified", "Only Modified");
			const Wui::WuiRect checkboxRect = narrowToolbar
				? Wui::WuiRect { rect.X, secondRowY + 2.0f, 190.0f, 20.0f }
				: Wui::WuiRect { rect.X + 232.0f, toolbarY + 2.0f, 190.0f, 20.0f };
			if (Wui::Checkbox(ctx, Wui::HashId("settings.only_modified"), checkboxRect,
				onlyModifiedLabel.Text, onlyModifiedLabel.Term, onlyModified, theme))
				state.OnlyModified = onlyModified;
		}
		{
			const float resetWidth = 160.0f;
			const Wui::WuiRect resetRect { rect.X + rect.W - resetWidth,
				narrowToolbar ? secondRowY : toolbarY, resetWidth, 24.0f };
			const bool canReset = CanResetScope(scope, state.Host);
			const bool enabled = canReset && registry.HasModified(scope);
			if (Wui::ButtonEx(ctx, Wui::HashId("settings.reset_scope"), resetRect,
				Wui::Tr("settings.reset", "Restore Defaults"), theme, enabled, false, canReset ? std::string() :
					Wui::Tr("settings.world.stop_first", "Stop Play or Simulate and open an editable level.")))
			{
				changed = ResetScope(scope, &error, &state);
				if (!error.empty())
					Wui::Label(ctx, { rect.X, rect.Y + rect.H - 16.0f }, error, theme.Danger, 12.0f);
			}
		}

		const std::vector<const SettingDescriptor*> filtered = registry.Search(scope, state.Search, state.OnlyModified);
		std::vector<const SettingDescriptor*> rows;
		for (const std::string& group : groups)
			for (const SettingDescriptor* descriptor : filtered)
				if (descriptor->Group == group)
					rows.push_back(descriptor);

		const Wui::WuiRect content { rect.X, rect.Y + toolbarHeight, rect.W, rect.H - toolbarHeight };
		float contentHeight = 8.0f;
		for (const std::string& group : groups)
		{
			float groupHeight = 0.0f;
			for (const SettingDescriptor* descriptor : rows)
				if (descriptor->Group == group)
					groupHeight += heightOf(*descriptor);
			if (groupHeight > 0.0f)
				contentHeight += kGroupHeaderHeight + groupHeight + 6.0f;
		}

		Wui::BeginScrollArea(ctx, content, contentHeight, state.ScrollY, theme);
		float y = content.Y + 4.0f - state.ScrollY;
		for (const std::string& group : groups)
		{
			std::vector<const SettingDescriptor*> groupRows;
			for (const SettingDescriptor* descriptor : rows)
				if (descriptor->Group == group)
					groupRows.push_back(descriptor);
			if (groupRows.empty())
				continue;
			const Wui::LocalizedLabel header = Wui::TrLabel("settings.group." + group, group);
			Wui::LabelWithTerm(ctx, { rect.X, y }, header.Text, header.Term, theme.TextMuted, 12.0f, theme,
				kLabelColumn);
			y += kGroupHeaderHeight;
			for (const SettingDescriptor* descriptor : groupRows)
			{
				const float rowHeight = heightOf(*descriptor);
				const bool rowVisible = (y + rowHeight > content.Y) && (y < content.Y + content.H);
				if (rowVisible && DrawSettingRow(ctx, theme, *descriptor, rect.X, y, rect.W, state.Host, &error, narrowRows))
				{
					changed = true;
					state.ChangedRestart |= descriptor->Apply == SettingApply::Restart;
				}
				y += rowHeight;
			}
			y += 6.0f;
		}
		Wui::EndScrollArea(ctx);

		if (rows.empty())
		{
			const std::string message = state.Search.empty() && !state.OnlyModified
				? Wui::Tr("settings.empty", "No settings in this category yet.")
				: Wui::Tr("settings.empty.filtered", "No settings match the current filter.");
			const float textWidth = ctx.MeasureTextWidth(message, 13.0f);
			Wui::Label(ctx, { content.X + (content.W - textWidth) * 0.5f, content.Y + 24.0f },
				message, theme.TextMuted, 13.0f);
		}
		return changed;
	}

	bool SettingsScopeModified(SettingScope scope)
	{
		return SettingsRegistry::Get().HasModified(scope);
	}

	bool ResetSettingsScope(SettingScope scope, std::string* error)
	{
		return ResetScope(scope, error, nullptr);
	}
}
