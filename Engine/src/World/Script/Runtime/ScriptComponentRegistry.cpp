#include "wldpch.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"

#include "World/Core/StringPool.h"
#include "World/Core/UUID.h"
#include "World/Core/WorldContext.h"
#include "World/Scene/Components.h"
#include "World/Scene/Entity.h"
#include "World/Scene/Scene.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Utils/Paths.h"

#include <entt.hpp>
#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace World
{
	namespace
	{
		const Schema::ModuleId kScriptComponentModule { "Script", 1 };

		template <std::uint32_t Slot>
		struct alignas(16) ScriptComponentSlot
		{
			ScriptComponentPod Pod;
		};

		static_assert(sizeof(ScriptComponentSlot<0>) == 64, "ScriptComponentSlot must be exactly 64 bytes");
		static_assert(alignof(ScriptComponentSlot<0>) == 16, "ScriptComponentSlot must be 16-byte aligned");
		static_assert(std::is_trivially_copyable_v<ScriptComponentSlot<0>>,
			"ScriptComponentSlot must stay trivially copyable");

		struct RuntimeFieldSlot
		{
			Schema::Kind Kind = Schema::Kind::None;
			std::size_t Offset = 0;
			std::size_t ByteSize = 0;
			bool Active = false;
		};

		struct RuntimeComponentSlot
		{
			bool Occupied = false;
			std::string QualifiedName;
			ScriptComponentPod DefaultPod {};
			std::uint32_t FieldCount = 0;
			std::array<RuntimeFieldSlot, kMaxScriptComponentFields> Fields {};
		};

		std::array<RuntimeComponentSlot, kMaxScriptComponentSlots> s_Slots {};
		std::unordered_map<std::string, std::uint32_t> s_NameToSlot;
		std::vector<ScriptComponentDecl> s_ActiveDeclarations;

		bool ExtractFloat(const Schema::Value& value, float* out)
		{
			if (!out)
				return false;
			if (const auto* f = std::get_if<float>(&value))
			{
				*out = *f;
				return true;
			}
			if (const auto* d = std::get_if<double>(&value))
			{
				*out = static_cast<float>(*d);
				return true;
			}
			if (const auto* i32 = std::get_if<int32_t>(&value))
			{
				*out = static_cast<float>(*i32);
				return true;
			}
			if (const auto* i64 = std::get_if<int64_t>(&value))
			{
				*out = static_cast<float>(*i64);
				return true;
			}
			if (const auto* u32 = std::get_if<uint32_t>(&value))
			{
				*out = static_cast<float>(*u32);
				return true;
			}
			if (const auto* u64 = std::get_if<uint64_t>(&value))
			{
				*out = static_cast<float>(*u64);
				return true;
			}
			return false;
		}

		bool ExtractInt32(const Schema::Value& value, int32_t* out)
		{
			if (!out)
				return false;
			if (const auto* i32 = std::get_if<int32_t>(&value))
			{
				*out = *i32;
				return true;
			}
			if (const auto* i64 = std::get_if<int64_t>(&value))
			{
				*out = static_cast<int32_t>(*i64);
				return true;
			}
			if (const auto* u32 = std::get_if<uint32_t>(&value))
			{
				*out = static_cast<int32_t>(*u32);
				return true;
			}
			if (const auto* u64 = std::get_if<uint64_t>(&value))
			{
				*out = static_cast<int32_t>(*u64);
				return true;
			}
			if (const auto* f = std::get_if<float>(&value))
			{
				*out = static_cast<int32_t>(*f);
				return true;
			}
			if (const auto* d = std::get_if<double>(&value))
			{
				*out = static_cast<int32_t>(*d);
				return true;
			}
			return false;
		}

		bool ExtractBool(const Schema::Value& value, bool* out)
		{
			if (!out)
				return false;
			if (const auto* b = std::get_if<bool>(&value))
			{
				*out = *b;
				return true;
			}
			if (const auto* u8 = std::get_if<uint8_t>(&value))
			{
				*out = (*u8 != 0);
				return true;
			}
			if (const auto* i32 = std::get_if<int32_t>(&value))
			{
				*out = (*i32 != 0);
				return true;
			}
			if (const auto* i64 = std::get_if<int64_t>(&value))
			{
				*out = (*i64 != 0);
				return true;
			}
			if (const auto* u64 = std::get_if<uint64_t>(&value))
			{
				*out = (*u64 != 0);
				return true;
			}
			return false;
		}

		bool ExtractUInt64(const Schema::Value& value, uint64_t* out)
		{
			if (!out)
				return false;
			if (const auto* u64 = std::get_if<uint64_t>(&value))
			{
				*out = *u64;
				return true;
			}
			if (const auto* i64 = std::get_if<int64_t>(&value))
			{
				*out = *i64 >= 0 ? static_cast<uint64_t>(*i64) : 0ull;
				return true;
			}
			if (const auto* u32 = std::get_if<uint32_t>(&value))
			{
				*out = static_cast<uint64_t>(*u32);
				return true;
			}
			if (const auto* i32 = std::get_if<int32_t>(&value))
			{
				*out = *i32 >= 0 ? static_cast<uint64_t>(*i32) : 0ull;
				return true;
			}
			if (const auto* d = std::get_if<double>(&value))
			{
				*out = (*d >= 0.0 && std::isfinite(*d)) ? static_cast<uint64_t>(*d) : 0ull;
				return true;
			}
			if (const auto* f = std::get_if<float>(&value))
			{
				*out = (*f >= 0.0f && std::isfinite(*f)) ? static_cast<uint64_t>(*f) : 0ull;
				return true;
			}
			return false;
		}

		void WriteFieldValueToPod(std::uint8_t* podBytes, const RuntimeFieldSlot& field,
			const Schema::Value& value, const std::uint8_t* defaultBytes)
		{
			if (!podBytes || !field.Active || field.Offset + field.ByteSize > sizeof(ScriptComponentPod))
				return;

			if (std::holds_alternative<std::monostate>(value))
			{
				if (defaultBytes)
					std::memcpy(podBytes + field.Offset, defaultBytes + field.Offset, field.ByteSize);
				else
					std::memset(podBytes + field.Offset, 0, field.ByteSize);
				return;
			}

			switch (field.Kind)
			{
				case Schema::Kind::Float:
				{
					float v = 0.0f;
					if (ExtractFloat(value, &v))
						std::memcpy(podBytes + field.Offset, &v, sizeof(float));
					break;
				}
				case Schema::Kind::Int32:
				{
					int32_t v = 0;
					if (ExtractInt32(value, &v))
						std::memcpy(podBytes + field.Offset, &v, sizeof(int32_t));
					break;
				}
				case Schema::Kind::Bool:
				{
					bool b = false;
					if (ExtractBool(value, &b))
						podBytes[field.Offset] = b ? 1u : 0u;
					break;
				}
				case Schema::Kind::UInt64:
				{
					uint64_t v = 0;
					if (ExtractUInt64(value, &v))
						std::memcpy(podBytes + field.Offset, &v, sizeof(uint64_t));
					break;
				}
				case Schema::Kind::String:
				case Schema::Kind::Asset:
				{
					if (const auto* text = std::get_if<std::string>(&value))
					{
						const uint32_t interned = text->empty()
							? 0u
							: StringPool::Get().InternName(*text).Value;
						std::memcpy(podBytes + field.Offset, &interned, sizeof(uint32_t));
					}
					break;
				}
				case Schema::Kind::Vec2:
				{
					if (const auto* v = std::get_if<glm::vec2>(&value))
						std::memcpy(podBytes + field.Offset, v, sizeof(glm::vec2));
					break;
				}
				case Schema::Kind::Vec3:
				{
					if (const auto* v = std::get_if<glm::vec3>(&value))
						std::memcpy(podBytes + field.Offset, v, sizeof(glm::vec3));
					break;
				}
				case Schema::Kind::Vec4:
				{
					if (const auto* v = std::get_if<glm::vec4>(&value))
						std::memcpy(podBytes + field.Offset, v, sizeof(glm::vec4));
					break;
				}
				default:
					break;
			}
		}

		Schema::Value ReadFieldValueFromPod(const std::uint8_t* podBytes, const RuntimeFieldSlot& field)
		{
			if (!podBytes || !field.Active || field.Offset + field.ByteSize > sizeof(ScriptComponentPod))
				return Schema::Value {};

			switch (field.Kind)
			{
				case Schema::Kind::Float:
				{
					float v = 0.0f;
					std::memcpy(&v, podBytes + field.Offset, sizeof(float));
					return Schema::Value(v);
				}
				case Schema::Kind::Int32:
				{
					int32_t v = 0;
					std::memcpy(&v, podBytes + field.Offset, sizeof(int32_t));
					return Schema::Value(v);
				}
				case Schema::Kind::Bool:
					return Schema::Value(podBytes[field.Offset] != 0u);
				case Schema::Kind::UInt64:
				{
					uint64_t v = 0;
					std::memcpy(&v, podBytes + field.Offset, sizeof(uint64_t));
					return Schema::Value(v);
				}
				case Schema::Kind::String:
				case Schema::Kind::Asset:
				{
					uint32_t rawId = 0;
					std::memcpy(&rawId, podBytes + field.Offset, sizeof(uint32_t));
					if (rawId == 0u)
						return Schema::Value(std::string());
					return Schema::Value(StringPool::Get().NameOf(NameId { rawId }));
				}
				case Schema::Kind::Vec2:
				{
					glm::vec2 v(0.0f);
					std::memcpy(&v, podBytes + field.Offset, sizeof(glm::vec2));
					return Schema::Value(v);
				}
				case Schema::Kind::Vec3:
				{
					glm::vec3 v(0.0f);
					std::memcpy(&v, podBytes + field.Offset, sizeof(glm::vec3));
					return Schema::Value(v);
				}
				case Schema::Kind::Vec4:
				{
					glm::vec4 v(0.0f);
					std::memcpy(&v, podBytes + field.Offset, sizeof(glm::vec4));
					return Schema::Value(v);
				}
				default:
					return Schema::Value {};
			}
		}

		template <std::uint32_t Slot>
		Schema::StorageBinding MakeSlotStorageBinding()
		{
			static_assert(sizeof(ScriptComponentSlot<Slot>) == 64, "ScriptComponentSlot must fit 64B cache line");
			static_assert(std::is_trivially_copyable_v<ScriptComponentSlot<Slot>>,
				"ScriptComponentSlot must be trivially copyable");

			Schema::StorageBinding binding;
			binding.ComponentId = static_cast<uint32_t>(entt::type_id<ScriptComponentSlot<Slot>>().hash());
			binding.Add = [](void* rawEntity)
			{
				auto* entity = static_cast<World::Entity*>(rawEntity);
				if (!entity || !entity->IsValid() || !entity->GetScene())
					return;
				ScriptComponentSlot<Slot> initial {};
				std::memcpy(&initial.Pod, &s_Slots[Slot].DefaultPod, sizeof(ScriptComponentPod));
				entity->GetScene()->GetRegistry().emplace_or_replace<ScriptComponentSlot<Slot>>(
					static_cast<entt::entity>(*entity), initial);
			};
			binding.Copy = [](void* rawDst, void* rawSrc)
			{
				auto* dst = static_cast<World::Entity*>(rawDst);
				auto* src = static_cast<World::Entity*>(rawSrc);
				if (!dst || !src || !dst->IsValid() || !src->IsValid()
					|| !dst->GetScene() || !src->GetScene())
					return;
				const auto& srcReg = static_cast<const World::Scene*>(src->GetScene())->GetRegistry();
				const entt::entity srcHandle = static_cast<entt::entity>(*src);
				if (const auto* existing = srcReg.try_get<ScriptComponentSlot<Slot>>(srcHandle))
				{
					dst->GetScene()->GetRegistry().emplace_or_replace<ScriptComponentSlot<Slot>>(
						static_cast<entt::entity>(*dst), *existing);
				}
			};
			binding.CopyAll = [](void* rawDstRegistry, void* rawSrcRegistry, const void* rawEntityMap)
			{
				auto& dstRegistry = *static_cast<entt::registry*>(rawDstRegistry);
				auto& srcRegistry = *static_cast<entt::registry*>(rawSrcRegistry);
				const auto& entityMap =
					*static_cast<const std::unordered_map<World::UUID, entt::entity>*>(rawEntityMap);
				for (const entt::entity entity : srcRegistry.view<ScriptComponentSlot<Slot>>())
				{
					if (!srcRegistry.all_of<World::UUIDComponent>(entity))
						continue;
					const World::UUID entityId = srcRegistry.get<World::UUIDComponent>(entity).ID;
					const auto it = entityMap.find(entityId);
					if (it != entityMap.end())
					{
						dstRegistry.emplace_or_replace<ScriptComponentSlot<Slot>>(
							it->second, srcRegistry.get<ScriptComponentSlot<Slot>>(entity));
					}
				}
			};
			return binding;
		}

		template <std::size_t... Slots>
		std::array<Schema::StorageBinding, kMaxScriptComponentSlots> BuildStorageBindings(
			std::index_sequence<Slots...>)
		{
			return { MakeSlotStorageBinding<static_cast<std::uint32_t>(Slots)>()... };
		}

		const std::array<Schema::StorageBinding, kMaxScriptComponentSlots>& StorageBindings()
		{
			static const std::array<Schema::StorageBinding, kMaxScriptComponentSlots> kBindings =
				BuildStorageBindings(std::make_index_sequence<kMaxScriptComponentSlots>{});
			return kBindings;
		}

		using FieldGetterFn = Schema::Value (*)(const void*);
		using FieldSetterFn = void (*)(void*, const Schema::Value&);

		template <std::uint32_t Slot, std::uint32_t FieldIdx>
		Schema::Value SlotFieldGet(const void* rawInstance)
		{
			if (!rawInstance)
				return Schema::Value {};
			const RuntimeComponentSlot& slot = s_Slots[Slot];
			if (!slot.Occupied || FieldIdx >= slot.FieldCount)
				return Schema::Value {};
			const auto* comp = static_cast<const ScriptComponentSlot<Slot>*>(rawInstance);
			return ReadFieldValueFromPod(comp->Pod.Bytes, slot.Fields[FieldIdx]);
		}

		template <std::uint32_t Slot, std::uint32_t FieldIdx>
		void SlotFieldSet(void* rawInstance, const Schema::Value& value)
		{
			if (!rawInstance)
				return;
			const RuntimeComponentSlot& slot = s_Slots[Slot];
			if (!slot.Occupied || FieldIdx >= slot.FieldCount)
				return;
			auto* comp = static_cast<ScriptComponentSlot<Slot>*>(rawInstance);
			WriteFieldValueToPod(comp->Pod.Bytes, slot.Fields[FieldIdx], value, slot.DefaultPod.Bytes);
		}

		template <std::uint32_t Slot, std::size_t... Fields>
		std::array<FieldGetterFn, kMaxScriptComponentFields> BuildSlotGetters(
			std::index_sequence<Fields...>)
		{
			return {{ &SlotFieldGet<Slot, static_cast<std::uint32_t>(Fields)>... }};
		}

		template <std::uint32_t Slot, std::size_t... Fields>
		std::array<FieldSetterFn, kMaxScriptComponentFields> BuildSlotSetters(
			std::index_sequence<Fields...>)
		{
			return {{ &SlotFieldSet<Slot, static_cast<std::uint32_t>(Fields)>... }};
		}

		template <std::size_t... Slots>
		std::array<std::array<FieldGetterFn, kMaxScriptComponentFields>, kMaxScriptComponentSlots>
		BuildAllGetters(std::index_sequence<Slots...>)
		{
			return {{ BuildSlotGetters<static_cast<std::uint32_t>(Slots)>(
				std::make_index_sequence<kMaxScriptComponentFields>{})... }};
		}

		template <std::size_t... Slots>
		std::array<std::array<FieldSetterFn, kMaxScriptComponentFields>, kMaxScriptComponentSlots>
		BuildAllSetters(std::index_sequence<Slots...>)
		{
			return {{ BuildSlotSetters<static_cast<std::uint32_t>(Slots)>(
				std::make_index_sequence<kMaxScriptComponentFields>{})... }};
		}

		const std::array<std::array<FieldGetterFn, kMaxScriptComponentFields>, kMaxScriptComponentSlots>& FieldGetters()
		{
			static const auto kGetters = BuildAllGetters(std::make_index_sequence<kMaxScriptComponentSlots>{});
			return kGetters;
		}

		const std::array<std::array<FieldSetterFn, kMaxScriptComponentFields>, kMaxScriptComponentSlots>& FieldSetters()
		{
			static const auto kSetters = BuildAllSetters(std::make_index_sequence<kMaxScriptComponentSlots>{});
			return kSetters;
		}
		void PushDiag(std::vector<std::string>* outDiagnostics, const std::string& logicalPath,
			std::size_t lineNumber, const std::string& message)
		{
			if (!outDiagnostics)
				return;
			std::string prefix = logicalPath.empty() ? std::string("<script>") : logicalPath;
			if (lineNumber > 0)
				prefix += ":" + std::to_string(lineNumber);
			outDiagnostics->push_back(prefix + ": " + message);
		}

		bool IsIdentStart(char ch)
		{
			const unsigned char c = static_cast<unsigned char>(ch);
			return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
		}

		bool IsIdentChar(char ch)
		{
			const unsigned char c = static_cast<unsigned char>(ch);
			return IsIdentStart(ch) || (c >= '0' && c <= '9');
		}

		bool IsValidIdentifier(std::string_view text)
		{
			if (text.empty() || !IsIdentStart(text[0]))
				return false;
			for (std::size_t i = 1; i < text.size(); ++i)
				if (!IsIdentChar(text[i]))
					return false;
			return true;
		}

		bool IsLuaKeyword(std::string_view text)
		{
			static constexpr std::array<std::string_view, 22> kLuaKeywords {
				"and", "break", "do", "else", "elseif", "end", "false", "for", "function",
				"goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then",
				"true", "until", "while"
			};
			return std::find(kLuaKeywords.begin(), kLuaKeywords.end(), text) != kLuaKeywords.end();
		}

		bool IsReservedComponentName(std::string_view text)
		{
			static constexpr std::array<std::string_view, 27> kReservedNames {
				"Entity", "WorldScript", "Comp", "Components", "Phase",
				"vec2", "vec3", "vec4", "vector", "mat3", "mat4", "quat",
				"number", "string", "boolean", "integer", "table", "any", "unknown", "thread", "userdata",
				"ecs", "world", "task", "ui", "events", "timers"
			};
			return std::find(kReservedNames.begin(), kReservedNames.end(), text) != kReservedNames.end();
		}

		std::string SanitizeDocLine(std::string_view text)
		{
			std::string cleaned;
			cleaned.reserve(text.size());
			for (const char ch : text)
			{
				const unsigned char uc = static_cast<unsigned char>(ch);
				if (uc < 32 || uc == 127)
					cleaned.push_back(' ');
				else
					cleaned.push_back(ch);
			}

			std::size_t start = 0;
			while (start < cleaned.size() && cleaned[start] == ' ')
				++start;
			std::size_t end = cleaned.size();
			while (end > start && cleaned[end - 1] == ' ')
				--end;
			cleaned = cleaned.substr(start, end - start);

			while (!cleaned.empty() && cleaned.front() == '@')
			{
				cleaned.erase(cleaned.begin());
				while (!cleaned.empty() && cleaned.front() == ' ')
					cleaned.erase(cleaned.begin());
			}
			return cleaned;
		}

		std::string AsciiLower(std::string_view text)
		{
			std::string out(text);
			for (char& ch : out)
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			return out;
		}

		std::string_view TrimView(std::string_view view)
		{
			while (!view.empty() && std::isspace(static_cast<unsigned char>(view.front())))
				view.remove_prefix(1);
			while (!view.empty() && std::isspace(static_cast<unsigned char>(view.back())))
				view.remove_suffix(1);
			return view;
		}

		struct Cursor
		{
			std::string_view Text;
			std::size_t Pos = 0;

			bool Eof() const { return Pos >= Text.size(); }
			char Peek(std::size_t offset = 0) const
			{
				return (Pos + offset < Text.size()) ? Text[Pos + offset] : '\0';
			}

			void SkipSpaces()
			{
				while (Pos < Text.size() && (Text[Pos] == ' ' || Text[Pos] == '\t'))
					++Pos;
			}

			std::string_view Remaining() const { return Pos < Text.size() ? Text.substr(Pos) : std::string_view(); }

			std::string ReadToken()
			{
				SkipSpaces();
				const std::size_t start = Pos;
				while (Pos < Text.size() && !std::isspace(static_cast<unsigned char>(Text[Pos])))
					++Pos;
				return std::string(Text.substr(start, Pos - start));
			}

			bool ReadQuotedString(std::string* out)
			{
				SkipSpaces();
				if (Eof())
					return false;
				const char quote = Peek();
				if (quote != '"' && quote != '\'')
					return false;
				const std::size_t saved = Pos;
				++Pos;
				std::string result;
				while (!Eof())
				{
					const char ch = Text[Pos++];
					if (ch == '\\' && !Eof())
					{
						const char esc = Text[Pos++];
						switch (esc)
						{
							case 'n': result.push_back('\n'); break;
							case 't': result.push_back('\t'); break;
							case 'r': result.push_back('\r'); break;
							case '\\': result.push_back('\\'); break;
							case '"': result.push_back('"'); break;
							case '\'': result.push_back('\''); break;
							default: result.push_back(esc); break;
						}
					}
					else if (ch == quote)
					{
						if (out)
							*out = std::move(result);
						return true;
					}
					else
					{
						result.push_back(ch);
					}
				}
				Pos = saved;
				return false;
			}

			bool ReadParenContent(std::string* out)
			{
				SkipSpaces();
				if (Peek() != '(')
					return false;
				const std::size_t saved = Pos;
				++Pos;
				int depth = 1;
				char activeQuote = '\0';
				const std::size_t contentStart = Pos;
				while (!Eof() && depth > 0)
				{
					const char ch = Text[Pos++];
					if (activeQuote != '\0')
					{
						if (ch == '\\' && !Eof())
							++Pos;
						else if (ch == activeQuote)
							activeQuote = '\0';
					}
					else if (ch == '"' || ch == '\'')
					{
						activeQuote = ch;
					}
					else if (ch == '(')
					{
						++depth;
					}
					else if (ch == ')')
					{
						--depth;
						if (depth == 0)
						{
							if (out)
								*out = std::string(Text.substr(contentStart, (Pos - 1) - contentStart));
							return true;
						}
					}
				}
				Pos = saved;
				return false;
			}
		};

		bool ParseStrictFloat(std::string_view text, float* out)
		{
			text = TrimView(text);
			if (text.empty())
				return false;
			std::string buf(text);
			char* endPtr = nullptr;
			const float parsed = std::strtof(buf.c_str(), &endPtr);
			if (!endPtr || static_cast<std::size_t>(endPtr - buf.c_str()) != buf.size() || !std::isfinite(parsed))
				return false;
			if (out)
				*out = parsed;
			return true;
		}

		bool ParseStrictInt64(std::string_view text, int64_t* out)
		{
			text = TrimView(text);
			if (text.empty())
				return false;
			std::string buf(text);
			char* endPtr = nullptr;
			const long long parsed = std::strtoll(buf.c_str(), &endPtr, 10);
			if (!endPtr || static_cast<std::size_t>(endPtr - buf.c_str()) != buf.size())
				return false;
			if (out)
				*out = static_cast<int64_t>(parsed);
			return true;
		}

		bool ParseStrictUInt64(std::string_view text, uint64_t* out)
		{
			text = TrimView(text);
			if (text.empty() || text.front() == '-')
				return false;
			std::string buf(text);
			char* endPtr = nullptr;
			const unsigned long long parsed = std::strtoull(buf.c_str(), &endPtr, 0);
			if (!endPtr || static_cast<std::size_t>(endPtr - buf.c_str()) != buf.size())
				return false;
			if (out)
				*out = static_cast<uint64_t>(parsed);
			return true;
		}

		std::vector<std::string> SplitCommaArgs(std::string_view text)
		{
			std::vector<std::string> parts;
			std::size_t start = 0;
			int depth = 0;
			char quote = '\0';
			for (std::size_t i = 0; i < text.size(); ++i)
			{
				const char ch = text[i];
				if (quote != '\0')
				{
					if (ch == '\\' && i + 1 < text.size())
						++i;
					else if (ch == quote)
						quote = '\0';
				}
				else if (ch == '"' || ch == '\'')
				{
					quote = ch;
				}
				else if (ch == '(')
				{
					++depth;
				}
				else if (ch == ')' && depth > 0)
				{
					--depth;
				}
				else if (ch == ',' && depth == 0)
				{
					parts.emplace_back(TrimView(text.substr(start, i - start)));
					start = i + 1;
				}
			}
			parts.emplace_back(TrimView(text.substr(start)));
			return parts;
		}

		std::string UnquoteOrTrim(std::string_view text)
		{
			text = TrimView(text);
			if (text.size() >= 2 && ((text.front() == '"' && text.back() == '"')
				|| (text.front() == '\'' && text.back() == '\'')))
			{
				Cursor c { text, 0 };
				std::string parsed;
				if (c.ReadQuotedString(&parsed) && c.Eof())
					return parsed;
			}
			return std::string(text);
		}

		bool TryParseVectorDefault(Cursor& cursor, int expectedComponents, glm::vec4* out)
		{
			cursor.SkipSpaces();
			const std::size_t saved = cursor.Pos;
			std::string_view rem = cursor.Remaining();

			const auto tryPrefix = [&](std::string_view prefix) -> bool
			{
				if (rem.size() < prefix.size())
					return false;
				if (AsciiLower(rem.substr(0, prefix.size())) != prefix)
					return false;
				std::size_t after = prefix.size();
				while (after < rem.size() && (rem[after] == ' ' || rem[after] == '\t'))
					++after;
				if (after >= rem.size() || rem[after] != '(')
					return false;
				cursor.Pos += prefix.size();
				return true;
			};

			bool matched = false;
			if (expectedComponents == 2)
				matched = tryPrefix("vec2");
			else if (expectedComponents == 3)
				matched = tryPrefix("vec3") || tryPrefix("vector.create") || tryPrefix("vector");
			else if (expectedComponents == 4)
				matched = tryPrefix("vec4");

			if (!matched)
				return false;

			std::string argsText;
			if (!cursor.ReadParenContent(&argsText))
			{
				cursor.Pos = saved;
				return false;
			}

			const std::vector<std::string> parts = SplitCommaArgs(argsText);
			glm::vec4 result(0.0f);
			if (parts.size() == 1 && !parts[0].empty())
			{
				float scalar = 0.0f;
				if (!ParseStrictFloat(parts[0], &scalar))
				{
					cursor.Pos = saved;
					return false;
				}
				result = glm::vec4(scalar);
			}
			else if (static_cast<int>(parts.size()) == expectedComponents)
			{
				for (int i = 0; i < expectedComponents; ++i)
				{
					float v = 0.0f;
					if (!ParseStrictFloat(parts[static_cast<std::size_t>(i)], &v))
					{
						cursor.Pos = saved;
						return false;
					}
					result[i] = v;
				}
			}
			else
			{
				cursor.Pos = saved;
				return false;
			}

			if (out)
				*out = result;
			return true;
		}

		struct ParsedTypeInfo
		{
			Schema::Kind Kind = Schema::Kind::None;
			std::size_t ByteSize = 0;
			std::size_t Alignment = 1;
			bool IsEntityRef = false;
			std::string AssetType;
			Schema::Value DefaultValue;
		};

		bool ParseFieldTypeToken(std::string_view token, ParsedTypeInfo* out)
		{
			if (!out || token.empty())
				return false;

			std::string base(token);
			std::string genericArg;
			const std::size_t lt = base.find('<');
			if (lt != std::string::npos && base.back() == '>')
			{
				genericArg = std::string(TrimView(std::string_view(base).substr(lt + 1, base.size() - lt - 2)));
				base = base.substr(0, lt);
			}

			const std::string lower = AsciiLower(base);
			if (lower == "number" || lower == "float")
			{
				out->Kind = Schema::Kind::Float;
				out->ByteSize = 4;
				out->Alignment = 4;
				out->DefaultValue = Schema::Value(0.0f);
				return true;
			}
			if (lower == "integer" || lower == "int" || lower == "int32")
			{
				out->Kind = Schema::Kind::Int32;
				out->ByteSize = 4;
				out->Alignment = 4;
				out->DefaultValue = Schema::Value(static_cast<int32_t>(0));
				return true;
			}
			if (lower == "boolean" || lower == "bool")
			{
				out->Kind = Schema::Kind::Bool;
				out->ByteSize = 1;
				out->Alignment = 1;
				out->DefaultValue = Schema::Value(false);
				return true;
			}
			if (lower == "string")
			{
				out->Kind = Schema::Kind::String;
				out->ByteSize = 4;
				out->Alignment = 4;
				out->DefaultValue = Schema::Value(std::string());
				return true;
			}
			if (lower == "asset")
			{
				out->Kind = Schema::Kind::Asset;
				out->ByteSize = 4;
				out->Alignment = 4;
				out->AssetType = genericArg;
				out->DefaultValue = Schema::Value(std::string());
				return true;
			}
			if (lower == "entity")
			{
				out->Kind = Schema::Kind::UInt64;
				out->ByteSize = 8;
				out->Alignment = 8;
				out->IsEntityRef = true;
				out->AssetType = kScriptEntityRefAssetType;
				out->DefaultValue = Schema::Value(static_cast<uint64_t>(0));
				return true;
			}
			if (lower == "vec2")
			{
				out->Kind = Schema::Kind::Vec2;
				out->ByteSize = 8;
				out->Alignment = 4;
				out->DefaultValue = Schema::Value(glm::vec2(0.0f));
				return true;
			}
			if (lower == "vec3" || lower == "vector")
			{
				out->Kind = Schema::Kind::Vec3;
				out->ByteSize = 12;
				out->Alignment = 4;
				out->DefaultValue = Schema::Value(glm::vec3(0.0f));
				return true;
			}
			if (lower == "vec4")
			{
				out->Kind = Schema::Kind::Vec4;
				out->ByteSize = 16;
				out->Alignment = 4;
				out->DefaultValue = Schema::Value(glm::vec4(0.0f));
				return true;
			}
			return false;
		}

		std::size_t AlignUp(std::size_t offset, std::size_t alignment)
		{
			if (alignment <= 1)
				return offset;
			const std::size_t rem = offset % alignment;
			return rem == 0 ? offset : (offset + (alignment - rem));
		}

		bool ComputeFieldLayout(std::vector<ScriptComponentFieldDecl>& fields,
			const std::vector<std::size_t>& alignments, std::size_t* outUsedBytes)
		{
			std::size_t cursor = 0;
			std::vector<std::size_t> declOffsets(fields.size(), 0);
			for (std::size_t i = 0; i < fields.size(); ++i)
			{
				cursor = AlignUp(cursor, alignments[i]);
				declOffsets[i] = cursor;
				cursor += fields[i].ByteSize;
			}
			if (cursor <= sizeof(ScriptComponentPod))
			{
				for (std::size_t i = 0; i < fields.size(); ++i)
					fields[i].Offset = declOffsets[i];
				if (outUsedBytes)
					*outUsedBytes = cursor;
				return true;
			}

			std::vector<std::size_t> order(fields.size());
			for (std::size_t i = 0; i < fields.size(); ++i)
				order[i] = i;
			std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b)
			{
				return alignments[a] > alignments[b];
			});

			std::size_t packedCursor = 0;
			std::vector<std::size_t> packedOffsets(fields.size(), 0);
			for (const std::size_t idx : order)
			{
				packedCursor = AlignUp(packedCursor, alignments[idx]);
				packedOffsets[idx] = packedCursor;
				packedCursor += fields[idx].ByteSize;
			}
			if (outUsedBytes)
				*outUsedBytes = packedCursor;
			if (packedCursor > sizeof(ScriptComponentPod))
				return false;

			for (std::size_t i = 0; i < fields.size(); ++i)
				fields[i].Offset = packedOffsets[i];
			return true;
		}

		void BuildDefaultPod(const ScriptComponentDecl& decl, ScriptComponentPod* outPod)
		{
			if (!outPod)
				return;
			*outPod = ScriptComponentPod {};
			for (const ScriptComponentFieldDecl& f : decl.Fields)
			{
				RuntimeFieldSlot slot;
				slot.Kind = f.Kind;
				slot.Offset = f.Offset;
				slot.ByteSize = f.ByteSize;
				slot.Active = true;
				WriteFieldValueToPod(outPod->Bytes, slot, f.Default, nullptr);
			}
		}

		Schema::TypeSchema BuildTypeSchema(const ScriptComponentDecl& decl)
		{
			const auto& bindings = StorageBindings();
			Schema::TypeSchema schema;
			schema.Id = Schema::TypeId(decl.QualifiedName);
			schema.DisplayName = decl.Name;
			schema.AbiVersion = Schema::WE_SCHEMA_ABI_VERSION;
			schema.Size = sizeof(ScriptComponentPod);
			schema.Category = Schema::TypeCategory::Component;
			schema.Storage = &bindings[decl.SlotIndex];
			schema.CategoryPath = decl.CategoryPath.empty() ? std::string("Scripting") : decl.CategoryPath;
			schema.Doc = decl.Doc;
			schema.Core = false;
			schema.NotInPrefab = false;

			schema.Fields.reserve(decl.Fields.size());
			for (std::size_t i = 0; i < decl.Fields.size(); ++i)
			{
				const ScriptComponentFieldDecl& fd = decl.Fields[i];
				Schema::FieldSchema fs;
				fs.Id = Schema::FieldId { Schema::Fnv1a64(decl.QualifiedName + "::" + fd.Name) };
				fs.Name = fd.Name;
				fs.K = fd.Kind;
				fs.Get = FieldGetters()[decl.SlotIndex][i];
				fs.Set = FieldSetters()[decl.SlotIndex][i];
				fs.Meta = fd.Meta;
				fs.Default = fd.Default;
				schema.Fields.push_back(std::move(fs));
			}
			return schema;
		}

		bool ReadFileToString(const std::filesystem::path& path, std::string* out)
		{
			std::ifstream in(path, std::ios::binary);
			if (!in.is_open())
				return false;
			std::ostringstream ss;
			ss << in.rdbuf();
			if (out)
				*out = ss.str();
			return true;
		}
	}
	bool ScriptComponentRegistry::ParseComponentDeclaration(std::string_view source,
		const std::string& logicalPath, ScriptComponentDecl* outDecl,
		std::vector<std::string>* outDiagnostics)
	{
		if (source.size() >= 3 && static_cast<unsigned char>(source[0]) == 0xEF
			&& static_cast<unsigned char>(source[1]) == 0xBB
			&& static_cast<unsigned char>(source[2]) == 0xBF)
		{
			source.remove_prefix(3);
		}

		ScriptComponentDecl decl;
		decl.LogicalPath = logicalPath;
		decl.CategoryPath = "Scripting";

		bool foundComponent = false;
		bool hadError = false;
		std::unordered_set<std::string> seenFields;
		std::vector<std::size_t> fieldAlignments;

		std::size_t linePos = 0;
		std::size_t lineNumber = 0;
		while (linePos <= source.size())
		{
			const std::size_t nl = source.find('\n', linePos);
			std::string_view line = (nl == std::string_view::npos)
				? source.substr(linePos)
				: source.substr(linePos, nl - linePos);
			++lineNumber;
			if (!line.empty() && line.back() == '\r')
				line.remove_suffix(1);

			const std::size_t nextPos = (nl == std::string_view::npos) ? (source.size() + 1) : (nl + 1);
			linePos = nextPos;

			const std::string_view trimmed = TrimView(line);
			if (trimmed.rfind("---", 0) != 0)
				continue;

			Cursor c { trimmed, 3 };
			c.SkipSpaces();
			if (c.Peek() != '@')
				continue;

			const std::string directive = AsciiLower(c.ReadToken());
			if (directive == "@component")
			{
				if (foundComponent)
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"multiple ---@component declarations in one file are not supported");
					hadError = true;
					continue;
				}
				const std::string name = c.ReadToken();
				if (!IsValidIdentifier(name))
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"invalid ---@component name '" + name + "' (expected identifier [A-Za-z_][A-Za-z0-9_]*)");
					hadError = true;
					continue;
				}
				if (IsLuaKeyword(name))
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"invalid ---@component name '" + name + "' (Lua reserved keyword is not allowed)");
					hadError = true;
					continue;
				}
				if (IsReservedComponentName(name))
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"invalid ---@component name '" + name + "' (reserved engine type or global table name)");
					hadError = true;
					continue;
				}
				foundComponent = true;
				decl.Name = name;
				decl.QualifiedName = "Script::" + name;

				std::string trailingDoc;
				while (!c.Eof())
				{
					c.SkipSpaces();
					if (c.Eof())
						break;
					const std::size_t attrStart = c.Pos;
					std::string_view rem = c.Remaining();
					const auto matchAttr = [&](std::string_view key) -> bool
					{
						if (rem.size() < key.size())
							return false;
						if (AsciiLower(rem.substr(0, key.size())) != key)
							return false;
						std::size_t after = key.size();
						while (after < rem.size() && (rem[after] == ' ' || rem[after] == '\t'))
							++after;
						if (after >= rem.size() || rem[after] != '(')
							return false;
						c.Pos += key.size();
						return true;
					};

					if (matchAttr("category") || matchAttr("@category"))
					{
						std::string arg;
						if (c.ReadParenContent(&arg))
						{
							const std::string unquoted = UnquoteOrTrim(arg);
							if (!unquoted.empty())
								decl.CategoryPath = unquoted;
							continue;
						}
						c.Pos = attrStart;
					}
					else if (matchAttr("doc") || matchAttr("@doc"))
					{
						std::string arg;
						if (c.ReadParenContent(&arg))
						{
							decl.Doc = UnquoteOrTrim(arg);
							continue;
						}
						c.Pos = attrStart;
					}

					if (!trailingDoc.empty())
						trailingDoc.push_back(' ');
					trailingDoc += c.ReadToken();
				}
				if (decl.Doc.empty() && !trailingDoc.empty())
					decl.Doc = UnquoteOrTrim(trailingDoc);
				decl.Doc = SanitizeDocLine(decl.Doc);
			}
			else if (directive == "@field")
			{
				if (!foundComponent)
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"---@field must appear after ---@component");
					hadError = true;
					continue;
				}
				if (decl.Fields.size() >= kMaxScriptComponentFields)
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"component '" + decl.Name + "' exceeds maximum of "
						+ std::to_string(kMaxScriptComponentFields) + " fields");
					hadError = true;
					continue;
				}

				const std::string fieldName = c.ReadToken();
				if (!IsValidIdentifier(fieldName))
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"invalid ---@field name '" + fieldName + "'");
					hadError = true;
					continue;
				}
				if (IsLuaKeyword(fieldName))
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"invalid ---@field name '" + fieldName + "' (Lua reserved keyword is not allowed)");
					hadError = true;
					continue;
				}
				if (!seenFields.insert(fieldName).second)
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"duplicate field '" + fieldName + "' in component '" + decl.Name + "'");
					hadError = true;
					continue;
				}

				const std::string typeToken = c.ReadToken();
				ParsedTypeInfo typeInfo;
				if (!ParseFieldTypeToken(typeToken, &typeInfo))
				{
					PushDiag(outDiagnostics, logicalPath, lineNumber,
						"unsupported field type '" + typeToken + "' for field '" + fieldName + "'");
					hadError = true;
					continue;
				}

				ScriptComponentFieldDecl fieldDecl;
				fieldDecl.Name = fieldName;
				fieldDecl.Kind = typeInfo.Kind;
				fieldDecl.IsEntityRef = typeInfo.IsEntityRef;
				fieldDecl.ByteSize = typeInfo.ByteSize;
				fieldDecl.Default = typeInfo.DefaultValue;
				if (!typeInfo.AssetType.empty())
					fieldDecl.Meta.AssetType = typeInfo.AssetType;

				c.SkipSpaces();
				if (c.Peek() == '=')
				{
					++c.Pos;
					c.SkipSpaces();
				}

				if (!c.Eof() && c.Peek() != '@')
				{
					const std::size_t beforeDefault = c.Pos;
					switch (fieldDecl.Kind)
					{
						case Schema::Kind::Float:
						{
							const std::string tok = c.ReadToken();
							float v = 0.0f;
							if (ParseStrictFloat(tok, &v))
								fieldDecl.Default = Schema::Value(v);
							else
								c.Pos = beforeDefault;
							break;
						}
						case Schema::Kind::Int32:
						{
							const std::string tok = c.ReadToken();
							int64_t v = 0;
							if (ParseStrictInt64(tok, &v))
								fieldDecl.Default = Schema::Value(static_cast<int32_t>(v));
							else
								c.Pos = beforeDefault;
							break;
						}
						case Schema::Kind::Bool:
						{
							const std::string tok = AsciiLower(c.ReadToken());
							if (tok == "true")
								fieldDecl.Default = Schema::Value(true);
							else if (tok == "false")
								fieldDecl.Default = Schema::Value(false);
							else
								c.Pos = beforeDefault;
							break;
						}
						case Schema::Kind::UInt64:
						{
							const std::string tok = c.ReadToken();
							const std::string lower = AsciiLower(tok);
							uint64_t v = 0;
							if (lower == "nil" || lower == "none")
								fieldDecl.Default = Schema::Value(static_cast<uint64_t>(0));
							else if (ParseStrictUInt64(tok, &v))
								fieldDecl.Default = Schema::Value(v);
							else
								c.Pos = beforeDefault;
							break;
						}
						case Schema::Kind::String:
						case Schema::Kind::Asset:
						{
							std::string s;
							if (c.ReadQuotedString(&s))
								fieldDecl.Default = Schema::Value(std::move(s));
							else
								c.Pos = beforeDefault;
							break;
						}
						case Schema::Kind::Vec2:
						{
							glm::vec4 v(0.0f);
							if (TryParseVectorDefault(c, 2, &v))
								fieldDecl.Default = Schema::Value(glm::vec2(v.x, v.y));
							else
								c.Pos = beforeDefault;
							break;
						}
						case Schema::Kind::Vec3:
						{
							glm::vec4 v(0.0f);
							if (TryParseVectorDefault(c, 3, &v))
								fieldDecl.Default = Schema::Value(glm::vec3(v.x, v.y, v.z));
							else
								c.Pos = beforeDefault;
							break;
						}
						case Schema::Kind::Vec4:
						{
							glm::vec4 v(0.0f);
							if (TryParseVectorDefault(c, 4, &v))
								fieldDecl.Default = Schema::Value(v);
							else
								c.Pos = beforeDefault;
							break;
						}
						default:
							break;
					}
				}

				std::string docFragments;
				while (!c.Eof())
				{
					c.SkipSpaces();
					if (c.Eof())
						break;

					if (c.Peek() == '@')
					{
						const std::size_t metaStart = c.Pos;
						std::size_t nameEnd = c.Pos + 1;
						while (nameEnd < c.Text.size() && IsIdentChar(c.Text[nameEnd]))
							++nameEnd;
						const std::string metaName = AsciiLower(c.Text.substr(c.Pos + 1, nameEnd - (c.Pos + 1)));

						if (metaName == "readonly")
						{
							c.Pos = nameEnd;
							fieldDecl.Meta.ReadOnly = true;
							continue;
						}
						if (metaName == "color")
						{
							c.Pos = nameEnd;
							fieldDecl.Meta.Color = true;
							continue;
						}
						if (metaName == "range" || metaName == "step" || metaName == "unit"
							|| metaName == "asset" || metaName == "group" || metaName == "display"
							|| metaName == "doc")
						{
							c.Pos = nameEnd;
							std::string arg;
							if (!c.ReadParenContent(&arg))
							{
								PushDiag(outDiagnostics, logicalPath, lineNumber,
									"invalid @" + metaName + "(...) metadata on field '" + fieldName + "'");
								hadError = true;
								c.Pos = metaStart;
								break;
							}
							if (metaName == "range")
							{
								const std::vector<std::string> parts = SplitCommaArgs(arg);
								float lo = 0.0f;
								float hi = 0.0f;
								if (parts.size() != 2 || !ParseStrictFloat(parts[0], &lo)
									|| !ParseStrictFloat(parts[1], &hi))
								{
									PushDiag(outDiagnostics, logicalPath, lineNumber,
										"@range requires two finite numbers on field '" + fieldName + "'");
									hadError = true;
									break;
								}
								fieldDecl.Meta.Min = lo;
								fieldDecl.Meta.Max = hi;
							}
							else if (metaName == "step")
							{
								float stepVal = 0.0f;
								if (!ParseStrictFloat(arg, &stepVal) || stepVal <= 0.0f)
								{
									PushDiag(outDiagnostics, logicalPath, lineNumber,
										"@step requires a positive number on field '" + fieldName + "'");
									hadError = true;
									break;
								}
								fieldDecl.Meta.Step = stepVal;
							}
							else if (metaName == "unit")
							{
								fieldDecl.Meta.Unit = UnquoteOrTrim(arg);
							}
							else if (metaName == "asset")
							{
								if (!fieldDecl.IsEntityRef)
									fieldDecl.Meta.AssetType = UnquoteOrTrim(arg);
							}
							else if (metaName == "group")
							{
								fieldDecl.Meta.Group = UnquoteOrTrim(arg);
							}
							else if (metaName == "display")
							{
								fieldDecl.Meta.DisplayName = UnquoteOrTrim(arg);
							}
							else if (metaName == "doc")
							{
								fieldDecl.Meta.Doc = UnquoteOrTrim(arg);
							}
							continue;
						}
					}

					const std::size_t tokStart = c.Pos;
					while (!c.Eof() && !std::isspace(static_cast<unsigned char>(c.Text[c.Pos])))
						++c.Pos;
					const std::string_view word = c.Text.substr(tokStart, c.Pos - tokStart);
					if (word == "--" || word == "#")
						continue;
					if (!docFragments.empty())
						docFragments.push_back(' ');
					docFragments.append(word.data(), word.size());
				}

				if (fieldDecl.Meta.Doc.empty() && !docFragments.empty())
					fieldDecl.Meta.Doc = UnquoteOrTrim(docFragments);
				fieldDecl.Meta.Doc = SanitizeDocLine(fieldDecl.Meta.Doc);

				decl.Fields.push_back(std::move(fieldDecl));
				fieldAlignments.push_back(typeInfo.Alignment);
			}
		}

		if (!foundComponent)
		{
			if (!hadError)
				PushDiag(outDiagnostics, logicalPath, 0, "missing ---@component declaration");
			return false;
		}
		if (hadError)
			return false;

		std::size_t usedBytes = 0;
		if (!ComputeFieldLayout(decl.Fields, fieldAlignments, &usedBytes))
		{
			PushDiag(outDiagnostics, logicalPath, 0,
				"component '" + decl.Name + "' requires " + std::to_string(usedBytes)
				+ " bytes, exceeding the 64-byte POD cache-line budget");
			return false;
		}
		decl.UsedBytes = usedBytes;

		if (outDecl)
			*outDecl = std::move(decl);
		return true;
	}

	std::size_t ScriptComponentRegistry::SyncProjectComponents(WorldContext& context,
		const std::filesystem::path& componentsDir, std::vector<std::string>* outDiagnostics)
	{
		context.Schemas().UnregisterModule(kScriptComponentModule);
		s_ActiveDeclarations.clear();
		for (auto& slot : s_Slots)
			slot.Occupied = false;

		std::vector<std::filesystem::path> files;
		const auto& vfs = context.Vfs();
		std::error_code dirError;
		const bool network = vfs.Exists("network/protocol.index");
		const bool packaged = network || std::filesystem::is_regular_file(Paths::ProjectFile("runtime.package"), dirError);
		const char* scriptIndex = network ? "scripts/network.index" : "scripts/runtime.index";
		Vfs::StatInfo indexSource;
		if (packaged)
		{
			std::vector<uint8_t> bytes;
			if (!vfs.Resolve(scriptIndex, indexSource, dirError) ||
				(!network && indexSource.source != Vfs::Source::Package) || !vfs.Read(scriptIndex, bytes, dirError))
			{
				PushDiag(outDiagnostics, scriptIndex, 0, "cannot read the package component index");
				return 0;
			}
			std::istringstream index(std::string(bytes.begin(), bytes.end()));
			for (std::string path; std::getline(index, path);)
				if (path.rfind("scripts/components/", 0) == 0)
					files.push_back(std::filesystem::u8path(path));
		}
		else
		{
			if (componentsDir.empty() || !std::filesystem::is_directory(componentsDir, dirError) || dirError)
				return 0;
			const std::filesystem::directory_options options =
				std::filesystem::directory_options::skip_permission_denied;
			for (std::filesystem::recursive_directory_iterator it(componentsDir, options, dirError), end;
				it != end; it.increment(dirError))
			{
				if (dirError)
				{
					dirError.clear();
					continue;
				}
				const std::filesystem::directory_entry& entry = *it;
				std::error_code entryError;
				if (entry.is_directory(entryError) && !entryError)
				{
					const std::string dirName = entry.path().filename().string();
					if (dirName == "intermediate" || (!dirName.empty() && dirName.front() == '.'))
						it.disable_recursion_pending();
					continue;
				}
				if (!entry.is_regular_file(entryError) || entryError)
					continue;
				const std::string ext = AsciiLower(entry.path().extension().string());
				if (ext != ".luau" && ext != ".lua")
					continue;
				files.push_back(entry.path());
			}
		}

		std::sort(files.begin(), files.end(), [&](const std::filesystem::path& a, const std::filesystem::path& b)
		{
			if (packaged) return a.generic_u8string() < b.generic_u8string();
			return a.lexically_relative(componentsDir).generic_string()
				< b.lexically_relative(componentsDir).generic_string();
		});

		const std::filesystem::path assetRoot = Paths::AssetRoot();
		std::vector<ScriptComponentDecl> parsedDecls;
		std::unordered_set<std::string> seenQualifiedNames;

		for (const std::filesystem::path& filePath : files)
		{
			std::string logicalPath;
			if (packaged)
				logicalPath = filePath.generic_u8string();
			else if (!assetRoot.empty())
			{
				std::error_code relError;
				const std::filesystem::path relToAssets = std::filesystem::relative(filePath, assetRoot, relError);
				if (!relError && !relToAssets.empty() && relToAssets.generic_string().rfind("..", 0) != 0)
					logicalPath = relToAssets.generic_string();
			}
			if (logicalPath.empty())
			{
				const std::filesystem::path rel = filePath.lexically_relative(componentsDir);
				logicalPath = "scripts/components/" + rel.generic_string();
			}

			std::string source;
			if (packaged)
			{
				std::vector<uint8_t> bytes;
				const std::string metadata = "metadata/" + logicalPath;
				Vfs::StatInfo info;
				if (!vfs.Resolve(metadata, info, dirError) || info.source != Vfs::Source::Package ||
					info.mountId != (network ? "pak:network.wpak" : indexSource.mountId) ||
					!vfs.Read(metadata, bytes, dirError))
				{
					PushDiag(outDiagnostics, logicalPath, 0, "missing component declaration in the script package");
					continue;
				}
				source.assign(bytes.begin(), bytes.end());
			}
			else if (!ReadFileToString(filePath, &source))
			{
				PushDiag(outDiagnostics, logicalPath, 0, "unable to read component declaration file");
				continue;
			}

			ScriptComponentDecl decl;
			if (!ParseComponentDeclaration(source, logicalPath, &decl, outDiagnostics))
				continue;

			if (!seenQualifiedNames.insert(decl.QualifiedName).second)
			{
				PushDiag(outDiagnostics, logicalPath, 0,
					"duplicate script component '" + decl.QualifiedName + "' ignored");
				continue;
			}

			parsedDecls.push_back(std::move(decl));
		}

		std::array<bool, kMaxScriptComponentSlots> slotReservedInBatch {};
		for (const ScriptComponentDecl& decl : parsedDecls)
		{
			const auto found = s_NameToSlot.find(decl.QualifiedName);
			if (found != s_NameToSlot.end() && found->second < kMaxScriptComponentSlots)
				slotReservedInBatch[found->second] = true;
		}

		const auto allocateSlot = [&](const std::string& qualifiedName, std::uint32_t* outSlot) -> bool
		{
			const auto existing = s_NameToSlot.find(qualifiedName);
			if (existing != s_NameToSlot.end() && existing->second < kMaxScriptComponentSlots)
			{
				*outSlot = existing->second;
				return true;
			}

			std::array<bool, kMaxScriptComponentSlots> slotInMap {};
			for (const auto& [name, idx] : s_NameToSlot)
				if (idx < kMaxScriptComponentSlots)
					slotInMap[idx] = true;

			for (std::uint32_t i = 0; i < kMaxScriptComponentSlots; ++i)
			{
				if (!slotReservedInBatch[i] && !slotInMap[i])
				{
					slotReservedInBatch[i] = true;
					s_NameToSlot[qualifiedName] = i;
					*outSlot = i;
					return true;
				}
			}

			for (std::uint32_t i = 0; i < kMaxScriptComponentSlots; ++i)
			{
				if (!slotReservedInBatch[i])
				{
					for (auto it = s_NameToSlot.begin(); it != s_NameToSlot.end();)
					{
						if (it->second == i)
							it = s_NameToSlot.erase(it);
						else
							++it;
					}
					slotReservedInBatch[i] = true;
					s_NameToSlot[qualifiedName] = i;
					*outSlot = i;
					return true;
				}
			}
			return false;
		};

		const auto& bindings = StorageBindings();
		std::vector<Schema::TypeSchema> typeSchemas;
		std::vector<ScriptComponentDecl> acceptedDecls;
		typeSchemas.reserve(parsedDecls.size());
		acceptedDecls.reserve(parsedDecls.size());

		for (ScriptComponentDecl& decl : parsedDecls)
		{
			std::uint32_t slotIndex = 0;
			if (!allocateSlot(decl.QualifiedName, &slotIndex))
			{
				PushDiag(outDiagnostics, decl.LogicalPath, 0,
					"exceeded maximum " + std::to_string(kMaxScriptComponentSlots)
					+ " script component slots; skipping '" + decl.QualifiedName + "'");
				continue;
			}

			decl.SlotIndex = slotIndex;
			decl.ComponentId = bindings[slotIndex].ComponentId;

			RuntimeComponentSlot& runtimeSlot = s_Slots[slotIndex];
			runtimeSlot = RuntimeComponentSlot {};
			runtimeSlot.Occupied = true;
			runtimeSlot.QualifiedName = decl.QualifiedName;
			runtimeSlot.FieldCount = static_cast<std::uint32_t>(decl.Fields.size());
			for (std::size_t i = 0; i < decl.Fields.size(); ++i)
			{
				runtimeSlot.Fields[i].Kind = decl.Fields[i].Kind;
				runtimeSlot.Fields[i].Offset = decl.Fields[i].Offset;
				runtimeSlot.Fields[i].ByteSize = decl.Fields[i].ByteSize;
				runtimeSlot.Fields[i].Active = true;
			}
			BuildDefaultPod(decl, &runtimeSlot.DefaultPod);

			typeSchemas.push_back(BuildTypeSchema(decl));
			acceptedDecls.push_back(std::move(decl));
		}

		if (!typeSchemas.empty())
		{
			const Schema::SchemaRegistry::Status status =
				context.Schemas().RegisterModule(kScriptComponentModule, typeSchemas);
			if (status == Schema::SchemaRegistry::Status::Ok)
			{
				s_ActiveDeclarations = std::move(acceptedDecls);
			}
			else
			{
				for (std::size_t i = 0; i < typeSchemas.size(); ++i)
				{
					const Schema::SchemaRegistry::Status single =
						context.Schemas().Register(kScriptComponentModule, typeSchemas[i]);
					if (single == Schema::SchemaRegistry::Status::Ok)
					{
						s_ActiveDeclarations.push_back(std::move(acceptedDecls[i]));
					}
					else
					{
						s_Slots[acceptedDecls[i].SlotIndex].Occupied = false;
						PushDiag(outDiagnostics, acceptedDecls[i].LogicalPath, 0,
							"failed to register schema '" + acceptedDecls[i].QualifiedName + "': "
							+ Schema::SchemaRegistry::StatusName(single));
					}
				}
			}
		}

		return s_ActiveDeclarations.size();
	}

	std::size_t ScriptComponentRegistry::SyncProjectComponents(WorldContext& context,
		std::vector<std::string>* outDiagnostics)
	{
		const std::filesystem::path assetRoot = Paths::AssetRoot();
		if (assetRoot.empty())
		{
			UnregisterAll(context);
			return 0;
		}
		return SyncProjectComponents(context, assetRoot / "scripts" / "components", outDiagnostics);
	}

	void ScriptComponentRegistry::UnregisterAll(WorldContext& context)
	{
		context.Schemas().UnregisterModule(kScriptComponentModule);
		s_ActiveDeclarations.clear();
		s_NameToSlot.clear();
		for (auto& slot : s_Slots)
			slot = RuntimeComponentSlot {};
	}

	bool ScriptComponentRegistry::IsScriptComponent(const Schema::TypeSchema& schema)
	{
		if (schema.Category != Schema::TypeCategory::Component)
			return false;
		if (schema.Id.Name.rfind("Script::", 0) == 0)
			return true;
		if (schema.Storage && schema.Storage->ComponentId != 0)
		{
			const auto& bindings = StorageBindings();
			const uint32_t id = schema.Storage->ComponentId;
			for (const Schema::StorageBinding& binding : bindings)
				if (binding.ComponentId == id)
					return true;
		}
		return false;
	}

	bool ScriptComponentRegistry::IsEntityReferenceField(const Schema::FieldSchema& field)
	{
		if (field.K != Schema::Kind::UInt64)
			return false;
		if (field.Meta.AssetType == kScriptEntityRefAssetType)
			return true;
		return field.AssetTypeName != nullptr
			&& std::strcmp(field.AssetTypeName, kScriptEntityRefAssetType) == 0;
	}

	const std::vector<ScriptComponentDecl>& ScriptComponentRegistry::ActiveDeclarations()
	{
		return s_ActiveDeclarations;
	}
}
