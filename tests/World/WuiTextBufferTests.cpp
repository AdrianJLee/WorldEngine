
#include "World/WUI/WuiTextBuffer.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/WuiContext.h"
#include "World/Core/KeyCodes.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	using namespace World::Wui;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	int g_MeasureOwner = 0;

	void CheckSharedScriptViews()
	{
		// Read the real project script without writing the template. The test's
		// working directory is the checkout root (see tests/CMakeLists.txt).
		std::ifstream input("templates/project-example/assets/scripts/lib/showcase_input.luau", std::ios::binary);
		CHECK(input.good());
		const std::string saved { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
		const std::string name = "inventory";
		const auto start = saved.find(name);
		CHECK(start != std::string::npos);
		WuiTextBuffer text;
		text.SetText(saved);
		auto other = text.CreateViewCursor();
		text.SetCaret(start + name.size());
		text.SetCaret(start, true); // reversed selection
		text.SwapViewCursor(other);
		const std::string prefix = u8"-- 第二视图\n";
		text.InsertAtCaret(prefix);
		text.SwapViewCursor(other);
		CHECK(text.Caret() == start + prefix.size() && text.Anchor() == text.Caret() + name.size());
		std::string selected;
		CHECK(text.Copy(selected) && selected == name);
		text.InsertAtCaret(u8"背包");
		text.SwapViewCursor(other);
		CHECK(!text.HasSelection() && text.Caret() == prefix.size());
		CHECK(text.Undo() && text.Text() == prefix + saved);
		text.SwapViewCursor(other);
		CHECK(text.Copy(selected) && selected == name);
		CHECK(text.Undo() && !text.Dirty() && text.Text() == saved);
		CHECK(text.Caret() == start && text.Anchor() == start + name.size());
		CHECK(text.Redo() && text.Redo());
		CHECK(text.Text().substr(start + prefix.size(), std::string(u8"背包").size()) == u8"背包");
		other.reset();
		text.MarkSaved();
		CHECK(!text.Dirty() && text.Undo() && text.Dirty() && text.Redo() && !text.Dirty());

		text.SetText(saved);
		other = text.CreateViewCursor();
		text.InsertAtCaret("--");
		text.SwapViewCursor(other);
		CHECK(text.Caret() == 2);
		text.InsertAtCaret(" ");
		text.SwapViewCursor(other);
		CHECK(text.Undo() && text.Text() == "--" + saved); // no coalescing across views
		CHECK(text.Undo() && text.Text() == saved);
		text.InsertAtCaret("--");
		text.MarkSaved();
		text.InsertAtCaret(" ");
		CHECK(text.Undo() && !text.Dirty() && text.Text() == "--" + saved);

		text.SetText(saved);
		const auto flag = saved.find("false");
		const auto comment = saved.find("sample");
		CHECK(comment < flag && flag < start);
		text.SwapViewCursor(other);
		text.SetCaret(start);
		text.SetCaret(start + name.size(), true);
		text.SwapViewCursor(other);
		CHECK(text.ReplaceRange(flag, flag + 5, "true"));
		auto conflict = saved;
		conflict.replace(flag, 5, "nil");
		const auto revision = text.Revision();
		const auto local = text.Text();
		CHECK(!text.RebaseExternal(saved, conflict));
		CHECK(text.Revision() == revision && text.Text() == local && text.Caret() == flag + 4);
		text.SwapViewCursor(other);
		CHECK(text.Copy(selected) && selected == name);
		text.SwapViewCursor(other);
		auto disk = saved;
		disk.replace(disk.find("menu"), 4, "pause");
		disk.replace(comment, 6, u8"示例脚本");
		CHECK(text.RebaseExternal(saved, disk));
		auto merged = disk;
		merged.replace(merged.find("false"), 5, "true");
		CHECK(text.Dirty() && text.Text() == merged);
		text.SwapViewCursor(other);
		CHECK(text.Copy(selected) && selected == name);
		CHECK(text.Undo() && !text.Dirty() && text.Text() == disk);
		CHECK(text.Copy(selected) && selected == name);
		CHECK(text.Redo() && text.Dirty() && text.Text() == merged);
		text.SwapViewCursor(other);
		CHECK(text.Caret() == merged.find("true") + 4);
	}

	void InstallFakeMeasure()
	{
		SetTextMeasureHook(&g_MeasureOwner, [](std::string_view text, float fontSize, WuiFontFamily)
		{
			float width = 0.0f;
			size_t i = 0;
			while (i < text.size())
			{
				const unsigned char lead = static_cast<unsigned char>(text[i]);
				size_t length = 1;
				if (lead >= 0xF0) length = 4;
				else if (lead >= 0xE0) length = 3;
				else if (lead >= 0xC0) length = 2;
				if (i + length > text.size()) length = 1;
				width += (lead < 0x80 ? 0.5f : 1.0f) * fontSize;
				i += length;
			}
			return width;
		});
	}

	void ClearFakeMeasure()
	{
		ClearTextMeasureHook(&g_MeasureOwner);
	}

	WuiCodeEditorResult RunEditorFrame(WuiContext& ctx, WuiTextBuffer& buffer, const WuiRect& rect,
		const WuiCodeEditorOptions& options, WuiInputState input)
	{
		ctx.BeginFrame(input);
		const WuiCodeEditorResult result = CodeEditor(ctx, HashId("test.editor"), rect, buffer, options);
		ctx.EndFrame();
		return result;
	}

	void ClickAt(WuiContext& ctx, WuiTextBuffer& buffer, const WuiRect& rect,
		const WuiCodeEditorOptions& options, float x, float y)
	{
		WuiInputState input;
		input.MousePos = { x, y };
		input.MouseClicked[0] = true;
		RunEditorFrame(ctx, buffer, rect, options, input);
	}

	void PressKeys(WuiContext& ctx, WuiTextBuffer& buffer, const WuiRect& rect,
		const WuiCodeEditorOptions& options, const std::vector<uint32_t>& keys,
		const std::vector<uint32_t>& chars = {}, bool ctrl = false, bool shift = false)
	{
		WuiInputState input;
		input.KeyDown = keys;
		input.KeyPressed = keys;
		input.TextInput = chars;
		input.Ctrl = ctrl;
		input.Shift = shift;
		RunEditorFrame(ctx, buffer, rect, options, input);
	}

	const WuiDrawCommand* FindTextCommand(const std::vector<WuiDrawCommand>& commands, const std::string& text)
	{
		for (const WuiDrawCommand& command : commands)
			if (command.Kind == WuiDrawKind::Text && command.Text == text)
				return &command;
		return nullptr;
	}
}

