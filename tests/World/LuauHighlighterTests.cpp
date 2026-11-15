
#include "World/Script/Tooling/LuauCompletion.h"
#include "World/Script/Tooling/LuauHighlighter.h"
#include "World/WUI/WuiTextBuffer.h"

#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	using World::LuauHighlightCache;
	using World::LuauHighlighter;
	using World::LuauHighlightState;
	using World::LuauEngineTypeSet;
	using World::LuauFileSymbolSet;
	using World::LuauCompletionIndex;
	using World::Wui::WuiCodeToken;
	using World::Wui::WuiCodeTokenKind;
	using World::Wui::WuiTextBuffer;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	WuiCodeTokenKind KindAt(const std::vector<WuiCodeToken>& tokens, std::size_t byte)
	{
		for (const WuiCodeToken& token : tokens)
			if (byte >= token.StartByte && byte < token.EndByte)
				return token.Kind;
		return WuiCodeTokenKind::Default;
	}

	bool HasToken(const std::vector<WuiCodeToken>& tokens, std::size_t start, std::size_t end,
		WuiCodeTokenKind kind)
	{
		for (const WuiCodeToken& token : tokens)
			if (token.StartByte == start && token.EndByte == end && token.Kind == kind)
				return true;
		return false;
	}

	void CheckWellFormed(const std::vector<WuiCodeToken>& tokens, std::size_t lineSize)
	{
		std::size_t previousEnd = 0;
		for (const WuiCodeToken& token : tokens)
		{
			CHECK(token.StartByte >= previousEnd);
			CHECK(token.EndByte <= lineSize);
			CHECK(token.EndByte > token.StartByte);
			previousEnd = token.EndByte;
		}
	}
}

