#include "wldpch.h"
#include "World/WUI/WuiCodeEditor.h"

#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiWidgets.h"

#include <algorithm>
#include <cmath>

namespace World::Wui
{
namespace WuiCodeEditorDetail {}
using namespace WuiCodeEditorDetail;
	namespace WuiCodeEditorDetail
	{
		constexpr float kScrollbarWidth = 10.0f;
		constexpr float kGutterPaddingLeft = 6.0f;
		constexpr float kGutterPaddingRight = 8.0f;
		constexpr float kThumbMinHeight = 24.0f;
		constexpr float kThumbMinWidth = 24.0f;
		constexpr float kCaretScrollMarginChars = 2.0f;

		const WuiColor kBackground { 0.10f, 0.105f, 0.11f, 1.0f };
		const WuiColor kGutterBackground { 0.13f, 0.135f, 0.14f, 1.0f };
		const WuiColor kGutterText { 0.44f, 0.46f, 0.50f, 1.0f };
		const WuiColor kGutterTextCurrent { 0.78f, 0.81f, 0.85f, 1.0f };
		const WuiColor kCurrentLine { 1.0f, 1.0f, 1.0f, 0.05f };
		const WuiColor kCaretColor { 0.90f, 0.92f, 0.95f, 1.0f };
		const WuiColor kScrollbarTrack { 0.15f, 0.155f, 0.16f, 1.0f };
		const WuiColor kScrollbarThumb { 0.33f, 0.35f, 0.38f, 1.0f };
		const WuiColor kSuggestBackground { 0.145f, 0.152f, 0.165f, 0.985f };
		const WuiColor kSuggestBorder { 0.30f, 0.32f, 0.36f, 1.0f };
		const WuiColor kSuggestSelected { 0.20f, 0.30f, 0.46f, 1.0f };
		const WuiColor kSuggestName { 0.86f, 0.89f, 0.93f, 1.0f };
		const WuiColor kSuggestType { 0.31f, 0.79f, 0.69f, 1.0f };
		const WuiColor kSuggestDoc { 0.66f, 0.69f, 0.74f, 1.0f };
		const WuiColor kFindBarBackground { 0.135f, 0.142f, 0.152f, 0.995f };
		const WuiColor kFindBarButton { 0.19f, 0.20f, 0.22f, 1.0f };
		const WuiColor kFindBarButtonHover { 0.26f, 0.28f, 0.31f, 1.0f };
		const WuiColor kFindBarButtonActive { 0.20f, 0.34f, 0.52f, 1.0f };
		const WuiColor kFindBarText { 0.80f, 0.83f, 0.87f, 1.0f };
		const WuiColor kFindBarTextActive { 0.92f, 0.95f, 0.99f, 1.0f };
		const WuiColor kFindBarNoMatch { 0.92f, 0.55f, 0.50f, 1.0f };
		const WuiColor kFindBarPlaceholder { 0.52f, 0.55f, 0.60f, 1.0f };
		constexpr float kFindBarRowHeight = 22.0f;
		constexpr float kFindBarPad = 4.0f;
		constexpr float kFindBarGap = 3.0f;
		constexpr float kFindBarFontSize = 13.0f;
		const WuiColor kOccurrenceStrong { 0.26f, 0.42f, 0.62f, 0.65f };
		const WuiColor kOccurrenceWeak { 0.34f, 0.37f, 0.42f, 0.32f };
		const WuiColor kTokenColors[16] = {
			{ 0.83f, 0.83f, 0.83f, 1.0f },
			{ 0.34f, 0.61f, 0.84f, 1.0f },   // Keyword
			{ 0.81f, 0.57f, 0.47f, 1.0f },   // String
			{ 0.42f, 0.60f, 0.33f, 1.0f },   // Comment
			{ 0.71f, 0.81f, 0.66f, 1.0f },   // Number
			{ 0.61f, 0.86f, 1.00f, 1.0f },   // Global
			{ 0.83f, 0.83f, 0.83f, 1.0f },   // Operator
			{ 0.31f, 0.79f, 0.69f, 1.0f },
			{ 0.86f, 0.86f, 0.67f, 1.0f },
			{ 0.67f, 0.84f, 0.94f, 1.0f },
			{ 0.77f, 0.53f, 0.75f, 1.0f },
			{ 0.34f, 0.71f, 0.76f, 1.0f },   // Constant(true/false/nil)
			{ 0.77f, 0.53f, 0.75f, 1.0f },   // Self(self)
			{ 0.67f, 0.84f, 0.94f, 1.0f },   // Parameter
			{ 0.63f, 0.66f, 0.70f, 1.0f },   // Punctuation
			{ 0.70f, 0.62f, 0.95f, 1.0f },
		};

		constexpr int kSuggestMaxRows = 12;
		constexpr float kSuggestRowHeight = 22.0f;
		constexpr float kSuggestWidth = 320.0f;
		constexpr float kSuggestFontSize = 13.0f;
		constexpr float kSuggestDocFontSize = 12.0f;
float ClampZoom(float zoom);

float FindBarHeight(bool visible, bool replaceMode, bool readOnly);


