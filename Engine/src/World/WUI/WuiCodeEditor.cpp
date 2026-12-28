#include "WuiCodeEditor_Internal.h"

namespace World::Wui
{

using namespace WuiCodeEditorDetail;


// ----------------------------------------------------------------------------

WuiCodeEditorResult CodeEditor(WuiContext& ctx, WuiId id, const WuiRect& rect, WuiTextBuffer& buffer, const WuiCodeEditorOptions& options){
		WuiCodeEditorResult result;
		if (rect.W <= 0.0f || rect.H <= 0.0f)
			return result;

		WuiCodeEditorState& state = ctx.Persist<WuiCodeEditorState>(id, {});
		if (!state.ZoomSeeded)
		{
			state.UiZoom = ClampZoom(options.UiZoom);
			state.ZoomSeeded = true;
		}
		state.UiZoom = ClampZoom(state.UiZoom);
		const float zoom = state.UiZoom;
		const float fontSize = (options.FontSize > 0.0f ? options.FontSize : 14.0f) * zoom;
		const float lineHeight = (options.LineHeight > 0.0f ? options.LineHeight : 20.0f) * zoom;
		result.UiZoom = zoom;
		const uint64_t revisionAtStart = buffer.Revision();
		bool selectionChangedThisFrame = false;
		{
			const auto [selStartNow, selEndNow] = buffer.Selection();
			selectionChangedThisFrame = state.LastSelectionStart != static_cast<int>(selStartNow)
				|| state.LastSelectionEnd != static_cast<int>(selEndNow);
			state.LastSelectionStart = static_cast<int>(selStartNow);
			state.LastSelectionEnd = static_cast<int>(selEndNow);
		}
		const int lineCount = std::max(1, buffer.LineCount());
		const float digitWidth = ctx.MeasureTextWidth("0", fontSize, WuiFontFamily::Monospace);
		const float gutterWidth = options.GutterWidth > 0.0f
			? options.GutterWidth
			: kGutterPaddingLeft + digitWidth * static_cast<float>(std::to_string(lineCount).size()) + kGutterPaddingRight;
		const float scrollbarWidth = rect.W > gutterWidth + kScrollbarWidth ? kScrollbarWidth : 0.0f;
		const float textWidth = std::max(0.0f, rect.W - gutterWidth - scrollbarWidth);
		const auto MeasureMaxLineWidth = [&]() -> float
		{
			const uint64_t revision = buffer.Revision();
			if (state.MaxLineWidthValid && state.MaxLineWidthRevision == revision
				&& state.MaxLineWidthFontSize == fontSize && state.MaxLineWidthDigit == digitWidth)
				return state.MaxLineWidth;
			float widest = 0.0f;
			for (int line = 0; line < lineCount; ++line)
			{
				size_t lineOffset = 0;
				widest = std::max(widest, ctx.MeasureTextWidth(
					LineView(buffer, line, lineOffset), fontSize, WuiFontFamily::Monospace));
			}
			state.MaxLineWidth = widest;
			state.MaxLineWidthRevision = revision;
			state.MaxLineWidthFontSize = fontSize;
			state.MaxLineWidthDigit = digitWidth;
			state.MaxLineWidthValid = true;
			return widest;
		};
		const float hScrollPadRight = digitWidth * kCaretScrollMarginChars;
		float contentWidth = gutterWidth + MeasureMaxLineWidth() + hScrollPadRight;
		const float viewWidth = gutterWidth + textWidth;
		float maxScrollX = std::max(0.0f, contentWidth - viewWidth);
		const float hbarHeight = (maxScrollX > 0.0f && rect.H > kScrollbarWidth * 2.0f) ? kScrollbarWidth : 0.0f;
		const WuiRect textRect { rect.X + gutterWidth, rect.Y, textWidth,
			std::max(0.0f, rect.H - hbarHeight) };
		const WuiRect hbarTrack { rect.X, rect.Y + rect.H - hbarHeight, viewWidth, hbarHeight };
		const WuiRect track { rect.X + rect.W - kScrollbarWidth, rect.Y, kScrollbarWidth, rect.H };
		const float contentHeight = static_cast<float>(lineCount) * lineHeight;
		const float maxScroll = std::max(0.0f, contentHeight - textRect.H);
		const bool needScrollbar = scrollbarWidth > 0.0f && maxScroll > 0.0f;
		bool focused = ctx.Focus() == id;
		const bool readOnly = options.ReadOnly;
		const WuiId findFieldId = HashId("code-editor.find");
		const WuiId findReplaceFieldId = HashId("code-editor.replace");
		bool& findCaseSetting = ctx.Persist<bool>(HashId("code-editor.find.case"), false);
		bool& findWordSetting = ctx.Persist<bool>(HashId("code-editor.find.word"), false);
		const WuiInputState& input = ctx.Input();
		const bool popupVisibleAtFrameStart = state.PopupVisible;
		if (WuiAccessibility::Get().Enabled() && id != 0)
		{
			WuiAccessNode node;
			node.Window = WuiAccessibility::Get().CurrentWindow();
			node.Panel = WuiAccessibility::Get().CurrentPanel();
			node.Id = id;
			node.Kind = "code-editor";
			node.Label = options.CompletionIdPrefix;
			node.Value = std::to_string(lineCount) + (readOnly ? " lines, read-only" : " lines");
			node.Rect = rect;
			node.Enabled = !readOnly;
			node.Interactive = true;
			node.Focused = focused;
			WuiAccessibility::Get().Register(node);
		}

		const auto HitOffset = [&](float mouseY, float mouseX)
		{
			int line = static_cast<int>(std::floor((mouseY - textRect.Y + state.ScrollY) / lineHeight));
			line = std::max(0, std::min(line, lineCount - 1));
			size_t lineStart = 0;
			const std::string_view view = LineView(buffer, line, lineStart);
			const float x = std::max(0.0f, mouseX - textRect.X + state.ScrollX);
			return lineStart + OffsetAtX(ctx, view, x, fontSize);
		};

// ----------------------------------------------------------------------------
		const auto caret = ctx.RouteTarget(id, textRect, "code-editor", WuiTargetIntent::Text);
		if (caret.Pressed && !caret.Cancelled)
		{
			ctx.SetFocus(id);
			focused = ctx.Focus() == id;
			const size_t offset = HitOffset(caret.PressPosition.y, caret.PressPosition.x);
			if (caret.DoubleClicked)
			{
				SelectWordAt(buffer, buffer.Text(), offset);
				state.MouseSelecting = false;
			}
			else
			{
				buffer.SetCaret(offset, input.Shift);
				state.MouseSelecting = true;
			}
			state.FollowCaret = true;
		}
		if (state.MouseSelecting && !caret.Cancelled && (caret.Held || caret.Released))
		{
			// The pointer can move again between the up edge and this paint.
			const auto point = caret.Held ? input.MousePos : caret.ReleasePosition;
			buffer.SetCaret(HitOffset(point.y, point.x), true);
			state.FollowCaret = true;
		}
		if (state.MouseSelecting && (!caret.Held || caret.Cancelled))
			state.MouseSelecting = false;
		if (state.PopupVisible && (caret.Pressed || input.MouseClicked[0])
			&& !state.PopupBounds.Contains(input.MousePos))
			state.PopupVisible = false;
		if (focused && input.MouseClicked[0] && !ctx.HitTestRaw(rect, input.MousePos))
		{
			ctx.SetFocus(0);
			ctx.SetTextInputActive(false);
			focused = false;
			state.PopupVisible = false;
		}

// ----------------------------------------------------------------------------
		const bool wheelOverPopup = state.PopupVisible
			&& state.PopupBounds.Contains(input.MousePos);
		if (ctx.IsHovered(textRect) && input.Wheel != 0.0f && !wheelOverPopup)
		{
			if (input.Ctrl)
			{
				const float next = ClampZoom(state.UiZoom + input.Wheel * kCodeEditorZoomStep);
				if (std::fabs(next - state.UiZoom) > 1e-6f)
				{
					state.UiZoom = next;
					result.ZoomChanged = true;
					result.UiZoom = next;
				}
			}
			else if (input.Shift)
			{
				state.ScrollX -= input.Wheel * digitWidth * 3.0f;
			}
			else
				state.ScrollY -= input.Wheel * lineHeight * 3.0f;
		}

// ----------------------------------------------------------------------------
		struct CompletionRequest
		{
			bool Wanted = false;
			bool CtrlSpace = false;
			bool Explicit = false;
		};
		CompletionRequest completionRequest;

// ----------------------------------------------------------------------------
		bool escapeConsumedByPopup = false;
		if (focused)
		{
			ctx.SetTextInputActive(true);
			if (ctx.IsHovered(textRect))
				ctx.SetCursor(WuiCursor::IBeam);

			// Holding Escape after dismissing completion must not cascade
			// through the find bar and then dismiss the editor itself.
			const bool escapeTriggered = ctx.WasKeyPressed(KeyCodes::Escape);
			bool escapeHandledByPopup = false;
			bool popupConsumedKey = false;
			if (state.PopupVisible)
			{
				const int count = static_cast<int>(state.PopupItems.size());
				if (escapeTriggered)
				{
					state.PopupVisible = false;
					escapeHandledByPopup = true;
					escapeConsumedByPopup = true;
				}
				else if (ctx.WasKeyTriggered(KeyCodes::Up))
				{
					popupConsumedKey = true;
					state.PopupAcceptEnter = true;
					if (count > 0)
						state.PopupSelected = (state.PopupSelected - 1 + count) % count;
					state.PopupScroll = std::max(0, std::min(
						std::max(0, count - kSuggestMaxRows), state.PopupSelected - kSuggestMaxRows / 2));
				}
				else if (ctx.WasKeyTriggered(KeyCodes::Down))
				{
					popupConsumedKey = true;
					state.PopupAcceptEnter = true;
					if (count > 0)
						state.PopupSelected = (state.PopupSelected + 1) % count;
					state.PopupScroll = std::max(0, std::min(
						std::max(0, count - kSuggestMaxRows), state.PopupSelected - kSuggestMaxRows / 2));
				}
				else if (ctx.WasKeyTriggered(KeyCodes::PageUp))
				{
					popupConsumedKey = true;
					state.PopupSelected = std::max(0, state.PopupSelected - kSuggestMaxRows);
					state.PopupScroll = std::max(0, std::min(
						std::max(0, count - kSuggestMaxRows), state.PopupSelected - kSuggestMaxRows / 2));
				}
				else if (ctx.WasKeyTriggered(KeyCodes::PageDown))
				{
					popupConsumedKey = true;
					if (count > 0)
						state.PopupSelected = std::min(count - 1, state.PopupSelected + kSuggestMaxRows);
					state.PopupScroll = std::max(0, std::min(
						std::max(0, count - kSuggestMaxRows), state.PopupSelected - kSuggestMaxRows / 2));
				}
			}
			if (state.PopupVisible && ctx.WasKeyTriggered(KeyCodes::Enter) && !state.PopupAcceptEnter)
				state.PopupVisible = false;
			bool acceptedCompletion = false;
			if (state.PopupVisible
				&& (ctx.WasKeyTriggered(KeyCodes::Tab)
					|| (state.PopupAcceptEnter && ctx.WasKeyTriggered(KeyCodes::Enter))))
			{
				acceptedCompletion = true;
				const std::string& text = buffer.Text();
				const std::size_t caretNow = std::min(buffer.Caret(), text.size());
				const std::size_t replaceStart = std::min(state.ReplaceStart, caretNow);
				const int count = static_cast<int>(state.PopupItems.size());
				if (state.PopupSelected >= 0 && state.PopupSelected < count)
				{
					const World::LuauCompletionItem& item =
						state.PopupItems[static_cast<std::size_t>(state.PopupSelected)];
					const std::string insertName = CompletionInsertName(item.Name);
					std::string inserted = insertName;
					const bool call = InsertAsCall(item);
					bool hasCallParens = false;
					for (std::size_t i = caretNow; i < text.size(); ++i)
					{
						if (text[i] == ' ' || text[i] == '\t')
							continue;
						hasCallParens = (text[i] == '(');
						break;
					}
					if (call && !hasCallParens)
					{
						inserted += "(";
						for (std::size_t i = 0; i < item.Params.size(); ++i)
						{
							if (i > 0)
								inserted += ", ";
							inserted += item.Params[i];
						}
					}
					buffer.SetCaret(replaceStart, false);
					buffer.SetCaret(caretNow, true);
					buffer.InsertAtCaret(inserted);
					if (call && !hasCallParens)
					{
						const std::size_t caretAfterName = buffer.Caret();
						buffer.InsertAtCaret(")");
						state.SnippetRanges.clear();
						state.SnippetIndex = 0;
						std::size_t paramCursor = replaceStart + insertName.size() + 1;
						for (std::size_t i = 0; i < item.Params.size(); ++i)
						{
							state.SnippetRanges.push_back(paramCursor);
							state.SnippetRanges.push_back(paramCursor + item.Params[i].size());
							paramCursor += item.Params[i].size() + (i + 1 < item.Params.size() ? 2 : 0);
						}
						if (state.SnippetRanges.size() >= 2)
						{
							buffer.SetCaret(state.SnippetRanges[0], false);
							buffer.SetCaret(state.SnippetRanges[1], true);
						}
						else
							buffer.SetCaret(caretAfterName, false);
					}
				}
				state.PopupVisible = false;
				state.FollowCaret = true;
			}
			if (!state.SnippetRanges.empty() && !acceptedCompletion)
			{
				if (ctx.WasKeyTriggered(KeyCodes::Tab))
				{
					popupConsumedKey = true;
					const std::size_t count = state.SnippetRanges.size() / 2;
					++state.SnippetIndex;
					if (state.SnippetIndex < count)
					{
						buffer.SetCaret(state.SnippetRanges[state.SnippetIndex * 2], false);
						buffer.SetCaret(state.SnippetRanges[state.SnippetIndex * 2 + 1], true);
					}
					else
					{
						buffer.SetCaret(state.SnippetRanges.back(), false);
						state.SnippetRanges.clear();
					}
				}
				else if (!input.TextInput.empty() || escapeTriggered
					|| caret.Pressed || input.MouseClicked[0] || input.Wheel != 0.0f)
					state.SnippetRanges.clear();
			}
			bool escapeHandledByFind = false;
			if (escapeTriggered && !escapeHandledByPopup && state.FindVisible)
			{
				state.FindVisible = false;
				state.FindReplaceMode = false;
				escapeHandledByFind = true;
			}
			if (escapeTriggered && !escapeHandledByPopup && !escapeHandledByFind && focused)
			{
				ctx.SetFocus(0);
				ctx.SetTextInputActive(false);
				focused = false;
			}
			const bool popupConsuming = popupConsumedKey || acceptedCompletion;
			bool caretAction = false;
			if (focused && !popupConsuming)
			{
				const bool ctrl = input.Ctrl;
				const bool shift = input.Shift;
				const int pageLines = std::max(1, static_cast<int>(textRect.H / lineHeight) - 1);
				if (ctrl)
				{
					if (ctx.WasKeyTriggered(KeyCodes::S) && !readOnly)
						result.SaveRequested = true;
					if (!input.Shift && ctx.WasKeyTriggered(KeyCodes::F))
					{
						state.FindVisible = true;
						state.PopupVisible = false;
						if (!ApplyFindQueryFromSelection(state, buffer))
							state.FindAnchor = std::min(buffer.Caret(), buffer.Text().size());
						ctx.SetFocus(findFieldId);
					}
					if (!input.Shift && ctx.WasKeyTriggered(KeyCodes::H) && !readOnly)
					{
						state.FindVisible = true;
						state.FindReplaceMode = true;
						state.FindAnchor = std::min(buffer.Caret(), buffer.Text().size());
						state.PopupVisible = false;
						ctx.SetFocus(findFieldId);
					}
					if (ctx.WasKeyTriggered(KeyCodes::D0) && std::fabs(state.UiZoom - 1.0f) > 1e-6f)
					{
						state.UiZoom = 1.0f;
						result.ZoomChanged = true;
						result.UiZoom = 1.0f;
					}
					if (ctx.WasKeyTriggered(KeyCodes::A))
						buffer.SelectAll();
					if (ctx.WasKeyTriggered(KeyCodes::C) && options.GetClipboard)
					{
						std::string selection;
						if (buffer.Copy(selection) && options.SetClipboard)
							options.SetClipboard(selection);
					}
					if (!readOnly && ctx.WasKeyTriggered(KeyCodes::X))
					{
						std::string selection;
						if (buffer.Cut(selection) && options.SetClipboard)
							options.SetClipboard(selection);
						caretAction = true;
					}
					if (!readOnly && ctx.WasKeyTriggered(KeyCodes::V) && options.GetClipboard)
					{
						std::string clip;
						if (options.GetClipboard(clip))
							buffer.Paste(clip);
						caretAction = true;
					}
					if (!readOnly && ctx.WasKeyTriggered(KeyCodes::Z))
					{
						shift ? buffer.Redo() : buffer.Undo();
						caretAction = true;
					}
					if (!readOnly && ctx.WasKeyTriggered(KeyCodes::Y))
					{
						buffer.Redo();
						caretAction = true;
					}
				}
				if (!readOnly && !ctrl)
				{
					if (ctx.WasKeyTriggered(KeyCodes::Enter))
					{
						buffer.InsertNewline();
						caretAction = true;
					}
					if (ctx.WasKeyTriggered(KeyCodes::Backspace))
					{
						buffer.Backspace();
						caretAction = true;
					}
					if (ctx.WasKeyTriggered(KeyCodes::Delete))
					{
						buffer.DeleteForward();
						caretAction = true;
					}
					if (ctx.WasKeyTriggered(KeyCodes::Tab))
					{
						buffer.IndentSelection(shift);
						caretAction = true;
					}
				}
				if (ctx.WasKeyTriggered(KeyCodes::Left))
				{
					buffer.MoveCaret(ctrl ? WuiTextBuffer::Motion::WordLeft : WuiTextBuffer::Motion::Left, shift);
					caretAction = true;
				}
				if (ctx.WasKeyTriggered(KeyCodes::Right))
				{
					buffer.MoveCaret(ctrl ? WuiTextBuffer::Motion::WordRight : WuiTextBuffer::Motion::Right, shift);
					caretAction = true;
				}
				if (ctx.WasKeyTriggered(KeyCodes::Up))
				{
					buffer.MoveCaret(WuiTextBuffer::Motion::Up, shift);
					caretAction = true;
				}
				if (ctx.WasKeyTriggered(KeyCodes::Down))
				{
					buffer.MoveCaret(WuiTextBuffer::Motion::Down, shift);
					caretAction = true;
				}
				if (ctx.WasKeyTriggered(KeyCodes::Home))
				{
					buffer.MoveCaret(WuiTextBuffer::Motion::LineStart, shift);
					caretAction = true;
				}
				if (ctx.WasKeyTriggered(KeyCodes::End))
				{
					buffer.MoveCaret(WuiTextBuffer::Motion::LineEnd, shift);
					caretAction = true;
				}
				if (ctx.WasKeyTriggered(KeyCodes::PageUp))
				{
					buffer.MoveCaret(WuiTextBuffer::Motion::PageUp, shift, pageLines);
					caretAction = true;
				}
				if (ctx.WasKeyTriggered(KeyCodes::PageDown))
				{
					buffer.MoveCaret(WuiTextBuffer::Motion::PageDown, shift, pageLines);
					caretAction = true;
				}
			}
			if (caretAction)
				state.FollowCaret = true;
		}
		else if (ctx.IsHovered(textRect))
		{
			ctx.SetCursor(WuiCursor::IBeam);
		}

// ----------------------------------------------------------------------------
		const bool findFieldFocused = ctx.Focus() == findFieldId;
		const bool findReplaceFocused = ctx.Focus() == findReplaceFieldId;
		const bool barFocused = findFieldFocused || findReplaceFocused;
		const auto SelectFindMatch = [&](int index)
		{
			if (index < 0 || index >= static_cast<int>(state.FindMatches.size()))
				return false;
			state.FindCurrent = index;
			const WuiCodeFindMatch& match = state.FindMatches[static_cast<size_t>(index)];
			buffer.SetCaret(match.Start, false);
			buffer.SetCaret(match.End, true);
			state.FindAnchor = match.Start;
			state.FollowCaret = true;
			return true;
		};
		const auto RefreshFindMatches = [&]()
		{
			if (!state.FindVisible)
				return;
			const std::string& text = buffer.Text();
			const uint64_t revision = buffer.Revision();
			const bool queryChanged = !state.FindScanned
				|| state.FindScannedQuery != state.FindQuery
				|| state.FindScannedCase != findCaseSetting
				|| state.FindScannedWord != findWordSetting;
			if (!queryChanged && state.FindScannedRevision == revision)
				return;
			size_t from = state.FindAnchor;
			if (state.FindCurrent >= 0 && state.FindCurrent < static_cast<int>(state.FindMatches.size()))
				from = state.FindMatches[static_cast<size_t>(state.FindCurrent)].Start;
			state.FindMatches = FindCodeMatches(text, state.FindQuery,
				WuiCodeFindOptions { findCaseSetting, findWordSetting });
			state.FindScanned = true;
			state.FindScannedQuery = state.FindQuery;
			state.FindScannedCase = findCaseSetting;
			state.FindScannedWord = findWordSetting;
			state.FindScannedRevision = revision;
			if (!queryChanged)
			{
				state.FindCurrent = state.FindMatches.empty() ? -1 : std::max(0, std::min(
					state.FindCurrent, static_cast<int>(state.FindMatches.size()) - 1));
				return;
			}
			SelectFindMatch(NextCodeMatchIndex(state.FindMatches, from));
		};
		const auto ReplaceCurrentMatch = [&]()
		{
			if (readOnly)
				return;
			RefreshFindMatches();
			if (state.FindCurrent < 0 || state.FindCurrent >= static_cast<int>(state.FindMatches.size()))
				return;
			const WuiCodeFindMatch match = state.FindMatches[static_cast<size_t>(state.FindCurrent)];
			if (!buffer.ReplaceRange(match.Start, match.End, state.FindReplaceQuery))
				return;
			state.FindScanned = false;
			state.FindCurrent = -1;
			state.FindAnchor = match.Start;
			RefreshFindMatches();
		};
		const auto ReplaceAllMatches = [&]()
		{
			if (readOnly)
				return;
			RefreshFindMatches();
			if (state.FindMatches.empty())
				return;
			const std::string text = buffer.Text();
			const size_t spanStart = state.FindMatches.front().Start;
			const size_t spanEnd = state.FindMatches.back().End;
			std::string rewritten;
			rewritten.reserve(text.size());
			size_t cursor = spanStart;
			for (const WuiCodeFindMatch& match : state.FindMatches)
			{
				if (match.Start > cursor)
					rewritten.append(text, cursor, match.Start - cursor);
				rewritten.append(state.FindReplaceQuery);
				cursor = match.End;
			}
			if (cursor < spanEnd)
				rewritten.append(text, cursor, spanEnd - cursor);
			if (!buffer.ReplaceRange(spanStart, spanEnd, rewritten))
				return;
			state.FindScanned = false;
			state.FindCurrent = -1;
			state.FindAnchor = spanStart;
			RefreshFindMatches();
		};
		if (state.FindVisible)
		{
			if (!escapeConsumedByPopup && ctx.WasKeyPressed(KeyCodes::Escape)
				&& (focused || barFocused))
			{
				state.FindVisible = false;
				state.FindReplaceMode = false;
				if (!focused)
				{
					ctx.SetFocus(id);
					ctx.SetTextInputActive(true);
				}
			}
		}
		if (state.FindVisible)
		{
			const bool findKey = input.Ctrl && !input.Shift && ctx.WasKeyTriggered(KeyCodes::F);
			const bool replaceKey = input.Ctrl && !input.Shift && !readOnly
				&& ctx.WasKeyTriggered(KeyCodes::H);
			if ((focused || barFocused) && (findKey || replaceKey))
			{
				if (findKey && !focused && selectionChangedThisFrame)
					ApplyFindQueryFromSelection(state, buffer);
				ctx.SetFocus(findFieldId);
			}
			if (!readOnly && barFocused && input.Ctrl && ctx.WasKeyTriggered(KeyCodes::Z))
			{
				if (input.Shift)
					buffer.Redo();
				else
					buffer.Undo();
				state.FollowCaret = true;
			}
			if (!readOnly && barFocused && input.Ctrl && ctx.WasKeyTriggered(KeyCodes::Y))
			{
				buffer.Redo();
				state.FollowCaret = true;
			}
			if (barFocused || focused)
			{
				const bool shift = input.Shift;
				bool navNext = false;
				bool navPrev = false;
				if (ctx.WasKeyTriggered(KeyCodes::F3))
					(shift ? navPrev : navNext) = true;
				else if (findFieldFocused && ctx.WasKeyTriggered(KeyCodes::Enter))
					(shift ? navPrev : navNext) = true;
				if (navNext || navPrev)
				{
					RefreshFindMatches();
					const auto [selStart, selEnd] = buffer.Selection();
					SelectFindMatch(navNext ? NextCodeMatchIndex(state.FindMatches, selEnd)
						: PrevCodeMatchIndex(state.FindMatches, selStart));
				}
			}
		}
		RefreshFindMatches();

// ----------------------------------------------------------------------------
		{
			const std::string& text = buffer.Text();
			size_t wordStart = 0;
			size_t wordEnd = 0;
			const auto [selStart, selEnd] = buffer.Selection();
			if (selEnd > selStart && IsIdentifierRange(text, selStart, selEnd))
			{
				wordStart = selStart;
				wordEnd = selEnd;
			}
			else
				WordAtOffset(text, buffer.Caret(), wordStart, wordEnd);
			if (wordEnd > wordStart)
			{
				const std::string word = text.substr(wordStart, wordEnd - wordStart);
				if (!state.OccurrenceScanned || state.OccurrenceScannedRevision != buffer.Revision()
					|| state.OccurrenceScannedWord != word || state.OccurrenceScannedCase != findCaseSetting)
				{
					state.OccurrenceMatches = FindCodeMatches(text, word,
						WuiCodeFindOptions { findCaseSetting, /*WholeWord=*/true });
					state.OccurrenceScanned = true;
					state.OccurrenceScannedRevision = buffer.Revision();
					state.OccurrenceScannedWord = word;
					state.OccurrenceScannedCase = findCaseSetting;
				}
				state.OccurrenceWord = word;
				state.OccurrenceWordStart = wordStart;
				state.OccurrenceWordEnd = wordEnd;
			}
			else
			{
				state.OccurrenceWord.clear();
				state.OccurrenceMatches.clear();
				state.OccurrenceScanned = false;
			}
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			if (accessibility.Enabled() && !state.OccurrenceWord.empty())
			{
				WuiAccessNode node;
				node.Id = HashId("code-editor.occurrences");
				node.Window = accessibility.CurrentWindow();
				node.Panel = accessibility.CurrentPanel();
				node.Kind = "status";
				node.Label = "occurrences";
				node.Value = std::to_string(state.OccurrenceMatches.size()) + " occurrences: "
					+ state.OccurrenceWord;
				node.Rect = rect;
				node.Interactive = false;
				accessibility.Register(node);
			}
		}

// ----------------------------------------------------------------------------
		bool keepPopupOpen = false;
		bool textHadSeparator = false;
		bool typedVisible = false;
		bool typedBlank = false;
		if (focused && !readOnly && !input.Ctrl)
		{
			for (uint32_t codepoint : input.TextInput)
			{
				if (codepoint < 0x20 || codepoint == 0x7F)
					continue;
				std::string encoded;
				EncodeUtf8(encoded, codepoint);
				buffer.InsertAtCaret(encoded);
				typedVisible = true;
				if (codepoint == ' ')
					typedBlank = true;
				if (codepoint == '.' || codepoint == ':')
					textHadSeparator = true;
			}
			if (typedVisible)
			{
				keepPopupOpen = popupVisibleAtFrameStart;
				state.PopupVisible = false;
				state.FollowCaret = true;
			}
		}
		if (focused && input.Ctrl && ctx.WasKeyTriggered(KeyCodes::Space))
			completionRequest = { true, true, true };
		else if (focused && (textHadSeparator || typedVisible || keepPopupOpen))
			completionRequest = { true, false, textHadSeparator };
		else if (focused && popupVisibleAtFrameStart
			&& (ctx.WasKeyTriggered(KeyCodes::Backspace) || ctx.WasKeyTriggered(KeyCodes::Delete)))
		{
			completionRequest = { true, false, false };
		}

// ----------------------------------------------------------------------------
		const int caretLine = buffer.LineOfOffset(buffer.Caret());
		size_t caretLineStart = 0;
		const std::string_view caretLineText = LineView(buffer, caretLine, caretLineStart);
		std::vector<WuiCodeToken> caretTokens;
		if (options.Highlight)
			options.Highlight(caretLineText, caretTokens);
		bool caretInStringOrComment = false;
		{
			const size_t localCaret = std::min(buffer.Caret(), caretLineStart + caretLineText.size())
				- caretLineStart;
			for (const WuiCodeToken& token : caretTokens)
			{
				if (token.Kind != WuiCodeTokenKind::String && token.Kind != WuiCodeTokenKind::Comment)
					continue;
				const size_t start = std::min<size_t>(token.StartByte, caretLineText.size());
				const size_t end = std::max(start, std::min<size_t>(token.EndByte, caretLineText.size()));
				if (localCaret > start && localCaret <= end)
				{
					caretInStringOrComment = true;
					break;
				}
			}
		}
		bool annotationContext = false;
		{
			const size_t localCaret = std::min(buffer.Caret(), caretLineStart + caretLineText.size())
				- caretLineStart;
			const std::string_view caretLinePrefixBytes = caretLineText.substr(0, localCaret);
			const std::size_t at = caretLinePrefixBytes.rfind("---@");
			if (at != std::string_view::npos)
			{
				bool markerAtLineIndent = true;
				for (const char c : caretLinePrefixBytes.substr(0, at))
					if (!IsBlankByte(c))
					{
						markerAtLineIndent = false;
						break;
					}
				if (markerAtLineIndent)
					annotationContext = IsAnnotationContextBody(caretLinePrefixBytes.substr(at + 4));
			}
		}
		if (focused && annotationContext && typedBlank && !completionRequest.Wanted)
			completionRequest = { true, false, false };
		if (completionRequest.Wanted && focused && options.Completion && !readOnly
			&& (!caretInStringOrComment || annotationContext))
		{
			const std::size_t caretNow = std::min(buffer.Caret(), buffer.Text().size());
			const std::size_t replaceStart = CompletionReplaceStart(buffer.Text(), caretNow);
			std::string linePrefix;
			if (caretNow >= caretLineStart)
				linePrefix.assign(buffer.Text(), caretLineStart, caretNow - caretLineStart);
			std::vector<World::LuauCompletionItem> items;
			const bool meaningfulPrefix = !linePrefix.empty()
				&& (IsIdentByte(linePrefix.back()) || linePrefix.back() == '.' || linePrefix.back() == ':'
					|| annotationContext);
			if (meaningfulPrefix)
				options.Completion(linePrefix, items);
			if (!items.empty())
			{
				if (!state.PopupVisible)
				{
					state.PopupAcceptEnter = completionRequest.Explicit
						|| (popupVisibleAtFrameStart && state.PopupAcceptEnter);
					WLD_CORE_INFO("[wui] completion popup: {0} items, prefix '{1}'", items.size(), linePrefix);
				}
				state.PopupVisible = true;
				state.ReplaceStart = replaceStart;
				state.CaretAtOpen = caretNow;
				state.PopupLinePrefix = linePrefix;
				state.PopupItems = std::move(items);
				state.PopupSelected = 0;
				state.PopupScroll = 0;
				{
					size_t anchorLineStart = 0;
					const std::string_view anchorLineText = LineView(buffer, caretLine, anchorLineStart);
					const std::size_t anchorLocal = std::min(caretNow,
						anchorLineStart + anchorLineText.size()) - anchorLineStart;
					state.PopupAnchorX = textRect.X + ctx.MeasureTextWidth(
						anchorLineText.substr(0, anchorLocal), fontSize, WuiFontFamily::Monospace);
					state.PopupAnchorY = textRect.Y + static_cast<float>(caretLine) * lineHeight
						- state.ScrollY;
				}
			}
			else
			{
				state.PopupVisible = false;
				state.PopupLinePrefix.clear();
			}
		}
		if (state.PopupVisible && (!focused || readOnly || !options.Completion
			|| (caretInStringOrComment && !annotationContext)))
			state.PopupVisible = false;

// ----------------------------------------------------------------------------
		{
			constexpr uint64_t kHoverDelayFrames = 24;
			const bool inputQuiet = input.TextInput.empty() && input.KeyPressed.empty()
				&& input.KeyRepeated.empty() && input.Wheel == 0.0f;
			const bool candidate = options.Hover && ctx.IsHovered(textRect) && !state.PopupVisible
				&& inputQuiet && !state.MouseSelecting;
			size_t wordStart = 0;
			size_t wordEnd = 0;
			std::string linePrefix;
			std::string word;
			if (candidate)
			{
				const size_t hoverOffset = HitOffset(input.MousePos.y, input.MousePos.x);
				const int hoverLine = buffer.LineOfOffset(hoverOffset);
				size_t hoverLineStart = 0;
				const std::string_view hoverLineText = LineView(buffer, hoverLine, hoverLineStart);
				const size_t local = std::min(hoverOffset - hoverLineStart, hoverLineText.size());
				size_t start = local;
				while (start > 0)
				{
					const size_t prev = PrevBoundary(hoverLineText, start);
					size_t length = 1;
					if (!IsWordCodepoint(DecodeCodepoint(hoverLineText, prev, length)))
						break;
					start = prev;
				}
				size_t end = start;
				while (end < hoverLineText.size())
				{
					size_t length = 1;
					if (!IsWordCodepoint(DecodeCodepoint(hoverLineText, end, length)))
						break;
					end += length;
				}
				if (end > start && local >= start && local <= end)
				{
					wordStart = hoverLineStart + start;
					wordEnd = hoverLineStart + end;
					linePrefix.assign(buffer.Text(), hoverLineStart, start);
					word.assign(hoverLineText, start, end - start);
				}
			}
			if (!word.empty())
			{
				const bool sameWord = state.HoverWordStart == wordStart && state.HoverWordEnd == wordEnd;
				const bool samePos = std::fabs(input.MousePos.x - state.HoverMousePos.x) <= 4.0f
					&& std::fabs(input.MousePos.y - state.HoverMousePos.y) <= 4.0f;
				if (!sameWord || !samePos)
				{
					state.HoverSinceFrame = ctx.Frame();
					state.HoverWordStart = wordStart;
					state.HoverWordEnd = wordEnd;
					state.HoverMousePos = input.MousePos;
					state.HoverVisible = false;
				}
				else if (ctx.Frame() >= state.HoverSinceFrame + kHoverDelayFrames)
				{
					World::LuauCompletionItem item;
					if (options.Hover(linePrefix, word, item) && !item.Name.empty())
					{
						state.HoverName = item.Name;
						state.HoverType = item.Type;
						state.HoverDoc = item.Doc;
						state.HoverVisible = true;
					}
					else
						state.HoverVisible = false;
				}
			}
			else
			{
				state.HoverWordStart = state.HoverWordEnd = 0;
				state.HoverVisible = false;
			}
			if (!candidate)
				state.HoverVisible = false;
		}

// ----------------------------------------------------------------------------
		if (state.FollowCaret && maxScroll > 0.0f)
		{
			const float caretTop = static_cast<float>(buffer.LineOfOffset(buffer.Caret())) * lineHeight;
			const float barHeight = FindBarHeight(state.FindVisible, state.FindReplaceMode, readOnly);
			if (caretTop < state.ScrollY + barHeight)
				state.ScrollY = std::max(0.0f, caretTop - barHeight);
			else if (caretTop + lineHeight > state.ScrollY + textRect.H)
				state.ScrollY = caretTop + lineHeight - textRect.H;
		}
		if (state.FollowCaret)
		{
			contentWidth = gutterWidth + MeasureMaxLineWidth() + hScrollPadRight;
			maxScrollX = std::max(0.0f, contentWidth - viewWidth);
			const float margin = state.MouseSelecting ? 0.0f : (digitWidth * kCaretScrollMarginChars);
			const size_t localCaret = std::min(buffer.Caret(),
				caretLineStart + caretLineText.size()) - caretLineStart;
			const float caretX = ctx.MeasureTextWidth(caretLineText.substr(0, localCaret),
				fontSize, WuiFontFamily::Monospace);
			const float scrollXBefore = state.ScrollX;
			if (caretX - state.ScrollX < margin)
				state.ScrollX = std::max(0.0f, caretX - margin);
			else if (caretX - state.ScrollX > textRect.W - margin)
				state.ScrollX = caretX - textRect.W + margin;
			if (state.PopupVisible && std::fabs(state.ScrollX - scrollXBefore) > 1e-6f)
				state.PopupAnchorX -= state.ScrollX - scrollXBefore;
		}
		state.FollowCaret = false;
		state.ScrollY = std::max(0.0f, std::min(state.ScrollY, maxScroll));
		state.ScrollX = std::max(0.0f, std::min(state.ScrollX, maxScrollX));

// ----------------------------------------------------------------------------
		{
			const int itemCount = static_cast<int>(state.PopupItems.size());
			if (state.PopupVisible && itemCount > 0)
			{
				const float caretX = state.PopupAnchorX;
				const float caretTop = state.PopupAnchorY;
				const bool showDoc = state.PopupSelected >= 0 && state.PopupSelected < itemCount
					&& !state.PopupItems[static_cast<std::size_t>(state.PopupSelected)].Doc.empty();
				const int rows = std::min(itemCount, kSuggestMaxRows);
				const float width = std::max(180.0f, std::min(kSuggestWidth, textRect.W));
				const float height = static_cast<float>(rows) * kSuggestRowHeight
					+ (showDoc ? 24.0f : 6.0f) + 6.0f;
				float x = std::min(caretX, textRect.X + textRect.W - width);
				x = std::max(textRect.X, x);
				float y = caretTop + lineHeight;
				if (y + height > rect.Y + rect.H)
					y = caretTop - height;
				if (y < rect.Y)
					y = std::max(rect.Y, rect.Y + rect.H - height);
				state.PopupBounds = { x, y, width, height };

				if (ctx.HitTestRaw(state.PopupBounds, input.MousePos) && input.Wheel != 0.0f)
				{
					const int maxFirst = std::max(0, itemCount - kSuggestMaxRows);
					state.PopupSelected = std::max(0, std::min(itemCount - 1,
						state.PopupSelected - (input.Wheel > 0.0f ? 1 : -1)));
					state.PopupScroll = std::max(0, std::min(maxFirst,
						state.PopupSelected - kSuggestMaxRows / 2));
				}
				if (state.PopupScroll > itemCount - rows)
					state.PopupScroll = std::max(0, itemCount - rows);
				if (state.PopupScroll < 0)
					state.PopupScroll = 0;

				const float firstRowY = state.PopupBounds.Y + 3.0f;
				int hoveredItem = -1, acceptedItem = -1;
				const std::string prefix = options.CompletionIdPrefix.empty()
					? std::string("editor.suggest") : options.CompletionIdPrefix;
				ctx.PushOverlay();
				for (int row = 0; row < rows; ++row)
				{
					const int itemIndex = state.PopupScroll + row;
					if (itemIndex >= itemCount)
						break;
					const WuiRect rowRect { state.PopupBounds.X,
						firstRowY + static_cast<float>(row) * kSuggestRowHeight,
						state.PopupBounds.W, kSuggestRowHeight };
					const auto& item = state.PopupItems[static_cast<std::size_t>(itemIndex)];
					const auto key = HashId((prefix + "." + std::to_string(itemIndex)).c_str());
					if (ctx.RouteTarget(key, rowRect, "suggest", WuiTargetIntent::Press, !readOnly,
						HashId(item.Name.c_str())).Activated)
						acceptedItem = itemIndex;
					if (ctx.HitTestRaw(rowRect, input.MousePos))
						hoveredItem = itemIndex;
				}
				if (acceptedItem >= 0 || hoveredItem >= 0)
				{
					state.PopupSelected = acceptedItem >= 0 ? acceptedItem : hoveredItem;
					ctx.SetCursor(WuiCursor::Hand);
					if (acceptedItem >= 0)
					{
						const World::LuauCompletionItem& item =
							state.PopupItems[static_cast<std::size_t>(state.PopupSelected)];
						const std::string& text = buffer.Text();
						const std::size_t caretNow = std::min(state.CaretAtOpen, text.size());
						const std::size_t replaceStart = std::min(state.ReplaceStart, caretNow);
						std::string inserted = CompletionInsertName(item.Name);
						const bool call = InsertAsCall(item);
						if (call && caretNow >= text.size())
							inserted += "(";
						buffer.SetCaret(replaceStart, false);
						buffer.SetCaret(caretNow, true);
						buffer.InsertAtCaret(inserted);
						if (call)
						{
							const std::size_t afterName = replaceStart + inserted.size();
							if (afterName > text.size() || text[afterName] != ')')
							{
								const std::size_t caretAfterName = buffer.Caret();
								buffer.InsertAtCaret(")");
								buffer.SetCaret(caretAfterName, false);
							}
						}
						state.PopupVisible = false;
						state.FollowCaret = true;
					}
				}
				if (state.PopupVisible)
				{
					WuiAccessibility& accessibility = WuiAccessibility::Get();
					if (accessibility.Enabled())
					{
						for (int row = 0; row < rows; ++row)
						{
							const int itemIndex = state.PopupScroll + row;
							if (itemIndex >= itemCount)
								break;
							const World::LuauCompletionItem& item =
								state.PopupItems[static_cast<std::size_t>(itemIndex)];
							WuiAccessNode node;
							node.Id = HashId((prefix + "." + std::to_string(itemIndex)).c_str());
							node.Window = accessibility.CurrentWindow();
							node.Panel = accessibility.CurrentPanel();
							node.Kind = "suggest";
							node.Label = item.Name;
							node.Value = item.Type;
							node.Rect = { state.PopupBounds.X + 3.0f,
								firstRowY + static_cast<float>(row) * kSuggestRowHeight,
								state.PopupBounds.W - 6.0f, kSuggestRowHeight };
							node.Focused = itemIndex == state.PopupSelected;
							node.Interactive = true;
							accessibility.Register(node);
						}
						WuiAccessNode statusNode;
						statusNode.Id = HashId((prefix + ".status").c_str());
						statusNode.Window = accessibility.CurrentWindow();
						statusNode.Panel = accessibility.CurrentPanel();
						statusNode.Kind = "suggest";
						statusNode.Label = "completion status";
						statusNode.Value = "prefix '" + state.PopupLinePrefix + "', "
							+ std::to_string(itemCount) + " items, selected "
							+ (state.PopupSelected >= 0 && state.PopupSelected < itemCount
								? state.PopupItems[static_cast<std::size_t>(state.PopupSelected)].Name
								: std::string());
						statusNode.Rect = { state.PopupBounds.X, state.PopupBounds.Y,
							state.PopupBounds.W, state.PopupBounds.H };
						statusNode.Interactive = false;
						accessibility.Register(statusNode);
					}
				}
				ctx.PopOverlay();
			}
			else
			{
				state.PopupVisible = false;
			}
			state.PopupVisibleLastFrame = state.PopupVisible;
		}

// ----------------------------------------------------------------------------
		float thumbHeight = 0.0f;
		float thumbY = 0.0f;
		if (needScrollbar)
		{
			thumbHeight = std::min(textRect.H, std::max(kThumbMinHeight, textRect.H * (textRect.H / contentHeight)));
			float travel = std::max(1.0f, textRect.H - thumbHeight);
			thumbY = rect.Y + (maxScroll > 0.0f ? state.ScrollY / maxScroll : 0.0f) * travel;
			const WuiRect thumb { track.X + 2.0f, thumbY, track.W - 4.0f, thumbHeight };
			const auto scroll = ctx.RouteTarget(id ^ HashId("code-editor.vscroll"), track,
				"scrollbar", WuiTargetIntent::Drag);
			if (scroll.Pressed)
			{
				if (thumb.Contains(scroll.PressPosition))
				{
					state.DraggingThumb = true;
					state.ThumbGrabOffset = scroll.PressPosition.y - thumbY;
				}
				else
				{
					state.ScrollY += (input.MousePos.y < thumbY ? -1.0f : 1.0f) * textRect.H;
				}
			}
			if (state.DraggingThumb && scroll.Held)
			{
				const float travelNow = std::max(1.0f, textRect.H - thumbHeight);
				state.ScrollY = (input.MousePos.y - state.ThumbGrabOffset - rect.Y) / travelNow * maxScroll;
			}
			if (state.DraggingThumb && !scroll.Held)
				state.DraggingThumb = false;
			state.ScrollY = std::max(0.0f, std::min(state.ScrollY, maxScroll));
			travel = std::max(1.0f, textRect.H - thumbHeight);
			thumbY = rect.Y + (maxScroll > 0.0f ? state.ScrollY / maxScroll : 0.0f) * travel;
		}

// ----------------------------------------------------------------------------
		float hThumbWidth = 0.0f;
		float hThumbX = 0.0f;
		if (hbarHeight > 0.0f)
		{
			const float hThumbHeight = std::max(0.0f, hbarTrack.H - 4.0f);
			hThumbWidth = std::min(viewWidth, std::max(kThumbMinWidth, viewWidth * (viewWidth / contentWidth)));
			float travel = std::max(1.0f, viewWidth - hThumbWidth);
			hThumbX = hbarTrack.X + (maxScrollX > 0.0f ? state.ScrollX / maxScrollX : 0.0f) * travel;
			const WuiRect thumb { hThumbX, hbarTrack.Y + 2.0f, hThumbWidth, hThumbHeight };
			const auto scroll = ctx.RouteTarget(HashId("code-editor.hscroll.thumb"), hbarTrack,
				"scrollbar-thumb", WuiTargetIntent::Drag, true, id);
			if (scroll.Pressed)
			{
				if (thumb.Contains(scroll.PressPosition))
				{
					state.DraggingHThumb = true;
					state.HThumbGrabOffset = scroll.PressPosition.x - hThumbX;
				}
				else
					state.ScrollX += (input.MousePos.x < hThumbX ? -1.0f : 1.0f) * textRect.W;
			}
			if (state.DraggingHThumb && scroll.Held)
			{
				const float travelNow = std::max(1.0f, viewWidth - hThumbWidth);
				state.ScrollX = (input.MousePos.x - state.HThumbGrabOffset - hbarTrack.X) / travelNow * maxScrollX;
			}
			if (state.DraggingHThumb && !scroll.Held)
				state.DraggingHThumb = false;
			state.ScrollX = std::max(0.0f, std::min(state.ScrollX, maxScrollX));
			travel = std::max(1.0f, viewWidth - hThumbWidth);
			hThumbX = hbarTrack.X + (maxScrollX > 0.0f ? state.ScrollX / maxScrollX : 0.0f) * travel;
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			if (accessibility.Enabled())
			{
				WuiAccessNode trackNode;
				trackNode.Id = HashId("code-editor.hscroll");
				trackNode.Window = accessibility.CurrentWindow();
				trackNode.Panel = accessibility.CurrentPanel();
				trackNode.Kind = "scrollbar";
				trackNode.Label = "horizontal scrollbar";
				trackNode.Value = "x " + std::to_string(static_cast<int>(state.ScrollX))
					+ " / max " + std::to_string(static_cast<int>(maxScrollX));
				trackNode.Rect = hbarTrack;
				trackNode.Interactive = false;
				accessibility.Register(trackNode);
				WuiAccessNode thumbNode = trackNode;
				thumbNode.Id = HashId("code-editor.hscroll.thumb");
				thumbNode.Kind = "scrollbar-thumb";
				thumbNode.Label = "horizontal scroll thumb";
				thumbNode.Rect = { hThumbX, hbarTrack.Y + 2.0f, hThumbWidth, hThumbHeight };
				thumbNode.Interactive = true;
				accessibility.Register(thumbNode);
			}
		}

// ----------------------------------------------------------------------------
		const auto pushText = [&](float x, float y, const WuiColor& color, std::string text,
			int selStart, int selEnd, int caretByte)
		{
			WuiDrawCommand command;
			command.Kind = WuiDrawKind::Text;
			command.Rect = { x, y, 0.0f, 0.0f };
			command.Color = color;
			command.Text = std::move(text);
			command.FontSize = fontSize;
			command.Family = WuiFontFamily::Monospace;
			command.TextSelStart = selStart;
			command.TextSelEnd = selEnd;
			command.TextCaretByte = caretByte;
			ctx.Commands().push_back(std::move(command));
		};

		ctx.Commands().push_back({ WuiDrawKind::Rect, rect, kBackground, 0.0f });
		ctx.Commands().push_back({ WuiDrawKind::Rect, { rect.X, rect.Y, gutterWidth, rect.H }, kGutterBackground, 0.0f });

		const int drawCaretLine = focused ? buffer.LineOfOffset(buffer.Caret()) : -1;
		const int firstVisible = std::max(0, static_cast<int>(std::floor(state.ScrollY / lineHeight)));
		const int lastVisible = std::min(lineCount - 1,
			static_cast<int>(std::floor((state.ScrollY + rect.H) / lineHeight)) + 1);
		const float textPadY = (lineHeight - fontSize) * 0.5f;
		for (int line = firstVisible; line <= lastVisible; ++line)
		{
			const float lineY = textRect.Y + static_cast<float>(line) * lineHeight - state.ScrollY;
			const std::string number = std::to_string(line + 1);
			const float numberWidth = ctx.MeasureTextWidth(number, fontSize, WuiFontFamily::Monospace);
			pushText(rect.X + gutterWidth - kGutterPaddingRight - numberWidth, lineY + textPadY,
				line == drawCaretLine ? kGutterTextCurrent : kGutterText, number, -1, -1, -1);
		}

		ctx.Commands().push_back({ WuiDrawKind::ClipPush, textRect, kBackground });
		std::vector<WuiCodeToken> tokens;
		const auto [selStart, selEnd] = buffer.Selection();
		const size_t caretOffset = buffer.Caret();
		for (int line = firstVisible; line <= lastVisible; ++line)
		{
			const float lineY = textRect.Y + static_cast<float>(line) * lineHeight - state.ScrollY;
			size_t lineStart = 0;
			const std::string_view lineView = LineView(buffer, line, lineStart);
			if (line == drawCaretLine)
				ctx.Commands().push_back({ WuiDrawKind::Rect, { textRect.X, lineY, textRect.W, lineHeight }, kCurrentLine, 0.0f });
			if (line == options.ErrorLine)
			{
				ctx.Commands().push_back({ WuiDrawKind::Rect, { textRect.X, lineY, textRect.W, lineHeight },
					{ 0.55f, 0.16f, 0.16f, 0.22f }, 0.0f });
				ctx.Commands().push_back({ WuiDrawKind::Rect,
					{ textRect.X, lineY + lineHeight - 2.0f, textRect.W, 2.0f },
					{ 0.85f, 0.25f, 0.25f, 0.9f }, 0.0f });
			}
			if (!state.OccurrenceMatches.empty())
			{
				const size_t lineAbsStart = lineStart;
				const size_t lineAbsEnd = lineStart + lineView.size();
				auto hit = std::lower_bound(state.OccurrenceMatches.begin(), state.OccurrenceMatches.end(),
					lineAbsStart,
					[](const WuiCodeFindMatch& match, size_t offset) { return match.End <= offset; });
				for (; hit != state.OccurrenceMatches.end() && hit->Start < lineAbsEnd; ++hit)
				{
					const size_t start = std::max(hit->Start, lineAbsStart);
					const size_t end = std::min(hit->End, lineAbsEnd);
					if (end <= start)
						continue;
					const float x1 = textRect.X - state.ScrollX + ctx.MeasureTextWidth(
						lineView.substr(0, start - lineAbsStart), fontSize, WuiFontFamily::Monospace);
					const float x2 = textRect.X - state.ScrollX + ctx.MeasureTextWidth(
						lineView.substr(0, end - lineAbsStart), fontSize, WuiFontFamily::Monospace);
					const bool current = hit->Start == state.OccurrenceWordStart
						&& hit->End == state.OccurrenceWordEnd;
					ctx.Commands().push_back({ WuiDrawKind::Rect, { x1, lineY, x2 - x1, lineHeight },
						current ? kOccurrenceStrong : kOccurrenceWeak, 0.0f });
				}
			}

			tokens.clear();
			if (options.Highlight)
				options.Highlight(lineView, tokens);
			std::sort(tokens.begin(), tokens.end(),
				[](const WuiCodeToken& a, const WuiCodeToken& b) { return a.StartByte < b.StartByte; });
			float pen = 0.0f;
			bool caretDrawn = false;
			const auto drawSegment = [&](size_t start, size_t end, WuiCodeTokenKind kind)
			{
				if (end <= start)
					return;
				const std::string_view segment = lineView.substr(start, end - start);
				const size_t absStart = lineStart + start;
				const size_t absEnd = lineStart + end;
				int localSelStart = -1;
				int localSelEnd = -1;
				if (selEnd > selStart && selStart < absEnd && selEnd > absStart)
				{
					const size_t s = std::max(selStart, absStart) - absStart;
					const size_t e = std::min(selEnd, absEnd) - absStart;
					if (e > s)
					{
						localSelStart = static_cast<int>(s);
						localSelEnd = static_cast<int>(e);
					}
				}
				int caretByte = -1;
				if (focused && line == drawCaretLine && !caretDrawn && caretOffset >= absStart && caretOffset <= absEnd)
				{
					caretByte = static_cast<int>(caretOffset - absStart);
					caretDrawn = true;
				}
				pushText(textRect.X - state.ScrollX + pen, lineY + textPadY, kTokenColors[static_cast<size_t>(kind)],
					std::string(segment), localSelStart, localSelEnd, caretByte);
				pen += ctx.MeasureTextWidth(segment, fontSize, WuiFontFamily::Monospace);
			};
			size_t cursor = 0;
			for (const WuiCodeToken& token : tokens)
			{
				const size_t tokenStart = std::min<size_t>(token.StartByte, lineView.size());
				const size_t tokenEnd = std::max(tokenStart, std::min<size_t>(token.EndByte, lineView.size()));
				const size_t start = std::max(tokenStart, cursor);
				if (start > cursor)
					drawSegment(cursor, start, WuiCodeTokenKind::Default);
				if (start < tokenEnd)
					drawSegment(start, tokenEnd, token.Kind);
				cursor = std::max(cursor, tokenEnd);
			}
			drawSegment(cursor, lineView.size(), WuiCodeTokenKind::Default);
			if (focused && line == drawCaretLine && !caretDrawn)
				pushText(textRect.X - state.ScrollX + pen, lineY + textPadY, kCaretColor, std::string(), -1, -1, 0);
			if (options.LineDecorator)
				options.LineDecorator(ctx, line, { textRect.X, lineY, textRect.W, lineHeight },
					textRect.X - state.ScrollX + pen);
		}
		ctx.Commands().push_back({ WuiDrawKind::ClipPop });

		if (needScrollbar)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, track, kScrollbarTrack, 0.0f });
			ctx.Commands().push_back({ WuiDrawKind::Rect,
				{ track.X + 2.0f, thumbY, track.W - 4.0f, thumbHeight }, kScrollbarThumb, 2.0f });
		}
		if (hbarHeight > 0.0f)
		{
			ctx.Commands().push_back({ WuiDrawKind::Rect, hbarTrack, kScrollbarTrack, 0.0f });
			ctx.Commands().push_back({ WuiDrawKind::Rect,
				{ hThumbX, hbarTrack.Y + 2.0f, hThumbWidth, std::max(0.0f, hbarTrack.H - 4.0f) },
				kScrollbarThumb, 2.0f });
		}