int main()
{
	try
	{
		CheckSharedScriptViews();
		{
			WuiTextBuffer buffer;
			buffer.SetText(u8"aé世b");
			CHECK(buffer.Text().size() == 7);
			CHECK(buffer.LineCount() == 1);
			buffer.MoveCaret(WuiTextBuffer::Motion::Right, false);
			CHECK(buffer.Caret() == 1);
			buffer.MoveCaret(WuiTextBuffer::Motion::Right, false);
			CHECK(buffer.Caret() == 3);
			buffer.MoveCaret(WuiTextBuffer::Motion::Right, false);
			CHECK(buffer.Caret() == 6);
			buffer.MoveCaret(WuiTextBuffer::Motion::Right, false);
			CHECK(buffer.Caret() == 7);
			buffer.MoveCaret(WuiTextBuffer::Motion::Right, false);
			CHECK(buffer.Caret() == 7);
			buffer.MoveCaret(WuiTextBuffer::Motion::Left, false);
			CHECK(buffer.Caret() == 6);

			buffer.Backspace();
			CHECK(buffer.Text() == u8"aéb");
			CHECK(buffer.Caret() == 3);
			buffer.Backspace();
			CHECK(buffer.Text() == u8"ab");
			buffer.SetCaret(0, false);
			buffer.DeleteForward();
			CHECK(buffer.Text() == u8"b");
			buffer.DeleteForward();
			CHECK(buffer.Text().empty());
			CHECK(buffer.ColumnOfOffset(0) == 0);
		}

		{
			WuiTextBuffer buffer;
			buffer.SetText(u8"a\r\nb\r\n");
			CHECK(buffer.LineCount() == 3);
			const auto line0 = buffer.LineRange(0);
			const auto line1 = buffer.LineRange(1);
			const auto line2 = buffer.LineRange(2);
			CHECK(line0.first == 0 && line0.second == 2);
			CHECK(line1.first == 3 && line1.second == 5);
			CHECK(line2.first == 6 && line2.second == 6);
			CHECK(buffer.LineOfOffset(0) == 0);
			CHECK(buffer.LineOfOffset(2) == 0);
			CHECK(buffer.LineOfOffset(3) == 1);
			CHECK(buffer.LineOfOffset(6) == 2);
			CHECK(buffer.ColumnOfOffset(2) == 1);

			buffer.SetCaret(1, false);
			buffer.InsertNewline();
			CHECK(buffer.Text() == u8"a\r\n\r\nb\r\n");

			buffer.SetText(u8"a\r\nb\r\n");
			buffer.SetCaret(2, false);
			buffer.InsertNewline();
			CHECK(buffer.Text() == u8"a\r\n\nb\r\n");
		}

		{
			WuiTextBuffer buffer;
			buffer.SetText(u8"hello world");
			buffer.SetCaret(6, false);
			buffer.SetCaret(11, true);
			CHECK(buffer.HasSelection());
			buffer.InsertAtCaret(u8"luau");
			CHECK(buffer.Text() == u8"hello luau");
			CHECK(buffer.Caret() == 10);

			buffer.SetText(u8"    x = 1");
			buffer.SetCaret(buffer.Text().size(), false);
			buffer.InsertNewline();
			CHECK(buffer.Text() == u8"    x = 1\n    ");
			CHECK(buffer.Caret() == 14);

			buffer.SetText(u8"a\nb\nc");
			buffer.SetCaret(0, false);
			buffer.SetCaret(buffer.Text().size(), true);
			buffer.IndentSelection(false);
			CHECK(buffer.Text() == u8"    a\n    b\n    c");
			buffer.IndentSelection(true);
			CHECK(buffer.Text() == u8"a\nb\nc");

			buffer.SetText(u8"a\r\nb\r\n");
			buffer.SetCaret(0, false);
			buffer.SetCaret(buffer.Text().size(), true);
			buffer.IndentSelection(false);
			CHECK(buffer.Text() == u8"    a\r\n    b\r\n");
			buffer.IndentSelection(true);
			CHECK(buffer.Text() == u8"a\r\nb\r\n");

			buffer.SetText(u8"x");
			buffer.SetCaret(0, false);
			buffer.IndentSelection(false);
			CHECK(buffer.Text() == u8"    x");
			CHECK(buffer.Caret() == 4);
			buffer.IndentSelection(true);
			CHECK(buffer.Text() == u8"x");
			CHECK(buffer.Caret() == 0);

			// SelectAll / Copy / Cut / Paste
			buffer.SetText(u8"one two");
			buffer.SelectAll();
			std::string clip;
			CHECK(buffer.Copy(clip) && clip == u8"one two");
			CHECK(buffer.Cut(clip) && clip == u8"one two");
			CHECK(buffer.Text().empty());
			CHECK(buffer.Paste(u8"three"));
			CHECK(buffer.Text() == u8"three");
			CHECK(buffer.Caret() == 5);
			CHECK(!buffer.Paste(std::string_view()));

			buffer.SetText(u8"abcdef");
			buffer.SetCaret(1, false);
			buffer.SetCaret(5, true);
			buffer.Backspace();
			CHECK(buffer.Text() == u8"af");
			buffer.SetCaret(1, false);
			buffer.DeleteForward();
			CHECK(buffer.Text() == u8"a");
		}

		{
			WuiTextBuffer buffer;
			buffer.SetText(u8"");
			CHECK(!buffer.Dirty());
			const uint64_t revisionBefore = buffer.Revision();
			buffer.InsertAtCaret(u8"a");
			buffer.InsertAtCaret(u8"b");
			buffer.InsertAtCaret(u8"c");
			CHECK(buffer.Text() == u8"abc");
			CHECK(buffer.Dirty());
			CHECK(buffer.Revision() > revisionBefore);
			CHECK(buffer.Undo());
			CHECK(buffer.Text().empty());
			CHECK(!buffer.Dirty());
			CHECK(buffer.Redo());
			CHECK(buffer.Text() == u8"abc");
			CHECK(buffer.Dirty());
			buffer.MarkSaved();
			CHECK(!buffer.Dirty());

			buffer.SetText(u8"abc");
			buffer.SetCaret(3, false);
			buffer.Backspace();
			buffer.Backspace();
			CHECK(buffer.Text() == u8"a");
			CHECK(buffer.Undo());
			CHECK(buffer.Text() == u8"abc");

			buffer.SetText(u8"");
			buffer.InsertAtCaret(u8"a");
			buffer.MoveCaret(WuiTextBuffer::Motion::Left, false);
			buffer.InsertAtCaret(u8"b");
			CHECK(buffer.Text() == u8"ba");
			CHECK(buffer.Undo());
			CHECK(buffer.Text() == u8"a");
			CHECK(buffer.Undo());
			CHECK(buffer.Text().empty());
			CHECK(buffer.Redo() && buffer.Redo());
			CHECK(buffer.Text() == u8"ba");

			WuiTextBuffer capped;
			capped.SetText(u8"");
			for (int i = 0; i < 250; ++i)
			{
				capped.InsertAtCaret(u8"x");
				capped.BreakUndoGroup();
			}
			CHECK(capped.Text().size() == 250);
			int undos = 0;
			while (capped.Undo())
				++undos;
			CHECK(undos == 200);
			CHECK(capped.Text().size() == 50);

			WuiTextBuffer byteCapped;
			byteCapped.SetText(u8"");
			const std::string huge(2300 * 1024, 'h');
			const std::string small(300 * 1024, 's');
			CHECK(byteCapped.Paste(huge));
			CHECK(byteCapped.Paste(small));
			CHECK(byteCapped.Undo());
			CHECK(byteCapped.Text().size() == huge.size());
			CHECK(!byteCapped.Undo());
		}

		{
			WuiTextBuffer buffer;
			buffer.SetText(u8"abcdef\nab\nabcdef");
			buffer.SetCaret(5, false);
			buffer.MoveCaret(WuiTextBuffer::Motion::Down, false);
			CHECK(buffer.Caret() == 9);
			buffer.MoveCaret(WuiTextBuffer::Motion::Down, false);
			CHECK(buffer.Caret() == 15);
			CHECK(buffer.LineOfOffset(buffer.Caret()) == 2);
			buffer.MoveCaret(WuiTextBuffer::Motion::LineStart, false);
			CHECK(buffer.Caret() == 10);
			buffer.MoveCaret(WuiTextBuffer::Motion::LineEnd, false);
			CHECK(buffer.Caret() == 16);
			buffer.MoveCaret(WuiTextBuffer::Motion::DocStart, false);
			CHECK(buffer.Caret() == 0);
			buffer.MoveCaret(WuiTextBuffer::Motion::DocEnd, false);
			CHECK(buffer.Caret() == buffer.Text().size());

			WuiTextBuffer words;
			words.SetText(u8"one two 三");
			words.MoveCaret(WuiTextBuffer::Motion::WordRight, false);
			CHECK(words.Caret() == 4);
			words.MoveCaret(WuiTextBuffer::Motion::WordRight, false);
			CHECK(words.Caret() == 8);
			words.MoveCaret(WuiTextBuffer::Motion::WordRight, false);
			CHECK(words.Caret() == 11);
			words.MoveCaret(WuiTextBuffer::Motion::WordLeft, false);
			CHECK(words.Caret() == 8);
			words.MoveCaret(WuiTextBuffer::Motion::WordLeft, false);
			CHECK(words.Caret() == 4);

			WuiTextBuffer pages;
			std::string text;
			for (int i = 0; i < 10; ++i)
				text += "L" + std::to_string(i) + "\n";
			pages.SetText(text);
			pages.SetCaret(8, false);
			pages.MoveCaret(WuiTextBuffer::Motion::PageDown, false, 3);
			CHECK(pages.LineOfOffset(pages.Caret()) == 5);
			pages.MoveCaret(WuiTextBuffer::Motion::PageUp, false, 3);
			CHECK(pages.LineOfOffset(pages.Caret()) == 2);

			WuiTextBuffer selection;
			selection.SetText(u8"abcdef");
			selection.SetCaret(2, false);
			selection.MoveCaret(WuiTextBuffer::Motion::Right, true);
			selection.MoveCaret(WuiTextBuffer::Motion::Right, true);
			CHECK(selection.Anchor() == 2);
			CHECK(selection.Caret() == 4);
			const auto [selStart, selEnd] = selection.Selection();
			CHECK(selStart == 2 && selEnd == 4);
		}

		InstallFakeMeasure();
		const WuiRect editorRect { 0.0f, 0.0f, 400.0f, 200.0f };
		WuiCodeEditorOptions editorOptions;
		editorOptions.FontSize = 10.0f;
		editorOptions.LineHeight = 20.0f;
		editorOptions.GutterWidth = 30.0f;
		{
			WuiContext ctx;
			WuiTextBuffer buffer;
			buffer.SetText(u8"a世界b"); // 'a' = 1 字节,'世' = 3,'界' = 3,'b' = 1
			ClickAt(ctx, buffer, editorRect, editorOptions, 37.0f, 5.0f);
			CHECK(buffer.Caret() == 1);
			CHECK(ctx.Focus() == HashId("test.editor"));
			ClickAt(ctx, buffer, editorRect, editorOptions, 46.0f, 5.0f);
			CHECK(buffer.Caret() == 4);
			ClickAt(ctx, buffer, editorRect, editorOptions, 200.0f, 5.0f);
			CHECK(buffer.Caret() == 8);

			// Cancel the old capture and re-press in the same batch. Position
			// immediately, then select up to the release, not a later move.
			WuiInputState press;
			press.MousePos = { 46, 5 };
			press.MouseDown[0] = press.MouseClicked[0] = true;
			press.Events = {
				{ ctx.Mount(), { 200, 5 }, {}, 1, 0, WuiEventKind::PointerCancel },
				{ ctx.Mount(), press.MousePos, {}, 1, 0, WuiEventKind::PointerDown }
			};
			RunEditorFrame(ctx, buffer, editorRect, editorOptions, press);
			CHECK(buffer.Caret() == 4 && buffer.Anchor() == 4);
			WuiInputState release;
			release.MousePos = { 200, 5 };
			release.MouseReleased[0] = true;
			release.Events = {
				{ ctx.Mount(), { 37, 5 }, {}, 1, 0, WuiEventKind::PointerUp },
				{ ctx.Mount(), release.MousePos, {}, 1, 0, WuiEventKind::PointerMove }
			};
			RunEditorFrame(ctx, buffer, editorRect, editorOptions, release);
			CHECK(buffer.Caret() == 1 && buffer.Anchor() == 4);
		}

		{
			WuiContext ctx;
			WuiTextBuffer buffer;
			buffer.SetText(u8"local x = 1\nprint(x)\n");
			WuiCodeEditorOptions options = editorOptions;
			options.Highlight = [](std::string_view line, std::vector<WuiCodeToken>& out)
			{
				const size_t at = line.find(u8"local");
				if (at != std::string_view::npos)
					out.push_back({ static_cast<uint32_t>(at), static_cast<uint32_t>(at + 5), WuiCodeTokenKind::Keyword });
			};
			ClickAt(ctx, buffer, editorRect, options, 31.0f, 5.0f);
			buffer.SetCaret(0, false);
			buffer.SetCaret(5, true);
			const WuiCodeEditorResult result = RunEditorFrame(ctx, buffer, editorRect, options, WuiInputState {});
			CHECK(!result.Changed);
			const std::vector<WuiDrawCommand>& commands = ctx.Commands();
			CHECK(FindTextCommand(commands, "1") != nullptr);
			bool selectionFound = false;
			bool caretFound = false;
			for (const WuiDrawCommand& command : commands)
			{
				if (command.Kind != WuiDrawKind::Text)
					continue;
				if (command.TextSelStart == 0 && command.TextSelEnd == 5)
					selectionFound = true;
				if (command.TextCaretByte >= 0 && command.Family == WuiFontFamily::Monospace)
					caretFound = true;
			}
			CHECK(selectionFound);
			CHECK(caretFound);

			WuiContext bigCtx;
			WuiTextBuffer bigBuffer;
			std::string big;
			for (int i = 0; i < 10000; ++i)
				big += "line " + std::to_string(i) + "\n";
			bigBuffer.SetText(big);
			CHECK(bigBuffer.LineCount() == 10001);
			WuiInputState click;
			click.MousePos = { 45.0f, 5.0f };
			click.MouseClicked[0] = true;
			RunEditorFrame(bigCtx, bigBuffer, editorRect, options, click);
			const int visibleLines = static_cast<int>(editorRect.H / options.LineHeight) + 2;
			const size_t commandCount = bigCtx.Commands().size();
			CHECK(commandCount < static_cast<size_t>(visibleLines) * 8 + 32);
			CHECK(commandCount < 200);
			std::printf("World.WuiTextBuffer: 10k-line editor frame commands=%zu (visible lines~%d)\n",
				commandCount, visibleLines);
		}

		{
			WuiContext ctx;
			WuiTextBuffer buffer;
			buffer.SetText(u8"alpha beta");
			ClickAt(ctx, buffer, editorRect, editorOptions, 31.0f, 5.0f);
			CHECK(WuiTextFocus::Get().Active());

			WuiInputState saveInput;
			saveInput.KeyDown = { World::KeyCodes::S };
			saveInput.KeyPressed = saveInput.KeyDown;
			saveInput.Ctrl = true;
			const WuiCodeEditorResult saveResult = RunEditorFrame(ctx, buffer, editorRect, editorOptions, saveInput);
			CHECK(saveResult.SaveRequested);
			CHECK(!saveResult.Changed);

			WuiCodeEditorOptions readOnly = editorOptions;
			readOnly.ReadOnly = true;
			WuiInputState editInput;
			editInput.KeyDown = { World::KeyCodes::Backspace, World::KeyCodes::Enter, World::KeyCodes::Tab };
			editInput.KeyPressed = editInput.KeyDown;
			editInput.TextInput = { 'x' };
			const WuiCodeEditorResult readOnlyResult = RunEditorFrame(ctx, buffer, editorRect, readOnly, editInput);
			CHECK(buffer.Text() == u8"alpha beta");
			CHECK(!readOnlyResult.Changed);
			CHECK(!readOnlyResult.SaveRequested);

			for (const uint32_t historyKey : { World::KeyCodes::Z, World::KeyCodes::Y })
			{
				WuiInputState readOnlyHistory;
				readOnlyHistory.KeyDown = { historyKey };
				readOnlyHistory.KeyPressed = readOnlyHistory.KeyDown;
				readOnlyHistory.Ctrl = true;
				const WuiCodeEditorResult historyResult =
					RunEditorFrame(ctx, buffer, editorRect, readOnly, readOnlyHistory);
				CHECK(buffer.Text() == u8"alpha beta");
				CHECK(!historyResult.Changed);
			}

			std::string clip;
			WuiCodeEditorOptions clipboardOptions = editorOptions;
			clipboardOptions.SetClipboard = [&clip](std::string_view text) { clip.assign(text); return true; };
			clipboardOptions.GetClipboard = [&clip](std::string& out) { out = clip; return true; };
			buffer.SetCaret(0, false);
			buffer.SetCaret(5, true);
			WuiInputState copyInput;
			copyInput.KeyDown = { World::KeyCodes::C };
			copyInput.KeyPressed = copyInput.KeyDown;
			copyInput.Ctrl = true;
			RunEditorFrame(ctx, buffer, editorRect, clipboardOptions, copyInput);
			CHECK(clip == u8"alpha");
			buffer.SetCaret(buffer.Text().size(), false);
			WuiInputState pasteInput;
			pasteInput.KeyDown = { World::KeyCodes::V };
			pasteInput.KeyPressed = pasteInput.KeyDown;
			pasteInput.Ctrl = true;
			RunEditorFrame(ctx, buffer, editorRect, clipboardOptions, pasteInput);
			CHECK(buffer.Text() == u8"alpha betaalpha");
			WuiInputState undoInput;
			undoInput.KeyDown = { World::KeyCodes::Z };
			undoInput.KeyPressed = undoInput.KeyDown;
			undoInput.Ctrl = true;
			RunEditorFrame(ctx, buffer, editorRect, clipboardOptions, undoInput);
			CHECK(buffer.Text() == u8"alpha beta");

			WuiInputState doubleClick;
			doubleClick.MousePos = { 31.0f + 15.0f, 5.0f };
			doubleClick.MouseClicked[0] = true;
			doubleClick.MouseDoubleClicked[0] = true;
			RunEditorFrame(ctx, buffer, editorRect, editorOptions, doubleClick);
			const auto [wordStart, wordEnd] = buffer.Selection();
			CHECK(wordStart == 0 && wordEnd == 5);

			WuiInputState escapeInput;
			escapeInput.KeyDown = { World::KeyCodes::Escape };
			escapeInput.KeyPressed = escapeInput.KeyDown;
			RunEditorFrame(ctx, buffer, editorRect, editorOptions, escapeInput);
			CHECK(ctx.Focus() == 0);
			CHECK(!WuiTextFocus::Get().Active());
		}

		{
			// The source window stays alive but idle after a tear-off. Only
			// the destination gets future key-up snapshots.
			WuiContext mainWindow, detached;
			mainWindow.SetWindowKey("main");
			mainWindow.SetPanelId("scripts");
			mainWindow.SetBindingScope(71);
			detached.SetWindowKey("float:scripts");
			detached.SetPanelId("previous-panel");
			detached.SetBindingScope(71);
			WuiTextBuffer buffer;
			buffer.SetText(u8"你A好");
			buffer.SetCaret(3, false);
			buffer.SetCaret(4, true);
			mainWindow.SetFocus(HashId("test.editor"));
			WuiInputState held;
			held.KeyDown = { World::KeyCodes::KP7 };
			RunEditorFrame(mainWindow, buffer, editorRect, editorOptions, held);
			mainWindow.SetPanelId("");
			CHECK(mainWindow.MoveBindingScopeTo(71, detached));
			const auto& focus = WuiTextFocus::Get();
			CHECK(!mainWindow.IsTextInputActive() && detached.IsTextInputActive());
			CHECK(focus.Window() == "float:scripts" && focus.Panel() == "scripts");
			detached.SetPanelId("scripts");
			WuiInputState cancel = held;
			cancel.KeyPressed = { World::KeyCodes::Escape, World::KeyCodes::Delete };
			cancel.KeyDown.insert(cancel.KeyDown.end(), cancel.KeyPressed.begin(), cancel.KeyPressed.end());
			const auto result = RunEditorFrame(detached, buffer, editorRect, editorOptions, cancel);
			CHECK(!result.Changed && buffer.Text() == u8"你A好");
			CHECK(!focus.Active() && focus.BlocksKey(World::KeyCodes::Delete));
			RunEditorFrame(detached, buffer, editorRect, editorOptions, held);
			CHECK(focus.BlocksKey(World::KeyCodes::KP7) && !focus.BlocksKey(World::KeyCodes::Delete));
			RunEditorFrame(detached, buffer, editorRect, editorOptions, {});
			CHECK(!focus.BlocksShortcuts());
		}

		{
			// The first frame can both acquire and cancel an editor.
			WuiContext ctx;
			WuiTextBuffer buffer;
			ctx.SetFocus(HashId("test.editor"));
			WuiInputState cancel;
			cancel.KeyDown = cancel.KeyPressed = { World::KeyCodes::Escape };
			RunEditorFrame(ctx, buffer, editorRect, editorOptions, cancel);
			CHECK(!ctx.IsTextInputActive() && WuiTextFocus::Get().BlocksKey(World::KeyCodes::Escape));
			RunEditorFrame(ctx, buffer, editorRect, editorOptions, {});
			CHECK(!WuiTextFocus::Get().BlocksShortcuts());
		}

		{
			WuiTextBuffer buffer;
			buffer.SetText(u8"ab\tX");
			CHECK(buffer.ColumnOfOffset(2) == 2);
			CHECK(buffer.ColumnOfOffset(3) == 6);
			CHECK(buffer.ColumnOfOffset(4) == 7);   // 'X'
		}

		{
			WuiTextFocus::Get().Clear();
			WuiContext a;
			WuiContext b;
			a.SetWindowKey("main");
			a.SetPanelId("panel.a");
			b.SetWindowKey("float:panel.b");
			b.SetPanelId("panel.b");
			WuiInputState empty;
			a.BeginFrame(empty);
			b.BeginFrame(empty);
			CHECK(!WuiTextFocus::Get().Active());
			a.SetFocus(42);
			a.SetTextInputActive(true);
			CHECK(WuiTextFocus::Get().Active());
			CHECK(WuiTextFocus::Get().Id() == 42);
			CHECK(WuiTextFocus::Get().Window() == "main");
			CHECK(WuiTextFocus::Get().Panel() == "panel.a");
			b.BeginFrame(empty);
			CHECK(WuiTextFocus::Get().Active());
			b.SetFocus(7);
			b.SetTextInputActive(true);
			CHECK(WuiTextFocus::Get().Id() == 7);
			CHECK(WuiTextFocus::Get().Panel() == "panel.b");
			WuiTextFocus::Get().BeginContextFrame(&a);
			CHECK(WuiTextFocus::Get().Active() && WuiTextFocus::Get().Id() == 7);
			WuiTextFocus::Get().BeginContextFrame(&b);
			CHECK(!WuiTextFocus::Get().Active());
		}

		{
			WuiContext ctx;
			WuiTextBuffer buffer;
			buffer.SetText(u8"a");
			WuiCodeEditorOptions options = editorOptions;
			ClickAt(ctx, buffer, editorRect, options, 31.0f, 5.0f);
			buffer.SetCaret(buffer.Text().size(), false);

			WuiInputState first;
			first.KeyDown = { World::KeyCodes::Enter };
			first.KeyPressed = { World::KeyCodes::Enter };
			RunEditorFrame(ctx, buffer, editorRect, options, first);
			CHECK(buffer.Text() == u8"a\n");

			WuiInputState held;
			held.KeyDown = { World::KeyCodes::Enter };
			RunEditorFrame(ctx, buffer, editorRect, options, held);
			CHECK(buffer.Text() == u8"a\n");

			WuiInputState repeat;
			repeat.KeyDown = { World::KeyCodes::Enter };
			repeat.KeyRepeated = { World::KeyCodes::Enter };
			RunEditorFrame(ctx, buffer, editorRect, options, repeat);
			CHECK(buffer.Text() == u8"a\n\n");
		}

		{
			WuiContext ctx;
			WuiTextBuffer buffer;
			std::string many;
			for (int i = 0; i < 100; ++i)
				many += "row " + std::to_string(i) + "\n";
			buffer.SetText(many);
			ClickAt(ctx, buffer, editorRect, editorOptions, 31.0f, 5.0f);
			WuiInputState wheel;
			wheel.MousePos = { 100.0f, 100.0f };
			wheel.Wheel = -3.0f;
			RunEditorFrame(ctx, buffer, editorRect, editorOptions, wheel);
			const std::vector<WuiDrawCommand>& commands = ctx.Commands();
			CHECK(FindTextCommand(commands, "1") == nullptr);
			CHECK(FindTextCommand(commands, "10") != nullptr);
		}

		{
			using Clock = std::chrono::steady_clock;
			std::string big;
			for (int i = 0; i < 10000; ++i)
				big += "line " + std::to_string(i) + " = " + std::to_string(i * 7) + "\n";
			WuiTextBuffer buffer;
			const auto t0 = Clock::now();
			buffer.SetText(big);
			const auto t1 = Clock::now();
			size_t sink = 0;
			for (int i = 0; i < 10000; ++i)
				sink += static_cast<size_t>(buffer.LineOfOffset(static_cast<size_t>(i) * 17 % big.size()));
			const auto t2 = Clock::now();
			buffer.SetCaret(buffer.Text().size() / 2, false);
			buffer.InsertAtCaret(u8"x");
			const auto t3 = Clock::now();
			buffer.Undo();
			const auto t4 = Clock::now();
			const auto ms = [](Clock::time_point a, Clock::time_point b)
			{
				return std::chrono::duration<double, std::milli>(b - a).count();
			};
			std::printf("World.WuiTextBuffer: 10k lines (%zu bytes): SetText=%.3f ms, 10000x LineOfOffset=%.3f ms, insert=%.3f ms, undo=%.3f ms (sink=%zu)\n",
				big.size(), ms(t0, t1), ms(t1, t2), ms(t2, t3), ms(t3, t4), sink);
			CHECK(buffer.Text() == big);
		}

		{
			WuiContext ctx;
			WuiTextBuffer bufferA;
			std::string linesA;
			for (int i = 0; i < 200; ++i)
				linesA += "line " + std::to_string(i) + "\n";
			bufferA.SetText(linesA);

			WuiTextBuffer bufferB;
			bufferB.SetText("short line 1\nshort line 2\n");

			const WuiRect editorRect { 0, 0, 400, 200 };
			WuiCodeEditorOptions options;

			const WuiId idA = HashId("script.editor:scripts/A.lua");
			const WuiId idB = HashId("script.editor:scripts/B.lua");

			// Observe the rendered lines. Persist<T> with a different T would
			// replace the editor's real state while trying to inspect it.
			const auto scrollAfterPaint = [&](WuiId id, WuiTextBuffer& buffer, const WuiInputState& input) {
				float scrollY = -1.0f;
				auto paintOptions = options;
				paintOptions.LineDecorator = [&](WuiContext&, int line, const WuiRect& row, float) {
					const float offset = editorRect.Y + line * row.H - row.Y;
					CHECK(offset >= 0.0f && (scrollY < 0.0f || scrollY == offset));
					scrollY = offset;
				};
				ctx.BeginFrame(input);
				CodeEditor(ctx, id, editorRect, buffer, paintOptions);
				ctx.EndFrame();
				CHECK(scrollY >= 0.0f);
				return scrollY;
			};
			bufferA.SetCaret(bufferA.Text().size() / 2, false);
			const float firstScroll = scrollAfterPaint(idA, bufferA, {});
			CHECK(firstScroll > 50.0f);
			CHECK(firstScroll == (bufferA.LineOfOffset(bufferA.Caret()) + 1) * options.LineHeight - editorRect.H);

			// Leave the automatic caret position so a discarded and recreated
			// editor state cannot accidentally pass the restoration check.
			WuiInputState wheel;
			wheel.MousePos = { editorRect.W * 0.5f, editorRect.H * 0.5f };
			wheel.Wheel = 1.0f;
			const float savedScrollA = scrollAfterPaint(idA, bufferA, wheel);
			CHECK(savedScrollA > 50.0f && savedScrollA < firstScroll);
			CHECK(scrollAfterPaint(idB, bufferB, {}) == 0.0f);
			CHECK(scrollAfterPaint(idA, bufferA, {}) == savedScrollA);
			CHECK(scrollAfterPaint(idA, bufferA, {}) == savedScrollA);
		}

		ClearFakeMeasure();
		std::printf("World.WuiTextBuffer: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.WuiTextBuffer: FAILED: %s\n", error.what());
		return 1;
	}
}
