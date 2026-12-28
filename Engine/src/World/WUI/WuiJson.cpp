#include "wldpch.h"
#include "World/WUI/WuiJson.h"

#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <sstream>

namespace World::Wui
{
	bool AppendJsonUnicode(const std::string& text, size_t& offset, std::string& value)
	{
		auto cursor = offset;
		const auto unit = [&](uint32_t& code) {
			if (cursor > text.size() || text.size() - cursor < 4) return false;
			code = 0;
			for (int i = 0; i < 4; ++i)
			{
				const auto ch = text[cursor++];
				code <<= 4;
				if (ch >= '0' && ch <= '9') code |= ch - '0';
				else if (ch >= 'a' && ch <= 'f') code |= ch - 'a' + 10;
				else if (ch >= 'A' && ch <= 'F') code |= ch - 'A' + 10;
				else return false;
			}
			return true;
		};
		uint32_t code = 0;
		if (!unit(code) || (code >= 0xdc00 && code <= 0xdfff)) return false;
		if (code >= 0xd800 && code <= 0xdbff)
		{
			if (text.compare(cursor, 2, "\\u") != 0) return false;
			cursor += 2;
			uint32_t low = 0;
			if (!unit(low) || low < 0xdc00 || low > 0xdfff) return false;
			code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
		}
		offset = cursor;
		if (code < 0x80) value.push_back(static_cast<char>(code));
		else
		{
			const int extra = code < 0x800 ? 1 : (code < 0x10000 ? 2 : 3);
			const unsigned lead = extra == 1 ? 0xc0 : (extra == 2 ? 0xe0 : 0xf0);
			value.push_back(static_cast<char>(lead | (code >> (6 * extra))));
			for (int i = extra - 1; i >= 0; --i)
				value.push_back(static_cast<char>(0x80 | ((code >> (6 * i)) & 0x3f)));
		}
		return true;
	}

	JsonValue JsonValue::Null() { return {}; }
	JsonValue JsonValue::MakeBool(bool value)
	{
		JsonValue node;
		node.type = Type::Bool;
		node.Bool = value;
		return node;
	}
	JsonValue JsonValue::MakeNumber(double value)
	{
		JsonValue node;
		node.type = Type::Number;
		node.Number = value;
		return node;
	}
	JsonValue JsonValue::MakeString(std::string value)
	{
		JsonValue node;
		node.type = Type::String;
		node.String = std::move(value);
		return node;
	}

	const JsonValue* JsonValue::Find(const std::string& key) const
	{
		if (type != Type::Object)
			return nullptr;
		for (const auto& [name, value] : Object)
			if (name == key)
				return &value;
		return nullptr;
	}

	bool JsonValue::AsBool(bool fallback) const
	{
		return type == Type::Bool ? Bool : fallback;
	}

	double JsonValue::AsNumber(double fallback) const
	{
		return type == Type::Number ? Number : fallback;
	}

	std::string JsonValue::AsString(const std::string& fallback) const
	{
		return type == Type::String ? String : fallback;
	}

	namespace
	{
		void AppendEscaped(std::string& out, const std::string& text)
		{
			for (unsigned char c : text)
			{
				switch (c)
				{
					case '"': out += "\\\""; break;
					case '\\': out += "\\\\"; break;
					case '\n': out += "\\n"; break;
					case '\r': out += "\\r"; break;
					case '\t': out += "\\t"; break;
					default:
						if (c < 0x20)
						{
							char buffer[8];
							std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
							out += buffer;
						}
						else
							out.push_back(static_cast<char>(c));
				}
			}
		}
	}

	void JsonValue::Dump(std::string& out, int depth) const
	{
		switch (type)
		{
			case Type::Null: out += "null"; break;
			case Type::Bool: out += Bool ? "true" : "false"; break;
			case Type::Number:
			{
				std::ostringstream stream;
				stream << Number;
				out += stream.str();
				break;
			}
			case Type::String:
				out += '"';
				AppendEscaped(out, String);
				out += '"';
				break;
			case Type::Array:
			{
				out += '[';
				for (size_t i = 0; i < Array.size(); ++i)
				{
					if (i) out += ',';
					Array[i].Dump(out, depth + 1);
				}
				out += ']';
				break;
			}
			case Type::Object:
			{
				out += '{';
				for (size_t i = 0; i < Object.size(); ++i)
				{
					if (i) out += ',';
					out += '"';
					AppendEscaped(out, Object[i].first);
					out += "\":";
					Object[i].second.Dump(out, depth + 1);
				}
				out += '}';
				break;
			}
		}
	}

	std::string JsonValue::Dump() const
	{
		std::string out;
		Dump(out, 0);
		return out;
	}

	namespace
	{
		class JsonParser
		{
		public:
			explicit JsonParser(const std::string& text) : m_Text(text) {}

			std::optional<JsonValue> Parse(std::string* error)
			{
				SkipWhitespace();
				auto value = ParseValue(error);
				if (!value)
					return std::nullopt;
				SkipWhitespace();
				if (!AtEnd())
				{
					*error = "trailing characters at offset " + std::to_string(m_Index);
					return std::nullopt;
				}
				return value;
			}

		private:
			bool AtEnd() const { return m_Index >= m_Text.size(); }
			char Peek() const { return m_Text[m_Index]; }
			char Take() { return m_Text[m_Index++]; }

