#include "WUI/UiAssetReferences.h"
#include "WUI/Common/ThemeAssetProtection.h"
#include "WUI/UiDocumentSession.h"

#include "World/UI/UiBehavior.h"
#include "World/UI/UiComponents.h"
#include "World/UI/UiEntryResolver.h"
#include "World/UI/UiLuauDocument.h"
#include "World/WUI/WuiLocalization.h"

#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <Windows.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;
		using Path = fs::path;
		using MoveFileFn = UiAssetReferences::ExclusiveMove;
		using Doc = UI::UiDocument;

		[[noreturn]] void Reject(const Path& path, const std::string& reason)
		{
			throw std::runtime_error(path.u8string() + ": " + reason);
		}

		void RequireWritable(const Path& path)
		{
			if (Editor::IsProtectedThemeAsset(path))
				Reject(path, Wui::Tr("panel.theme.asset_read_only",
					"This theme asset is read-only. Copy it to a writable project folder to edit it."));
		}

		std::string Read(const Path& path)
		{
			std::ifstream input(path, std::ios::binary);
			if (!input) Reject(path, "Cannot read this file. Restore access and retry.");
			std::string bytes(std::istreambuf_iterator<char>(input), {});
			if (input.bad()) Reject(path, "Incomplete read. Restore access and retry.");
			return bytes;
		}

		std::string Fold(std::string text)
		{
			std::replace(text.begin(), text.end(), '\\', '/');
#ifdef _WIN32
			const auto wide = fs::u8path(text).native();
			const auto count = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
				wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr, 0);
			if (count > 0)
			{
				std::wstring folded(static_cast<size_t>(count), L'\0');
				if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(),
					static_cast<int>(wide.size()), folded.data(), count, nullptr, nullptr, 0))
					return Path(folded).generic_u8string();
			}
