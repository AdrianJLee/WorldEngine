#include "wldpch.h"
#include "WUI/Panels/NetworkRulesEditor.h"

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/MaterialEditorPanel_DraftIO.h"
#include "World/Core/KeyCodes.h"
#include "World/Network/NetFields.h"
#include "World/Schema/SchemaRegistry.h"
#include "World/Utils/Paths.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <bitset>
#include <charconv>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <map>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;
		using Json = Wui::JsonValue;
		using Wui::HashId;
		using Wui::Tr;
		using Wui::WuiRect;
		constexpr int LastId = 65534;
		constexpr size_t MaxRecoveryBytes = 32 * 1024 * 1024;
		constexpr int MaxRules = 256, MaxServices = 64;
		constexpr int MaxUdp = 65507, MaxBody = 1048576, MaxDownload = 67108864;
		constexpr int MaxRate = 10000, MaxBandwidth = 16777216, MessageOverhead = 25;
		constexpr char Letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
		const std::vector<std::string> Kinds { "request", "event", "field" };
		const std::vector<std::string> Protocols { "https", "wss", "http", "ws", "tcp", "udp" };

		enum class Action { None, Add, Delete, Reset, Save, Reload, Discard, Cancel, Undo, Redo, Rescan };

		std::string Quote(const std::string& text) { return Json::MakeString(text).Dump(); }
		const char* Boolean(bool value) { return value ? "true" : "false"; }

		// Keep extension values as source slices, including integers wider than a
		// double. WuiJson's generic Dump rounds numbers to six significant digits.
		// Parse all structure before accepting any fields, including unknown ones.
		struct Reader
		{
			using Fields = std::vector<std::pair<std::string, std::string_view>>;
			std::string_view Text;
			size_t Pos = 0;

			void Space()
			{
				while (Pos < Text.size() && std::string_view(" \r\n\t").find(Text[Pos]) != Text.npos) ++Pos;
			}

			bool Take(char c)
			{
				if (Pos == Text.size() || Text[Pos] != c) return false;
				++Pos;
				return true;
			}

			bool String(std::string* key)
			{
				const size_t begin = Pos;
				if (!Take('"')) return false;
				while (Pos < Text.size())
				{
					if (Take('"'))
					{
						std::string error;
						auto decoded = Json::Parse(std::string(Text.substr(begin, Pos - begin)), &error);
						if (!decoded) return false;
						if (key) *key = std::move(decoded->String);
						return true;
					}
					if (Take('\\') && Pos == Text.size()) return false;
					if (static_cast<unsigned char>(Text[Pos++]) < 32) return false;
				}
				return false;
			}

			bool Digits()
			{
				const size_t start = Pos;
				while (Pos < Text.size() && Text[Pos] >= '0' && Text[Pos] <= '9') ++Pos;
				return Pos != start;
			}

			bool Value(int depth, Fields* fields)
			{
				if (Pos == Text.size()) return false;
				if (Text[Pos] == '"') return String(nullptr);
				const bool object = Take('{');
				if (object || Take('['))
				{
					if (depth >= 16) return false;
					const char end = object ? '}' : ']';
					Space();
					if (Take(end)) return true;
					std::unordered_set<std::string> keys;
					do
					{
						Space();
						std::string key;
						if (object)
						{
							if (!String(&key) || !keys.emplace(key).second) return false;
							Space();
							if (!Take(':')) return false;
							Space();
						}
						const size_t start = Pos;
						if (!Value(depth + 1, nullptr)) return false;
						if (fields) fields->emplace_back(std::move(key), Text.substr(start, Pos - start));
						Space();
					} while (Take(','));
					return Take(end);
				}
				for (std::string_view literal : { "true", "false", "null" })
				{
					if (Text.substr(Pos, literal.size()) == literal)
					{
						Pos += literal.size();
						return true;
					}
				}
				Take('-');
				if (!Take('0') && !Digits()) return false;
				if (Take('.') && !Digits()) return false;
				if (Take('e') || Take('E'))
				{
					if (!Take('-')) Take('+');
					if (!Digits()) return false;
				}
				return true;
			}

			bool Read(char type, Fields& fields)
			{
				Space();
				if (Pos == Text.size() || Text[Pos] != type || !Value(0, &fields)) return false;
				Space();
				return Pos == Text.size();
			}
		};

		std::string_view Find(const Reader::Fields& fields, std::string_view key)
		{
			for (const auto& field : fields)
				if (field.first == key) return field.second;
			return {};
		}

		// Preserve extension data without converting numbers through a floating-point value.
		std::string Extras(const Reader::Fields& fields, std::initializer_list<std::string_view> known)
		{
			std::string result;
			for (const auto& [key, value] : fields)
				if (std::find(known.begin(), known.end(), key) == known.end())
					result += "," + Quote(key) + ":" + std::string(value);
			return result;
		}

		int Integer(std::string_view text, int fallback = -1)
		{
			if (text.empty()) return fallback;
			int n = -1;
			const auto result = std::from_chars(text.data(), text.data() + text.size(), n);
			if (result.ec == std::errc() && result.ptr == text.data() + text.size()) return n;
			// The runtime also accepts exactly integral JSON doubles.
			std::string error;
			auto value = Json::Parse(std::string(text), &error);
			const double number = value ? value->AsNumber(-1) : -1;
			return number >= 0 && number <= INT32_MAX && number == std::floor(number) ? static_cast<int>(number) : -1;
		}

		std::string String(const Reader::Fields& fields, const char* key, const char* fallback = "")
		{
			auto text = Find(fields, key);
			if (text.empty()) return fallback;
			if (text.front() != '"') return {};
			std::string error;
			return Json::Parse(std::string(text), &error)->String;
		}

		struct MessagePolicy
		{
			int Rate = 0, Bandwidth = 0, Priority = 1;
			bool Default() const { return !Rate && !Bandwidth && Priority == 1; }
		};

		struct EndpointDraft
		{
			std::string Host = "localhost", Path = "/";
			bool AllowInsecure = false;
			int Port = 443, Body = 65536, Download = MaxBody, Timeout = 10000, Concurrency = 4, Retries = 0;
		};

		struct Entry : EndpointDraft
		{
			std::string Name;
			int Type = 0;
			int Id = 1;
			int PublishedId = 0;
			int Limit = 1024;
			bool Realtime = false;
			MessagePolicy Policy;
			std::string Binding, ValueType;
			bool OwnerOnly = false, Optional = false;
			bool ValidBinding() const
			{
				if (Binding.empty()) return ValueType.empty() && !OwnerOnly && !Optional;
				const auto dot = Binding.rfind('.');
				if (Type != 2 || dot == std::string::npos) return false;
				const Network::FieldBinding binding { Binding.substr(0, dot), Binding.substr(dot+1), ValueType, OwnerOnly };
				return binding.Valid(static_cast<uint32_t>(Limit));
			}
			// Inactive endpoints belong to local recovery and undo, never to the runtime file.
			std::map<int, EndpointDraft> Endpoints;
			std::shared_ptr<const std::string> Extra;
			bool Secure() const { return Type <= 1; }
			bool Udp() const { return Type == 5; }
			int DefaultPort() const { return Secure() ? 443 : 80; }

			bool Read(std::string_view source, bool service)
			{
				Reader::Fields fields;
				if (!Reader{ source }.Read('{', fields)) return false;
				const auto& options = service ? Protocols : Kinds;
				auto kind = String(fields, service ? "protocol" : "kind");
				const auto found = std::find(options.begin(), options.end(), kind);
				if (found == options.end()) return false;
				Type = static_cast<int>(found - options.begin());
				const auto flag = Find(fields, service ? "allowInsecure" : "realtime");
				if (flag != "true" && flag != "false" && !(service && flag.empty())) return false;
				if (service)
				{
					Host = String(fields, "host");
					Path = String(fields, "path", "/");
					AllowInsecure = flag == "true";
					Port = Integer(Find(fields, "port"), Type >= 4 ? -1 : DefaultPort());
					Body = Integer(Find(fields, "maxBytes"), Udp() ? MaxUdp : Body);
					Download = Integer(Find(fields, "maxDownloadBytes"), Download);
					Timeout = Integer(Find(fields, "timeoutMs"), Timeout);
					Concurrency = Integer(Find(fields, "concurrency"), Concurrency);
					Retries = Integer(Find(fields, "reconnects"), Retries);
					Extra = std::make_shared<std::string>(Extras(fields, { "protocol", "host", "path", "port",
						"allowInsecure", "maxBytes", "maxDownloadBytes", "timeoutMs", "concurrency", "reconnects" }));
				}
				else
				{
					Name = String(fields, "name");
					Id = Integer(Find(fields, "id"));
					PublishedId = Id;
					Limit = Integer(Find(fields, "limit"));
					Realtime = flag == "true";
					const auto rate = Find(fields, "rate"), bandwidth = Find(fields, "bandwidth"), priority = Find(fields, "priority");
					if (!rate.empty() || !bandwidth.empty() || !priority.empty())
					{
						if (Type == 2 || rate.empty() || bandwidth.empty() || priority.empty()) return false;
						Policy = { Integer(rate), Integer(bandwidth), Integer(priority) };
					}
					const auto optional = Find(fields, "optional");
					if (!Find(fields, "bind").empty() || !Find(fields, "valueType").empty()
						|| !Find(fields, "visibility").empty() || !optional.empty())
					{
						Binding = String(fields, "bind");
						ValueType = String(fields, "valueType");
						const auto scope = String(fields, "visibility");
						if (Type != 2 || Binding.empty() || ValueType.empty() || (scope != "owner" && scope != "relevant")) return false;
						if (!optional.empty() && optional != "true" && optional != "false") return false;
						OwnerOnly = scope == "owner";
						Optional = optional == "true";
					}
					Extra = std::make_shared<std::string>(Extras(fields, { "id", "name", "kind", "limit", "realtime",
						"rate", "bandwidth", "priority", "bind", "valueType", "visibility", "optional" }));
				}
				return true;
			}

			std::string Encode(bool service) const
			{
				std::string text;
				if (service)
				{
					text = Quote(Name) + ": {\"protocol\":" + Quote(Protocols[Type]) + ",\"host\":" + Quote(Host)
						+ ",\"port\":" + std::to_string(Port) + ",\"path\":" + Quote(Path)
						+ ",\"allowInsecure\":" + Boolean(AllowInsecure)
						+ ",\"maxBytes\":" + std::to_string(Body) + ",\"maxDownloadBytes\":" + std::to_string(Download)
						+ ",\"timeoutMs\":" + std::to_string(Timeout) + ",\"concurrency\":" + std::to_string(Concurrency)
						+ ",\"reconnects\":" + std::to_string(Retries);
				}
				else
				{
					text = "{\"id\":" + std::to_string(Id) + ",\"name\":" + Quote(Name) + ",\"kind\":" + Quote(Kinds[Type])
						+ ",\"limit\":" + std::to_string(Limit) + ",\"realtime\":" + Boolean(Realtime);
					if (Type != 2 && !Policy.Default())
						text += ",\"rate\":" + std::to_string(Policy.Rate) + ",\"bandwidth\":" + std::to_string(Policy.Bandwidth)
							+ ",\"priority\":" + std::to_string(Policy.Priority);
					if (!Binding.empty())
					{
						text += ",\"bind\":" + Quote(Binding) + ",\"valueType\":" + Quote(ValueType)
							+ ",\"visibility\":" + Quote(OwnerOnly ? "owner" : "relevant");
						if (Optional) text += ",\"optional\":true";
					}
				}
				if (Extra) text += *Extra;
				return text + "}";
			}
		};

		struct Draft
		{
			std::vector<Entry> Rows;
			std::bitset<LastId + 1> Retired;
			int Selected = 0;
			uint64_t Revision = 0;
		};

		std::string CheckEntry(const Entry& e, bool service)
		{
			const std::string valid = std::string(Letters) + (service ? "_-" : "_.");
			if (e.Name.empty() || e.Name.size() > 64 || e.Name.find_first_not_of(valid) != e.Name.npos)
				return service ? Tr("panel.network.rule.bad_service", "Use 1–64 letters (A–Z, a–z), digits, _ or -.")
					: Tr("panel.network.rule.bad_name", "Use 1–64 letters (A–Z, a–z), digits, _ or .");
			if (!service)
			{
				if (e.Id < 1 || e.Id > LastId || e.Limit < 1 || e.Limit > 60000)
					return Tr("panel.network.rule.bad_range", "ID must be 1–65534 and payload size 1–60000 bytes.");
				if (!e.ValidBinding()) return Tr("panel.network.rule.bad_binding", "Check the field type, size, visibility and duplicate bindings.");
				if (e.Realtime && (e.Type == 2 || e.Limit > 1100))
					return Tr("panel.network.rule.bad_realtime", "Real-time delivery requires a request or event of at most 1100 bytes.");
				const auto& policy = e.Policy;
				if ((e.Type == 2 && !policy.Default()) || policy.Rate < 0 || policy.Rate > MaxRate ||
					policy.Bandwidth < 0 || policy.Bandwidth > MaxBandwidth || policy.Priority < 0 || policy.Priority > 2)
					return Tr("panel.network.rule.bad_limits", "Requests and events allow 0–10000 messages/s, 0–16777216 B/s and priority 0–2.");
				if (policy.Bandwidth && policy.Bandwidth < e.Limit + MessageOverhead)
					return Wui::TrFormat("panel.network.rule.small_bandwidth",
						"Set bandwidth to 0 or at least {minimum} B/s to fit the payload and 25-byte header.",
						{ { "minimum", std::to_string(e.Limit + MessageOverhead) } });
				return {};
			}
			if (e.Host.empty() || e.Host.size() > 253 || e.Host.find_first_not_of(std::string(Letters) + ".:-") != e.Host.npos)
				return Tr("panel.network.rule.bad_host", "Enter a host name or IP address without a scheme or path (1–253 characters).");
			if (e.Path.empty() || e.Path.size() > 2048 || e.Path.front() != '/' || e.Path.find_first_of("?#\\%:") != e.Path.npos
				|| e.Path.find("//") != e.Path.npos || e.Path.find("/.") != e.Path.npos
				|| !std::all_of(e.Path.begin(), e.Path.end(), [](unsigned char c) { return c > 32 && c < 127; }))
				return Tr("panel.network.rule.bad_path", "Use an absolute ASCII path without spaces, queries, fragments, escapes or dot segments.");
			if (!e.Secure() && !e.AllowInsecure)
				return Tr("panel.network.rule.bad_insecure", "Explicitly allow unencrypted traffic for HTTP, WS, TCP and UDP.");
			if (e.Port < 1 || e.Port > 65535 || e.Body < 1 || e.Body > (e.Udp() ? MaxUdp : MaxBody)
				|| e.Download < 1 || e.Download > MaxDownload || e.Timeout < 50 || e.Timeout > 120000
				|| e.Concurrency < 1 || e.Concurrency > 16 || e.Retries < 0 || e.Retries > 3)
				return Tr("panel.network.rule.bad_policy", "Port, size, timeout, concurrency or reconnect limit is outside the allowed range.");
			return {};
		}

		std::string Validate(const Draft& draft, bool service)
		{
			std::unordered_map<std::string, int> names;
			std::unordered_map<int, int> ids;
			std::unordered_set<std::string> bindings;
			for (int i = 0; i < static_cast<int>(draft.Rows.size()); ++i)
			{
				const auto& row = draft.Rows[i];
				const auto prefix = "#" + std::to_string(i + 1) + "  ";
				const auto error = CheckEntry(row, service);
				if (!error.empty()) return prefix + error;
				if (!row.Binding.empty() && (!bindings.insert(row.Binding).second || bindings.size() > 64))
					return prefix + Tr("panel.network.rule.bad_binding", "Check the field type, size, visibility and duplicate bindings.");
				if (!service && draft.Retired[row.Id])
					return prefix + Tr("panel.network.rule.retired_id", "This ID is retired.") + "  " + std::to_string(row.Id);
				if (!service && std::any_of(draft.Rows.begin(), draft.Rows.end(), [&](const auto& other) {
						return other.PublishedId == row.Id && other.Id != row.Id;
					}))
					return prefix + Tr("panel.network.rule.pending_id", "This published ID will retire on save.");
				if (const auto name = names.emplace(row.Name, i + 1); !name.second)
					return prefix + Tr("panel.network.rule.duplicate_name", "Name also used by") + " #" + std::to_string(name.first->second);
				if (!service)
				{
					if (const auto id = ids.emplace(row.Id, i + 1); !id.second)
						return prefix + Tr("panel.network.rule.duplicate_id", "ID also used by") + " #" + std::to_string(id.first->second);
				}
			}
			return {};
		}

		struct Source
		{
			std::string Path;
			int Line, Id;
			std::string Name;
			bool Native = false, Annotation = false;
			std::string Details;
			std::string Other;
			bool DuplicateAnnotation = false;
			std::string Binding;
			std::string Location() const { return Path + ":" + std::to_string(Line); }
			int MatchingRule(const Draft& draft) const
			{
				if (Name.empty()) return 0;
				for (size_t i = 0; i < draft.Rows.size(); ++i)
					if (draft.Rows[i].Id == Id || draft.Rows[i].Name == Name || (!Binding.empty() && draft.Rows[i].Binding == Binding)) return static_cast<int>(i + 1);
				return 0;
			}
			std::string Label() const
			{
				const std::string origin = Native ? "C++" : "Luau";
				return origin + (Annotation ? " @net  " : " Define  ") + (Id ? std::to_string(Id) : "?")
					+ "  " + Name + "   /   " + Location() + Details;
			}
		};

		std::string Identifier(Reader& input)
		{
			const auto start = input.Pos;
			while (input.Pos < input.Text.size())
			{
				const auto c = static_cast<unsigned char>(input.Text[input.Pos]);
				if (c != '_' && !std::isalnum(c)) break;
				++input.Pos;
			}
			return std::string(input.Text.substr(start, input.Pos - start));
		}

		// Recognize simple Luau constants, including parallel local declarations
		// such as "local request, result = 4101, 4102" in the co-op level.
		void CollectIds(Reader input, std::unordered_map<std::string, int>& locals)
		{
			std::vector<std::string> names;
			do
			{
				input.Space();
				auto name = Identifier(input);
				if (name.empty()) return;
				locals.erase(name);
				names.push_back(std::move(name));
				input.Space();
			} while (input.Take(','));
			if (!input.Take('=')) return;
			for (const auto& name : names)
			{
				input.Space();
				const auto start = input.Pos;
				if (!input.Digits()) return;
				const int id = Integer(input.Text.substr(start, input.Pos - start));
				input.Space();
				const bool more = input.Take(',');
				if (!more && input.Pos < input.Text.size() && input.Text[input.Pos] != ';'
					&& input.Text.substr(input.Pos, 2) != "--") return;
				if (id > 0 && id <= LastId) locals[name] = id;
				if (!more) return;
			}
		}

		// Keep one overflow row so the UI can report an incomplete scan. The
		// runtime, not the source index, decides which conditional calls execute.
		constexpr size_t SourceLimit = MaxRules + 1;

		void Annotation(std::string_view line, const std::string& path, int number, bool native, std::vector<Source>& result)
		{
			Reader input { line };
			input.Space();
			if (line.substr(input.Pos, 2) != (native ? "//" : "--")) return;
			input.Pos += 2;
			input.Space();
			if (line.substr(input.Pos, 4) != "@net") return;
			input.Pos += 4;
			if (input.Pos < line.size() && !std::isspace(static_cast<unsigned char>(line[input.Pos]))) return;

			Source source { path, number, 0, {}, native, true };
			std::istringstream fields { std::string(line.substr(input.Pos)) };
			std::string id, kind, limit, delivery, extra;
			Entry rule;
			const bool base = bool(fields >> id >> kind >> rule.Name >> limit >> delivery);
			const auto digits = [](const std::string& value) { return value.find_first_not_of("0123456789") == value.npos; };
			std::string first, second, third;
			const bool hasOptions = bool(fields >> first);
			bool valid = !hasOptions || bool(fields >> second >> third);
			if (hasOptions && valid)
			{
				if (kind == "field")
				{
					rule.Binding = first;
					rule.ValueType = second;
					rule.OwnerOnly = third == "owner";
					valid = rule.OwnerOnly || third == "relevant";
					if (fields >> extra)
					{
						rule.Optional = extra == "optional";
						valid = valid && rule.Optional;
					}
				}
				else
				{
					valid = digits(first) && digits(second) && digits(third);
					if (valid) rule.Policy = { Integer(first), Integer(second), Integer(third) };
				}
				if (fields >> extra) valid = false;
			}
			if (base && valid && digits(id) && digits(limit)
				&& (delivery == "reliable" || delivery == "realtime"))
			{
				const auto type = std::find(Kinds.begin(), Kinds.end(), kind);
				rule.Type = static_cast<int>(type - Kinds.begin());
				rule.Id = Integer(id);
				rule.Limit = Integer(limit);
				rule.Realtime = delivery == "realtime";
				if (type != Kinds.end() && CheckEntry(rule, false).empty())
				{
					source.Id = rule.Id;
					source.Name = std::move(rule.Name);
					source.Binding = rule.Binding;
					source.Details = "   /   " + kind + "  " + limit + " B  " + delivery;
					if (!rule.Binding.empty())
					{
						source.Details += "  " + rule.Binding + "  " + rule.ValueType + "  " + third;
						if (rule.Optional) source.Details += "  optional";
					}
					else if (hasOptions)
						source.Details += "  " + Wui::TrFormat("panel.network.rule.source_policy",
							"{rate} msg/s  {bandwidth} B/s  priority {priority}",
							{ { "rate", first }, { "bandwidth", second }, { "priority", third } });
				}
			}
			if (!source.Id) source.Details = "   /   " + Tr("panel.network.rule.bad_annotation",
				"Invalid @net. Use ID kind name bytes reliable|realtime. Requests and events may add rate bandwidth priority. Fields may add path type visibility followed by the keyword optional.");
			result.push_back(std::move(source));
		}

		using LocalIds = std::unordered_map<std::string, int>;

		void LuauDefine(Reader args, const LocalIds& locals, const std::string& path, int line, std::vector<Source>& result)
		{
			args.Space();
			if (!args.Take('(')) return;
			args.Space();
			const auto argument = Identifier(args);
			if (argument.empty()) return;
			int id = 0;
			if (const auto it = locals.find(argument); it != locals.end()) id = it->second;
			else if (argument.find_first_not_of("0123456789") == argument.npos) id = Integer(argument);
			args.Space();
			if (id < 0 || id > LastId || !args.Take(',')) return;
			args.Space();
			if (args.Pos >= args.Text.size() || (args.Text[args.Pos] != '"' && args.Text[args.Pos] != '\'')) return;
			const char quote = args.Text[args.Pos++];
			const auto end = args.Text.find(quote, args.Pos);
			if (end == args.Text.npos || end - args.Pos > 64) return;
			const auto name = args.Text.substr(args.Pos, end - args.Pos);
			if (name.empty() || name.find_first_not_of(std::string(Letters) + "_.") != name.npos) return;
			result.push_back({ path, line, id, std::string(name) });
		}

		// Read the literal ID and name only for calls with the network MessageKind.
		// A generic .Define on an unrelated builder should not reserve a wire ID.
		void NativeDefine(Reader args, const std::string& path, int line, std::vector<Source>& result)
		{
			args.Space();
			if (!args.Take('(')) return;
			args.Space();
			const auto start = args.Pos;
			if (!args.Digits()) return;
			const int id = Integer(args.Text.substr(start, args.Pos - start));
			if (id < 1 || id > LastId) return;
			if (!args.Take('u')) args.Take('U');
			args.Space();
			if (!args.Take(',')) return;
			args.Space();
			std::string name;
			if (!args.String(&name) || name.empty() || name.size() > 64 ||
				name.find_first_not_of(std::string(Letters) + "_.") != name.npos) return;
			args.Space();
			if (!args.Take(',')) return;
			args.Space();
			if (args.Take(':') && !args.Take(':')) return;
			for (;;)
			{
				args.Space();
				const auto part = Identifier(args);
				args.Space();
				if (part.empty() || !args.Take(':') || !args.Take(':')) return;
				if (part == "MessageKind") break;
			}
			args.Space();
			const auto kind = Identifier(args);
			args.Space();
			if (!args.Take(',') || (kind != "Request" && kind != "Event" && kind != "Field")) return;
			Source source { path, line, id, std::move(name), true };
			source.Details = "   /   " + kind;
			result.push_back(std::move(source));
		}

		// Match CompileProtocol.py's standalone comments. Consume complete literals
		// first so no declaration in a raw string, long bracket or comment leaks
		// into the index. Count physical lines even across escaped newlines.
		void ScanCode(std::string_view code, const std::string& path, bool native, std::vector<Source>& result)
		{
			if (code.substr(0, 3) == "\xef\xbb\xbf") code.remove_prefix(3);
			LocalIds locals;
			int number = 1;
			size_t lineStart = 0;
			const auto boundary = [&](size_t start) {
				return !start || (code[start - 1] != '_' && !std::isalnum(static_cast<unsigned char>(code[start - 1])));
			};
			for (size_t pos = 0; pos < code.size() && result.size() < SourceLimit; )
			{
				const size_t start = pos;
				const auto pair = code.substr(pos, 2);
				const char c = code[pos++];
				const bool comment = pair == (native ? "//" : "--");
				const size_t bracket = comment ? start + 2 : start;
				size_t open = code.npos;
				if (!native && bracket < code.size() && code[bracket] == '[')
					open = code.find_first_not_of('=', bracket + 1);
				if (open != code.npos && code[open] == '[')
				{
					const std::string close = "]" + std::string(open - bracket - 1, '=') + "]";
					pos = code.find(close, open + 1);
					if (pos != code.npos) pos += close.size();
				}
				else if (comment)
				{
					pos = code.find('\n', pos);
					Annotation(code.substr(lineStart, pos - lineStart), path, number, native, result);
					while (native && pos != code.npos && pos > 0 && (code[pos - 1] == '\\' ||
						(pos > 1 && code[pos - 1] == '\r' && code[pos - 2] == '\\')))
						pos = code.find('\n', pos + 1);
				}
				else if (native && pair == "/*")
				{
					pos = code.find("*/", pos + 1);
					if (pos != code.npos) pos += 2;
				}
				else if (native && pair == "R\"")
				{
					const auto length = code.substr(pos + 1, 17).find('(');
					if (length == code.npos) continue;
					const auto delimiter = code.substr(pos + 1, length);
					if (delimiter.find_first_of(" \t\r\n)\\") != code.npos) continue;
					const std::string close = ")" + std::string(delimiter) + "\"";
					pos = code.find(close, pos + length + 2);
					if (pos != code.npos) pos += close.size();
				}
				else if (c == '"' || c == '\'' || (!native && c == '\x60'))
				{
					if (native && c == '\'' && start && std::isdigit(static_cast<unsigned char>(code[start - 1]))
						&& pos < code.size() && std::isalnum(static_cast<unsigned char>(code[pos]))) continue;
					while (pos < code.size())
					{
						const char next = code[pos++];
						if (next == c || (next == '\n' && c != '\x60')) break;
						if (next == '\\' && pos < code.size())
						{
							if (code.substr(pos, 2) == "\r\n") ++pos;
							++pos;
						}
					}
				}
				else if (!native && c == 'l' && boundary(start) && code.substr(start, 5) == "local"
					&& start + 5 < code.size() && std::isspace(static_cast<unsigned char>(code[start + 5])))
				{
					const auto end = code.find('\n', start);
					CollectIds({ code.substr(start, end - start), 5 }, locals);
				}
				else if (c == 'D' && start && code.substr(start, 6) == "Define")
				{
					const auto op = code.find_last_not_of(" \t\r\n", start - 1);
					if (op == code.npos || !op) continue;
					if (native && (code[op] == '.' || code.substr(op - 1, 2) == "->"))
						NativeDefine({ code, start + 6 }, path, number, result);
					else if (!native && (code[op] == '.' || code[op] == ':'))
					{
						const auto receiver = code.find_last_not_of(" \t\r\n", op - 1);
						if (receiver != code.npos && receiver >= 2 && boundary(receiver - 2) && code.substr(receiver - 2, 3) == "Net")
							LuauDefine({ code, start + 6 }, locals, path, number, result);
					}
				}
				if (pos == code.npos) break;
				for (size_t i = start; i < pos; ++i)
					if (code[i] == '\n') { ++number; lineStart = i + 1; }
			}
		}

		bool ReadFileText(const fs::path& path, size_t limit, std::optional<std::string>& bytes);

		std::vector<Source> CodeDefinitions()
		{
			std::vector<Source> result;
			for (bool native : { false, true })
			{
				const auto& root = native ? Paths::ProjectDir() : Paths::AssetRoot();
				if (root.empty()) continue;
				std::error_code ec;
				const auto folder = root / (native ? "src" : "scripts");
				fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
				for (; !ec && it != fs::recursive_directory_iterator() && result.size() < SourceLimit; it.increment(ec))
				{
					const auto& path = it->path();
					if (path.filename() == "intermediate") { it.disable_recursion_pending(); continue; }
					auto ext = path.extension().u8string();
					std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					if (native ? (ext != ".cpp" && ext != ".h" && ext != ".hpp" && ext != ".hh"
						&& ext != ".hxx" && ext != ".cc" && ext != ".cxx") : (ext != ".luau" && ext != ".lua")) continue;
					std::error_code error;
					const auto size = it->file_size(error);
					if (error || size > 16 * 1024 * 1024 || it->is_symlink(error) || error) continue;
					std::optional<std::string> code;
					if (ReadFileText(path, static_cast<size_t>(size), code) && code)
						ScanCode(*code, path.lexically_relative(root).generic_u8string(), native, result);
				}
			}
			std::sort(result.begin(), result.end(), [](const Source& a, const Source& b) {
				if (a.Native != b.Native) return a.Native;
				return a.Path != b.Path ? a.Path < b.Path : a.Line < b.Line;
			});
			// Compute both sides once per scan. Prefer deterministic annotation
			// collisions to advisory Define matches, even for a three-way clash.
			for (auto& source : result)
			{
				if (source.Name.empty()) continue;
				for (const auto& other : result)
				{
					if (&source == &other || other.Name.empty()) continue;
					if (source.Name != other.Name && (!source.Id || source.Id != other.Id) &&
						(source.Binding.empty() || source.Binding != other.Binding)) continue;
					source.Other = other.Location();
					source.DuplicateAnnotation = source.Annotation && other.Annotation;
					if (!source.Annotation || source.DuplicateAnnotation) break;
				}
			}
			return result;
		}

		bool ReadFileText(const fs::path& path, size_t limit, std::optional<std::string>& bytes)
		{
			std::error_code error;
			bytes.reset();
			if (!fs::exists(path, error)) return !error;
			if (!fs::is_regular_file(path, error)) return false;
			std::ifstream file(path, std::ios::binary);
			if (!file) return false;
			std::string text(limit + 1, '\0');
			file.read(text.data(), static_cast<std::streamsize>(text.size()));
			if (file.bad() || static_cast<size_t>(file.gcount()) > limit) return false;
			text.resize(static_cast<size_t>(file.gcount()));
			bytes = std::move(text);
			return true;
		}

		bool SaveFileText(const fs::path& path, const std::string& text, bool replace)
		{
			const fs::path tmp = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L"."
				+ std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()) + L".tmp";
			HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE) return false;
			DWORD count = 0;
			const bool complete = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &count, nullptr)
				&& count == text.size() && FlushFileBuffers(file);
			CloseHandle(file);
			const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
			if (complete && MoveFileExW(tmp.c_str(), path.c_str(), flags)) return true;
			DeleteFileW(tmp.c_str());
			return false;
		}

		struct Document
		{
			bool Service = false;
			bool Loaded = false, Valid = false, Confirm = false;
			fs::path Path;
			std::optional<std::string> Original;
			std::string Extra, Error, Problem;
			Draft Data;
			std::bitset<LastId + 1> SavedRetired;
			std::vector<Draft> Undo, Redo;
			uint64_t NextRevision = 0, SavedRevision = 0;
			Wui::WuiId Editing = 0;
			std::vector<Source> Sources;
			std::map<std::string, std::string> Available;
			float Scroll = 0;

			bool Dirty() const { return Data.Revision != SavedRevision; }
			int Capacity() const { return Service ? MaxServices : MaxRules; }
			size_t SizeLimit() const { return Service ? 65536 : MaxBody; }
			const char* Filename() const { return Service ? "network.services.json" : "network.protocol.json"; }

			bool Decode(std::string_view text)
			{
				if (text.substr(0, 3) == "\xef\xbb\xbf") text.remove_prefix(3);
				Reader::Fields root, items;
				if (!Reader{ text }.Read('{', root)) return false;
				if (Service)
				{
					if (root.size() != 1 || !Reader{ Find(root, "services") }.Read('{', items)) return false;
				}
				else
				{
					Reader::Fields retired;
					const auto previous = Find(root, "retired");
					if (Integer(Find(root, "version")) != 1 || !Reader{ Find(root, "rules") }.Read('[', items)
						|| (!previous.empty() && !Reader{ previous }.Read('[', retired)) || retired.size() > LastId) return false;
					for (const auto& item : retired)
					{
						const int id = Integer(item.second);
						if (id < 1 || id > LastId || Data.Retired[id]) return false;
						Data.Retired.set(id);
					}
					Extra = Extras(root, { "version", "rules", "retired" });
				}
				if (items.size() > static_cast<size_t>(Capacity())) return false;
				for (const auto& item : items)
				{
					Entry entry;
					entry.Name = item.first;
					if (!entry.Read(item.second, Service)) return false;
					Data.Rows.push_back(std::move(entry));
				}
				Error = Validate(Data, Service);
				return Error.empty();
			}

			auto ReservedIds() const
			{
				auto ids = Data.Retired;
				for (const auto& entry : Data.Rows)
					if (entry.PublishedId && entry.PublishedId != entry.Id) ids.set(entry.PublishedId);
				return ids;
			}

			std::string RetirementNotice() const
			{
				const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
				std::string retiring;
				if (!Service && Dirty())
				{
					const auto pending = ReservedIds() & ~SavedRetired;
					if (pending.any())
					{
						for (int value = 1; value <= LastId; ++value)
							if (pending[value]) retiring += (retiring.empty() ? "" : ", ") + std::to_string(value);
						retiring = (zh ? "保存后永久退役的编号 " : "IDs permanently retired on save ") + retiring;
					}
				}
				return retiring;
			}

			std::string Encode() const
			{
				std::string text = Service ? "{\n  \"services\": {" : "{\n  \"version\": 1,\n  \"rules\": [";
				for (size_t i = 0; i < Data.Rows.size(); ++i)
				{
					text += i == 0 ? "\n    " : ",\n    ";
					text += Data.Rows[i].Encode(Service);
				}
				if (Service) return text + "\n  }\n}\n";
				text += "\n  ],\n  \"retired\": [";
				const auto retired = ReservedIds();
				bool first = true;
				for (int id = 1; id <= LastId; ++id)
				{
					if (!retired[id]) continue;
					if (!first) text += ',';
					text += std::to_string(id);
					first = false;
				}
				return text + "]" + Extra + "\n}\n";
			}

			void CheckDraft()
			{
				Problem = Validate(Data, Service);
				if (Service || !Problem.empty()) return;
				size_t bound = 0;
				for (const auto& row : Data.Rows)
				{
					if (row.Binding.empty()) continue;
					++bound;
					const auto found = Available.find(row.Binding);
					if (found == Available.end() || found->second != row.ValueType)
					{
						Problem = row.Binding + "  " + Tr("panel.network.rule.missing_field", "The field is unavailable or has changed type. Select it again.");
						return;
					}
				}
				// @net entries are always compiled. Only these can invalidate a
				// draft here: a literal Define may live in an inactive code path.
				const auto reserved = ReservedIds();
				size_t total = Data.Rows.size();
				for (const auto& source : Sources)
				{
					if (!source.Annotation) continue;
					const auto where = source.Location() + "   ";
					if (!source.Id)
						Problem = where + source.Details;
					else if (source.DuplicateAnnotation)
						Problem = where + Tr("panel.network.rule.source_conflict", "Conflicts with") + "  " + source.Other;
					else if (reserved[source.Id])
						Problem = where + Tr("panel.network.rule.retired_id", "This ID is retired.") + "  " + std::to_string(source.Id);
					else if (const int match = source.MatchingRule(Data))
						Problem = where + Tr("panel.network.rule.conflict", "Conflict with rule") + " #" + std::to_string(match);
					else if (!source.Binding.empty() && ++bound > 64)
						Problem = where + Tr("panel.network.rule.bad_binding", "Check the field type, size, visibility and duplicate bindings.");
					else if (++total > MaxRules)
						Problem = Tr("panel.network.rule.code_full", "Project rules and @net annotations exceed the 256-rule limit.");
					if (!Problem.empty()) return;
				}
			}

			void RefreshFields(PanelHost& host)
			{
				if (Service) return;
				const bool needsFields = std::any_of(Data.Rows.begin(), Data.Rows.end(),
					[](const Entry& row){ return row.Type == 2; });
				if (needsFields)
				{
					std::map<std::string,std::string> available;
					if (auto scene = host.GetActiveScene())
						for (const auto* schema : scene->GetContext().Schemas().List(Schema::TypeCategory::Component))
							for (const auto& f : schema->Fields)
								if (const auto* type = Network::FieldBinding::TypeOf(*schema, f))
									available.emplace(schema->Id.Name + "." + f.Name, type);
					if (Available != available)
					{
						Available.swap(available);
						CheckDraft();
					}
				}
			}

			// Project JSON cannot represent two unfinished services with the same
			// name, the previous wire ID of a renamed rule, or inactive transports.
			// Keep each row separately, with its original extension values intact.
			std::string Snapshot() const
			{
				std::string rows = "[";
				for (const auto& row : Data.Rows)
				{
					if (rows.size() > 1) rows += ',';
					const auto item = Service ? "{" + row.Encode(true) + "}" : row.Encode(false);
					rows += "{\"from\":" + std::to_string(row.PublishedId) + ",\"row\":" + Quote(item) + ",\"other\":[";
					bool first = true;
					for (const auto& [type, endpoint] : row.Endpoints)
					{
						if (type == row.Type) continue;
						Entry other;
						static_cast<EndpointDraft&>(other) = endpoint;
						other.Type = type;
						if (!first) rows += ',';
						first = false;
						rows += "{" + other.Encode(true) + "}";
					}
					rows += "]}";
					if (rows.size() > MaxRecoveryBytes) return {};
				}
				rows += ']';
				auto result = AssetDraftIO::Pack({ "network/1", Filename(), Original ? "1" : "0",
					Original ? std::string_view(*Original) : std::string_view(""), std::to_string(Data.Selected), rows });
				return result.size() <= MaxRecoveryBytes ? result : std::string{};
			}

			// Parse into a new document only. A failed recovery or comparison
			// must leave the open editor, including its history, untouched.
			bool ReadSnapshot(const std::string& key, const std::string& snapshot)
			{
				Service = key == "network.services.json";
				std::string version, file, present, original, selection, rows;
				if (key != Filename() || snapshot.size() > MaxRecoveryBytes ||
					!AssetDraftIO::Unpack(snapshot, {&version, &file, &present, &original, &selection, &rows}) ||
					version != "network/1" || file != key || original.size() > SizeLimit()) return false;
				if (present == "1")
				{
					Original = std::move(original);
					if (!Decode(*Original)) return false;
				}
				else if (present != "0" || !original.empty()) return false;
				SavedRetired = Data.Retired;
				auto unmatched = std::bitset<LastId + 1>{};
				if (!Service) for (const auto& row : Data.Rows) unmatched.set(row.Id);
				Reader::Fields records;
				if (!Reader{ rows }.Read('[', records) || records.size() > static_cast<size_t>(Capacity())) return false;
				BeginChange();
				Data.Rows.clear();
				Data.Selected = Integer(selection);
				if (Data.Selected < 0 || Data.Selected >= std::max(1, static_cast<int>(records.size()))) return false;
				const auto readService = [](std::string_view text, Entry& entry) {
					Reader::Fields fields;
					if (!Reader{ text }.Read('{', fields) || fields.size() != 1) return false;
					entry.Name = fields.front().first;
					return entry.Read(fields.front().second, true);
				};
				for (const auto& record : records)
				{
					Reader::Fields fields, others;
					if (!Reader{ record.second }.Read('{', fields) || fields.size() != 3 ||
						!Reader{ Find(fields, "other") }.Read('[', others) || others.size() >= Protocols.size()) return false;
					const auto encoded = String(fields, "row");
					const int published = Integer(Find(fields, "from"));
					Entry row;
					if (Service)
					{
						if (published || !readService(encoded, row)) return false;
						for (const auto& item : others)
						{
							Entry other;
							if (!readService(item.second, other) || other.Type == row.Type ||
								!row.Endpoints.emplace(other.Type, static_cast<const EndpointDraft&>(other)).second) return false;
						}
					}
					else
					{
						// Incomplete edits may fail validation (e.g. duplicate IDs).
						// Still enforce all bounds used for indexing and arithmetic.
						if (!others.empty() || !row.Read(encoded, false) || row.Id < 1 || row.Id > LastId ||
							row.Limit < 1 || row.Limit > 60000 || row.Policy.Priority < 0 || row.Policy.Priority > 2 ||
							published < 0 || published > LastId || (published && !unmatched[published])) return false;
						row.PublishedId = published;
						if (published) unmatched.reset(published);
					}
					Data.Rows.push_back(std::move(row));
				}
				// Only original IDs whose rows were deleted have already retired
				// in the draft. A changed ID remains reversible until explicit Save.
				Data.Retired |= unmatched;
				return true;
			}

			void Rescan()
			{
				if (!Service) Sources = CodeDefinitions();
				CheckDraft();
			}

			void Load(bool service)
			{
				const auto previousRevision = NextRevision;
				*this = Document{};
				NextRevision = previousRevision;
				Service = service;
				Loaded = true;
				Path = Paths::ProjectFile(Filename());
				std::error_code ec;
				if (Paths::ProjectDir().empty() || !fs::is_regular_file(Paths::ProjectFile("project.we.yaml"), ec))
					Error = Tr("panel.network.no_project", "Open a project with a project.we.yaml manifest first.");
				else if (!ReadFileText(Path, SizeLimit(), Original))
					Error = Tr("panel.network.rule.read_failed", "Cannot read the file or it exceeds the size limit.");
				else if (Original && !Decode(*Original))
				{
					if (Error.empty()) Error = Tr("panel.network.rule.invalid", "Malformed, duplicate or unsupported data. Fix the file and reload.");
					Data = Draft{};
				}
				else
					Valid = true;
				SavedRetired = Data.Retired;
				if (!service) Rescan();
			}

			void Save()
			{
				Rescan();
				if (!Problem.empty()) return;
				const auto bytes = Encode();
				std::optional<std::string> current;
				if (bytes.size() > SizeLimit())
					Error = Tr("panel.network.rule.size", "File is too large. Maximum bytes") + "  " + std::to_string(SizeLimit());
				else if (!ReadFileText(Path, SizeLimit(), current) || current != Original)
					Error = Tr("panel.network.rule.external", "The file changed outside the editor or cannot be read. Reload before saving.");
				else if (!SaveFileText(Path, bytes, Original.has_value()))
					Error = Tr("panel.network.rule.write_failed", "Save failed. Check file permissions and available space.");
				else
				{
					Original = bytes;
					SavedRevision = Data.Revision;
					Error.clear();
					if (!Service)
					{
						// History may cross ordinary saves, but not publication or retirement of IDs.
						Data.Retired = ReservedIds();
						SavedRetired = Data.Retired;
						const bool published = std::any_of(Data.Rows.begin(), Data.Rows.end(),
							[](const Entry& e) { return e.PublishedId != e.Id; });
						for (auto& entry : Data.Rows) entry.PublishedId = entry.Id;
						const auto incompatible = [&](const Draft& previous) { return previous.Retired != Data.Retired; };
						if (published || std::any_of(Undo.begin(), Undo.end(), incompatible)) Undo.clear();
						if (published || std::any_of(Redo.begin(), Redo.end(), incompatible)) Redo.clear();
					}
				}
			}

			void BeginChange(Wui::WuiId id = 0)
			{
				if (Editing != id || id == 0)
				{
					if (Undo.size() == 64) Undo.erase(Undo.begin());
					Undo.push_back(Data);
				}
				Editing = id;
				Redo.clear();
				Data.Revision = ++NextRevision;
				Confirm = false;
				Error.clear();
			}

			void Add()
			{
				if (static_cast<int>(Data.Rows.size()) >= Capacity()) return;
				auto used = ReservedIds();
				std::unordered_set<std::string> names;
				for (const auto& entry : Data.Rows) { used.set(entry.Id); names.insert(entry.Name); }
				for (const auto& source : Sources) { used.set(source.Id); names.insert(source.Name); }
				Entry item;
				if (!Service)
				{
					while (item.Id <= LastId && used[item.Id]) ++item.Id;
					if (item.Id > LastId)
					{
						Error = Tr("panel.network.rule.no_id", "All protocol IDs are in use or retired.");
						return;
					}
				}
				int suffix = 1;
				do { item.Name = (Service ? "Service" : "Message") + std::to_string(suffix++); } while (names.count(item.Name));
				BeginChange();
				Data.Selected = static_cast<int>(Data.Rows.size());
				Data.Rows.push_back(std::move(item));
				Scroll = 0;
			}

			void Apply(Action action)
			{
				if (action == Action::None) return;
				Editing = 0;
				if (action == Action::Rescan) { Rescan(); return; }
				if (action == Action::Reload && Dirty()) { Confirm = true; return; }
				Confirm = false;
				if (action == Action::Reload || action == Action::Discard) { Load(Service); return; }
				if (!Valid) return;
				if (action == Action::Save) { Save(); return; }
				if (action == Action::Add) Add();
				if (action == Action::Delete && !Data.Rows.empty())
				{
					BeginChange();
					const int published = Data.Rows[Data.Selected].PublishedId;
					Data.Rows.erase(Data.Rows.begin() + Data.Selected);
					Data.Selected = std::max(0, std::min(Data.Selected, static_cast<int>(Data.Rows.size()) - 1));
					if (published) Data.Retired.set(published);
				}
				if (action == Action::Reset && !Data.Rows.empty())
				{
					BeginChange();
					auto& old = Data.Rows[Data.Selected];
					Entry item;
					item.Id = old.Id;
					item.PublishedId = old.PublishedId;
					item.Name = old.Name;
					item.Extra = old.Extra;
					old = std::move(item);
				}
				if (action == Action::Undo || action == Action::Redo)
				{
					auto& from = action == Action::Undo ? Undo : Redo;
					auto& to = action == Action::Undo ? Redo : Undo;
					if (!from.empty())
					{
						to.push_back(std::move(Data));
						Data = std::move(from.back());
						from.pop_back();
						Error.clear();
					}
				}
				CheckDraft();
			}
		};

		void Describe(Wui::WuiId id, const std::string& label, const std::string& help)
		{
			auto& access = Wui::WuiAccessibility::Get();
			if (!access.Enabled()) return;
			if (const auto* found = access.Find(id))
			{
				auto node = *found;
				node.Label = label;
				node.Tooltip = help;
				node.Localized = true;
				access.Register(node);
			}
		}

		void Readout(Wui::WuiId id, const WuiRect& bounds, const std::string& label, const std::string& value,
			const std::string& state = {})
		{
			auto& access = Wui::WuiAccessibility::Get();
			if (!access.Enabled()) return;
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Panel = access.CurrentPanel();
			node.Window = access.CurrentWindow();
			node.Kind = "label";
			node.Interactive = false;
			node.Localized = true;
			node.Label = label;
			node.Value = value;
			node.States = state;
			node.Rect = bounds;
			access.Register(node);
		}
	}

	struct NetworkRulesEditor::Impl
	{
		Document Protocol, Services;
		Action Pending = Action::None;
	};

	NetworkRulesEditor::NetworkRulesEditor() : m_Impl(std::make_unique<Impl>()) {}
	NetworkRulesEditor::~NetworkRulesEditor() = default;

	bool NetworkRulesEditor::Dirty(bool services) const
	{
		return (services ? m_Impl->Services : m_Impl->Protocol).Dirty();
	}

	void NetworkRulesEditor::CollectDrafts(PanelHost& host, bool idle, std::vector<EditorDraft>& drafts)
	{
		for (auto* doc : { &m_Impl->Protocol, &m_Impl->Services })
		{
			if (!doc->Loaded || !doc->Dirty()) continue;
			EditorDraft item;
			item.Key = item.Label = doc->Filename();
			const auto notice = doc->RetirementNotice();
			if (!notice.empty()) item.Label += " · " + notice;
			item.Revision = doc->Data.Revision;
			item.Snapshot = [doc] { return doc->Snapshot(); };
			item.Discard = [this, doc] {
				m_Impl->Pending = Action::None;
				doc->Load(doc->Service);
			};
			item.Save = [this, doc, &host, idle](std::string& error) {
				if (!idle || host.IsReadOnlyMode())
				{
					error = Tr("panel.network.rule.locked", "Stop Play, simulation and network sessions to edit project settings.");
					return false;
				}
				if (!doc->Valid || Paths::ProjectDir().empty() || doc->Path != Paths::ProjectFile(doc->Filename()))
					return false;
				m_Impl->Pending = Action::None;
				doc->RefreshFields(host);
				doc->Apply(Action::Save);
				if (!doc->Dirty()) return true;
				error = doc->Problem.empty() ? doc->Error : doc->Problem;
				return false;
			};
			drafts.emplace_back(std::move(item));
		}
	}

	bool NetworkRulesEditor::ReadDraft(const std::string& key, const std::string& snapshot, bool& existed,
		std::string& baseline, std::string& draft)
	{
		Document parsed;
		if (!parsed.ReadSnapshot(key, snapshot)) return false;
		existed = parsed.Original.has_value();
		baseline = parsed.Original.value_or("");
		draft = parsed.Encode();
		return true;
	}

	bool NetworkRulesEditor::RestoreDraft(PanelHost& host, const std::string& key, const std::string& snapshot, std::string& error)
	{
		auto& target = key == "network.services.json" ? m_Impl->Services : m_Impl->Protocol;
		Document restored;
		restored.NextRevision = target.NextRevision;
		std::error_code ec;
		if (target.Dirty() || Paths::ProjectDir().empty() || !fs::is_regular_file(Paths::ProjectFile("project.we.yaml"), ec)
			|| !restored.ReadSnapshot(key, snapshot))
		{
			error = Tr("panel.network.rule.invalid", "Malformed, duplicate or unsupported data. Fix the file and reload.");
			return false;
		}
		restored.Loaded = restored.Valid = true;
		restored.Path = Paths::ProjectFile(restored.Filename());
		restored.RefreshFields(host);
		restored.Rescan();
		// Never rebase a recovered edit onto an external writer's version.
		std::optional<std::string> current;
		if (!ReadFileText(restored.Path, restored.SizeLimit(), current) || current != restored.Original)
			restored.Error = Tr("panel.network.rule.external", "The file changed outside the editor or cannot be read. Reload before saving.");
		target = std::move(restored);
		m_Impl->Pending = Action::None;
		return true;
	}

	bool NetworkRulesEditor::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (!ctrl || alt || Wui::WuiTextFocus::Get().Active()) return false;
		if (keyCode == KeyCodes::S && !shift) m_Impl->Pending = Action::Save;
		else if (keyCode == KeyCodes::R && !shift) m_Impl->Pending = Action::Reload;
		else if (keyCode == KeyCodes::Z && !shift) m_Impl->Pending = Action::Undo;
		else if (keyCode == KeyCodes::Y || (keyCode == KeyCodes::Z && shift)) m_Impl->Pending = Action::Redo;
		else return false;
		return true;
	}

	void NetworkRulesEditor::Draw(Wui::WuiContext& ctx, const WuiRect& rect, PanelHost& host, bool service, bool idle, const std::string& publication)
	{
		auto& doc = service ? m_Impl->Services : m_Impl->Protocol;
		if (!doc.Loaded || doc.Path != Paths::ProjectFile(doc.Filename())) doc.Load(service);
		doc.RefreshFields(host);
		const auto& theme = host.Theme();
		const float pad = theme.Pad, gap = theme.PadSmall, h = theme.ControlHeight, step = h + gap;
		const float body = theme.FontSizeBody, small = theme.FontSizeSmall;
		const float x = rect.X + pad, w = rect.W - pad * 2;
		float y = rect.Y + pad;
		if (w <= pad * 4 || rect.H <= step + pad * 2) return;
		const auto id = [&](const char* field) {
			return HashId((std::string(service ? "network.service." : "network.rule.") + field).c_str());
		};
		const bool locked = !idle || host.IsReadOnlyMode();
		const bool editable = doc.Valid && !locked;
		const bool hasRow = !doc.Data.Rows.empty();
		const auto lockTip = Tr("panel.network.rule.locked", "Stop Play, simulation and network sessions to edit project settings.");
		const auto reason = locked ? lockTip : (!doc.Valid ? doc.Error : std::string{});
		Action action = std::exchange(m_Impl->Pending, Action::None);
		const auto label = [&](const WuiRect& bounds, const std::string& text, const Wui::WuiColor& color, float size)
		{
			if (bounds.W <= 0) return;
			const auto visible = Wui::EllipsizeMiddleToWidth(ctx, text, bounds.W, size);
			Wui::Label(ctx, { bounds.X, bounds.Y + (bounds.H - size) * 0.5f }, visible, color, size);
			if (visible != text) Wui::Tooltip(ctx, bounds, text);
		};
		const auto button = [&](const char* key, const WuiRect& bounds, const std::string& title, bool enabled,
			const std::string& tip, Action command)
		{
			if (bounds.W <= gap) return;
			const auto shown = Wui::EllipsizeMiddleToWidth(ctx, title, std::max(gap, bounds.W - pad * 2), body);
			const auto& help = !enabled && !reason.empty() ? reason : tip;
			const bool pressed = command == Action::Delete || command == Action::Discard
				? Wui::ActionButton(ctx, id(key), bounds, shown, theme, enabled, help, true)
				: Wui::ButtonEx(ctx, id(key), bounds, shown, theme, enabled, command == Action::Save, help);
			if (shown != title) Describe(id(key), title, help);
			if (pressed) action = command;
		};
		const float toolWidth = std::min(pad * 10, (w - gap * 3) / 4);
		const float toolStart = x + w - toolWidth * 4 - gap * 3;
		const auto tool = [&](int column) { return WuiRect{ toolStart + (toolWidth + gap) * column, y, toolWidth, h }; };
		const bool stack = w < pad * 64;
		const WuiRect status { x, y, stack ? w : toolStart - x - pad, h };
		const auto statusText = doc.Dirty() ? Tr("panel.network.rule.dirty", "Unsaved")
			: (!doc.Valid ? Tr("panel.network.rule.invalid_label", "Invalid") : doc.Original
				? Tr("panel.network.rule.on_disk", "Saved") : Tr("panel.network.rule.new_file", "New file"));
		label(status, std::string(doc.Filename()) + "   /   " + statusText,
			!doc.Valid ? theme.Danger : (doc.Dirty() ? theme.Warning : theme.TextMuted), small);
		Readout(id("status"), status, doc.Filename(), statusText, !doc.Valid ? "invalid" : doc.Dirty() ? "dirty" : "clean");
		if (stack) y += step;
		button("undo", tool(0), Tr("panel.network.rule.undo", "Undo"), editable && !doc.Undo.empty(),
			doc.Undo.empty() ? Tr("panel.network.rule.no_undo", "No earlier edit in this document.") :
			Tr("panel.network.rule.undo_tip", "Undo the last edit in this document (Ctrl+Z)."), Action::Undo);
		button("redo", tool(1), Tr("panel.network.rule.redo", "Redo"), editable && !doc.Redo.empty(),
			doc.Redo.empty() ? Tr("panel.network.rule.no_redo", "No edit to restore.") :
			Tr("panel.network.rule.redo_tip", "Restore an undone edit (Ctrl+Y)."), Action::Redo);
		button("reload", tool(2), Tr("panel.network.rule.reload", "Reload"), !locked || !doc.Dirty(),
			Tr("panel.network.rule.reload_tip", "Read from disk and reset this document's history (Ctrl+R)."), Action::Reload);
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const auto retiring = doc.RetirementNotice();
		auto saveTip = !doc.Problem.empty() ? doc.Problem : !doc.Dirty() ? Tr("panel.network.rule.no_changes", "No changes to save.")
			: service ? Tr("panel.network.rule.save_service", "Save the approved service list for the next run (Ctrl+S).")
			: Tr("panel.network.rule.save_protocol", "Save for the next run (Ctrl+S). Publishing or retiring IDs resets undo history.");
		if (!retiring.empty()) saveTip += "\n" + retiring;
		button("save", tool(3), Tr("panel.network.rule.save", "Save"), editable && doc.Dirty() && doc.Problem.empty(), saveTip, Action::Save);
		y += step + gap;
		if (doc.Confirm)
		{
			const float bw = std::min((w - gap) / 2, pad * 13);
			const auto prompt = Tr("panel.network.rule.discard_prompt", "Discard changes and reload from disk?");
			if (stack) { label({ x, y, w, h }, prompt, theme.Warning, body); y += step; }
			else label({ x, y, w - 2 * bw - 2 * gap, h }, prompt, theme.Warning, body);
			button("cancel", { x + w - bw * 2 - gap, y, bw, h }, Tr("panel.network.rule.cancel", "Cancel"), true,
				Tr("panel.network.rule.keep", "Keep editing this draft."), Action::Cancel);
			button("discard", { x + w - bw, y, bw, h }, Tr("panel.network.rule.discard", "Discard"), !locked,
				Tr("panel.network.rule.discard_tip", "Replace this draft with the saved file."), Action::Discard);
			y += step + gap;
		}

		const auto selectLabel = service ? Tr("panel.network.rule.endpoint", "Endpoint") : Tr("panel.network.rule.rule", "Rule");
		const float itemWidth = std::min(pad * 10, (w - gap * 2) / 3);
		const float itemTools = 3 * itemWidth + 2 * gap;
		const auto selector = Wui::SelectorRect({ x, y, stack ? w : w - itemTools - pad, h }, Wui::SelectorUse::Toolbar);
		const float itemStart = stack ? x : selector.X + selector.W + pad;
		int selection = doc.Data.Selected;
		if (hasRow)
		{
			std::vector<std::string> options;
			for (const auto& row : doc.Data.Rows)
			{
				const std::string prefix = "#" + std::to_string(options.size() + 1) + "   ";
				options.push_back(prefix + (service ? Protocols[row.Type] : std::to_string(row.Id)) + "   " + row.Name);
			}
			const auto tip = Tr("panel.network.rule.select_tip", "Find an entry by name, protocol or ID.");
			Wui::Tooltip(ctx, selector, tip);
			Wui::SearchableCombo(ctx, id("select"), selector, selectLabel, options, selection, theme);
			Describe(id("select"), selectLabel, tip);
		}
		else
		{
			const auto text = service ? Tr("panel.network.rule.no_services", "No approved endpoints") :
				Tr("panel.network.rule.no_rules", "No project rules");
			label(selector, text, theme.TextMuted, body);
			Readout(id("empty"), selector, selectLabel, text);
		}
		if (stack) y += step;
		const auto itemTool = [&](int col) { return WuiRect{ itemStart + (itemWidth + gap) * col, y, itemWidth, h }; };
		const bool full = static_cast<int>(doc.Data.Rows.size()) >= doc.Capacity();
		const auto emptyTip = Tr("panel.network.rule.empty_tip", "Add or select an entry first.");
		button("new", itemTool(0), Tr("panel.network.rule.new", "New"), editable && !full,
			full ? Tr("panel.network.rule.full", "Entry limit reached.") :
			Tr("panel.network.rule.new_tip", "Add an entry to this draft. Save to apply it to the project."), Action::Add);
		button("reset", itemTool(1), Tr("panel.network.rule.reset", "Reset"), editable && hasRow,
			hasRow ? Tr("panel.network.rule.reset_tip", "Restore defaults, keeping the name, ID and extension data.") : emptyTip, Action::Reset);
		button("delete", itemTool(2), Tr("panel.network.rule.delete", "Delete"), editable && hasRow,
			!hasRow ? emptyTip : service ? Tr("panel.network.rule.remove_service", "Remove this address from the project's allowed services.")
			: Tr("panel.network.rule.remove_rule", "Remove this rule. Its ID is permanently retired when you save."), Action::Delete);
		y += step + gap;

		const auto& error = doc.Error.empty() ? doc.Problem : doc.Error;
		auto hint = service
			? Tr("panel.network.rule.service_hint", "Scripts can only use approved names. Keep credentials out of this file.")
			: Tr("panel.network.rule.code_hint", "Edit C++ and Luau in source, then rescan. @net conflicts block saving. Define calls are checked at runtime.");
		if (!service && doc.Sources.size() >= SourceLimit)
			hint += " " + Tr("panel.network.rule.code_partial", "Only the first 257 declarations are shown. Run the protocol compiler to check all annotations.");
		const WuiRect viewport { x, y, w, rect.Y + rect.H - pad - y };
		const float rail = pad + gap;
		const float width = w - rail - gap;
		if (viewport.H <= 0 || width <= gap) return;
		const bool columns = service && width >= pad * 72;
		const bool sideBySide = !service && hasRow && width >= pad * 128;
		const float columnW = sideBySide ? (width - pad * 2) * 0.44f : columns ? (width - pad * 2) / 2 : width;
		const float infoW = sideBySide ? width - columnW - pad * 2 : width;
		const float infoX = x + width - infoW;
		const auto paragraph = [&](const std::string& text, float available) {
			return text.empty() ? 0.0f : Wui::MeasureWrappedTextHeight(text, available, small, gap) + pad;
		};
		const auto* row = hasRow ? &doc.Data.Rows[doc.Data.Selected] : nullptr;
		const int fieldRows = !row ? 0 : service ? (columns ? 7 : 11) :
			row->Type == 2 && row->Binding.empty() ? 6 : 8;
		const float fieldsH = hasRow ? step * fieldRows + pad : 0;
		const float infoH = paragraph(hint, infoW) + (!service ? (static_cast<float>(doc.Sources.size()) + 1) * step : 0);
		const auto buildStatus = !service ? publication : std::string();
		const float total = paragraph(retiring, width) + paragraph(buildStatus, width) + paragraph(error, width) + (locked ? paragraph(lockTip, width) : 0)
			+ (sideBySide ? std::max(fieldsH, infoH) : fieldsH + infoH);
		Wui::BeginScrollArea(ctx, viewport, total, doc.Scroll, theme, id("scroll"));
		y -= doc.Scroll;
		const auto notice = [&](const char* key, const std::string& text, const Wui::WuiColor& color, bool info = false)
		{
			if (text.empty()) return;
			const float left = info ? infoX : x;
			const float available = info ? infoW : width;
			const float height = paragraph(text, available);
			Wui::LabelWrapped(ctx, { left, y }, text, available, color, small, theme, gap);
			Readout(id(key), { left, y, available, height }, selectLabel, text);
			y += height;
		};
		notice("error", error, theme.Danger);
		notice("retiring", retiring, theme.Warning);
		notice("publication", buildStatus, theme.TextMuted);
		if (locked) notice("locked", lockTip, theme.Warning);
		const float fieldsTop = y;
		if (hasRow)
		{
			auto& selected = doc.Data.Rows[doc.Data.Selected];
			Entry next = selected;
			Wui::WuiId changed = 0;
			bool grouped = false, cancel = false;
			int cell = 0;
			const auto applicable = [&](std::string_view key)
			{
				if (!service) return true;
				if (key == "path") return next.Type < 4;
				if (key == "allowInsecure") return !next.Secure();
				if (key == "maxDownloadBytes") return next.Type == 0 || next.Type == 2;
				if (key == "reconnects") return next.Type == 1 || next.Type == 3;
				return true;
			};
			const auto field = [&](const char* key, const std::string& name, const std::string& help,
				const std::string& value, bool wide = false, bool selectorField = false)
			{
				const float left = x + cell * (columnW + pad * 2);
				const float totalW = wide ? width : columnW;
				const float titleW = std::min(pad * 16, totalW * 0.40f);
				WuiRect bounds { left + titleW + pad, y, std::max(gap, totalW - titleW - pad), h };
				if (selectorField) bounds = Wui::SelectorRect(bounds, Wui::SelectorUse::Property);
				const bool active = applicable(key);
				const auto tip = !active ? (zh ? "当前协议不使用此项。 " : "Unused for this protocol. ") + help : editable ? help : lockTip;
				label({ left, y, titleW, h }, name, active ? theme.Text : theme.TextMuted, body);
				Wui::Tooltip(ctx, { left, y, bounds.X + bounds.W - left, h }, tip);
				if (!editable || !active)
				{
					label(bounds, value, theme.TextMuted, body);
					Readout(id(key), bounds, name, value, active ? "locked" : "not-applicable");
					auto& access = Wui::WuiAccessibility::Get();
					if (const auto* existing = access.Find(id(key)))
					{
						auto disabled = *existing;
						disabled.Enabled = false;
						disabled.Tooltip = tip;
						access.Register(disabled);
					}
				}
				if (!wide && columns && cell == 0) cell = 1;
				else { y += step; cell = 0; }
				return bounds;
			};
			const auto text = [&](const char* key, const std::string& name, const std::string& help,
				std::string& value, bool wide = false)
			{
				const auto bounds = field(key, name, help, value, wide);
				if (!editable || !applicable(key)) return;
				const auto before = value;
				bool cancelled = false;
				const Wui::TextFieldA11y a11y{ name, {} };
				Wui::TextField(ctx, id(key), bounds, value, theme, &cancelled, &a11y);
				if (ctx.Focus() == id(key)) ctx.SetTextInputActive(true, true);
				if (cancelled && doc.Editing == id(key)) cancel = true;
				else if (before != value) { changed = id(key); grouped = true; }
				Describe(id(key), name, help);
			};
			const auto integer = [&](const char* key, const std::string& name, const std::string& help,
				int& value, int lo, int hi, const char* unit = "")
			{
				auto bounds = field(key, name, help, std::to_string(value) + (applicable(key) && *unit ? std::string(" ") + unit : std::string()));
				if (!editable || !applicable(key)) return;
				if (*unit && bounds.W > pad * 12)
				{
					const float unitW = ctx.MeasureTextWidth(unit, small) + gap;
					bounds.W -= unitW + gap;
					label({ bounds.X + bounds.W + gap, bounds.Y, unitW, h }, unit, theme.TextMuted, small);
				}
				int64_t wide = value;
				if (Wui::DragInt(ctx, id(key), bounds, wide, lo, hi, theme) && wide != value)
				{
					value = static_cast<int>(wide);
					changed = id(key);
					grouped = ctx.Input().MouseDown[0];
				}
				Describe(id(key), name, help);
			};
			const auto check = [&](const char* key, const std::string& name, const std::string& help, bool& value)
			{
				const auto caption = Tr("panel.network.rule.enabled", "Enabled");
				const auto bounds = field(key, name, help, value ? caption : Tr("panel.network.rule.disabled", "Disabled"));
				if (!editable || !applicable(key)) return;
				const auto shown = Wui::EllipsizeMiddleToWidth(ctx, caption, std::max(gap, bounds.W - pad * 3), body);
				if (Wui::Checkbox(ctx, id(key), bounds, shown, value, theme)) changed = id(key);
				Describe(id(key), name, help);
			};
			text("name", Tr("panel.network.rule.name", "Name"), service
				? Tr("panel.network.rule.service_name_tip", "Script service key. Defaults to Service plus a number. Use letters, digits, _ or - (1–64).")
				: Tr("panel.network.rule.name_tip", "Protocol key. Defaults to Message plus a number. Use letters, digits, _ or . (1–64)."), next.Name);
			if (!service)
			{
				integer("id", Tr("panel.network.rule.id", "Wire ID"),
					Tr("panel.network.rule.id_tip", "1–65534. New rules take the first available ID. Changing a published ID retires it on save."),
					next.Id, 1, LastId);
				const auto kind = Tr("panel.network.rule.kind", "Kind");
				const auto help = Tr("panel.network.rule.kind_tip", "Requests go to the authority (default). Events and persistent fields go to clients.");
				const std::vector<std::string> options { Tr("panel.network.rule.request", "Request"),
					Tr("panel.network.rule.event", "Event"), Tr("panel.network.rule.field", "Field") };
				const auto bounds = field("kind", kind, help, options[next.Type]);
				if (editable)
				{
					Wui::Segmented(ctx, id("kind"), bounds, options, next.Type, theme);
					Describe(id("kind"), kind, help);
				}
				integer("limit", Tr("panel.network.rule.limit", "Payload limit"),
					Tr("panel.network.rule.limit_tip", "Maximum bytes per message. Default 1024, range 1–60000. Real-time maximum 1100."),
					next.Limit, 1, 60000, "B");
				check("realtime", Tr("panel.network.rule.realtime", "Real-time"),
					Tr("panel.network.rule.realtime_tip", "Use the real-time channel for requests or events up to 1100 bytes. Off by default."), next.Realtime);
				// Finish any pending numeric text edit on the old controls before
				// changing kind. Keep the transition in a single undo step.
				if (selected.Type != 2)
				{
					integer("rate", Tr("panel.network.rule.rate", "Message rate"),
						Tr("panel.network.rule.rate_tip", "Limit this message to 0–10000 messages per second. Default 0 means unlimited. Applies next run."),
						next.Policy.Rate, 0, MaxRate, Tr("panel.network.rule.rate_unit", "msg/s").c_str());
					integer("bandwidth", Tr("panel.network.rule.bandwidth", "Bandwidth"),
						Wui::TrFormat("panel.network.rule.bandwidth_tip",
							"Default 0 means unlimited. Allow {minimum}–16777216 B/s for this message, including a 25-byte header. Applies next run.",
							{ { "minimum", std::to_string(next.Limit + MessageOverhead) } }),
						next.Policy.Bandwidth, 0, MaxBandwidth, "B/s");
					const auto title = Tr("panel.network.rule.priority", "Queue priority");
					const auto tip = Tr("panel.network.rule.priority_tip",
						"Normal by default. Higher priorities can enter a fuller queue. Accepted messages keep their order. Applies next run.");
					const std::vector<std::string> levels { Tr("panel.network.rule.low", "Low"),
						Tr("panel.network.rule.normal", "Normal"), Tr("panel.network.rule.high", "High") };
					const auto box = field("priority", title, tip, levels[next.Policy.Priority]);
					if (editable)
					{
						if (Wui::Segmented(ctx, id("priority"), box, levels, next.Policy.Priority, theme)) changed = id("priority");
						Describe(id("priority"), title, tip);
					}
				}
				else
				{
					const auto title = Tr("panel.network.rule.binding", "Automatic field");
					const auto tip = Tr("panel.network.rule.binding_tip", "Select a writable component field. Manual publishing is the default. Automatic fields use the entity update rate and visibility.");
					std::vector<std::string> labels{ Tr("panel.network.rule.manual", "Publish manually") };
					std::vector<std::string> paths{ "" };
					int current = 0;
					for (const auto& [path, type] : doc.Available)
					{
						if (next.Binding == path && type == next.ValueType) current = static_cast<int>(paths.size());
						labels.push_back(path + "  (" + type + ")");
						paths.push_back(path);
					}
					const std::string shown = !current && !next.Binding.empty() ? next.Binding + "  (?)" : labels[current];
					const auto box = field("bind", title, tip, shown, false, true);
					if (editable)
					{
						if (Wui::SearchableCombo(ctx, id("bind"), box, title, labels, current, theme, shown))
						{
							changed = id("bind");
							next.Binding = paths.at(current);
							next.ValueType = current ? doc.Available.at(next.Binding) : std::string();
							if (!current) next.OwnerOnly = next.Optional = false;
							else next.Realtime = false;
						}
						Describe(id("bind"), title, tip);
					}
					if (!next.Binding.empty())
					{
						check("owner", Tr("panel.network.rule.only_owner", "Owner only"), Tr("panel.network.rule.only_owner_tip",
							"Off by default. Restrict updates to the owner. Losing access restores the local value."), next.OwnerOnly);
						check("optional", Tr("panel.network.rule.optional", "Optional field"), Tr("panel.network.rule.optional_tip",
							"Off by default. If the peer lacks this rule, connect and keep the local scene or prototype value. Conflicting rules still prevent connection. Applies next run."), next.Optional);
					}
				}
				if (next.Type != selected.Type)
				{
					if (next.Type == 2) next.Policy = {};
					else { next.Binding.clear(); next.ValueType.clear(); next.OwnerOnly = next.Optional = false; }
					changed = id("kind");
					grouped = false;
				}
			}
			else
			{
				const auto transport = Tr("panel.network.rule.transport", "Protocol");
				const auto help = Tr("panel.network.rule.transport_tip", "Defaults to HTTPS. HTTP, WS, TCP and UDP require explicit unencrypted access.");
				const auto bounds = field("protocol", transport, help, Protocols[next.Type], false, true);
				if (editable)
				{
					if (Wui::Combo(ctx, id("protocol"), bounds, transport, Protocols, next.Type, theme))
					{
						changed = id("protocol");
						next.Endpoints[selected.Type] = static_cast<const EndpointDraft&>(selected);
						const auto prior = next.Endpoints.find(next.Type);
						if (prior != next.Endpoints.end()) static_cast<EndpointDraft&>(next) = prior->second;
						else
						{
							if (next.Port == selected.DefaultPort()) next.Port = next.DefaultPort();
							if (next.Udp()) next.Body = std::min(next.Body, MaxUdp);
							if (next.Secure()) next.AllowInsecure = false;
							if (next.Type >= 4) next.Path = "/";
							if (next.Type != 1 && next.Type != 3) next.Retries = 0;
							if (next.Type != 0 && next.Type != 2) next.Download = MaxBody;
						}
					}
					Describe(id("protocol"), transport, help);
				}
				text("host", Tr("panel.network.rule.host", "Host"), Tr("panel.network.rule.host_tip",
					"Host name or IP address without the protocol. Default localhost, maximum 253 characters."), next.Host, true);
				text("path", Tr("panel.network.rule.path", "Base path"), Tr("panel.network.rule.path_tip",
					"HTTP and WebSocket path prefix. Default /, maximum 2048 characters. Exclude queries and fragments."), next.Path, true);
				integer("port", Tr("panel.network.rule.port", "Port"), Tr("panel.network.rule.port_tip",
					"Target port, 1–65535. Defaults to 443 for TLS or 80 otherwise. Confirm the port for TCP and UDP."), next.Port, 1, 65535);
				check("allowInsecure", Tr("panel.network.rule.insecure", "Allow plaintext"), Tr("panel.network.rule.insecure_tip",
					"Permit unencrypted HTTP, WS, TCP or UDP for this endpoint. Off by default. Does not disable TLS verification."), next.AllowInsecure);
				integer("maxBytes", Tr("panel.network.rule.body", "Message limit"), Tr("panel.network.rule.body_tip",
					"Body or message size. Default 65536 B, range 1–1048576 B. UDP defaults to its maximum of 65507 B."),
					next.Body, 1, next.Udp() ? MaxUdp : MaxBody, "B");
				integer("maxDownloadBytes", Tr("panel.network.rule.download", "Download limit"), Tr("panel.network.rule.download_tip",
					"Maximum streamed download. Default 1048576 B, range 1–67108864 B."), next.Download, 1, MaxDownload, "B");
				integer("timeoutMs", Tr("panel.network.rule.timeout", "Timeout"), Tr("panel.network.rule.timeout_tip",
					"Request timeout. Default 10000 ms, range 50–120000 ms."), next.Timeout, 50, 120000, "ms");
				integer("concurrency", Tr("panel.network.rule.concurrency", "Concurrency"), Tr("panel.network.rule.concurrency_tip",
					"Maximum simultaneous operations for this endpoint. Default 4, range 1–16."), next.Concurrency, 1, 16);
				integer("reconnects", Tr("panel.network.rule.retries", "Reconnects"), Tr("panel.network.rule.retries_tip",
					"Maximum reconnection attempts. Default 0, range 0–3."), next.Retries, 0, 3);
				if (cell) y += step;
			}

			if (cancel)
			{
				doc.Apply(Action::Undo);
				doc.Redo.clear();
			}
			else if (changed)
			{
				doc.BeginChange(grouped ? changed : 0);
				selected = std::move(next);
				doc.CheckDraft();
			}
			else if (ctx.Focus() != doc.Editing || (ctx.Input().MouseReleased[0]
				&& doc.Editing != id("name") && doc.Editing != id("host") && doc.Editing != id("path")))
				doc.Editing = 0;
			y += pad;
		}
		if (sideBySide) y = fieldsTop;
		notice("hint", hint, theme.TextMuted, true);
		if (!service)
		{
			const auto reserved = doc.ReservedIds();
			const auto summary = Wui::TrFormat("panel.network.rule.summary",
				"{count} / 256 rules    {retired} retired IDs    {code} code declarations",
				{ { "count", std::to_string(doc.Data.Rows.size()) }, { "retired", std::to_string(reserved.count()) },
					{ "code", std::to_string(doc.Sources.size()) } });
			const float openW = std::min(infoW * 0.4f, pad * 12);
			const WuiRect summaryRect { infoX, y, infoW - openW - pad, h };
			label(summaryRect, summary, theme.TextMuted, small);
			Readout(id("summary"), summaryRect, selectLabel, summary);
			button("rescan", { infoX + infoW - openW, y, openW, h }, Tr("panel.network.rule.rescan", "Rescan"),
				true, Tr("panel.network.rule.rescan_tip", "Read saved C++ and Luau declarations again without discarding this draft."), Action::Rescan);
			y += step;
			for (size_t i = 0; i < doc.Sources.size(); ++i)
			{
				if (!ctx.ClipAllows({ infoX, y, infoW, h })) { y += step; continue; }
				const auto& source = doc.Sources[i];
				const int match = source.MatchingRule(doc.Data);
				const bool conflict = match || reserved[source.Id] || !source.Other.empty() || (source.Annotation && !source.Id);
				std::string title;
				if (match)
					title = Tr("panel.network.rule.conflict", "Conflict with rule") + " #" + std::to_string(match) + "    ";
				else if (reserved[source.Id])
					title = Tr("panel.network.rule.retired_id", "This ID is retired.") + "    ";
				title += source.Label();
				if (!source.Other.empty())
					title += "   /   " + Tr("panel.network.rule.source_conflict", "Conflicts with") + "  " + source.Other;
				const WuiRect sourceRect { infoX, y, infoW - openW - pad, h };
				label(sourceRect, title, conflict ? theme.Warning : theme.Text, small);
				const auto key = "network.rule.source." + std::to_string(i);
				Readout(HashId(key.c_str()), sourceRect, source.Path, title, conflict ? "conflict" : "source");
				const auto open = source.Native ? Tr("panel.network.rule.open_cpp", "Open C++") : Tr("panel.network.rule.open", "Open script");
				if (Wui::ActionButton(ctx, HashId((key + ".open").c_str()), { infoX + infoW - openW, y, openW, h },
					Wui::EllipsizeMiddleToWidth(ctx, open, std::max(gap, openW - pad * 2), body), theme, true, title))
					host.OpenScriptEditor(source.Path);
				y += step;
			}
		}
		Wui::EndScrollArea(ctx);
		if (total > viewport.H)
			Wui::ScrollBar(ctx, id("bar"), { x + w - rail, viewport.Y, rail, viewport.H }, total, viewport.H, doc.Scroll, theme);

		if (selection != doc.Data.Selected && selection >= 0 && selection < static_cast<int>(doc.Data.Rows.size()))
		{
			doc.Data.Selected = selection;
			doc.Scroll = 0;
			doc.Editing = 0;
		}
		// DragInt commits pending text on a click outside the field. Apply toolbar
		// commands afterwards so Save and Undo include that same-frame commit.
		if (action == Action::Save && (!doc.Dirty() || !doc.Problem.empty())) return;
		if (editable || action == Action::Rescan || action == Action::Cancel || (action == Action::Reload && !(locked && doc.Dirty())))
			doc.Apply(action);
	}
}
