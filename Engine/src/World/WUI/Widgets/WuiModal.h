#pragma once


#include "World/WUI/WuiWidgets.h"

#include <cstddef>
#include <string>

namespace World::Wui
{
	WLD_API void BeginModalInputBlock(WuiContext& ctx);
	WLD_API void EndModalInputBlock(WuiContext& ctx);

	struct ModalFrameDesc
	{
		WuiId Id = 0;
		std::string Title;
		glm::vec2 Size { 420.0f, 320.0f };
		float TitleHeight = 34.0f;
	};
	WLD_API bool BeginModalFrame(WuiContext& ctx, const ModalFrameDesc& desc, WuiRect* frameRect,
		bool* escapePressed, const WuiTheme& theme);
	WLD_API void EndModalFrame(WuiContext& ctx);

	enum class ModalResult
	{
		None = 0,
		Confirm,
		Cancel,
	};
	inline constexpr float ModalFooterPadding = 16.0f;
	inline constexpr float ModalFooterHeight = 30.0f;
	WLD_API ModalResult ModalFooter(WuiContext& ctx, const WuiRect& frameRect, const std::string& confirmLabel,
		const std::string& cancelLabel, WuiId confirmId, WuiId cancelId, bool confirmEnabled,
		const WuiTheme& theme);

	struct ModalButtonDesc
	{
		std::string Label;
		WuiId Id = 0;
		bool Enabled = true;
		float Width = 0.0f;
	};
	WLD_API int ModalButtons(WuiContext& ctx, const WuiRect& frameRect, const ModalButtonDesc* buttons,
		std::size_t count, const WuiTheme& theme);
}
