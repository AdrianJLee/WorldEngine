#include "wldpch.h"

#include "World/Renderer/MaterialParams.h"

#include "World/Renderer/MaterialSurface.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		constexpr uint32_t kParamBlobAlignment = 16;
		constexpr uint32_t kScalarSize = 4;
		constexpr const char* kParamPermutationKey = "material-params";

		std::string Trim(const std::string& text)
		{
			const size_t begin = text.find_first_not_of(" \t\r\n");
			if (begin == std::string::npos)
				return {};
			const size_t end = text.find_last_not_of(" \t\r\n");
			return text.substr(begin, end - begin + 1);
		}

		std::string QuoteAnnotationText(const std::string& value)
		{
			std::string out;
			out.reserve(value.size() + 2);
			out.push_back('"');
			for (const char ch : value)
			{
				if (ch == '\\' || ch == '"')
				{
					out.push_back('\\');
					out.push_back(ch);
				}
				else if (ch == '\n')
				{
					out += "\\n";
				}
				else
				{
					out.push_back(ch);
				}
			}
			out.push_back('"');
			return out;
		}

		std::string TruncateDocText(const std::string& text)
		{
			if (text.size() <= kMaxMaterialParamDocBytes)
				return text;
			size_t end = kMaxMaterialParamDocBytes;
			while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u)
				--end;
			return text.substr(0, end);
		}

		size_t FindAnnotationCommentStart(const std::string& text, size_t from)
		{
			bool inString = false;
			for (size_t index = from; index + 1 < text.size(); ++index)
			{
				const char ch = text[index];
				if (inString)
				{
					if (ch == '\\')
					{
						++index;
						continue;
					}
					if (ch == '"')
						inString = false;
					continue;
				}
				if (ch == '"')
				{
					inString = true;
					continue;
				}
				if (ch == '/' && text[index + 1] == '/'
					&& (index == from || text[index - 1] == ' ' || text[index - 1] == '\t'))
					return index;
			}
			return std::string::npos;
		}

		bool IsIdentifierStart(char ch)
		{
			return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_';
		}

		bool IsIdentifierBody(char ch)
		{
			return IsIdentifierStart(ch) || (ch >= '0' && ch <= '9');
		}

		bool IsValidIdentifier(const std::string& text)
		{
			if (text.empty() || !IsIdentifierStart(text.front()))
				return false;
			for (const char ch : text)
				if (!IsIdentifierBody(ch))
					return false;
			return true;
		}

		const char* const kReservedParamNames[] = {
			"Surface", "MaterialInputs", "SurfaceVSInput", "SurfaceVSOutput",
			"SurfaceInstancedInput", "SurfaceSkinnedInput", "SurfacePSOutput", "GpuLight",
			"VSMain", "VSMainInstanced", "VSMainSkinned", "PSMain", "PSShadow",
			"WeApplySurfaceAlphaTest", "Evaluate",
			"MakeDefaultSurface", "BuildVSOutput", "BuildMaterialInputs",
			"ResolveShadingNormal", "EvaluateEngineLighting", "ApplyEngineFog",
			"WeLinearizeColor", "WeDefaultNormal", "ComputeSkinPalette",
			"SampleDirectionalShadow", "MaterialParams",
			"input", "output", "surface", "materialInputs", "instance", "materialParams",
		};

		bool IsReservedParamName(const std::string& name)
		{
			if (name.rfind("u_", 0) == 0)
				return true;
			for (const char* reserved : kReservedParamNames)
				if (name == reserved)
					return true;
			return false;
		}

		std::string MakeError(uint32_t line, size_t column, const std::string& reason)
		{
			return std::to_string(line) + ":" + std::to_string(column) + ": " + reason;
		}

		std::string Join(const std::vector<std::string>& parts)
		{
			std::string out;
			for (const std::string& part : parts)
			{
				if (!out.empty())
					out.append("; ");
				out.append(part);
			}
			return out;
		}

		std::vector<std::string> SplitCommaList(const std::string& text)
		{
			std::vector<std::string> parts;
			std::string current;
			for (const char ch : text)
			{
				if (ch == ',')
				{
					parts.push_back(Trim(current));
					current.clear();
				}
				else
				{
					current.push_back(ch);
				}
			}
			parts.push_back(Trim(current));
			return parts;
		}

		bool ParseNumber(const std::string& rawText, double* out)
		{
			std::string text = Trim(rawText);
			if (text.empty())
				return false;
			if (text.back() == 'f' || text.back() == 'F')
				text.pop_back();
			if (text.empty())
				return false;
			if (text.find_first_not_of("+-.0123456789eE") != std::string::npos)
				return false;
			char* end = nullptr;
			const double value = std::strtod(text.c_str(), &end);
			if (end == nullptr || *end != '\0' || !std::isfinite(value))
				return false;
			if (out) *out = value;
			return true;
		}

		std::string FormatFloat(float value)
		{
			if (std::isfinite(value))
			{
				char buffer[64] = {};
				const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), value);
				if (result.ec == std::errc())
					return std::string(buffer, result.ptr);
			}
			std::ostringstream stream;
			stream.precision(6);
			stream << std::fixed << value;
			std::string text = stream.str();
			while (text.size() > 3 && text.back() == '0' && text[text.size() - 2] != '.')
				text.pop_back();
			return text;
		}

		bool ParseIntText(const std::string& rawText, int* out)
		{
			const std::string text = Trim(rawText);
			if (text.empty() || text.back() == 'f' || text.back() == 'F')
				return false;
			int value = 0;
			const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
			if (result.ec != std::errc() || result.ptr != text.data() + text.size())
				return false;
			if (out) *out = value;
			return true;
		}

		bool ParseBoolText(const std::string& rawText, bool* out)
		{
			const std::string text = Trim(rawText);
			if (text == "true" || text == "True" || text == "TRUE" || text == "1")
			{
				if (out) *out = true;
				return true;
			}
			if (text == "false" || text == "False" || text == "FALSE" || text == "0")
			{
				if (out) *out = false;
				return true;
			}
			return false;
		}

		int ComponentCount(ParamType type)
		{
			switch (type)
			{
				case ParamType::Vec2: return 2;
				case ParamType::Vec3: return 3;
				case ParamType::Vec4: case ParamType::Color: return 4;
				default: return 1;
			}
		}

		bool ReflectedTypeMatches(ParamType declared, const std::string& reflected)
		{
			switch (declared)
			{
				case ParamType::Float: return reflected == "float";
				case ParamType::Vec2: return reflected == "v2float" || reflected == "float2";
				case ParamType::Vec3: return reflected == "v3float" || reflected == "float3";
				case ParamType::Vec4: case ParamType::Color:
					return reflected == "v4float" || reflected == "float4";
				case ParamType::Int: return reflected == "int";
				case ParamType::Bool: return reflected == "uint" || reflected == "bool";
				case ParamType::Texture2D: return true;
			}
			return false;
		}

		ParamType DeriveTypeFromReflected(const std::string& reflected)
		{
			if (reflected == "float") return ParamType::Float;
			if (reflected == "v2float" || reflected == "float2") return ParamType::Vec2;
			if (reflected == "v3float" || reflected == "float3") return ParamType::Vec3;
			if (reflected == "v4float" || reflected == "float4") return ParamType::Vec4;
			if (reflected == "int") return ParamType::Int;
			if (reflected == "uint" || reflected == "bool") return ParamType::Bool;
			return ParamType::Float;
		}


		class AnnotationLine
		{
		public:
			AnnotationLine(const std::string& text, uint32_t lineNumber)
				: m_Text(text), m_Line(lineNumber)
			{
			}

			bool Parse(size_t startColumn)
			{
				m_Pos = startColumn;
				SkipSpaces();
				const size_t keywordColumn = m_Pos + 1;
				const std::string keyword = ReadIdentifier();
				if (keyword.empty())
					return Fail(keywordColumn, "Missing annotation directive (expected 'param')");
				if (keyword != "param")
					return Fail(keywordColumn, "Unknown annotation directive '" + keyword + "' (expected 'param')");

				SkipSpaces();
				const size_t typeColumn = m_Pos + 1;
				const std::string typeName = ReadIdentifier();
				if (!ParseParamTypeName(typeName, &m_Decl.Type))
				{
					return Fail(typeColumn, "Unknown parameter type '" + typeName
						+ "' (valid: Float/Vec2/Vec3/Vec4/Color/Int/Bool/Texture2D)");
				}

				SkipSpaces();
				const size_t nameColumn = m_Pos + 1;
				m_Decl.Name = ReadIdentifier();
				m_NameColumn = nameColumn;
				if (m_Decl.Name.empty())
					return Fail(nameColumn, "Missing parameter name");
				if (!IsUsableParamName(m_Decl.Name))
				{
					if (!IsValidIdentifier(m_Decl.Name))
						return Fail(nameColumn, "Parameter name '" + m_Decl.Name + "' is not a valid HLSL identifier");
					return Fail(nameColumn, "Parameter name '" + m_Decl.Name
						+ "' conflicts with a reserved engine template/uniform name (u_ prefix and template identifiers are reserved)");
				}

				SkipSpaces();
				const size_t equalColumn = m_Pos + 1;
				if (m_Pos >= m_Text.size() || m_Text[m_Pos] != '=')
					return Fail(equalColumn, "Missing default value (requires '= <default>')");
				++m_Pos;
				SkipSpaces();
				const size_t defaultColumn = m_Pos + 1;
				const size_t defaultEnd = FindOptionStart();
				std::string defaultText = Trim(m_Text.substr(m_Pos, defaultEnd - m_Pos));
				m_Pos = defaultEnd;
				if (defaultText.empty())
					return Fail(equalColumn, "Missing default value (requires '= <default>')");
				if (defaultText.front() == '"')
				{
					std::string unquoted;
					if (!Unquote(defaultText, &unquoted))
						return Fail(defaultColumn, "Unclosed quote in default value");
					defaultText = unquoted;
				}

				std::string normalized;
				std::string reason;
				if (!NormalizeParamValue(m_Decl.Type, defaultText, &normalized, &reason))
					return Fail(defaultColumn, "Default value '" + defaultText + "' is invalid:" + reason);
				m_Decl.Default = normalized;

				if (!ParseOptions())
					return false;
				return ApplyRangeToDefault(defaultColumn);
			}

			const MaterialParamDecl& Decl() const { return m_Decl; }
			const std::string& Error() const { return m_Error; }
			size_t NameColumn() const { return m_NameColumn; }

		private:
			bool Fail(size_t column, const std::string& reason)
			{
				m_Error = MakeError(m_Line, column, reason);
				return false;
			}

			static bool IsSpace(char ch) { return ch == ' ' || ch == '\t'; }

			void SkipSpaces()
			{
				while (m_Pos < m_Text.size() && IsSpace(m_Text[m_Pos]))
					++m_Pos;
			}

			std::string ReadIdentifier()
			{
				const size_t begin = m_Pos;
				if (m_Pos < m_Text.size() && IsIdentifierStart(m_Text[m_Pos]))
				{
					++m_Pos;
					while (m_Pos < m_Text.size() && IsIdentifierBody(m_Text[m_Pos]))
						++m_Pos;
				}
				return m_Text.substr(begin, m_Pos - begin);
			}

			size_t FindOptionStart() const
			{
				for (size_t index = m_Pos; index < m_Text.size(); ++index)
				{
					if (m_Text[index] == '"')
					{
						++index;
						while (index < m_Text.size() && m_Text[index] != '"')
							++index;
						continue;
					}
					if (m_Text[index] == '[' && (index == m_Pos || IsSpace(m_Text[index - 1])))
						return index;
					if (IsOptionBoundaryAt(index))
						return index;
				}
				return m_Text.size();
			}

			bool IsOptionBoundaryAt(size_t index) const
			{
				if (index > m_Pos && !IsSpace(m_Text[index - 1]))
					return false;
				if (index >= m_Text.size() || !IsIdentifierStart(m_Text[index]))
					return false;
				size_t cursor = index;
				while (cursor < m_Text.size() && IsIdentifierBody(m_Text[cursor]))
					++cursor;
				return cursor < m_Text.size() && m_Text[cursor] == '(';
			}

			static bool Unquote(const std::string& text, std::string* out)
			{
				if (text.size() < 2 || text.front() != '"' || text.back() != '"')
					return false;
				std::string result;
				for (size_t index = 1; index + 1 < text.size(); ++index)
				{
					if (text[index] == '\\' && index + 2 < text.size())
					{
						++index;
						result.push_back(text[index] == 'n' ? '\n' : text[index]);
						continue;
					}
					if (text[index] == '"')
						return false;
					result.push_back(text[index]);
				}
				if (out) *out = result;
				return true;
			}

			size_t FindStringEnd() const
			{
				size_t index = m_Pos + 1;
				while (index < m_Text.size())
				{
					if (m_Text[index] == '\\')
					{
						index += 2;
						continue;
					}
					if (m_Text[index] == '"')
						return index;
					++index;
				}
				return std::string::npos;
			}

			bool ParseOptions()
			{
				for (;;)
				{
					SkipSpaces();
					if (m_Pos >= m_Text.size())
						break;
					const size_t optionColumn = m_Pos + 1;
					if (m_Text[m_Pos] == '[')
					{
						const size_t close = m_Text.find(']', m_Pos);
						if (close == std::string::npos)
							return Fail(optionColumn, "Range missing ']'");
						const std::string body = m_Text.substr(m_Pos + 1, close - m_Pos - 1);
						m_Pos = close + 1;
						if (m_HasRange)
							return Fail(optionColumn, "Duplicate [min,max] range");
						if (m_Decl.Type != ParamType::Float && m_Decl.Type != ParamType::Int)
							return Fail(optionColumn, "Range [min,max] only valid for Float/Int");
						const std::vector<std::string> parts = SplitCommaList(body);
						double min = 0.0;
						double max = 0.0;
						if (parts.size() != 2 || !ParseNumber(parts[0], &min) || !ParseNumber(parts[1], &max))
							return Fail(optionColumn, "Range requires '[min,max]' with two numbers");
						if (min > max)
							return Fail(optionColumn, "Range lower bound " + parts[0] + " exceeds upper bound " + parts[1]);
						m_Decl.Min = static_cast<float>(min);
						m_Decl.Max = static_cast<float>(max);
						m_HasRange = true;
						continue;
					}

					std::string field;
					if (m_Text.compare(m_Pos, 5, "unit(") == 0) field = "unit";
					else if (m_Text.compare(m_Pos, 6, "group(") == 0) field = "group";
					else if (m_Text.compare(m_Pos, 6, "label(") == 0) field = "label";
					else if (m_Text.compare(m_Pos, 4, "doc(") == 0) field = "doc";
					else return Fail(optionColumn, "Unrecognized annotation content '" + Trim(m_Text.substr(m_Pos)) + "'");

					m_Pos += field.size() + 1;
					const size_t valueColumn = m_Pos + 1;
					if (m_Pos >= m_Text.size() || m_Text[m_Pos] != '"')
						return Fail(valueColumn, field + " requires a quoted string");
					const size_t close = FindStringEnd();
					if (close == std::string::npos)
						return Fail(valueColumn, field + " has an unclosed quote");
					std::string value;
					if (!Unquote(m_Text.substr(m_Pos, close - m_Pos + 1), &value))
						return Fail(valueColumn, field + " has an invalid string");
					m_Pos = close + 1;
					if (m_Pos >= m_Text.size() || m_Text[m_Pos] != ')')
						return Fail(m_Pos + 1, field + " is missing closing ')'");
					++m_Pos;
					if (m_SeenFields.count(field) != 0)
						return Fail(optionColumn, "Field " + field + "(...) is duplicated");
					m_SeenFields.insert(field);
					if (field == "unit") m_Decl.Unit = value;
					else if (field == "group") m_Decl.Group = value;
					else if (field == "label") m_Decl.Label = value;
					else m_Decl.Doc = TruncateDocText(value);
				}
				return true;
			}

			bool ApplyRangeToDefault(size_t defaultColumn)
			{
				if (!m_HasRange)
					return true;
				if (m_Decl.Type == ParamType::Float)
				{
					float value = 0.0f;
					if (!ParseParamFloat(m_Decl.Default, &value))
						return true;
					if (value < m_Decl.Min || value > m_Decl.Max)
					{
						return Fail(defaultColumn, "Default value " + FormatFloat(value) + " is out of range ["
							+ FormatFloat(m_Decl.Min) + ", " + FormatFloat(m_Decl.Max) + "]");
					}
				}
				else if (m_Decl.Type == ParamType::Int)
				{
					int value = 0;
					if (!ParseIntText(m_Decl.Default, &value))
						return true;
					if (static_cast<float>(value) < m_Decl.Min || static_cast<float>(value) > m_Decl.Max)
					{
						return Fail(defaultColumn, "Default value " + std::to_string(value) + " is out of range ["
							+ FormatFloat(m_Decl.Min) + ", " + FormatFloat(m_Decl.Max) + "]");
					}
				}
				return true;
			}

			const std::string& m_Text;
			uint32_t m_Line = 0;
			size_t m_Pos = 0;
			bool m_HasRange = false;
			size_t m_NameColumn = 0;
			std::string m_Error;
			MaterialParamDecl m_Decl;
			std::unordered_set<std::string> m_SeenFields;
		};

		//
		struct JsonValue
		{
			enum class Kind { Null, Bool, Number, String, Array, Object };

			Kind ValueKind = Kind::Null;
			bool Boolean = false;
			double Number = 0.0;
			std::string Text;                                          // Kind::String
			std::vector<JsonValue> Items;                              // Kind::Array
			std::vector<std::pair<std::string, JsonValue>> Members;    // Kind::Object

			const JsonValue* Find(const char* key) const
			{
				if (ValueKind != Kind::Object)
					return nullptr;
				for (const auto& member : Members)
					if (member.first == key)
						return &member.second;
				return nullptr;
			}

			bool IsNumber() const { return ValueKind == Kind::Number; }
			bool IsString() const { return ValueKind == Kind::String; }
		};

		class JsonReader
		{
		public:
			explicit JsonReader(const std::string& text) : m_Text(text) {}

			bool Parse(JsonValue* out, std::string* error)
			{
				if (!ParseValue(out, 0))
				{
					if (error) *error = m_Error.empty() ? "Reflection JSON parse failed" : m_Error;
					return false;
				}
				SkipWhitespace();
				return true;
			}

		private:
			void SkipWhitespace()
			{
				while (m_Pos < m_Text.size())
				{
					const char ch = m_Text[m_Pos];
					if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
						++m_Pos;
					else
						break;
				}
			}

			bool Fail(const char* reason)
			{
				m_Error = std::string("Reflection JSON parse failed (") + reason + ", offset "
					+ std::to_string(m_Pos) + ")";
				return false;
			}

			bool ParseValue(JsonValue* out, int depth)
			{
				if (depth > 64)
					return Fail("nesting too deep");
				SkipWhitespace();
				if (m_Pos >= m_Text.size())
					return Fail("unexpected end");
				const char ch = m_Text[m_Pos];
				if (ch == '{')
					return ParseObject(out, depth);
				if (ch == '[')
					return ParseArray(out, depth);
				if (ch == '"')
				{
					out->ValueKind = JsonValue::Kind::String;
					return ParseString(&out->Text);
				}
				if (ch == 't' || ch == 'f')
				{
					const bool value = ch == 't';
					const char* literal = value ? "true" : "false";
					const size_t length = value ? 4u : 5u;
					if (m_Text.compare(m_Pos, length, literal) != 0)
						return Fail("invalid boolean literal");
					m_Pos += length;
					out->ValueKind = JsonValue::Kind::Bool;
					out->Boolean = value;
					return true;
				}
				if (ch == 'n')
				{
					if (m_Text.compare(m_Pos, 4, "null") != 0)
						return Fail("null");
					m_Pos += 4;
					out->ValueKind = JsonValue::Kind::Null;
					return true;
				}
				return ParseNumber(out);
			}

			bool ParseObject(JsonValue* out, int depth)
			{
				out->ValueKind = JsonValue::Kind::Object;
				++m_Pos;   // '{'
				SkipWhitespace();
				if (m_Pos < m_Text.size() && m_Text[m_Pos] == '}')
				{
					++m_Pos;
					return true;
				}
				while (true)
				{
					SkipWhitespace();
					if (m_Pos >= m_Text.size() || m_Text[m_Pos] != '"')
						return Fail("invalid object key");
					std::string key;
					if (!ParseString(&key))
						return false;
					SkipWhitespace();
					if (m_Pos >= m_Text.size() || m_Text[m_Pos] != ':')
						return Fail("expected ':' in object");
					++m_Pos;
					JsonValue value;
					if (!ParseValue(&value, depth + 1))
						return false;
					out->Members.emplace_back(std::move(key), std::move(value));
					SkipWhitespace();
					if (m_Pos < m_Text.size() && m_Text[m_Pos] == ',')
					{
						++m_Pos;
						continue;
					}
					if (m_Pos < m_Text.size() && m_Text[m_Pos] == '}')
					{
						++m_Pos;
						return true;
					}
					return Fail("expected ',' or '}' in object");
				}
			}

			bool ParseArray(JsonValue* out, int depth)
			{
				out->ValueKind = JsonValue::Kind::Array;
				++m_Pos;   // '['
				SkipWhitespace();
				if (m_Pos < m_Text.size() && m_Text[m_Pos] == ']')
				{
					++m_Pos;
					return true;
				}
				while (true)
				{
					JsonValue item;
					if (!ParseValue(&item, depth + 1))
						return false;
					out->Items.push_back(std::move(item));
					SkipWhitespace();
					if (m_Pos < m_Text.size() && m_Text[m_Pos] == ',')
					{
						++m_Pos;
						continue;
					}
					if (m_Pos < m_Text.size() && m_Text[m_Pos] == ']')
					{
						++m_Pos;
						return true;
					}
					return Fail("expected ',' or ']' in array");
				}
			}

			bool ParseString(std::string* out)
			{
				++m_Pos;   // '"'
				out->clear();
				while (m_Pos < m_Text.size())
				{
					const char ch = m_Text[m_Pos++];
					if (ch == '"')
						return true;
					if (ch != '\\')
					{
						*out += ch;
						continue;
					}
					if (m_Pos >= m_Text.size())
						return Fail("invalid escape sequence");
					const char escape = m_Text[m_Pos++];
					switch (escape)
					{
						case '"': *out += '"'; break;
						case '\\': *out += '\\'; break;
						case '/': *out += '/'; break;
						case 'b': *out += '\b'; break;
						case 'f': *out += '\f'; break;
						case 'n': *out += '\n'; break;
						case 'r': *out += '\r'; break;
						case 't': *out += '\t'; break;
						case 'u':
						{
							if (m_Pos + 4 > m_Text.size())
								return Fail("invalid \\u escape");
							uint32_t code = 0;
							for (int index = 0; index < 4; ++index)
							{
								const char digit = m_Text[m_Pos + static_cast<size_t>(index)];
								code <<= 4;
								if (digit >= '0' && digit <= '9') code |= static_cast<uint32_t>(digit - '0');
								else if (digit >= 'a' && digit <= 'f') code |= static_cast<uint32_t>(digit - 'a' + 10);
								else if (digit >= 'A' && digit <= 'F') code |= static_cast<uint32_t>(digit - 'A' + 10);
								else return Fail("invalid \\u hex digits");
							}
							m_Pos += 4;
							if (code < 0x80)
								*out += static_cast<char>(code);
							else if (code < 0x800)
							{
								*out += static_cast<char>(0xC0 | (code >> 6));
								*out += static_cast<char>(0x80 | (code & 0x3F));
							}
							else
							{
								*out += static_cast<char>(0xE0 | (code >> 12));
								*out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
								*out += static_cast<char>(0x80 | (code & 0x3F));
							}
							break;
						}
						default:
							return Fail("unknown escape");
					}
				}
				return Fail("unterminated string");
			}

			bool ParseNumber(JsonValue* out)
			{
				const size_t begin = m_Pos;
				while (m_Pos < m_Text.size())
				{
					const char ch = m_Text[m_Pos];
					const bool part = (ch >= '0' && ch <= '9') || ch == '-' || ch == '+'
						|| ch == '.' || ch == 'e' || ch == 'E';
					if (!part)
						break;
					++m_Pos;
				}
				if (begin == m_Pos)
					return Fail("invalid number");
				const std::string text = m_Text.substr(begin, m_Pos - begin);
				char* end = nullptr;
				const double value = std::strtod(text.c_str(), &end);
				if (end == nullptr || *end != '\0')
					return Fail("invalid number format");
				out->ValueKind = JsonValue::Kind::Number;
				out->Number = value;
				return true;
			}

			const std::string& m_Text;
			size_t m_Pos = 0;
			std::string m_Error;
		};

		uint32_t JsonBindingNumber(const JsonValue* binding, const char* key)
		{
			if (!binding || binding->ValueKind != JsonValue::Kind::Object)
				return 0;
			const JsonValue* value = binding->Find(key);
			if (!value || !value->IsNumber() || value->Number < 0.0)
				return 0;
			return static_cast<uint32_t>(value->Number);
		}

		std::string ReflectedTypeFromJson(const JsonValue& type)
		{
			const JsonValue* kind = type.Find("kind");
			if (!kind || !kind->IsString())
				return "unknown";
			const std::string& kindText = kind->Text;
			if (kindText == "scalar")
			{
				const JsonValue* scalar = type.Find("scalarType");
				const std::string scalarText = scalar && scalar->IsString() ? scalar->Text : std::string();
				if (scalarText == "float32") return "float";
				if (scalarText == "int32") return "int";
				if (scalarText == "uint32") return "uint";
				if (scalarText == "bool") return "uint";
				if (scalarText == "float16") return "half";
				return scalarText.empty() ? std::string("scalar") : scalarText;
			}
			if (kindText == "vector")
			{
				const JsonValue* count = type.Find("elementCount");
				const uint32_t elements = count && count->IsNumber()
					? static_cast<uint32_t>(count->Number) : 0u;
				const JsonValue* element = type.Find("elementType");
				const std::string inner = element ? ReflectedTypeFromJson(*element) : std::string("float");
				return elements == 0 ? std::string("vector") : ("v" + std::to_string(elements) + inner);
			}
			if (kindText == "matrix")
				return "matrix";
			if (kindText == "resource")
			{
				const JsonValue* shape = type.Find("baseShape");
				const std::string shapeText = shape && shape->IsString() ? shape->Text : std::string();
				if (shapeText == "texture2D") return "type.2d.image";
				if (shapeText == "textureCube") return "type.cube.image";
				if (shapeText == "texture2DArray") return "type.2d.image.array";
				return shapeText.empty() ? std::string("resource") : shapeText;
			}
			if (kindText == "samplerState")
				return "sampler";
			return kindText;
		}

		//
		struct SpirvUsage
		{
			std::unordered_map<uint32_t, uint32_t> DescriptorSet;
			std::unordered_map<uint32_t, uint32_t> Binding;
			std::unordered_set<uint32_t> UniformVariables;
			std::unordered_map<uint32_t, uint64_t> Constants;
			std::vector<std::pair<uint32_t, std::vector<uint32_t>>> AccessChains;
		};

		bool ScanSpirvUsage(const std::vector<uint8_t>& spirv, SpirvUsage* out, std::string* error)
		{
			if (!out)
			{
				if (error) *error = "SPIR-V usage output is empty";
				return false;
			}
			if (spirv.size() < 20 || (spirv.size() % 4) != 0)
			{
				if (error) *error = "invalid SPIR-V binary length";
				return false;
			}
			const uint32_t* words = reinterpret_cast<const uint32_t*>(spirv.data());
			if (words[0] != 0x07230203u)
			{
				if (error) *error = "SPIR-V magic mismatch";
				return false;
			}
			const size_t wordCount = spirv.size() / 4;
			size_t index = 5;
			while (index < wordCount)
			{
				const uint32_t instruction = words[index];
				const uint32_t opcode = instruction & 0xFFFFu;
				const uint32_t length = instruction >> 16;
				if (length == 0 || index + length > wordCount)
				{
					if (error) *error = "SPIR-V instruction length out of bounds";
					return false;
				}
				const uint32_t* operands = words + index + 1;
				switch (opcode)
				{
					case 71:   // OpDecorate: target, decoration, ...
						if (length >= 3 && operands[1] == 33)        // Binding
							out->Binding[operands[0]] = operands[2];
						else if (length >= 3 && operands[1] == 34)   // DescriptorSet
							out->DescriptorSet[operands[0]] = operands[2];
						break;
					case 59:   // OpVariable: resultType, resultId, storageClass
						if (length >= 4 && operands[2] == 2)         // StorageClass Uniform
							out->UniformVariables.insert(operands[1]);
						break;
					case 43:   // OpConstant: resultType, resultId, value...
						if (length >= 4)
							out->Constants[operands[1]] = static_cast<uint64_t>(operands[2]);
						break;
					case 65:   // OpAccessChain: resultType, resultId, base, indexes...
						if (length >= 5)
						{
							std::vector<uint32_t> indexes;
							indexes.reserve(length - 4);
							for (uint32_t operand = 3; operand < length; ++operand)
								indexes.push_back(operands[operand]);
							out->AccessChains.emplace_back(operands[2], std::move(indexes));
						}
						break;
					default:
						break;
				}
				index += length;
			}
			return true;
		}
		uint32_t RoundUp16(uint32_t value)
		{
			return ((value + kParamBlobAlignment - 1) / kParamBlobAlignment) * kParamBlobAlignment;
		}

		bool ReadTextFile(const fs::path& path, std::string& out)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
				return false;
			std::ostringstream buffer;
			buffer << stream.rdbuf();
			out = buffer.str();
			return true;
		}
	}

	const char* ParamTypeName(ParamType type)
	{
		switch (type)
		{
			case ParamType::Float: return "Float";
			case ParamType::Vec2: return "Vec2";
			case ParamType::Vec3: return "Vec3";
			case ParamType::Vec4: return "Vec4";
			case ParamType::Color: return "Color";
			case ParamType::Int: return "Int";
			case ParamType::Bool: return "Bool";
			case ParamType::Texture2D: return "Texture2D";
		}
		return "Float";
	}

	bool ParseParamTypeName(const std::string& text, ParamType* out)
	{
		static const ParamType kTypes[] = {
			ParamType::Float, ParamType::Vec2, ParamType::Vec3, ParamType::Vec4,
			ParamType::Color, ParamType::Int, ParamType::Bool, ParamType::Texture2D,
		};
		for (const ParamType type : kTypes)
		{
			if (text == ParamTypeName(type))
			{
				if (out) *out = type;
				return true;
			}
		}
		return false;
	}

	bool IsTextureParamType(ParamType type)
	{
		return type == ParamType::Texture2D;
	}

	bool IsUsableParamName(const std::string& name)
	{
		return IsValidIdentifier(name) && !IsReservedParamName(name);
	}

	std::string FormatParamFloatText(float value)
	{
		return FormatFloat(value);
	}

	bool ParseParamFloat(const std::string& text, float* out)
	{
		double value = 0.0;
		if (!ParseNumber(text, &value))
			return false;
		if (out) *out = static_cast<float>(value);
		return true;
	}

	bool ParseParamInt(const std::string& text, int* out)
	{
		if (ParseIntText(text, out))
			return true;
		double value = 0.0;
		if (!ParseNumber(text, &value))
			return false;
		if (value != std::floor(value) || std::fabs(value) > 2147483647.0)
			return false;
		if (out) *out = static_cast<int>(value);
		return true;
	}

	bool ParseParamBool(const std::string& text, bool* out)
	{
		return ParseBoolText(text, out);
	}

	bool ParseParamFloatComponents(const std::string& text, ParamType type, float* out, int count)
	{
		if (!out || count <= 0 || count > 4)
			return false;
		const std::vector<std::string> parts = SplitCommaList(text);
		const bool shortColor = type == ParamType::Color && parts.size() == 3 && count == 4;
		if (static_cast<int>(parts.size()) != count && !shortColor)
			return false;
		for (int index = 0; index < count; ++index)
		{
			if (index < static_cast<int>(parts.size()))
			{
				if (!ParseParamFloat(parts[index], &out[index]))
					return false;
			}
			else
			{
				out[index] = 1.0f;
			}
		}
		return true;
	}

	bool NormalizeParamValue(ParamType type, const std::string& text, std::string* normalized, std::string* error)
	{
		const std::string trimmed = Trim(text);
		if (error) error->clear();
		if (type == ParamType::Texture2D)
		{
			std::string path = trimmed;
			if (!path.empty() && path.front() == '"')
			{
				if (path.size() < 2 || path.back() != '"')
				{
					if (error) *error = "unclosed quote in texture path";
					return false;
				}
				path = path.substr(1, path.size() - 2);
			}
			for (const char ch : path)
			{
				if (ch == '\n' || ch == '\r' || ch == '\t')
				{
					if (error) *error = "texture path cannot contain newlines or tabs";
					return false;
				}
			}
			if (normalized) *normalized = path;
			return true;
		}
		if (type == ParamType::Bool)
		{
			bool value = false;
			if (!ParseBoolText(trimmed, &value))
			{
				if (error) *error = "'" + trimmed + "' is not Bool(true/false)";
				return false;
			}
			if (normalized) *normalized = value ? "true" : "false";
			return true;
		}
		if (type == ParamType::Int)
		{
			int value = 0;
			if (!ParseParamInt(trimmed, &value))
			{
				if (error) *error = "'" + trimmed + "' is not an integer";
				return false;
			}
			if (normalized) *normalized = std::to_string(value);
			return true;
		}
		if (type == ParamType::Float)
		{
			float value = 0.0f;
			if (!ParseParamFloat(trimmed, &value))
			{
				if (error) *error = "'" + trimmed + "' is not a number";
				return false;
			}
			if (normalized) *normalized = FormatFloat(value);
			return true;
		}

		const int count = ComponentCount(type);
		float components[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
		if (!ParseParamFloatComponents(trimmed, type, components, count))
		{
			if (error)
			{
				*error = "'" + trimmed + "' is not " + std::to_string(count) + " numbers"
					+ (type == ParamType::Color ? "(Color allows 3 or 4)" : "");
			}
			return false;
		}
		std::string result;
		for (int index = 0; index < count; ++index)
		{
			if (index != 0)
				result.append(", ");
			result.append(FormatFloat(components[index]));
		}
		if (normalized) *normalized = result;
		return true;
	}

	bool IsParamValueCompatible(ParamType type, const std::string& text)
	{
		return NormalizeParamValue(type, text, nullptr, nullptr);
	}

	bool IsReflectedTypeCompatible(ParamType type, const std::string& reflectedType)
	{
		return ReflectedTypeMatches(type, reflectedType);
	}

	std::string FormatMaterialParamAnnotation(const MaterialParamDecl& decl)
	{
		std::string text = "param ";
		text += ParamTypeName(decl.Type);
		text += " ";
		text += decl.Name;
		text += " = ";
		std::string normalized;
		std::string reason;
		if (NormalizeParamValue(decl.Type, decl.Default, &normalized, &reason))
		{
			if (decl.Type == ParamType::Texture2D)
			{
				text += QuoteAnnotationText(normalized);
			}
			else
			{
				text += normalized;
			}
		}
		else
		{
			text += QuoteAnnotationText(decl.Default);
		}
		if (decl.Type == ParamType::Float || decl.Type == ParamType::Int)
		{
			if (decl.Min != 0.0f || decl.Max != 1.0f)
			{
				text += " [";
				text += FormatFloat(decl.Min);
				text += ",";
				text += FormatFloat(decl.Max);
				text += "]";
			}
		}
		if (!decl.Unit.empty())
			text += " unit(" + QuoteAnnotationText(decl.Unit) + ")";
		if (!decl.Group.empty())
			text += " group(" + QuoteAnnotationText(decl.Group) + ")";
		if (!decl.Label.empty())
			text += " label(" + QuoteAnnotationText(decl.Label) + ")";
		const std::string doc = TruncateDocText(decl.Doc);
		if (!doc.empty())
			text += " doc(" + QuoteAnnotationText(doc) + ")";
		return text;
	}

	const char* ParamCbufferName()
	{
		return "MaterialParams";
	}

	uint32_t ParamCbufferSet()
	{
		return 1;
	}

	uint32_t ParamCbufferBinding()
	{
		return 4;
	}

	uint32_t ParamTextureBaseBinding()
	{
		return 4;
	}

	bool ParseMaterialParams(const std::string& hlslSource, std::vector<MaterialParamDecl>* out, std::string* error)
	{
		if (!out)
		{
			if (error) *error = "output table is empty";
			return false;
		}
		out->clear();
		if (error) error->clear();

		std::vector<MaterialParamDecl> decls;
		std::unordered_map<std::string, uint32_t> firstLine;
		std::istringstream stream(hlslSource);
		std::string line;
		uint32_t lineNumber = 0;
		while (std::getline(stream, line))
		{
			++lineNumber;
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			size_t index = 0;
			while (index < line.size() && (line[index] == ' ' || line[index] == '\t'))
				++index;
			if (line.compare(index, 3, "//!") != 0)
				continue;

			std::string annotationText = line;
			const size_t commentStart = FindAnnotationCommentStart(annotationText, index + 3);
			if (commentStart != std::string::npos)
				annotationText.erase(commentStart);

			AnnotationLine annotation(annotationText, lineNumber);
			if (!annotation.Parse(index + 3))
			{
				if (error) *error = annotation.Error();
				return false;
			}
			const MaterialParamDecl& decl = annotation.Decl();
			const auto previous = firstLine.find(decl.Name);
			if (previous != firstLine.end())
			{
				if (error)
				{
					*error = MakeError(lineNumber, annotation.NameColumn(),
						"duplicate parameter name '" + decl.Name + "' (line " + std::to_string(previous->second)
							+ " already declared)");
				}
				return false;
			}
			firstLine.emplace(decl.Name, lineNumber);
			decls.push_back(decl);
		}

		*out = std::move(decls);
		return true;
	}

	bool ReflectParamLayoutFromReflectionJson(const std::string& reflectionJson,
		const std::vector<uint8_t>& spirv, MaterialParamLayout* out, std::string* error)
	{
		if (!out)
		{
			if (error) *error = "output layout is empty";
			return false;
		}
		*out = MaterialParamLayout {};
		out->CbufferSet = ParamCbufferSet();
		out->CbufferBinding = ParamCbufferBinding();

		JsonValue root;
		if (!JsonReader(reflectionJson).Parse(&root, error))
			return false;
		const JsonValue* parameters = root.Find("parameters");
		if (!parameters || parameters->ValueKind != JsonValue::Kind::Array)
		{
			if (error) *error = "JSON parameters";
			return false;
		}

		const JsonValue* block = nullptr;
		for (const JsonValue& parameter : parameters->Items)
		{
			const JsonValue* type = parameter.Find("type");
			const JsonValue* kind = type ? type->Find("kind") : nullptr;
			if (!kind || !kind->IsString() || kind->Text != "constantBuffer")
				continue;
			const JsonValue* binding = parameter.Find("binding");
			if (JsonBindingNumber(binding, "space") == ParamCbufferSet()
				&& JsonBindingNumber(binding, "index") == ParamCbufferBinding())
			{
				block = &parameter;
				break;
			}
		}
		if (!block)
		{
			for (const JsonValue& parameter : parameters->Items)
			{
				const JsonValue* name = parameter.Find("name");
				if (name && name->IsString() && name->Text == ParamCbufferName())
				{
					block = &parameter;
					break;
				}
			}
		}
		if (block)
		{
			const JsonValue* type = block->Find("type");
			const JsonValue* elementType = type ? type->Find("elementType") : nullptr;
			const JsonValue* fields = elementType ? elementType->Find("fields") : nullptr;
			if (!fields || fields->ValueKind != JsonValue::Kind::Array)
			{
				if (error)
					*error = "Parameter cbuffer " + std::string(ParamCbufferName()) + " missing from reflection JSON";
				return false;
			}

			uint32_t end = 0;
			for (const JsonValue& field : fields->Items)
			{
				MaterialParamLayoutField layoutField;
				const JsonValue* name = field.Find("name");
				layoutField.Name = name && name->IsString() ? name->Text : std::string("member");
				const JsonValue* fieldType = field.Find("type");
				layoutField.ReflectedType = fieldType
					? ReflectedTypeFromJson(*fieldType) : std::string("unknown");
				layoutField.Type = DeriveTypeFromReflected(layoutField.ReflectedType);
				const JsonValue* binding = field.Find("binding");
				layoutField.Offset = JsonBindingNumber(binding, "offset");
				layoutField.Size = JsonBindingNumber(binding, "size");
				end = std::max(end, layoutField.Offset + layoutField.Size);
				out->Fields.push_back(std::move(layoutField));
			}

			uint32_t blockSize = 0;
			const JsonValue* sizes = elementType->Find("sizes");
			if (sizes && sizes->ValueKind == JsonValue::Kind::Array)
			{
				for (const JsonValue& size : sizes->Items)
				{
					const JsonValue* kind = size.Find("kind");
					const JsonValue* value = size.Find("value");
					if (kind && kind->IsString() && kind->Text == "uniform"
						&& value && value->IsNumber())
					{
						blockSize = static_cast<uint32_t>(value->Number);
					}
				}
			}
			out->CbufferSize = blockSize != 0 ? blockSize : RoundUp16(end);

			SpirvUsage usage;
			std::string usageError;
			if (!spirv.empty() && ScanSpirvUsage(spirv, &usage, &usageError))
			{
				uint32_t blockVariable = 0;
				for (const uint32_t variable : usage.UniformVariables)
				{
					const auto set = usage.DescriptorSet.find(variable);
					const auto binding = usage.Binding.find(variable);
					if (set == usage.DescriptorSet.end() || binding == usage.Binding.end())
						continue;
					if (set->second == ParamCbufferSet() && binding->second == ParamCbufferBinding())
					{
						blockVariable = variable;
						break;
					}
				}
				if (blockVariable != 0)
				{
					bool dynamicIndex = false;
					std::unordered_set<uint32_t> usedIndices;
					for (const auto& chain : usage.AccessChains)
					{
						if (chain.first != blockVariable || chain.second.empty())
							continue;
						const auto constant = usage.Constants.find(chain.second.front());
						if (constant == usage.Constants.end())
						{
							dynamicIndex = true;
							continue;
						}
						usedIndices.insert(static_cast<uint32_t>(constant->second));
					}
					for (size_t index = 0; index < out->Fields.size(); ++index)
					{
						if (dynamicIndex || usedIndices.count(static_cast<uint32_t>(index)) != 0)
							out->UsedMembers.push_back(out->Fields[index].Name);
					}
					std::sort(out->UsedMembers.begin(), out->UsedMembers.end());
				}
			}
		}

		for (const JsonValue& parameter : parameters->Items)
		{
			const JsonValue* type = parameter.Find("type");
			const JsonValue* kind = type ? type->Find("kind") : nullptr;
			if (!kind || !kind->IsString() || kind->Text != "resource")
				continue;
			const JsonValue* binding = parameter.Find("binding");
			const uint32_t space = JsonBindingNumber(binding, "space");
			const uint32_t index = JsonBindingNumber(binding, "index");
			if (space != 2 || index < ParamTextureBaseBinding())
				continue;
			MaterialParamTextureSlot slot;
			const JsonValue* name = parameter.Find("name");
			slot.Name = name && name->IsString() ? name->Text : std::string();
			slot.ReflectedType = type ? ReflectedTypeFromJson(*type) : std::string("type.2d.image");
			slot.Set = space;
			slot.Binding = index;
			out->Textures.push_back(std::move(slot));
		}
		std::sort(out->Textures.begin(), out->Textures.end(),
			[](const MaterialParamTextureSlot& a, const MaterialParamTextureSlot& b)
			{
				if (a.Binding != b.Binding) return a.Binding < b.Binding;
				return a.Name < b.Name;
			});
		return true;
	}

	bool BuildParamLayout(const std::string& hlslSource, const std::vector<MaterialParamDecl>& table,
		MaterialParamLayout* out, std::string* error,
		const std::vector<std::filesystem::path>& includeRoots)
	{
		if (!out)
		{
			if (error) *error = "output layout is empty";
			return false;
		}
		const SurfaceCompileResult compiled = MaterialSurfaceCompiler::CompileSurfaceWithParams(
			hlslSource, table, kParamPermutationKey, SurfaceShaderBackend::VulkanSpirV, includeRoots);
		if (!compiled.Success)
		{
			std::vector<std::string> messages;
			for (const SurfaceDiagnostic& diagnostic : compiled.Diagnostics)
			{
				if (diagnostic.Severity == "error")
					messages.push_back(diagnostic.Message);
			}
			if (messages.empty())
				messages.push_back("Slang");
			if (error) *error = "Parameter table compilation failed: " + Join(messages);
			return false;
		}
		const std::string reflectionPath = MaterialSurfaceCompiler::ReflectionPath(compiled.Artifact);
		if (reflectionPath.empty())
		{
			if (error)
				*error = "Slang JSON,;"
					"please recompile the shader";
			return false;
		}
		std::string reflectionJson;
		if (!ReadTextFile(fs::path(reflectionPath), reflectionJson))
		{
			if (error) *error = "Slang JSON:" + reflectionPath;
			return false;
		}
		MaterialParamLayout layout;
		if (!ReflectParamLayoutFromReflectionJson(reflectionJson, compiled.Artifact.Bytecode,
			&layout, error))
			return false;

		for (MaterialParamLayoutField& field : layout.Fields)
		{
			const MaterialParamDecl* decl = FindParamDecl(table, field.Name);
			if (decl && ReflectedTypeMatches(decl->Type, field.ReflectedType))
				field.Type = decl->Type;
		}
		*out = std::move(layout);
		return true;
	}

	bool ValidateParamsWithReflection(const std::string& hlslSource, const std::vector<MaterialParamDecl>& table,
		std::vector<std::string>* warnings, std::string* error)
	{
		if (warnings) warnings->clear();
		if (error) error->clear();

		std::unordered_set<std::string> names;
		for (const MaterialParamDecl& decl : table)
		{
			if (!IsUsableParamName(decl.Name))
			{
				if (error)
				{
					*error = IsValidIdentifier(decl.Name)
						? "Parameter name '" + decl.Name + "' /uniform"
						: "Parameter name '" + decl.Name + "' HLSL";
				}
				return false;
			}
			if (!names.insert(decl.Name).second)
			{
				if (error) *error = "duplicate parameter name '" + decl.Name + "'";
				return false;
			}
			std::string normalized;
			std::string reason;
			if (!IsTextureParamType(decl.Type))
			{
				if (!NormalizeParamValue(decl.Type, decl.Default, &normalized, &reason))
				{
					if (error)
						*error = "Parameter '" + decl.Name + "' default value '" + decl.Default + "' is invalid:" + reason;
					return false;
				}
			}
		}

		MaterialParamLayout layout;
		if (!BuildParamLayout(hlslSource, table, &layout, error))
			return false;

		std::unordered_set<std::string> used(layout.UsedMembers.begin(), layout.UsedMembers.end());
		std::unordered_set<std::string> reflectedFields;
		for (const MaterialParamLayoutField& field : layout.Fields)
		{
			reflectedFields.insert(field.Name);
			const MaterialParamDecl* decl = FindParamDecl(table, field.Name);
			if (!decl)
			{
				if (error)
				{
					*error = "Parameter '" + field.Name + "' in parameter buffer " + ParamCbufferName()
						+ " is declared but has no annotation declaration (add '//! param ... "
						+ field.Name + " = <default>' or remove the member)";
				}
				return false;
			}
			if (!ReflectedTypeMatches(decl->Type, field.ReflectedType))
			{
				if (error)
				{
					*error = "Parameter '" + field.Name + "' is annotated as " + ParamTypeName(decl->Type)
						+ ", but reflects as " + field.ReflectedType;
				}
				return false;
			}
			if (used.count(field.Name) == 0)
			{
				if (warnings)
				{
					warnings->push_back("Parameter '" + field.Name
						+ "' is declared but never read by the shader (unused; shown in the editor, ignored at runtime)");
				}
			}
		}

		uint32_t textureIndex = 0;
		for (const MaterialParamDecl& decl : table)
		{
			if (!IsTextureParamType(decl.Type))
				continue;
			if (textureIndex >= kMaxMaterialTextureSlots)
			{
				if (error)
				{
					*error = "Texture parameter '" + decl.Name + "' exceeds the limit: at most "
						+ std::to_string(kMaxMaterialTextureSlots) + " textures (t"
						+ std::to_string(ParamTextureBaseBinding()) + "..t"
						+ std::to_string(ParamTextureBaseBinding() + kMaxMaterialTextureSlots - 1) + ")";
				}
				return false;
			}
			const uint32_t expectedBinding = ParamTextureBaseBinding() + textureIndex;
			++textureIndex;
			const MaterialParamTextureSlot* slot = nullptr;
			for (const MaterialParamTextureSlot& candidate : layout.Textures)
				if (candidate.Name == decl.Name)
					slot = &candidate;
			if (!slot)
			{
				if (warnings)
				{
					warnings->push_back("Texture parameter '" + decl.Name
						+ "' is declared but never sampled (unused)");
				}
				continue;
			}
			if (slot->Binding != expectedBinding)
			{
				if (error)
				{
					*error = "Texture parameter '" + decl.Name + "' is bound to set " + std::to_string(slot->Binding)
						+ ", expected set " + std::to_string(expectedBinding)
						+ " (cbuffer allocates space2 slots t4, t5... in annotation order)";
				}
				return false;
			}
		}
		for (const MaterialParamTextureSlot& slot : layout.Textures)
		{
			const MaterialParamDecl* decl = FindParamDecl(table, slot.Name);
			if (!decl || !IsTextureParamType(decl->Type))
			{
				if (error)
				{
					*error = "Texture '" + slot.Name + "' set" + std::to_string(slot.Set)
						+ " binding " + std::to_string(slot.Binding)
						+ ", Texture2D";
				}
				return false;
			}
		}
		return true;
	}

	std::string FormatParamLayout(const MaterialParamLayout& layout)
	{
		std::ostringstream out;
		out << ParamCbufferName() << " (set " << layout.CbufferSet << ", binding " << layout.CbufferBinding
			<< ") size " << layout.CbufferSize << " bytes\n";
		for (const MaterialParamLayoutField& field : layout.Fields)
		{
			out << "  " << field.Name << "  " << ParamTypeName(field.Type) << "  " << field.ReflectedType
				<< "  offset " << field.Offset << "  size " << field.Size << '\n';
		}
		for (const MaterialParamTextureSlot& slot : layout.Textures)
		{
			out << "  " << slot.Name << "  Texture2D  " << slot.ReflectedType
				<< "  set " << slot.Set << "  binding " << slot.Binding << '\n';
		}
		if (!layout.UsedMembers.empty())
		{
			out << "  used:";
			for (const std::string& name : layout.UsedMembers)
				out << ' ' << name;
			out << '\n';
		}
		return out.str();
	}

	const MaterialParamDecl* FindParamDecl(const std::vector<MaterialParamDecl>& table, const std::string& name)
	{
		for (const MaterialParamDecl& decl : table)
			if (decl.Name == name)
				return &decl;
		return nullptr;
	}

	std::vector<std::string> BuildParamWarnings(const std::vector<MaterialParamDecl>& table,
		const std::vector<MaterialParamOverride>& overrides, const std::string& shaderPath)
	{
		std::vector<std::string> warnings;
		const std::string shaderName = shaderPath.empty() ? std::string("< shader>") : shaderPath;
		for (const MaterialParamOverride& entry : overrides)
		{
			const MaterialParamDecl* decl = FindParamDecl(table, entry.Name);
			if (!decl)
			{
				warnings.push_back("Parameter '" + entry.Name + "' shader '" + shaderName
					+ "' is not declared (value kept in the file, ignored at runtime)");
				continue;
			}
			std::string normalized;
			std::string reason;
			if (!NormalizeParamValue(decl->Type, entry.Value, &normalized, &reason))
			{
				warnings.push_back("Parameter '" + entry.Name + "' value '" + entry.Value + "' does not match declared "
					+ ParamTypeName(decl->Type) + " mismatch (" + reason + "); shader '"
					+ decl->Default + "'");
			}
		}
		return warnings;
	}

	bool ParamOverridesEquivalent(const std::vector<MaterialParamOverride>& actual,
		const std::vector<MaterialParamOverride>& expected,
		const std::vector<MaterialParamDecl>& table)
	{
		if (actual.size() != expected.size())
			return false;
		for (size_t index = 0; index < actual.size(); ++index)
		{
			if (actual[index].Name != expected[index].Name)
				return false;
			const MaterialParamDecl* decl = FindParamDecl(table, actual[index].Name);
			if (actual[index].Value == expected[index].Value) continue;
			if (!decl) return false;
			std::string actualValue;
			std::string expectedValue;
			std::string reason;
			if (!NormalizeParamValue(decl->Type, actual[index].Value, &actualValue, &reason)
				|| !NormalizeParamValue(decl->Type, expected[index].Value, &expectedValue, &reason))
			{
				return false;
			}
			if (actualValue != expectedValue)
				return false;
		}
		return true;
	}

	bool PackParamValues(const MaterialParamLayout& layout, const std::vector<MaterialParamDecl>& table,
		const std::vector<MaterialParamOverride>& overrides, std::vector<uint8_t>* out, std::string* error)
	{
		if (!out)
		{
			if (error) *error = "output buffer is empty";
			return false;
		}
		if (error) error->clear();
		out->assign(layout.CbufferSize, 0);

		for (const MaterialParamLayoutField& field : layout.Fields)
		{
			const MaterialParamDecl* decl = FindParamDecl(table, field.Name);
			if (!decl)
			{
				if (error) *error = "Parameter cbuffer member '" + field.Name + "' has no annotation declaration and cannot be packed";
				return false;
			}
			const MaterialParamOverride* override = nullptr;
			for (const MaterialParamOverride& candidate : overrides)
			{
				if (candidate.Name == field.Name)
				{
					override = &candidate;
					break;
				}
			}
			const std::string& text = override ? override->Value : decl->Default;
			std::string normalized;
			std::string reason;
			if (!NormalizeParamValue(decl->Type, text, &normalized, &reason))
			{
				if (error)
				{
					*error = "Parameter '" + field.Name + "' value '" + text + "' does not match " + ParamTypeName(decl->Type)
						+ " mismatch: " + reason;
				}
				return false;
			}
			if (field.Offset + field.Size > out->size())
			{
				if (error)
				{
					*error = "Parameter '" + field.Name + "' offset " + std::to_string(field.Offset)
						+ " + size " + std::to_string(field.Size) + " exceeds parameter buffer "
						+ std::to_string(out->size()) + " bytes";
				}
				return false;
			}
			uint8_t* target = out->data() + field.Offset;
			if (decl->Type == ParamType::Float)
			{
				const float value = std::strtof(normalized.c_str(), nullptr);
				std::memcpy(target, &value, sizeof(value));
			}
			else if (decl->Type == ParamType::Int)
			{
				const int value = static_cast<int>(std::strtol(normalized.c_str(), nullptr, 10));
				std::memcpy(target, &value, sizeof(value));
			}
			else if (decl->Type == ParamType::Bool)
			{
				const uint32_t value = normalized == "true" ? 1u : 0u;
				std::memcpy(target, &value, sizeof(value));
			}
			else
			{
				float components[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
				const int count = ComponentCount(decl->Type);
				if (!ParseParamFloatComponents(normalized, decl->Type, components, count))
				{
					if (error) *error = "Parameter '" + field.Name + "' vector component parse failed";
					return false;
				}
				for (int index = 0; index < count; ++index)
					std::memcpy(target + index * kScalarSize, &components[index], sizeof(float));
			}
		}
		return true;
	}
}
