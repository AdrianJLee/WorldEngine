#pragma once

#include "World/UI/UiDocument.h"

namespace World::UI
{
	class UiScreen;

	// Existing layout fields are the base. Only explicit deviations are stored
	// in Props; each one has its own merge/undo key in both source formats.
	WLD_API bool IsUiResponsiveMetadata(std::string_view name);
	WLD_API UiViewport ComputeUiViewport(const UiDocument& page, const UiSurface& surface);
	WLD_API std::string UiResponsiveValue(const UiNode& node, std::string_view field, bool compact,
		std::string_view fallback = {});
	WLD_API void SetUiResponsiveValue(UiNode& node, std::string_view field, bool compact, const std::string& value);
	WLD_API bool ResetUiResponsiveValue(UiNode& node, std::string_view field, bool compact);
	WLD_API UiLayoutSpec UiResponsiveLayout(const UiNode& node, bool compact);
	WLD_API bool MoveUiResponsiveItem(UiNode& parent, std::string_view movingId, std::string_view beforeId,
		bool compact, std::string* error = nullptr);
	WLD_API bool WrapUiResponsiveItems(UiDocument& page, const std::vector<std::string>& selected,
		const UiScreen& screen, UiLayoutKind kind, std::string& groupId, std::string* error = nullptr);

	// Internal World implementation; renderer and authoring use UiScreen geometry.
	bool HasUiResponsiveRules(const UiDocument& page);
	bool ValidateUiResponsiveRules(const UiDocument& page, std::string* error);
	void ArrangeUiResponsive(UiScreen& screen);
}