// ----------------------------------------------------------------------------
		if (state.PopupVisible && !state.PopupItems.empty())
		{
			const int itemCount = static_cast<int>(state.PopupItems.size());
			const int rows = std::min(itemCount, kSuggestMaxRows);
			const bool showDoc = state.PopupSelected >= 0 && state.PopupSelected < itemCount
				&& !state.PopupItems[static_cast<std::size_t>(state.PopupSelected)].Doc.empty();
			const float firstRowY = state.PopupBounds.Y + 3.0f;
			ctx.Commands().push_back({ WuiDrawKind::Rect, state.PopupBounds, kSuggestBackground, 4.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, state.PopupBounds, kSuggestBorder, 4.0f, 1.0f });
			ctx.RegisterOverlayRect(state.PopupBounds);
			for (int row = 0; row < rows; ++row)
			{
				const int itemIndex = state.PopupScroll + row;
				if (itemIndex >= itemCount)
					break;
				const World::LuauCompletionItem& item =
					state.PopupItems[static_cast<std::size_t>(itemIndex)];
				const WuiRect rowRect { state.PopupBounds.X + 3.0f,
					firstRowY + static_cast<float>(row) * kSuggestRowHeight,
					state.PopupBounds.W - 6.0f, kSuggestRowHeight };
				if (itemIndex == state.PopupSelected)
					ctx.Commands().push_back({ WuiDrawKind::Rect, rowRect, kSuggestSelected, 3.0f });
				const float textY = rowRect.Y + (kSuggestRowHeight - kSuggestFontSize) * 0.5f;
				{
					WuiDrawCommand nameCommand;
					nameCommand.Kind = WuiDrawKind::Text;
					nameCommand.Rect = { rowRect.X + 8.0f, textY, 0.0f, 0.0f };
					nameCommand.Color = kSuggestName;
					nameCommand.Text = TruncateBytes(item.Name, 34);
					nameCommand.FontSize = kSuggestFontSize;
					nameCommand.Family = WuiFontFamily::Monospace;
					ctx.Commands().push_back(std::move(nameCommand));
				}
				if (!item.Type.empty())
				{
					const float typeWidth = ctx.MeasureTextWidth(item.Type, kSuggestFontSize,
						WuiFontFamily::Monospace);
					WuiDrawCommand typeCommand;
					typeCommand.Kind = WuiDrawKind::Text;
					typeCommand.Rect = { rowRect.X + rowRect.W - 8.0f - typeWidth, textY, 0.0f, 0.0f };
					typeCommand.Color = kSuggestType;
					typeCommand.Text = TruncateBytes(item.Type, 24);
					typeCommand.FontSize = kSuggestFontSize;
					typeCommand.Family = WuiFontFamily::Monospace;
					ctx.Commands().push_back(std::move(typeCommand));
				}
			}
			if (showDoc)
			{
				const World::LuauCompletionItem& item =
					state.PopupItems[static_cast<std::size_t>(state.PopupSelected)];
				ctx.Commands().push_back({ WuiDrawKind::Rect,
					{ state.PopupBounds.X + 1.0f,
						state.PopupBounds.Y + state.PopupBounds.H - 25.0f,
						state.PopupBounds.W - 2.0f, 24.0f },
					{ 0.10f, 0.11f, 0.12f, 0.98f }, 0.0f });
				WuiDrawCommand docCommand;
				docCommand.Kind = WuiDrawKind::Text;
				docCommand.Rect = { state.PopupBounds.X + 8.0f,
					state.PopupBounds.Y + state.PopupBounds.H - 21.0f, 0.0f, 0.0f };
				docCommand.Color = kSuggestDoc;
				docCommand.Text = EllipsizeToWidth(ctx, item.Doc, state.PopupBounds.W - 16.0f,
					kSuggestDocFontSize);
				docCommand.FontSize = kSuggestDocFontSize;
				docCommand.Family = WuiFontFamily::Ui;
				ctx.Commands().push_back(std::move(docCommand));
			}
		}