		struct WuiCodeEditorState
		{
			float ScrollY = 0.0f;
			float ScrollX = 0.0f;
			bool DraggingHThumb = false;
			float HThumbGrabOffset = 0.0f;
			float MaxLineWidth = 0.0f;
			uint64_t MaxLineWidthRevision = 0;
			float MaxLineWidthFontSize = 0.0f;
			float MaxLineWidthDigit = 0.0f;
			bool MaxLineWidthValid = false;
			bool MouseSelecting = false;
			bool DraggingThumb = false;
			float ThumbGrabOffset = 0.0f;
			bool FollowCaret = true;
			bool PopupVisible = false;
			std::size_t ReplaceStart = 0;
			std::size_t CaretAtOpen = 0;
			std::vector<World::LuauCompletionItem> PopupItems;
			std::string PopupLinePrefix;
			float PopupAnchorX = 0.0f;
			float PopupAnchorY = 0.0f;
			int PopupSelected = 0;
			int PopupScroll = 0;
			bool PopupAcceptEnter = false;
			bool PopupVisibleLastFrame = false;
			WuiRect PopupBounds {};
			bool HoverVisible = false;
			uint64_t HoverSinceFrame = 0;
			std::size_t HoverWordStart = 0;
			std::size_t HoverWordEnd = 0;
			glm::vec2 HoverMousePos { 0, 0 };
			std::string HoverName;
			std::string HoverType;
			std::string HoverDoc;
			std::vector<std::size_t> SnippetRanges;
			std::size_t SnippetIndex = 0;
			float UiZoom = 1.0f;
			bool ZoomSeeded = false;
			bool FindVisible = false;
			bool FindReplaceMode = false;
			std::string FindQuery;
			std::string FindReplaceQuery;
			std::vector<WuiCodeFindMatch> FindMatches;
			std::string FindScannedQuery;
			bool FindScannedCase = false;
			bool FindScannedWord = false;
			uint64_t FindScannedRevision = 0;
			bool FindScanned = false;
			int FindCurrent = -1;
			size_t FindAnchor = 0;
			int LastSelectionStart = -1;
			int LastSelectionEnd = -1;
			std::vector<WuiCodeFindMatch> OccurrenceMatches;
			std::string OccurrenceWord;
			size_t OccurrenceWordStart = 0;
			size_t OccurrenceWordEnd = 0;
			std::string OccurrenceScannedWord;
			uint64_t OccurrenceScannedRevision = 0;
			bool OccurrenceScannedCase = false;
			bool OccurrenceScanned = false;
		};
size_t CodepointLength(unsigned char lead);

uint32_t DecodeCodepoint(std::string_view text, size_t offset, size_t& length);

void EncodeUtf8(std::string& out, uint32_t codepoint);

bool IsWordCodepoint(uint32_t codepoint);

bool IsIdentByte(char c);

bool IsBlankByte(char c);

bool IsAnnotationContextBody(std::string_view body);

bool InsertAsCall(const World::LuauCompletionItem& item);

std::string CompletionInsertName(std::string name);

std::string TruncateBytes(const std::string& text, std::size_t maxBytes);

size_t OffsetAtX(const WuiContext& ctx, std::string_view line, float x, float fontSize);

void SelectWordAt(WuiTextBuffer& buffer, const std::string& text, size_t offset);

std::string_view LineView(const WuiTextBuffer& buffer, int line, size_t& lineStart);

std::size_t CompletionReplaceStart(std::string_view text, std::size_t caret);

std::size_t PrevBoundary(std::string_view text, std::size_t offset);

std::string EllipsizeToWidth(const WuiContext& ctx, std::string_view text, float maxWidth, float fontSize);

std::vector<std::string> WrapToWidth(const WuiContext& ctx, std::string_view text, float maxWidth, float fontSize, size_t maxLines);

char FoldAsciiChar(char c);

bool MatchAt(std::string_view text, size_t at, std::string_view needle, bool caseSensitive);

bool WholeWordAt(std::string_view text, size_t start, size_t end);

void WordAtOffset(std::string_view text, size_t offset, size_t& wordStart, size_t& wordEnd);

bool IsIdentifierRange(std::string_view text, size_t start, size_t end);

	}
std::vector<WuiCodeFindMatch> FindCodeMatches(std::string_view text, std::string_view needle, const WuiCodeFindOptions& options);

int NextCodeMatchIndex(const std::vector<WuiCodeFindMatch>& matches, size_t fromOffset);

int PrevCodeMatchIndex(const std::vector<WuiCodeFindMatch>& matches, size_t fromOffset);


	namespace WuiCodeEditorDetail
	{
bool SeedFindQueryFromSelection(std::string_view text, size_t selStart, size_t selEnd, std::string& out);

bool SelectionIsCurrentFindMatch(const WuiCodeEditorState& state, size_t selStart, size_t selEnd);

bool ApplyFindQueryFromSelection(WuiCodeEditorState& state, const WuiTextBuffer& buffer);

	}
WuiCodeEditorResult CodeEditor(WuiContext& ctx, WuiId id, const WuiRect& rect, WuiTextBuffer& buffer, const WuiCodeEditorOptions& options);

}
