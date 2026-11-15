#pragma once

#include "World/Core/Export.h"
#include "World/WUI/WuiCore.h"

#include <cstdint>
#include <string>
#include <vector>

namespace World::Wui
{
	struct WuiContext;
	struct WuiTheme;
	struct WuiRect;

	//
	//
	struct WuiTexturePickerEntry
	{
		std::string Value;
		std::string Label;
		std::string Badges;
	};

	enum class WuiTexturePickerState : uint8_t
	{
		Auto = 0,
		Empty,
		Set,
		Missing,
		MissingSource,
		Stale,
		Unbaked,
		Legacy,
		Container,
	};

	WLD_API const char* WuiTexturePickerStateToken(WuiTexturePickerState state);
	WLD_API WuiTexturePickerState WuiTexturePickerDeriveState(const std::string& value,
		const std::string& badges);
	WLD_API std::string WuiTexturePickerBadgeText(const std::string& token);

	struct WuiTexturePickerOptions
	{
		// ---- Content ----
		std::string Label;
		std::string IdPrefix;
		std::string ImportSourceName;
		std::vector<WuiTexturePickerEntry> Entries;
		std::string Badges;
		std::string NoneLabel;
		std::string DroppedValue;

		// ---- Behavior ----
		bool AllowClear = true;
		bool AllowReveal = true;
		bool AllowPick = true;
		bool ReadOnly = false;
		WuiTexturePickerState State = WuiTexturePickerState::Auto;

		float BadgeFontSize = 11.0f;
		float BadgeFillAlpha = 0.22f;

		bool* RevealRequested = nullptr;
	};

	//
	WLD_API bool WuiTexturePicker(WuiContext& ctx, WuiId id, const WuiRect& rect, std::string& value,
		const WuiTexturePickerOptions& options, const WuiTheme& theme);
}