// ----------------------------------------------------------------------------
		if (state.HoverVisible && !state.HoverName.empty())
		{
			constexpr float kHoverFontSize = 13.0f;
			constexpr float kHoverTitleSize = 14.0f;
			constexpr float kHoverLineH = 16.0f;
			const float maxTextWidth = std::min(400.0f, std::max(160.0f, rect.W - 24.0f));
			const std::vector<std::string> docLines = state.HoverDoc.empty()
				? std::vector<std::string> {}
				: WrapToWidth(ctx, state.HoverDoc, maxTextWidth, kHoverFontSize, 4);
			const float width = std::min(maxTextWidth + 16.0f, rect.W);
			const float height = 8.0f + kHoverLineH
				+ (state.HoverType.empty() ? 0.0f : kHoverLineH)
				+ static_cast<float>(docLines.size()) * kHoverLineH + 4.0f;
			float x = input.MousePos.x + 14.0f;
			float y = input.MousePos.y + 18.0f;
			if (x + width > rect.X + rect.W)
				x = input.MousePos.x - width - 8.0f;
			if (y + height > rect.Y + rect.H)
				y = input.MousePos.y - height - 8.0f;
			x = std::max(rect.X, std::min(x, rect.X + rect.W - width));
			y = std::max(rect.Y, std::min(y, rect.Y + rect.H - height));
			const WuiRect tooltip { x, y, width, height };
			ctx.Commands().push_back({ WuiDrawKind::Rect, tooltip, { 0.10f, 0.11f, 0.13f, 0.98f }, 3.0f });
			ctx.Commands().push_back({ WuiDrawKind::RectOutline, tooltip, kSuggestBorder, 3.0f, 1.0f });
			float lineY = tooltip.Y + 4.0f;
			{
				WuiDrawCommand title;
				title.Kind = WuiDrawKind::Text;
				title.Rect = { tooltip.X + 8.0f, lineY, 0.0f, 0.0f };
				title.Color = kSuggestName;
				title.Text = EllipsizeToWidth(ctx, state.HoverName, maxTextWidth, kHoverTitleSize);
				title.FontSize = kHoverTitleSize;
				title.Family = WuiFontFamily::Monospace;
				ctx.Commands().push_back(std::move(title));
			}
			lineY += kHoverLineH;
			if (!state.HoverType.empty())
			{
				WuiDrawCommand type;
				type.Kind = WuiDrawKind::Text;
				type.Rect = { tooltip.X + 8.0f, lineY, 0.0f, 0.0f };
				type.Color = kSuggestType;
				type.Text = EllipsizeToWidth(ctx, state.HoverType, maxTextWidth, kHoverFontSize);
				type.FontSize = kHoverFontSize;
				type.Family = WuiFontFamily::Monospace;
				ctx.Commands().push_back(std::move(type));
				lineY += kHoverLineH;
			}
			for (const std::string& docLine : docLines)
			{
				WuiDrawCommand doc;
				doc.Kind = WuiDrawKind::Text;
				doc.Rect = { tooltip.X + 8.0f, lineY, 0.0f, 0.0f };
				doc.Color = kSuggestDoc;
				doc.Text = docLine;
				doc.FontSize = kHoverFontSize;
				doc.Family = WuiFontFamily::Ui;
				ctx.Commands().push_back(std::move(doc));
				lineY += kHoverLineH;
			}
			WuiAccessibility& accessibility = WuiAccessibility::Get();
			if (accessibility.Enabled())
			{
				const std::string prefix = options.CompletionIdPrefix.empty()
					? std::string("editor.suggest") : options.CompletionIdPrefix;
				WuiAccessNode node;
				node.Id = HashId((prefix + ".hover").c_str());
				node.Window = accessibility.CurrentWindow();
				node.Panel = accessibility.CurrentPanel();
				node.Kind = "hover";
				node.Label = state.HoverName;
				node.Value = state.HoverType.empty() ? state.HoverDoc
					: state.HoverType + (state.HoverDoc.empty() ? "" : " | " + state.HoverDoc);
				node.Rect = tooltip;
				node.Interactive = false;
				accessibility.Register(node);
			}
		}

