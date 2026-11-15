#pragma once

//
//

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace World
{
	namespace SlangFormatDetail
	{
		struct LineScan
		{
			std::string Text;
			std::string_view Trimmed;
			std::size_t IndentBytes = 0;
			bool Blank = true;
			bool LeadingClose = false;
			bool Directive = false;
			int Open = 0;
			int Close = 0;
			bool BlockComment = false;
		};

		inline bool IsSpace(char c)
		{
			return c == ' ' || c == '\t' || c == '\r';
		}

		inline LineScan ScanLine(std::string_view raw, int indentSize, bool& inBlockComment)
		{
			LineScan scan;
			scan.Text.reserve(raw.size() + 8);
			std::size_t index = 0;
			bool inString = false;
			bool inLineComment = false;
			bool firstCode = true;
			for (; index < raw.size(); ++index)
			{
				const char c = raw[index];
				if (inLineComment)
				{
					scan.Text.push_back(c);
					continue;
				}
				if (inBlockComment)
				{
					scan.Text.push_back(c);
					if (c == '*' && index + 1 < raw.size() && raw[index + 1] == '/')
					{
						scan.Text.push_back('/');
						++index;
						inBlockComment = false;
					}
					continue;
				}
				if (inString)
				{
					scan.Text.push_back(c);
					if (c == '\\' && index + 1 < raw.size())
					{
						scan.Text.push_back(raw[index + 1]);
						++index;
						continue;
					}
					if (c == '"')
						inString = false;
					continue;
				}
				if (c == '/' && index + 1 < raw.size() && raw[index + 1] == '/')
				{
					inLineComment = true;
					scan.Text.append("//");
					++index;
					continue;
				}
				if (c == '/' && index + 1 < raw.size() && raw[index + 1] == '*')
				{
					inBlockComment = true;
					scan.Text.append("/*");
					++index;
					continue;
				}
				if (c == '"')
					inString = true;
				if (c != ' ' && c != '\t')
				{
					if (firstCode)
					{
						firstCode = false;
						scan.LeadingClose = (c == '}');
						scan.Directive = (c == '#');
					}
					if (c == '{')
						++scan.Open;
					else if (c == '}')
						++scan.Close;
				}
				if (c == '\t')
				{
					scan.Text.append(static_cast<std::size_t>(std::max(1, indentSize)), ' ');
					continue;
				}
				scan.Text.push_back(c);
			}
			scan.BlockComment = inBlockComment;
			while (!scan.Text.empty() && IsSpace(scan.Text.back()))
				scan.Text.pop_back();
			std::size_t first = 0;
			while (first < scan.Text.size() && (scan.Text[first] == ' ' || scan.Text[first] == '\t'))
				++first;
			scan.IndentBytes = first;
			scan.Trimmed = std::string_view(scan.Text).substr(first);
			scan.Blank = scan.Trimmed.empty();
			if (scan.Trimmed.size() > 3 && scan.Trimmed[0] == '/' && scan.Trimmed[1] == '/'
				&& scan.Trimmed[2] == '!')
			{
				std::size_t body = 3;
				while (body < scan.Trimmed.size() && (scan.Trimmed[body] == ' ' || scan.Trimmed[body] == '\t'))
					++body;
				if (body < scan.Trimmed.size())
				{
					const std::string normalized = std::string("//! ") + std::string(scan.Trimmed.substr(body));
					scan.Text = scan.Text.substr(0, scan.IndentBytes) + normalized;
					scan.Trimmed = std::string_view(scan.Text).substr(scan.IndentBytes);
				}
			}
			return scan;
		}
	}

	inline std::string FormatSlangSource(std::string_view source, int indentSize = 4)
	{
		if (indentSize <= 0)
			indentSize = 4;
		if (source.empty())
			return std::string();
		const std::size_t firstNewline = source.find('\n');
		const bool crlf = firstNewline != std::string_view::npos && firstNewline > 0
			&& source[firstNewline - 1] == '\r';
		const std::string_view newline = crlf ? std::string_view("\r\n") : std::string_view("\n");

		std::string out;
		out.reserve(source.size() + 16);
		int level = 0;
		int blankRun = 0;
		bool inBlockComment = false;
		std::size_t start = 0;
		for (;;)
		{
			const std::size_t end = source.find('\n', start);
			const bool last = end == std::string_view::npos;
			std::string_view raw = source.substr(start, (last ? source.size() : end) - start);
			if (!raw.empty() && raw.back() == '\r')
				raw.remove_suffix(1);
			const SlangFormatDetail::LineScan scan =
				SlangFormatDetail::ScanLine(raw, indentSize, inBlockComment);
			if (scan.Blank)
			{
				++blankRun;
			}
			else
			{
				const int keep = blankRun <= 2 ? blankRun : 1;
				for (int blank = 0; blank < keep; ++blank)
					out += newline;
				blankRun = 0;
				const int indent = scan.Directive
					? 0 : std::max(0, level - (scan.LeadingClose ? 1 : 0));
				out.append(static_cast<std::size_t>(indent * indentSize), ' ');
				out.append(scan.Text.substr(scan.IndentBytes));
				out += newline;
				if (!scan.Directive)
					level = std::max(0, level + scan.Open - scan.Close);
			}
			if (last)
				break;
			start = end + 1;
		}
		while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
			out.pop_back();
		out += newline;
		return out;
	}
}
