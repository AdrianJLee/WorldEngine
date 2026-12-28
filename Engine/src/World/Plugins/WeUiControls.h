#pragma once
#include <cstddef>
#include <cstdint>

namespace World::Plugins
{
	// Optional export, negotiated independently of WeHostApi. The host owns
	// input, focus, layout and accessibility. All pointers are call-scoped.
	inline constexpr char WE_UI_CONTROLS_EXPORT[] = "world.ui.controls";
	inline constexpr uint32_t WE_UI_CONTROLS_VERSION = 1;
	struct WeUiControlFrame
	{
		uint32_t Size = sizeof(WeUiControlFrame);
		uint32_t Version = WE_UI_CONTROLS_VERSION;
		const char* Id = nullptr;
		const char* Label = nullptr;
		const char* Value = nullptr;
		const char* State = nullptr;
		float Width = 0, Height = 0;
		uint32_t Disabled = 0, Focused = 0;
	};
	// Coordinates and radius are fractions of the content box. Colours use
	// the same straight RGBA as WUI. Nothing can extend the hit area.
	struct WeUiControlRect
	{
		float X = 0, Y = 0, W = 1, H = 1, Radius = 0;
		float R = 1, G = 1, B = 1, A = 1;
	};
	using WeUiDecorateFn = uint32_t (*)(const WeUiControlFrame*, WeUiControlRect*, uint32_t capacity);
	struct WeUiControlDesc
	{
		uint32_t Size = sizeof(WeUiControlDesc);
		uint32_t Version = WE_UI_CONTROLS_VERSION;
		const char* Type = nullptr; // <plugin id>.<local type>
		const char* Base = nullptr; // Button, Label or Panel
		const char* Description = nullptr;
		WeUiDecorateFn Decorate = nullptr;
	};
	using WeUiControlsFn = const WeUiControlDesc* (*)(uint32_t version, uint32_t* count);
	static_assert(sizeof(WeUiControlFrame) == 56 && offsetof(WeUiControlFrame, Size) == 0 &&
		offsetof(WeUiControlFrame, Version) == 4 && offsetof(WeUiControlFrame, Id) == 8 &&
		offsetof(WeUiControlFrame, Label) == 16 && offsetof(WeUiControlFrame, Value) == 24 &&
		offsetof(WeUiControlFrame, State) == 32 && offsetof(WeUiControlFrame, Width) == 40 &&
		offsetof(WeUiControlFrame, Height) == 44 && offsetof(WeUiControlFrame, Disabled) == 48 &&
		offsetof(WeUiControlFrame, Focused) == 52);
	static_assert(sizeof(WeUiControlRect) == 36 && offsetof(WeUiControlRect, X) == 0 &&
		offsetof(WeUiControlRect, Y) == 4 && offsetof(WeUiControlRect, W) == 8 &&
		offsetof(WeUiControlRect, H) == 12 && offsetof(WeUiControlRect, Radius) == 16 &&
		offsetof(WeUiControlRect, R) == 20 && offsetof(WeUiControlRect, G) == 24 &&
		offsetof(WeUiControlRect, B) == 28 && offsetof(WeUiControlRect, A) == 32);
	static_assert(sizeof(WeUiControlDesc) == 40 && offsetof(WeUiControlDesc, Size) == 0 &&
		offsetof(WeUiControlDesc, Version) == 4 && offsetof(WeUiControlDesc, Type) == 8 &&
		offsetof(WeUiControlDesc, Base) == 16 && offsetof(WeUiControlDesc, Description) == 24 &&
		offsetof(WeUiControlDesc, Decorate) == 32);
}