			void SkipWhitespace()
			{
				while (!AtEnd())
				{
					const char c = Peek();
					if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { Take(); continue; }
					break;
				}
			}

			bool Expect(char expected, std::string* error)
			{
				if (AtEnd() || Peek() != expected)
				{
					*error = "expected '" + std::string(1, expected) + "' at offset " + std::to_string(m_Index);
					return false;
				}
				Take();
				return true;
			}

			std::optional<JsonValue> ParseValue(std::string* error)
			{
				if (AtEnd())
				{
					*error = "unexpected end of input";
					return std::nullopt;
				}
				switch (Peek())
				{
					case '{': return ParseObject(error);
					case '[': return ParseArray(error);
					case '"': return ParseString(error);
					case 't': return ParseLiteral("true", JsonValue::MakeBool(true), error);
					case 'f': return ParseLiteral("false", JsonValue::MakeBool(false), error);
					case 'n': return ParseLiteral("null", JsonValue::Null(), error);
					default: return ParseNumber(error);
				}
			}

			std::optional<JsonValue> ParseLiteral(const char* literal, JsonValue value, std::string* error)
			{
				for (const char* p = literal; *p; ++p)
				{
					if (AtEnd() || Take() != *p)
					{
						*error = "invalid literal at offset " + std::to_string(m_Index);
						return std::nullopt;
					}
				}
				return value;
			}

			std::optional<JsonValue> ParseObject(std::string* error)
			{
				Take(); // '{'
				JsonValue object;
				object.type = JsonValue::Type::Object;
				SkipWhitespace();
				if (!AtEnd() && Peek() == '}')
				{
					Take();
					return object;
				}
				while (true)
				{
					SkipWhitespace();
					auto key = ParseString(error);
					if (!key)
						return std::nullopt;
					SkipWhitespace();
					if (!Expect(':', error))
						return std::nullopt;
					SkipWhitespace();
					auto value = ParseValue(error);
					if (!value)
						return std::nullopt;
					object.Object.emplace_back(key->String, std::move(*value));
					SkipWhitespace();
					if (!AtEnd() && Peek() == ',')
					{
						Take();
						continue;
					}
					if (!Expect('}', error))
						return std::nullopt;
					return object;
				}
			}

			std::optional<JsonValue> ParseArray(std::string* error)
			{
				Take(); // '['
				JsonValue array;
				array.type = JsonValue::Type::Array;
				SkipWhitespace();
				if (!AtEnd() && Peek() == ']')
				{
					Take();
					return array;
				}
				while (true)
				{
					SkipWhitespace();
					auto value = ParseValue(error);
					if (!value)
						return std::nullopt;
					array.Array.push_back(std::move(*value));
					SkipWhitespace();
					if (!AtEnd() && Peek() == ',')
					{
						Take();
						continue;
					}
					if (!Expect(']', error))
						return std::nullopt;
					return array;
				}
			}

			std::optional<JsonValue> ParseString(std::string* error)
			{
				Take(); // '"'
				std::string text;
				while (!AtEnd())
				{
					const char c = Take();
					if (c == '"')
						return JsonValue::MakeString(std::move(text));
					if (c != '\\')
					{
						text.push_back(c);
						continue;
					}
					if (AtEnd())
						break;
					const char escape = Take();
					switch (escape)
					{
						case '"': text.push_back('"'); break;
						case '\\': text.push_back('\\'); break;
						case '/': text.push_back('/'); break;
						case 'n': text.push_back('\n'); break;
						case 'r': text.push_back('\r'); break;
						case 't': text.push_back('\t'); break;
						case 'b': text.push_back('\b'); break;
						case 'f': text.push_back('\f'); break;
						case 'u':
							if (!AppendJsonUnicode(m_Text, m_Index, text))
							{
								*error = "invalid Unicode escape";
								return std::nullopt;
							}
							break;
						default:
							*error = "invalid escape character";
							return std::nullopt;
					}
				}
				*error = "unterminated string";
				return std::nullopt;
			}

			std::optional<JsonValue> ParseNumber(std::string* error)
			{
				const size_t start = m_Index;
				if (!AtEnd() && (Peek() == '-' || Peek() == '+'))
					Take();
				bool anyDigit = false;
				while (!AtEnd() && Peek() >= '0' && Peek() <= '9')
				{
					Take();
					anyDigit = true;
				}
				if (!AtEnd() && Peek() == '.')
				{
					Take();
					while (!AtEnd() && Peek() >= '0' && Peek() <= '9') { Take(); anyDigit = true; }
				}
				if (!AtEnd() && (Peek() == 'e' || Peek() == 'E'))
				{
					Take();
					if (!AtEnd() && (Peek() == '+' || Peek() == '-')) Take();
					while (!AtEnd() && Peek() >= '0' && Peek() <= '9') { Take(); anyDigit = true; }
				}
				if (!anyDigit)
				{
					*error = "invalid number at offset " + std::to_string(start);
					return std::nullopt;
				}
				return JsonValue::MakeNumber(std::strtod(m_Text.c_str() + start, nullptr));
			}

			const std::string& m_Text;
			size_t m_Index = 0;
		};
	}

	std::optional<JsonValue> JsonValue::Parse(const std::string& text, std::string* error)
	{
		JsonParser parser(text);
		return parser.Parse(error);
	}
}