// ----------------------------------------------------------------------------
		if (state.FindVisible)
		{
			RefreshFindMatches();
			const bool replaceRow = state.FindReplaceMode && !readOnly;
			const float barHeight = FindBarHeight(true, state.FindReplaceMode, readOnly);
			const WuiRect barRect { rect.X, rect.Y, rect.W, std::min(barHeight, rect.H) };
			const WuiTheme& theme = CurrentTheme();
			const float fixedWidth = 44.0f + 24.0f + 24.0f + 22.0f + 22.0f + 20.0f + kFindBarGap * 5.0f;
			const float fieldWidth = std::max(48.0f, std::min(180.0f,
				rect.W - fixedWidth - kFindBarPad * 2.0f - kFindBarGap * 2.0f));
			const float rowY = barRect.Y + kFindBarPad;
			float x = barRect.X + kFindBarPad;
			const WuiRect findFieldRect { x, rowY, fieldWidth, kFindBarRowHeight };
			x += fieldWidth + kFindBarGap;
			const WuiRect statusRect { x, rowY, 44.0f, kFindBarRowHeight };
			x += 44.0f + kFindBarGap;
			const WuiRect caseRect { x, rowY, 24.0f, kFindBarRowHeight };
			x += 24.0f + kFindBarGap;
			const WuiRect wordRect { x, rowY, 24.0f, kFindBarRowHeight };
			x += 24.0f + kFindBarGap;
			const WuiRect prevRect { x, rowY, 22.0f, kFindBarRowHeight };
			x += 22.0f + kFindBarGap;
			const WuiRect nextRect { x, rowY, 22.0f, kFindBarRowHeight };
			x += 22.0f + kFindBarGap;
			const WuiRect closeRect { x, rowY, 20.0f, kFindBarRowHeight };
			const float row2Y = rowY + kFindBarRowHeight + kFindBarGap;
			const WuiRect replaceFieldRect { barRect.X + kFindBarPad, row2Y, fieldWidth, kFindBarRowHeight };
			const WuiRect replaceRect { replaceFieldRect.X + fieldWidth + kFindBarGap, row2Y, 62.0f, kFindBarRowHeight };
			const WuiRect replaceAllRect { replaceRect.X + 62.0f + kFindBarGap, row2Y, 34.0f, kFindBarRowHeight };

			ctx.PushOverlay();
			const auto barHit = [&](const WuiRect& r, const char* key)
			{
				return ctx.RouteTarget(HashId(key), r, "find-action", WuiTargetIntent::Press, true, id).Pressed;
			};
			const bool caseClicked = barHit(caseRect, "code-editor.find.case");
			const bool wordClicked = barHit(wordRect, "code-editor.find.word");
			const bool prevClicked = barHit(prevRect, "code-editor.find.prev");
			const bool nextClicked = barHit(nextRect, "code-editor.find.next");
			const bool closeClicked = barHit(closeRect, "code-editor.find.close");
			const bool replaceClicked = replaceRow && barHit(replaceRect, "code-editor.find.replace");
			const bool replaceAllClicked = replaceRow && barHit(replaceAllRect, "code-editor.find.replace_all");
			ctx.PopOverlay();
			if (caseClicked)
				findCaseSetting = !findCaseSetting;
			if (wordClicked)
				findWordSetting = !findWordSetting;
			if (closeClicked)
			{
				state.FindVisible = false;
				state.FindReplaceMode = false;
				ctx.SetFocus(id);
			}
			if (state.FindVisible)
			{
				ctx.PushOverlay();
				ctx.RegisterOverlayRect(barRect);
				ctx.Commands().push_back({ WuiDrawKind::ClipPush, rect, kFindBarBackground });
				ctx.Commands().push_back({ WuiDrawKind::Rect, barRect, kFindBarBackground, 0.0f });
				ctx.Commands().push_back({ WuiDrawKind::Rect,
					{ barRect.X, barRect.Y + barRect.H - 1.0f, barRect.W, 1.0f }, kSuggestBorder, 0.0f });

				const TextFieldA11y findA11y { "Find", "Find (Ctrl+F)" };
				bool findCancelled = false;
				const bool findSubmitted = TextField(ctx, findFieldId, findFieldRect, state.FindQuery,
					theme, &findCancelled, &findA11y);
				if (state.FindQuery.empty())
				{
					WuiDrawCommand placeholder;
					placeholder.Kind = WuiDrawKind::Text;
					placeholder.Rect = { findFieldRect.X + 6.0f,
						findFieldRect.Y + (findFieldRect.H - kFindBarFontSize) * 0.5f, 0.0f, 0.0f };
					placeholder.Color = kFindBarPlaceholder;
					placeholder.Text = "Find (Ctrl+F)";
					placeholder.FontSize = kFindBarFontSize;
					ctx.Commands().push_back(std::move(placeholder));
				}
				bool replaceSubmitted = false;
				bool replaceCancelled = false;
				if (replaceRow)
				{
					const TextFieldA11y replaceA11y { "Replace", "Replace with" };
					replaceSubmitted = TextField(ctx, findReplaceFieldId, replaceFieldRect,
						state.FindReplaceQuery, theme, &replaceCancelled, &replaceA11y);
				}
				const int matchCount = static_cast<int>(state.FindMatches.size());
				const int currentOrdinal = (state.FindCurrent >= 0 && state.FindCurrent < matchCount)
					? state.FindCurrent + 1 : 0;
				const std::string statusText = std::to_string(currentOrdinal) + "/"
					+ std::to_string(matchCount);
				{
					WuiDrawCommand status;
					status.Kind = WuiDrawKind::Text;
					const float width = ctx.MeasureTextWidth(statusText, kFindBarFontSize, WuiFontFamily::Ui);
					status.Rect = { statusRect.X + statusRect.W - width - 2.0f,
						statusRect.Y + (statusRect.H - kFindBarFontSize) * 0.5f, 0.0f, 0.0f };
					status.Color = (!state.FindQuery.empty() && matchCount == 0)
						? kFindBarNoMatch : kFindBarText;
					status.Text = statusText;
					status.FontSize = kFindBarFontSize;
					ctx.Commands().push_back(std::move(status));
				}
				WuiAccessibility& accessibility = WuiAccessibility::Get();
				if (accessibility.Enabled())
				{
					WuiAccessNode node;
					node.Id = HashId("code-editor.find.status");
					node.Window = accessibility.CurrentWindow();
					node.Panel = accessibility.CurrentPanel();
					node.Kind = "status";
					node.Label = "find status";
					node.Value = statusText;
					node.Rect = statusRect;
					node.Interactive = false;
					accessibility.Register(node);
				}
				const auto barButton = [&](const WuiRect& r, const std::string& label, WuiId buttonId,
					const std::string& kind, const std::string& value, bool active,
					const std::string& tooltip)
				{
					const bool hovered = ctx.HitTestRaw(r, input.MousePos);
					ctx.Commands().push_back({ WuiDrawKind::Rect, r,
						active ? kFindBarButtonActive : (hovered ? kFindBarButtonHover : kFindBarButton), 3.0f });
					ctx.Commands().push_back({ WuiDrawKind::RectOutline, r, kSuggestBorder, 3.0f, 1.0f });
					WuiDrawCommand text;
					text.Kind = WuiDrawKind::Text;
					const float width = ctx.MeasureTextWidth(label, kFindBarFontSize, WuiFontFamily::Ui);
					text.Rect = { r.X + (r.W - width) * 0.5f,
						r.Y + (r.H - kFindBarFontSize) * 0.5f, 0.0f, 0.0f };
					text.Color = active ? kFindBarTextActive : kFindBarText;
					text.Text = label;
					text.FontSize = kFindBarFontSize;
					ctx.Commands().push_back(std::move(text));
					if (hovered)
					{
						ctx.SetCursor(WuiCursor::Hand);
						ctx.SetTooltip(tooltip);
					}
					if (accessibility.Enabled())
					{
						WuiAccessNode node;
						node.Id = buttonId;
						node.Window = accessibility.CurrentWindow();
						node.Panel = accessibility.CurrentPanel();
						node.Kind = kind;
						node.Label = label;
						node.Value = value;
						node.Tooltip = tooltip;
						node.Rect = r;
						node.Interactive = true;
						accessibility.Register(node);
					}
				};
				barButton(caseRect, "Aa", HashId("code-editor.find.case"), "toggle",
					findCaseSetting ? "on" : "off", findCaseSetting, "Match case");
				barButton(wordRect, "ab", HashId("code-editor.find.word"), "toggle",
					findWordSetting ? "on" : "off", findWordSetting, "Whole word");
				barButton(prevRect, "<", HashId("code-editor.find.prev"), "button",
					"Shift+Enter / Shift+F3", false, "Previous match (Shift+Enter / Shift+F3)");
				barButton(nextRect, ">", HashId("code-editor.find.next"), "button",
					"Enter / F3", false, "Next match (Enter / F3)");
				barButton(closeRect, "X", HashId("code-editor.find.close"), "button",
					"Esc", false, "Close (Esc)");
				if (replaceRow)
				{
					barButton(replaceRect, "Replace", HashId("code-editor.find.replace"), "button",
						"Ctrl+H", false, "Replace (Ctrl+H)");
					barButton(replaceAllRect, "All", HashId("code-editor.find.replace_all"), "button",
						"Replace all", false, "Replace all");
				}
				ctx.Commands().push_back({ WuiDrawKind::ClipPop });
				ctx.PopOverlay();
				if (findSubmitted)
					ctx.SetFocus(findFieldId);
				if (findCancelled || replaceCancelled)
				{
					state.FindVisible = false;
					state.FindReplaceMode = false;
					ctx.SetFocus(id);
				}
				else if (input.MouseClicked[0])
				{
					if (ctx.HitTestRaw(barRect, input.MousePos))
					{
						if (ctx.Focus() == 0)
							ctx.SetFocus(findFieldId);
					}
					else if (id != 0 && ctx.Focus() == 0 && ctx.HitTestRaw(rect, input.MousePos))
						ctx.SetFocus(id);
				}
				if (nextClicked || prevClicked)
				{
					RefreshFindMatches();
					const auto [selStart, selEnd] = buffer.Selection();
					SelectFindMatch(nextClicked ? NextCodeMatchIndex(state.FindMatches, selEnd)
						: PrevCodeMatchIndex(state.FindMatches, selStart));
				}
				if (replaceClicked || replaceSubmitted)
					ReplaceCurrentMatch();
				if (replaceAllClicked)
					ReplaceAllMatches();
				if (replaceSubmitted)
					ctx.SetFocus(findReplaceFieldId);
			}
		}

		if (id != 0)
		{
			// Submitting a find/replace field first ends its TextField session.
			// Restoring focus after that draw must also restore ownership now,
			// before the host and gameplay poll the next batch of keys.
			const WuiId current = ctx.Focus();
			if (!ctx.IsTextInputActive() && (current == id ||
				(state.FindVisible && (current == findFieldId || current == findReplaceFieldId))))
				ctx.SetTextInputActive(true, /*releaseOnTab=*/current != id);
			ctx.RegisterFocusable(id, rect);
			DrawFocusRing(ctx, rect, id, CurrentTheme());
		}
		result.ScrollX = state.ScrollX;
		result.Changed = buffer.Revision() != revisionAtStart;
		return result;
	}

}
