#pragma once

#include "World/Core/Export.h"
#include "World/Script/Tooling/LuauCompletion.h"
#include "World/WUI/WuiContext.h"
#include "World/WUI/WuiTextBuffer.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace World::Wui
{
	enum class WuiCodeTokenKind : uint8_t
	{
		Default,
		Keyword,
		String,
		Comment,
		Number,
		Global,
		Operator,
		Type,
		Function,
		Field,
		Annotation,
		Constant,   // true / false / nil
		Self,       // self
		Parameter,
		Punctuation,
		EngineType,
	};

	struct WuiCodeToken
	{
		uint32_t StartByte = 0;
		uint32_t EndByte = 0;
		WuiCodeTokenKind Kind = WuiCodeTokenKind::Default;
	};

	constexpr float kCodeEditorZoomMin = 0.5f;
	constexpr float kCodeEditorZoomMax = 3.0f;
	constexpr float kCodeEditorZoomStep = 0.05f;

	struct WuiCodeFindOptions
	{
		bool CaseSensitive = false;
		bool WholeWord = false;
	};

	struct WuiCodeFindMatch
	{
		size_t Start = 0;
		size_t End = 0;
	};

	WLD_API std::vector<WuiCodeFindMatch> FindCodeMatches(std::string_view text, std::string_view needle,
		const WuiCodeFindOptions& options);
	WLD_API int NextCodeMatchIndex(const std::vector<WuiCodeFindMatch>& matches, size_t fromOffset);
	WLD_API int PrevCodeMatchIndex(const std::vector<WuiCodeFindMatch>& matches, size_t fromOffset);

	struct WuiCodeEditorOptions
	{
		float FontSize = 14.0f;
		float LineHeight = 20.0f;
		float GutterWidth = 0.0f;
		bool ReadOnly = false;
		float UiZoom = 1.0f;
		std::function<void(std::string_view line, std::vector<WuiCodeToken>& out)> Highlight;
		std::function<bool(std::string& out)> GetClipboard;
		std::function<bool(std::string_view text)> SetClipboard;
		std::function<void(std::string_view linePrefix,
			std::vector<World::LuauCompletionItem>& out)> Completion;
		std::string CompletionIdPrefix = "editor.suggest";
		std::function<bool(std::string_view linePrefix, std::string_view word,
			World::LuauCompletionItem& out)> Hover;
		int ErrorLine = -1;
		std::function<void(WuiContext&, int line, const WuiRect& lineRect, float textEndX)> LineDecorator;
	};

	struct WuiCodeEditorResult
	{
		bool Changed = false;
		bool SaveRequested = false;
		bool ZoomChanged = false;
		float UiZoom = 1.0f;
		float ScrollX = 0.0f;
	};

	WLD_API WuiCodeEditorResult CodeEditor(WuiContext& ctx, WuiId id, const WuiRect& rect,
		WuiTextBuffer& buffer, const WuiCodeEditorOptions& options);
}