#endif
			std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
			return text;
		}

		bool Linked(const Path& path)
		{
#ifdef _WIN32
			const auto attr = GetFileAttributesW(path.c_str());
			if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#endif
			return fs::is_symlink(path);
		}

		bool SamePath(const Path& a, const Path& b)
		{
			return Fold(a.generic_u8string()) == Fold(b.generic_u8string());
		}

		bool Child(const Path& path, const Path& base, Path* tail = nullptr)
		{
			auto it = path.begin();
			for (auto parent = base.begin(); parent != base.end(); ++parent, ++it)
				if (it == path.end() || Fold(it->generic_u8string()) != Fold(parent->generic_u8string())) return false;
			if (tail)
			{
				tail->clear();
				for (; it != path.end(); ++it) *tail /= *it;
			}
			return true;
		}

		Path MovedPath(const Path& file, const Path& from, const Path& to)
		{
			Path tail;
			if (!Child(file, from, &tail)) return file;
			return tail.empty() ? to : to / tail;
		}

		std::string Logical(std::string value)
		{
			std::replace(value.begin(), value.end(), '\\', '/');
			auto result = UI::ResolveUiEntry(value, {});
			return result.Mode == UI::UiEntryMode::Document ? result.Target : std::string();
		}

		YAML::Node Mapping(const Path& path, const std::string& bytes)
		{
			try
			{
				const auto docs = YAML::LoadAll(bytes);
				if (docs.size() != 1 || !docs.front().IsMap()) Reject(path, "Expected one YAML mapping. Repair or keep a copy before moving.");
				return docs.front();
			}
			catch (const YAML::Exception& e) { Reject(path, std::string("Cannot inspect YAML. Repair it and retry. ") + e.what()); }
		}

		YAML::Node Field(const Path& path, const YAML::Node& map, const std::string& name)
		{
			if (!map.IsMap()) Reject(path, "Cannot identify the owner of " + name);
			YAML::Node result(YAML::NodeType::Undefined);
			for (const auto& pair : map)
			{
				if (!pair.first.IsScalar()) Reject(path, "Unsupported YAML key. Use explicit field names.");
				if (pair.first.Scalar() == "<<") Reject(path, "Resolve YAML merge aliases before moving UI references.");
				if (pair.first.Scalar() != name) continue;
				if (result.IsDefined()) Reject(path, "Ambiguous duplicate YAML field " + name);
				result.reset(pair.second);
			}
			return result;
		}

		struct Project
		{
			Path Manifest, Root;
			std::string Bytes;
		};

		Project Locate(const Path& from, const Path& to)
		{
			for (auto dir = from.parent_path(); !dir.empty(); dir = dir.parent_path())
			{
				const auto manifest = dir / "project.we.yaml";
				if (fs::is_regular_file(manifest))
				{
					if (Linked(manifest)) Reject(manifest, "Linked project manifests cannot be changed safely.");
					const auto bytes = Read(manifest);
					const auto config = Mapping(manifest, bytes);
					const auto field = Field(manifest, config, "content_root");
					if (field && !field.IsScalar()) Reject(manifest, "Invalid content_root.");
					const auto relative = fs::u8path(field ? field.Scalar() : "assets");
					auto root = (dir / relative).lexically_normal();
					if (root != root.root_path() && root.filename().empty()) root = root.parent_path();
					Path origin, target;
					if (!Child(from, root, &origin)) return {};
					if (relative.empty() || relative.has_root_path() || !Child(root, dir) || SamePath(root, dir) ||
						!fs::is_directory(root) || Linked(root) || !Child(fs::canonical(root), fs::canonical(dir)))
						Reject(manifest, "Cannot safely resolve the project's content root.");
					const auto physical = fs::canonical(root);
					if (!Child(to, root, &target) || origin.empty() || target.empty() ||
						!SamePath(fs::canonical(from), physical / origin) ||
						!SamePath(fs::weakly_canonical(to), physical / target))
						Reject(to, "Keep referenced layouts inside this project's content root. Use Copy for a different project.");
					return { manifest, root, bytes };
				}
				if (dir == dir.root_path()) break;
			}
			return {};
		}

		struct Destination
		{
			std::string Logical;
			std::string DocumentKey, NodeKey, Type;
		};
		using MappingTable = std::map<std::string, Destination>;

		const Destination* Lookup(const MappingTable& moves, const std::string& value)
		{
			const auto key = Logical(value);
			if (key.empty()) return nullptr;
			const auto it = moves.find(Fold(key));
			return it == moves.end() ? nullptr : &it->second;
		}

		bool RemapAction(std::string& command, const MappingTable& moves)
		{
			const auto start = command.find_first_not_of(" \t\r\n");
			if (start == std::string::npos) return false;
			if (command.compare(start, 8, "ui.open:") == 0)
			{
				const auto count = command.find_last_not_of(" \t\r\n") + 1 - (start + 8);
				const auto* dest = Lookup(moves, command.substr(start + 8, count));
				if (!dest) return false;
				command.replace(start + 8, count, dest->Logical);
				return true;
			}
			if (command.rfind(UI::kUiStepsPrefix, 0) != 0) return false;
			UI::UiBehaviorSteps steps;
			std::string diagnostic;
			if (!UI::DecodeUiSteps(command, steps, diagnostic))
				throw std::runtime_error("Repair the interaction declaration before moving: " + diagnostic);
			bool changed = false;
			for (auto& step : steps)
			{
				if (step.empty() || step.front() != "open") continue;
				if (step.size() != 2) throw std::runtime_error("Repair the invalid open step before moving.");
				if (const auto* dest = Lookup(moves, step[1])) { step[1] = dest->Logical; changed = true; }
			}
			if (changed) command = UI::EncodeUiSteps(steps);
			return changed;
		}

		bool ActionOverride(const std::string& key)
		{
			// Only the third dotted token after the prefix identifies the kind.
			// A property override may itself contain the text "ui.open:".
			constexpr std::string_view prefix = "componentOverride.";
			if (key.rfind(prefix, 0) != 0) return false;
			const auto node = key.find('.', prefix.size());
			const auto type = node == std::string::npos ? node : key.find('.', node + 1);
			return type != std::string::npos && key.compare(type + 1, 7, "action.") == 0;
		}

		bool RemapDocument(Doc& doc, const MappingTable& moves)
		{
			bool changed = false;
			doc.ForEachNode([&](UI::UiNode& node, const std::string&) {
				for (auto& field : node.Props)
				{
					if (field.Name == "componentSource")
					{
						const auto* dest = Lookup(moves, field.Value);
						if (!dest) continue;
						const auto* key = node.FindProp("componentKey");
						const auto* root = node.FindProp("componentRoot");
						if (!key || !root || dest->DocumentKey.empty() || dest->NodeKey.empty() ||
							key->Value != dest->DocumentKey || root->Value != dest->NodeKey || node.Type != dest->Type)
							throw std::runtime_error(node.Id + ": another component occupies the old path. Restore or relink its source first.");
						field.Value = dest->Logical;
						changed = true;
					}
					else if (ActionOverride(field.Name)) changed |= RemapAction(field.Value, moves);
				}
				for (auto& action : node.On) changed |= RemapAction(action.Command, moves);
			});
			return changed;
		}

		void ReplaceScalar(const Path& file, const std::string& data, const YAML::Node& entry,
			const std::string& value, std::string& changed, size_t& limit)
		{
			if (entry.Mark().pos < 0) Reject(file, "Cannot locate the declared path.");
			const auto begin = static_cast<size_t>(entry.Mark().pos);
			if (begin >= data.size()) Reject(file, "Invalid path source range.");
			size_t end = begin;
			const auto quote = data[begin];
			if (quote == '\'' || quote == '"')
			{
				for (++end; end < data.size(); ++end)
				{
					if (quote == '"' && data[end] == '\\') { ++end; continue; }
					if (data[end] != quote) continue;
					if (quote == '\'' && end + 1 < data.size() && data[end + 1] == quote) { ++end; continue; }
					++end;
					break;
				}
			}
			else
			{
				if (data.compare(begin, entry.Scalar().size(), entry.Scalar()) != 0)
					Reject(file, "Use a direct, single-line path instead of an alias, tag or block scalar.");
				end = begin + entry.Scalar().size();
			}
			if (end > limit) Reject(file, "Incomplete or shared YAML scalar. Use a separate path for each reference.");
			YAML::Emitter literal;
			literal << YAML::DoubleQuoted << value;
			changed.replace(begin, end - begin, literal.c_str());
			limit = begin;
		}

		enum class Declaration { Project, Level, Keep };

		std::string PatchEntry(const Path& file, const std::string& bytes, Declaration kind, const MappingTable& moves)
		{
			const size_t bom = bytes.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
			const auto data = bytes.substr(bom);
			const auto read = [&](const std::string& text) {
				const auto root = Mapping(file, text);
				const auto owner = kind == Declaration::Level ? Field(file, root, "World") : root;
				std::vector<YAML::Node> entries;
				if (!owner || owner.IsNull()) return entries;
				const bool list = kind == Declaration::Keep;
				const auto value = Field(file, owner, list ? "Dynamic" : "ui_entry");
				if (!value || (!list && value.IsNull())) return entries;
				const auto& container = list ? value : owner;
				if (container.Mark().pos >= 0 && static_cast<size_t>(container.Mark().pos) < text.size() &&
					text[container.Mark().pos] == '&')
					Reject(file, "Use direct UI declarations instead of a shared YAML mapping or list.");
				if (list)
				{
					if (!value.IsSequence()) Reject(file, "Expected a Dynamic list in ui/theme.keep.yaml.");
					for (const auto& item : value) entries.push_back(item);
				}
				else entries.push_back(value);
				for (const auto& entry : entries)
					if (!entry.IsScalar()) Reject(file, "Use an explicit layout path before moving.");
				return entries;
			};
			const auto entries = read(data);
			auto changed = data;
			size_t limit = data.size();
			std::vector<std::string> expected(entries.size());
			for (size_t i = entries.size(); i-- > 0;)
			{
				expected[i] = entries[i].Scalar();
				if (const auto* destination = Lookup(moves, expected[i]))
				{
					expected[i] = destination->Logical;
					ReplaceScalar(file, data, entries[i], expected[i], changed, limit);
				}
			}
			if (changed == data) return bytes;
			const auto verified = read(changed);
			if (verified.size() != expected.size()) Reject(file, "The layout reference count changed unexpectedly.");
			for (size_t i = 0; i < expected.size(); ++i)
				if (verified[i].Scalar() != expected[i]) Reject(file, "Could not verify the updated reference. The original was kept.");
			return bytes.substr(0, bom) + changed;
		}

		struct Token
		{
			std::string Value;
			size_t Line = 0;
			bool Literal = false;
		};

		// Read-only inspection. Never execute or emit a rewritten gameplay program.
		// Quoted strings, long strings and comments are lexically distinct.
		std::vector<Token> Tokens(const std::string& source)
		{
			size_t line = 1;
			std::vector<Token> result;
			const auto longString = [&](size_t& pos, bool comment) {
				if (pos >= source.size() || source[pos] != '[') return false;
				auto begin = pos + 1;
				while (begin < source.size() && source[begin] == '=') ++begin;
				if (begin >= source.size() || source[begin] != '[') return false;
				const auto closer = "]" + std::string(begin - pos - 1, '=') + "]";
				const auto finish = source.find(closer, ++begin);
				const auto stop = finish == std::string::npos ? source.size() : finish + closer.size();
				if (!comment) result.push_back({source.substr(begin, finish - begin), line, true});
				line += std::count(source.begin() + pos, source.begin() + stop, '\n');
				pos = stop;
				return true;
			};
			for (size_t pos = 0; pos < source.size();)
			{
				const auto c = static_cast<unsigned char>(source[pos]);
				if (std::isspace(c)) { if (c == '\n') ++line; ++pos; continue; }
				if (source.compare(pos, 2, "--") == 0)
				{
					pos += 2;
					if (!longString(pos, true))
						while (pos < source.size() && source[pos] != '\n') ++pos;
					continue;
				}
				if (longString(pos, false)) continue;
				const auto start = pos++;
				if (c == '\'' || c == '"' || c == 96)
				{
					auto& token = result.emplace_back();
					token.Line = line;
					token.Literal = true;
					while (pos < source.size())
					{
						char part = source[pos++];
						if (static_cast<unsigned char>(part) == c) break;
						if (part == '\\' && pos < source.size()) part = source[pos++];
						if (part == '\n') ++line;
						token.Value.push_back(part);
					}
				}
				else
				{
					if (std::isalnum(c) || c == '_')
						while (pos < source.size() && (std::isalnum(static_cast<unsigned char>(source[pos])) ||
							source[pos] == '_')) ++pos;
					else if (c == '.' && pos < source.size() && source[pos] == '.') ++pos;
					result.push_back({ source.substr(start, pos - start), line, false });
				}
			}
			return result;
		}

		void InspectScript(const Path& path, const std::string& data, const MappingTable& moves,
			bool draft, std::string& warning)
		{
			if (data.find("open") == std::string::npos || data.find("ui") == std::string::npos) return;
			const auto tokens = Tokens(data);
			const auto is = [&](size_t i, std::string_view word) {
				return i < tokens.size() && !tokens[i].Literal && tokens[i].Value == word;
			};
			const auto location = [&](size_t line) { return path.u8string() + ":" + std::to_string(line) +
				(draft ? " (unsaved draft)" : ""); };
			const auto block = [&](size_t line) {
				throw std::runtime_error(location(line) + ": ui.open depends on this layout. Update and save the script first, "
					"or Copy the layout to keep the old path. No script was rewritten.");
			};
			const auto literal = [&](size_t arg) {
				std::string name = tokens[arg].Value;
				size_t next = arg + 1;
				while (is(next, "..") && next + 1 < tokens.size() && tokens[next + 1].Literal)
				{ name += tokens[next + 1].Value; next += 2; }
				if (Lookup(moves, name)) block(tokens[arg].Line);
				if (is(next, "..") || name.find('{') != std::string::npos)
				{
					// A complete stem followed by a computed extension is specific
					// enough to identify a dependency. A folder prefix alone is not.
					const auto prefix = Fold(name.substr(0, name.find('{')));
					for (const auto& item : moves)
					{
						const auto& old = item.first;
						const auto suffix = UiDocumentSession::IsLuau(fs::u8path(old)) ? 8u : 4u;
						if (prefix.size() >= old.size() - suffix && old.rfind(prefix, 0) == 0) block(tokens[arg].Line);
					}
				}
				return next;
			};
			for (size_t i = 0; i + 3 < tokens.size(); ++i)
			{
				if (!is(i, "ui")) continue;
				size_t arg;
				if ((is(i + 1, ".") || is(i + 1, ":")) && is(i + 2, "open")) arg = i + 3;
				else if (is(i + 1, "[") && tokens[i + 2].Literal && tokens[i + 2].Value == "open" && is(i + 3, "]"))
					arg = i + 4;
				else continue;
				const auto call = is(arg, "(");
				if (call) ++arg;
				if (arg >= tokens.size()) continue;
				if (tokens[arg].Literal)
				{
					const auto next = literal(arg);
					if ((!call || is(next, ")")) && tokens[arg].Value.find('{') == std::string::npos) continue;
				}
				else if (call)
				{
					// Match a local path or a table actually indexed by ui.open.
					// Unrelated literals, labels and examples are never edited.
					for (size_t j = 0; j + 2 < i; ++j)
					{
						if (!is(j, tokens[arg].Value) || !is(j + 1, "=")) continue;
						if (tokens[j + 2].Literal) literal(j + 2);
						if (!is(j + 2, "{") || !is(arg + 1, "[")) continue;
						int depth = 1;
						for (size_t k = j + 3; k < i && depth; ++k)
						{
							if (is(k, "{")) ++depth;
							if (is(k, "}")) --depth;
							if (tokens[k].Literal) literal(k);
						}
					}
				}
				if (warning.empty()) warning = location(tokens[i].Line) + ": check the computed ui.open path. "
					"The script was not changed. Move back or retain a copy at the previous path if needed.";
			}
		}

		struct Identity
		{
			uint64_t Device = 0, File = 0;
			bool operator==(const Identity& other) const { return Device == other.Device && File == other.File; }
		};

		Identity Identify(const Path& path)
		{
#ifdef _WIN32
			HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			if (handle == INVALID_HANDLE_VALUE) Reject(path, "Cannot verify file identity. Close other writers and retry.");
			BY_HANDLE_FILE_INFORMATION info {};
			const bool ok = GetFileInformationByHandle(handle, &info) != FALSE;
			CloseHandle(handle);
			if (!ok || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) Reject(path, "Linked or unreadable asset.");
			return { info.dwVolumeSerialNumber, (uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow };
#else
			struct stat info {};
			if (::lstat(path.c_str(), &info) || S_ISLNK(info.st_mode)) Reject(path, "Linked or unreadable asset.");
			return { static_cast<uint64_t>(info.st_dev), static_cast<uint64_t>(info.st_ino) };
#endif
		}

		void WriteExclusive(const Path& path, const std::string& bytes)
		{
#ifdef _WIN32
			auto* file = _wfopen(path.c_str(), L"wbx");
#else
			auto* file = std::fopen(path.c_str(), "wbx");
#endif
			if (!file) Reject(path, "Cannot reserve a staging file. Check permissions and retry.");
			bool ok = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size() && std::fflush(file) == 0;
#ifdef _WIN32
			ok = ok && _commit(_fileno(file)) == 0;
#else
			ok = ok && fsync(fileno(file)) == 0;
#endif
			if (std::fclose(file) || !ok || Read(path) != bytes)
				Reject(path, "Failed to flush or verify this temporary file. Review the retained file before retrying.");
		}

		struct Edit
		{
			Path File, Staged, Recovery;
			std::string Original, Candidate;
			Identity OriginalId, CandidateId;
			bool Prepared = false, Saved = false, Published = false;
		};

		struct Watched
		{
			Path File;
			Identity Id;
			std::string Data;
		};

		struct Batch
		{
			Path From, To;
			Identity SourceId;
			const MoveFileFn& Exclusive;
			std::vector<Edit> Edits;
			std::vector<Watched> Moving;
			std::vector<std::function<void()>> Sessions;
			bool Moved = false;
			Path Intermediate;

			void Add(const Path& file, const std::string& original, std::string next)
			{
				if (original == next) return;
				// Check only actual rewrites. An unrelated installed theme must
				// not prevent a normal layout move elsewhere in the project.
				RequireWritable(file);
				if (fs::hard_link_count(file) != 1) Reject(file, "A linked reference cannot be updated safely. Make an independent copy.");
				const auto scratch = file.parent_path() / (".ui-move-" + UI::NewUiKey());
				Edit edit;
				edit.File = file;
				edit.Staged = scratch;
				edit.Staged += ".new";
				edit.Recovery = scratch;
				edit.Recovery += ".original";
				edit.Original = original;
				edit.Candidate = std::move(next);
				edit.OriginalId = Identify(file);
				Edits.push_back(std::move(edit));
			}

			Path Current(const Path& file) const
			{
				return Moved ? MovedPath(file, From, To) :
					Intermediate.empty() ? file : MovedPath(file, From, Intermediate);
			}

			void MoveChecked(const Path& from, const Path& to)
			{
				std::string error;
				if (!Exclusive(from, to, &error)) Reject(from, error.empty() ? "Move failed." : error);
			}

			void Check(const Path& path, const Identity& id, const std::string& bytes) const
			{
				if (!(Identify(path) == id) || Read(path) != bytes)
					Reject(path, "A file changed during the move. Review that version before retrying.");
			}

			void VerifyLayout(const Path& path, const std::string& expected) const
			{
				if (!UiDocumentSession::IsLayout(path)) return;
				Doc before, reloaded;
				std::string detail;
				const bool valid = UiDocumentSession::IsLuau(path)
					? UI::UiLuauDocument::Parse(expected, before, &detail) : UI::UiDocumentIO::Parse(expected, before, &detail);
				if (!valid || !UI::UiDocumentIO::LoadFile(path, reloaded, &detail) ||
					!UI::UiDocumentsEquivalent(before, reloaded))
					Reject(path, "Cannot reload the relocated layout. " + detail);
			}

			void Cleanup(const Path& file, const Identity& id, const std::string& bytes, std::string& message)
			{
				try
				{
					Check(file, id, bytes);
					if (!fs::remove(file)) Reject(file, "Temporary file retained.");
				}
				catch (const std::exception&) { message += "\nReview the retained copy at " + file.u8string(); }
			}

			std::string Undo()
			{
				std::string result;
				if (Moved || !Intermediate.empty())
				{
					try
					{
						const auto source = Current(From);
						if (!(Identify(source) == SourceId)) Reject(source, "The target has been replaced.");
						if (Moved && SamePath(source, From))
						{
							const auto temp = From.parent_path() / (".ui-case-" + UI::NewUiKey());
							MoveChecked(source, temp);
							Moved = false;
							Intermediate = temp;
						}
						MoveChecked(Current(From), From);
						Moved = false;
						Intermediate.clear();
					}
					catch (const std::exception& e)
					{
						result += "\nCould not restore the original path. Keep the moved asset at " +
							Current(From).u8string() + " and reconcile it manually. " + e.what();
					}
				}
				for (auto it = Edits.rbegin(); it != Edits.rend(); ++it)
				{
					auto& edit = *it;
					const auto live = Current(edit.File), recovery = Current(edit.Recovery), staged = Current(edit.Staged);
					try
					{
						if (edit.Published)
						{
							Check(live, edit.CandidateId, edit.Candidate);
							MoveChecked(live, staged);
							edit.Prepared = true;
							edit.Published = false;
							Check(staged, edit.CandidateId, edit.Candidate);
						}
						if (edit.Saved)
						{
							// Never replace a new file that appeared at the old path.
							MoveChecked(recovery, live);
							edit.Saved = false;
							Check(live, edit.OriginalId, edit.Original);
						}
					}
					catch (const std::exception& e)
					{
						result += "\nRestore " + live.u8string() + " from the retained original at " +
							(edit.Saved ? recovery : live).u8string() + " after reviewing any external edits. " + e.what();
					}
					if (edit.Prepared) Cleanup(staged, edit.CandidateId, edit.Candidate, result);
				}
				return result;
			}

			bool Publish(std::string& warning, std::string* error)
			{
				try
				{
					for (auto& edit : Edits)
					{
						RequireWritable(edit.Staged);
						WriteExclusive(edit.Staged, edit.Candidate);
						edit.CandidateId = Identify(edit.Staged);
						edit.Prepared = true;
					}
					for (const auto& file : Moving) Check(file.File, file.Id, file.Data);
					for (auto& edit : Edits)
					{
						Check(edit.File, edit.OriginalId, edit.Original);
						MoveChecked(edit.File, edit.Recovery);
						edit.Saved = true;
						Check(edit.Recovery, edit.OriginalId, edit.Original);
						MoveChecked(edit.Staged, edit.File);
						edit.Prepared = false;
						edit.Published = true;
						Check(edit.File, edit.CandidateId, edit.Candidate);
						if (SamePath(edit.File, From)) SourceId = edit.CandidateId;
					}
					if (!(Identify(From) == SourceId)) Reject(From, "The asset has been replaced.");
					if (SamePath(From, To))
					{
						const auto temp = From.parent_path() / (".ui-case-" + UI::NewUiKey());
						MoveChecked(From, temp);
						Intermediate = temp;
						MoveChecked(temp, To);
						Intermediate.clear();
					}
					else MoveChecked(From, To);
					Moved = true;
					if (!(Identify(To) == SourceId)) Reject(To, "The destination changed before verification.");
					for (const auto& edit : Edits)
					{
						Check(Current(edit.File), edit.CandidateId, edit.Candidate);
						VerifyLayout(Current(edit.File), edit.Candidate);
					}
					for (const auto& file : Moving)
					{
						if (std::any_of(Edits.begin(), Edits.end(), [&](const auto& edit) { return SamePath(edit.File, file.File); }))
							continue;
						Check(Current(file.File), file.Id, file.Data);
						VerifyLayout(Current(file.File), file.Data);
					}
				}
				catch (const std::exception& e)
				{
					const auto recovery = Undo();
					if (error) *error = std::string(e.what()) + recovery;
					return false;
				}
				for (auto& apply : Sessions) apply();
				for (auto& edit : Edits) Cleanup(Current(edit.Recovery), edit.OriginalId, edit.Original, warning);
				return true;
			}
		};
	}

	bool UiAssetReferences::RemapEntry(const Path& root, const Path& from, const Path& to, std::string& entry)
	{
		try
		{
			const auto logical = Logical(entry);
			if (logical.empty()) return false;
			const auto base = fs::absolute(root).lexically_normal();
			const auto origin = fs::absolute(from).lexically_normal();
			const auto destination = fs::absolute(to).lexically_normal();
			if (!Child(origin, base) || !Child(destination, base)) return false;
			Path tail;
			if (!Child(base / fs::u8path(logical), origin, &tail)) return false;
			auto file = destination;
			// Use actual on-disk spelling for every descendant, not the spelling
			// the old reference happened to use on a case-insensitive machine.
			for (const auto& part : tail)
			{
				Path actual;
				for (const auto& item : fs::directory_iterator(file))
				{
					if (Fold(item.path().filename().u8string()) != Fold(part.u8string())) continue;
					if (!actual.empty()) return false;
					actual = item.path();
				}
				if (actual.empty() || Linked(actual)) return false;
				file = std::move(actual);
			}
			if (Linked(file) || !fs::is_regular_file(file) || !UiDocumentSession::IsLayout(file)) return false;
			Path relative;
			if (!Child(file, base, &relative)) return false;
			const auto updated = Logical(relative.generic_u8string());
			if (updated.empty() || updated == entry) return false;
			entry = updated;
			return true;
		}
		catch (const std::exception&) { return false; }
	}

	bool UiAssetReferences::Move(const Path& from, const Path& to, const ExclusiveMove& move,
		const UiAssetOperations::ScriptDraftReader& script, std::string& warning, std::string* error)
	{
		warning.clear();
		if (error) error->clear();
		try
		{
			if (from == to) return true;
			if (fs::exists(to) && (!SamePath(from, to) ||
				!fs::equivalent(from, to))) Reject(to, "Destination already exists. Choose a new name.");
			if (!fs::is_directory(to.parent_path())) Reject(to, "Choose an existing destination folder.");
			Batch batch { from, to, Identify(from), move };
			const auto publish = [&] {
				return UiDocumentSession::Relocate(from, to, [&] { return batch.Publish(warning, error); }, error);
			};
			std::vector<Path> layouts;
			if (fs::is_directory(from))
			{
				for (auto it = fs::recursive_directory_iterator(from); it != fs::recursive_directory_iterator(); ++it)
				{
					if (Linked(it->path())) Reject(it->path(), "Move linked assets separately.");
					RequireWritable(to / it->path().lexically_relative(from));
					if (it->is_regular_file() && UiDocumentSession::IsLayout(it->path())) layouts.push_back(it->path());
				}
			}
			else if (UiDocumentSession::IsLayout(from)) layouts.push_back(from);
			if (layouts.empty()) return publish();
			const auto project = Locate(from, to);
			if (project.Root.empty()) return publish();
			const auto& root = project.Root;
			MappingTable destinations;
			std::map<std::string, Path> owners;
			for (const auto& file : layouts)
			{
				Path relative, target;
				if (!Child(file, root, &relative) || !Child(MovedPath(file, from, to), root, &target))
					Reject(file, "The move leaves the content root.");
				const auto old = Logical(relative.generic_u8string());
				const auto next = Logical(target.generic_u8string());
				if (old.empty() || next.empty()) Reject(file, "Use a valid content-relative layout path.");
				const auto id = Identify(file);
				auto bytes = Read(file);
				Doc definition;
				std::string diagnostic;
				const bool valid = UiDocumentSession::IsLuau(file)
					? UI::UiLuauDocument::Parse(bytes, definition, &diagnostic) : UI::UiDocumentIO::Parse(bytes, definition, &diagnostic);
				if (!valid) Reject(file, "Repair the layout before moving it. " + diagnostic);
				Destination entry { next, definition.DocumentKey };
				if (definition.Nodes.size() == 1 && definition.Nodes.front().FindProp("componentDefinition"))
				{
					std::vector<UI::UiComponentField> fields;
					if (!UI::DescribeUiComponent(definition, fields, &diagnostic))
						Reject(file, "Repair the component definition before moving it. " + diagnostic);
					entry.NodeKey = definition.Nodes.front().NodeKey;
					entry.Type = definition.Nodes.front().Type;
				}
				if (!destinations.emplace(Fold(old), std::move(entry)).second)
					Reject(file, "These layout paths differ only by case. Separate the conflicting files first.");
				owners.emplace(Fold(old), file);
				owners.emplace(Fold(next), file);
				batch.Moving.push_back({file, id, std::move(bytes)});
			}

			batch.Add(project.Manifest, project.Bytes, PatchEntry(project.Manifest, project.Bytes, Declaration::Project, destinations));
			const auto keep = root / "ui/theme.keep.yaml";
			if (fs::is_regular_file(keep))
			{
				if (Linked(keep.parent_path()) || Linked(keep) || Child(keep, from))
					Reject(keep, "Keep the deployment list at ui/theme.keep.yaml. Move the layouts separately.");
				const auto bytes = Read(keep);
				batch.Add(keep, bytes, PatchEntry(keep, bytes, Declaration::Keep, destinations));
			}
			const auto remap = [&](Doc& doc) { return RemapDocument(doc, destinations); };
			for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it)
			{
				const auto& file = it->path();
				const auto name = file.filename().u8string();
				if (!name.empty() && (name.front() == '.' || name == "intermediate"))
				{ it.disable_recursion_pending(); continue; }
				if (Linked(file))
				{
					it.disable_recursion_pending();
					if (UiDocumentSession::IsLayout(file) || Fold(file.extension().u8string()) == ".wlevel")
						Reject(file, "Resolve this linked reference before moving layouts.");
					continue;
				}
				if (!it->is_regular_file()) continue;
				const auto extension = Fold(file.extension().u8string());
				const bool layout = UiDocumentSession::IsLayout(file);
				if (!layout && extension != ".wlevel" && extension != ".luau" && extension != ".lua") continue;
				const auto bytes = Read(file);
				if (layout)
				{
					const auto owner = owners.find(Fold(file.lexically_relative(root).generic_u8string()));
					if (owner != owners.end() && !fs::equivalent(file, owner->second))
						Reject(file, "Another layout would have the same path ignoring case. Choose an unambiguous name.");
					std::string candidate;
					std::function<void()> apply;
					if (!UiDocumentSession::PrepareReferenceEdit(file, bytes, remap, candidate, apply, error)) return false;
					batch.Add(file, bytes, std::move(candidate));
					if (apply) batch.Sessions.push_back(std::move(apply));
				}
				else if (extension == ".wlevel")
					batch.Add(file, bytes, PatchEntry(file, bytes, Declaration::Level, destinations));
				else
				{
					InspectScript(file, bytes, destinations, false, warning);
					std::string draft, why;
					if (script && script(file, draft, why))
					{
						if (!why.empty()) Reject(file, "Reconcile the open script draft before moving. " + why);
						if (draft != bytes) InspectScript(file, draft, destinations, true, warning);
					}
				}
			}
			for (const auto& draft : UiDocumentSession::PendingForProject(root))
			{
				if (fs::is_regular_file(draft->File())) continue;
				auto doc = draft->Document();
				if (!draft->Valid() || remap(doc))
					Reject(draft->File(), "Restore or discard this missing layout draft before moving.");
			}
			return publish();
		}
		catch (const std::exception& ex)
		{
			if (error) *error = ex.what();
			return false;
		}
	}
}