int main()
{
	try
	{
		{
			const std::string line = "local ui = events.x + 0x1F * 2.5e3 - 0b1010";
			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			LuauHighlighter::HighlightLine(line, state, tokens);
			CheckWellFormed(tokens, line.size());
			CHECK(state.BlockCommentLevel == -1 && state.LongStringLevel == -1);

			CHECK(KindAt(tokens, 0) == WuiCodeTokenKind::Keyword);   // local
			CHECK(KindAt(tokens, 6) == WuiCodeTokenKind::Global);    // ui
			CHECK(KindAt(tokens, 11) == WuiCodeTokenKind::Global);   // events
			CHECK(KindAt(tokens, 18) == WuiCodeTokenKind::Default);
			CHECK(KindAt(tokens, line.find("0x1F")) == WuiCodeTokenKind::Number);
			CHECK(KindAt(tokens, line.find("2.5e3")) == WuiCodeTokenKind::Number);
			CHECK(KindAt(tokens, line.find("0b1010")) == WuiCodeTokenKind::Number);
			CHECK(HasToken(tokens, line.find("+"), line.find("+") + 1, WuiCodeTokenKind::Operator));
		}

		{
			const std::string line = "local s = \"a\\\"b\" .. 'c' -- tail";
			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			LuauHighlighter::HighlightLine(line, state, tokens);
			CheckWellFormed(tokens, line.size());
			const std::size_t comment = line.find("--");
			CHECK(HasToken(tokens, line.find('"'), line.find(" .."), WuiCodeTokenKind::String));
			CHECK(KindAt(tokens, line.find('\'')) == WuiCodeTokenKind::String);
			CHECK(HasToken(tokens, comment, line.size(), WuiCodeTokenKind::Comment));
		}

		{
			const std::string line = u8"local t = \"中文\" .. '好好'";
			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			LuauHighlighter::HighlightLine(line, state, tokens);
			CheckWellFormed(tokens, line.size());
			const std::size_t open = line.find('"');
			CHECK(HasToken(tokens, open, line.find(" .."), WuiCodeTokenKind::String));
			CHECK(KindAt(tokens, open + 3) == WuiCodeTokenKind::String);
			CHECK(KindAt(tokens, line.size() - 4) == WuiCodeTokenKind::String);
		}

		{
			const std::string line = "local a = [[x]] b = [==[y]==]";
			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			LuauHighlighter::HighlightLine(line, state, tokens);
			CheckWellFormed(tokens, line.size());
			CHECK(state.LongStringLevel == -1);
			CHECK(HasToken(tokens, line.find("[["), line.find("]]") + 2, WuiCodeTokenKind::String));
			CHECK(HasToken(tokens, line.find("[==["), line.find("]==]") + 4, WuiCodeTokenKind::String));
		}
		{
			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			const std::string first = "local s = [[abc";
			LuauHighlighter::HighlightLine(first, state, tokens);
			CHECK(state.LongStringLevel == 0);
			CHECK(HasToken(tokens, first.find("[["), first.size(), WuiCodeTokenKind::String));

			const std::string second = "def]] .. \"z\"";
			LuauHighlighter::HighlightLine(second, state, tokens);
			CheckWellFormed(tokens, second.size());
			CHECK(state.LongStringLevel == -1);
			CHECK(HasToken(tokens, 0, second.find("]]") + 2, WuiCodeTokenKind::String));
			CHECK(KindAt(tokens, second.find("\"z\"")) == WuiCodeTokenKind::String);
		}

		{
			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			const std::string open = "local x = 1 --[[ note";
			LuauHighlighter::HighlightLine(open, state, tokens);
			CHECK(state.BlockCommentLevel == 0);
			CHECK(HasToken(tokens, open.find("--[["), open.size(), WuiCodeTokenKind::Comment));

			const std::string middle = "still comment -- [[ not a string";
			LuauHighlighter::HighlightLine(middle, state, tokens);
			CHECK(state.BlockCommentLevel == 0);
			CHECK(tokens.size() == 1 && tokens[0].Kind == WuiCodeTokenKind::Comment
				&& tokens[0].StartByte == 0 && tokens[0].EndByte == middle.size());

			const std::string close = "end ]] local y = 2";
			LuauHighlighter::HighlightLine(close, state, tokens);
			CheckWellFormed(tokens, close.size());
			CHECK(state.BlockCommentLevel == -1);
			CHECK(HasToken(tokens, 0, close.find("]]") + 2, WuiCodeTokenKind::Comment));
			CHECK(KindAt(tokens, close.find("local")) == WuiCodeTokenKind::Keyword);
			CHECK(KindAt(tokens, close.find('2')) == WuiCodeTokenKind::Number);
		}
		{
			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			const std::string open = "--[==[ long comment";
			LuauHighlighter::HighlightLine(open, state, tokens);
			CHECK(state.BlockCommentLevel == 2);
			const std::string close = "done ]==] local z = 3";
			LuauHighlighter::HighlightLine(close, state, tokens);
			CHECK(state.BlockCommentLevel == -1);
			CHECK(HasToken(tokens, 0, close.find("]==]") + 4, WuiCodeTokenKind::Comment));
			const std::string almost = "done ]] still comment";
			LuauHighlightState reopened { 2, -1 };
			LuauHighlighter::HighlightLine(almost, reopened, tokens);
			CHECK(reopened.BlockCommentLevel == 2);
			CHECK(tokens.size() == 1 && tokens[0].Kind == WuiCodeTokenKind::Comment);
		}

		{
			WuiTextBuffer buffer;
			buffer.SetText("local a = 1\n--[[ c\nstill\n]] local b = 2\n");
			LuauHighlightCache cache;
			cache.Update(buffer);
			CHECK(cache.LineCount() == 5);
			CHECK(cache.Tokens(2).size() == 1 && cache.Tokens(2)[0].Kind == WuiCodeTokenKind::Comment);
			CHECK(HasToken(cache.Tokens(3), 0, 2, WuiCodeTokenKind::Comment));
			CHECK(KindAt(cache.Tokens(3), 13) == WuiCodeTokenKind::Number);

			{
				const std::string& text = buffer.Text();
				const std::pair<std::size_t, std::size_t> range = buffer.LineRange(1);
				const std::string_view view(text.data() + range.first, range.second - range.first);
				const std::vector<WuiCodeToken>* found = cache.Find(view);
				CHECK(found != nullptr);
				CHECK(found->size() == 1 && (*found)[0].Kind == WuiCodeTokenKind::Comment);
				const std::string_view unknown = "not in buffer at all";
				CHECK(cache.Find(unknown) == nullptr);
			}

			buffer.SetText("local a = 1\n--[[ c\nstill\n]] local b = 3\n");
			cache.Update(buffer);
			CHECK(KindAt(cache.Tokens(3), 13) == WuiCodeTokenKind::Number);
			CHECK(HasToken(cache.Tokens(3), 0, 2, WuiCodeTokenKind::Comment));
			CHECK(cache.Tokens(2).size() == 1 && cache.Tokens(2)[0].Kind == WuiCodeTokenKind::Comment);

			buffer.SetText("local a = 1 --[[\nstill\nstill2 ]]\nlocal c = 4\n");
			cache.Update(buffer);
			CHECK(cache.Tokens(1).size() == 1 && cache.Tokens(1)[0].Kind == WuiCodeTokenKind::Comment);
			CHECK(cache.Tokens(2).size() == 1 && cache.Tokens(2)[0].Kind == WuiCodeTokenKind::Comment);
			CHECK(KindAt(cache.Tokens(3), 0) == WuiCodeTokenKind::Keyword);

			cache.Clear();
			CHECK(cache.LineCount() == -1 && cache.Tokens(0).empty());
		}

		{
			std::string script;
			for (int i = 0; i < 10000; ++i)
				script += "local value_" + std::to_string(i) + " = " + std::to_string(i)
					+ " --[[ note " + std::to_string(i) + " ]]\n";
			WuiTextBuffer buffer;
			buffer.SetText(script);
			LuauHighlightCache cache;
			const auto start = std::chrono::steady_clock::now();
			cache.Update(buffer);
			const auto finish = std::chrono::steady_clock::now();
			const double milliseconds =
				std::chrono::duration<double, std::milli>(finish - start).count();
			std::size_t tokenCount = 0;
			for (int line = 0; line < cache.LineCount(); ++line)
				tokenCount += cache.Tokens(line).size();
			std::printf("World.LuauHighlighter: 10k lines (%zu bytes) tokenized in %.3f ms (%zu tokens)\n",
				buffer.Text().size(), milliseconds, tokenCount);
			CHECK(cache.LineCount() == 10001);
			CHECK(tokenCount >= 10000 * 3);
		}

		{
			LuauEngineTypeSet engineTypes;
			engineTypes.Set({ "vec2", "vec3", "vec4", "mat3", "mat4", "Entity", "WorldScript" });
			CHECK(!engineTypes.Empty() && engineTypes.Contains("vec3") && !engineTypes.Contains("ui"));

			const std::string code = "local v = vec3.new(1.0, 0.0, 0.0)";
			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			LuauHighlighter::HighlightLine(code, state, tokens, &engineTypes);
			CHECK(KindAt(tokens, code.find("vec3")) == WuiCodeTokenKind::EngineType);
			CHECK(KindAt(tokens, code.find("new")) == WuiCodeTokenKind::Function);

			const std::string member = "transform.Location = vec3.new(0.0)";
			tokens.clear();
			LuauHighlighter::HighlightLine(member, state, tokens, &engineTypes);
			CHECK(KindAt(tokens, member.find("Location")) == WuiCodeTokenKind::Default);
			CHECK(KindAt(tokens, member.find("transform")) == WuiCodeTokenKind::Default);
			CHECK(KindAt(tokens, member.find("vec3")) == WuiCodeTokenKind::EngineType);

			const std::string globals = "Entity.new() ui.panel()";
			tokens.clear();
			LuauHighlighter::HighlightLine(globals, state, tokens, &engineTypes);
			CHECK(KindAt(tokens, globals.find("Entity")) == WuiCodeTokenKind::EngineType);
			CHECK(KindAt(tokens, globals.find("ui")) == WuiCodeTokenKind::Global);

			const std::string quoted = "local s = \"vec3\" -- vec3 comment";
			tokens.clear();
			LuauHighlighter::HighlightLine(quoted, state, tokens, &engineTypes);
			CHECK(KindAt(tokens, quoted.find("\"vec3\"") + 1) == WuiCodeTokenKind::String);
			CHECK(KindAt(tokens, quoted.find("comment")) == WuiCodeTokenKind::Comment);

			tokens.clear();
			LuauHighlighter::HighlightLine(code, state, tokens);
			CHECK(KindAt(tokens, code.find("vec3")) == WuiCodeTokenKind::Default);
		}

		{
			LuauFileSymbolSet fileSymbols;
			fileSymbols.Set({ "a" }, { "Level" });
			CHECK(!fileSymbols.Empty());
			CHECK(fileSymbols.ContainsLocal("a") && !fileSymbols.ContainsField("a"));
			CHECK(fileSymbols.ContainsField("Level") && !fileSymbols.ContainsLocal("Level"));
			CHECK(fileSymbols.Hash() != 0);

			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;

			const std::string key = "        Level = 3,";
			LuauHighlighter::HighlightLine(key, state, tokens, nullptr, &fileSymbols);
			CHECK(KindAt(tokens, key.find("Level")) == WuiCodeTokenKind::Field);
			CHECK(KindAt(tokens, key.find('3')) == WuiCodeTokenKind::Number);

			const std::string inlineKey = "local t = { Level = 1 }";
			tokens.clear();
			LuauHighlighter::HighlightLine(inlineKey, state, tokens, nullptr, &fileSymbols);
			CHECK(KindAt(tokens, inlineKey.find("Level")) == WuiCodeTokenKind::Field);

			const std::string member = "local x = self.ExtraInfo.Level";
			tokens.clear();
			LuauHighlighter::HighlightLine(member, state, tokens, nullptr, &fileSymbols);
			CHECK(KindAt(tokens, member.find("Level")) == WuiCodeTokenKind::Field);
			CHECK(KindAt(tokens, member.find("ExtraInfo")) == WuiCodeTokenKind::Default);

			const std::string service = "local s = Level.Primary()";
			tokens.clear();
			LuauHighlighter::HighlightLine(service, state, tokens, nullptr, &fileSymbols);
			CHECK(KindAt(tokens, service.find("Level")) == WuiCodeTokenKind::Global);
			CHECK(KindAt(tokens, service.find("Primary")) == WuiCodeTokenKind::Function);

			const std::string localDecl = "local a = 1";
			tokens.clear();
			LuauHighlighter::HighlightLine(localDecl, state, tokens, nullptr, &fileSymbols);
			CHECK(KindAt(tokens, localDecl.find("a = ")) == WuiCodeTokenKind::Default);
			const std::string localUse = "a = a + 1";
			tokens.clear();
			LuauHighlighter::HighlightLine(localUse, state, tokens, nullptr, &fileSymbols);
			CHECK(KindAt(tokens, 0) == WuiCodeTokenKind::Default);

			LuauEngineTypeSet engineTypes;
			engineTypes.Set({ "vec3" });
			const std::string engine = "local v = vec3.new(Level.Primary())";
			tokens.clear();
			LuauHighlighter::HighlightLine(engine, state, tokens, &engineTypes, &fileSymbols);
			CHECK(KindAt(tokens, engine.find("vec3")) == WuiCodeTokenKind::EngineType);
			CHECK(KindAt(tokens, engine.find("Level")) == WuiCodeTokenKind::Global);

			tokens.clear();
			LuauHighlighter::HighlightLine(key, state, tokens);
			CHECK(KindAt(tokens, key.find("Level")) == WuiCodeTokenKind::Global);
			tokens.clear();
			LuauHighlighter::HighlightLine(member, state, tokens);
			CHECK(KindAt(tokens, member.find("Level")) == WuiCodeTokenKind::Global);
		}

		{
			LuauCompletionIndex index;
			index.SetFileSource(
				"---@class PlayerScript : WorldScript\n"
				"---@field Speed number 移动速度\n"
				"local PlayerScript = {\n"
				"    Speed = 5.0,\n"
				"    InferredStats = {\n"
				"        Level = 3,\n"
				"    },\n"
				"}\n");
			std::vector<std::string> locals;
			std::vector<std::string> fields;
			index.CollectFileSymbols(locals, fields);
			LuauFileSymbolSet fileSymbols;
			fileSymbols.Set(std::move(locals), std::move(fields));
			CHECK(fileSymbols.ContainsLocal("PlayerScript"));
			CHECK(fileSymbols.ContainsField("Speed"));
			CHECK(fileSymbols.ContainsField("Level"));
			CHECK(!fileSymbols.ContainsLocal("Level"));

			LuauHighlightState state;
			std::vector<WuiCodeToken> tokens;
			const std::string field = "        Level = 3,";
			LuauHighlighter::HighlightLine(field, state, tokens, nullptr, &fileSymbols);
			CHECK(KindAt(tokens, field.find("Level")) == WuiCodeTokenKind::Field);
			const std::string service = "local s = Level.Primary()";
			tokens.clear();
			LuauHighlighter::HighlightLine(service, state, tokens, nullptr, &fileSymbols);
			CHECK(KindAt(tokens, service.find("Level")) == WuiCodeTokenKind::Global);

			LuauCompletionIndex empty;
			empty.SetFileSource("");
			std::vector<std::string> emptyLocals;
			std::vector<std::string> emptyFields;
			empty.CollectFileSymbols(emptyLocals, emptyFields);
			CHECK(emptyLocals.empty() && emptyFields.empty());
		}

		{
			WuiTextBuffer buffer;
			buffer.SetText("Level = 3\n");
			LuauHighlightCache cache;
			cache.Update(buffer);
			CHECK(KindAt(cache.Tokens(0), 0) == WuiCodeTokenKind::Global);
			cache.SetFileSymbols({}, { "Level" });
			CHECK(cache.FileSymbols().ContainsField("Level"));
			cache.Update(buffer);
			CHECK(KindAt(cache.Tokens(0), 0) == WuiCodeTokenKind::Field);
			cache.SetFileSymbols({}, {});
			cache.Update(buffer);
			CHECK(KindAt(cache.Tokens(0), 0) == WuiCodeTokenKind::Global);
			CHECK(cache.FileSymbols().Empty());
		}

		std::printf("World.LuauHighlighter: all checks passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.LuauHighlighter: FAILED: %s\n", error.what());
		return 1;
	}
}
