#include "WUI/Shell/WorkspaceStore.h"

#include "World/WUI/WuiJson.h"
#include "World/WUI/WuiLayoutStore.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>
#include <utility>

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;
		using Json = Wui::JsonValue;
		using Bindings = std::map<std::string, std::string>;

		constexpr size_t MaxBytes = 8 * 1024 * 1024;
		constexpr int LegacyVersion = 3;
		constexpr int Version = 4;

		// The shell chooses the file, including whether to import a legacy
		// layout. A backup is always interpreted using its primary's format.
		int FileVersion(const fs::path& path)
		{
			const auto ext = path.extension();
			if (ext == ".v3" || ext == ".V3") return LegacyVersion;
			if (ext == ".v4" || ext == ".V4") return Version;
			return 0;
		}

		void Require(bool condition, const char* message)
		{
			if (!condition) throw std::runtime_error(message);
		}

		// A future format must never be treated as a damaged file or replaced by
		// an automatic save, even if a readable older backup is present.
		struct OtherVersion : std::runtime_error
		{
			OtherVersion() : std::runtime_error("version: unsupported workspace format") {}
		};

		const Json& Field(const Json& value, const char* key, Json::Type type)
		{
			const auto* item = value.Find(key);
			if (!item || item->type != type)
				throw std::runtime_error(std::string("Invalid workspace field: ") + key);
			return *item;
		}

		Json* Edit(Json& object, const char* key)
		{
			for (auto& [name, value] : object.Object)
				if (name == key) return &value;
			return nullptr;
		}

		void CheckObjectKeys(const Json& json)
		{
			std::set<std::string> keys;
			for (const auto& [key, value] : json.Object)
			{
				if (!keys.insert(key).second)
				{
					if (key == "version") throw OtherVersion();
					throw std::runtime_error("Duplicate workspace field: " + key);
				}
				CheckObjectKeys(value);
			}
			for (const auto& value : json.Array) CheckObjectKeys(value);
		}

		Json Parse(const std::string& text)
		{
			// Bound the recursive WUI parser before feeding it a user's file.
			Require(!text.empty() && text.size() <= MaxBytes, "Invalid workspace size");
			int depth = 0;
			size_t separators = 0;
			bool quoted = false;
			for (size_t i = 0; i < text.size(); ++i)
			{
				const char c = text[i];
				if (quoted && c == '\\') { ++i; continue; }
				if (c == '"') quoted = !quoted;
				if (quoted) continue;
				if (c == '{' || c == '[') Require(++depth <= 96, "Workspace is too deeply nested");
				if (c == '}' || c == ']') Require(--depth >= 0, "Invalid workspace structure");
				if (c == ',' || c == ':') Require(++separators <= 262144, "Too many workspace entries");
			}
			Require(!quoted && !depth, "Incomplete workspace");
			std::string error;
			auto json = Json::Parse(text, &error);
			if (!json) throw std::runtime_error("Cannot parse workspace: " + error);
			return std::move(*json);
		}

		Json WriteBindings(const Bindings& items)
		{
			Json result;
			result.type = Json::Type::Object;
			for (const auto& [id, value] : items)
				result.Object.emplace_back(id, Json::MakeString(value));
			return result;
		}

		std::string Encode(const WorkspaceSnapshot& snapshot)
		{
			Json windows;
			windows.type = Json::Type::Array;
			for (const auto& window : snapshot.Windows)
			{
				Json rect;
				rect.type = Json::Type::Array;
				for (float n : { window.Rect.X, window.Rect.Y, window.Rect.W, window.Rect.H })
					rect.Array.push_back(Json::MakeNumber(n));
				Json item;
				item.type = Json::Type::Object;
				item.Object = {
					{ "key", Json::MakeString(window.Key) },
					{ "active", Json::MakeString(window.Active) },
					{ "rect", std::move(rect) },
					{ "layout", Parse(window.Layout.Serialize()) }
				};
				windows.Array.push_back(std::move(item));
			}
			Json root;
			root.type = Json::Type::Object;
			root.Object = {
				{ "version", Json::MakeNumber(Version) },
				// JsonValue numbers are doubles. Keep the full allocator sequence.
				{ "next_id", Json::MakeString(std::to_string(snapshot.NextId)) },
				{ "main_closed", Json::MakeBool(snapshot.MainClosed) },
				{ "active", Json::MakeString(snapshot.Active) },
				{ "main", Parse(snapshot.Main.Serialize()) },
				{ "windows", std::move(windows) },
				{ "displays", Json::MakeString(snapshot.Displays) },
				{ "sources", WriteBindings(snapshot.Sources) },
				{ "targets", WriteBindings(snapshot.Targets) },
				{ "assets", WriteBindings(snapshot.Assets) }
			};
			return root.Dump();
		}

		bool IsId(const std::string& id)
		{
			return !id.empty() && id.find('\0') == std::string::npos;
		}

		// Preserve opaque plugin/document IDs, including references to assets
		// currently offline. Only a syntactically bad entry can be discarded here.
		void ReadBindings(const Json& root, const char* key, Bindings& out, bool& repaired)
		{
			for (const auto& [id, value] : Field(root, key, Json::Type::Object).Object)
			{
				if (!IsId(id) || value.type != Json::Type::String || value.String.find('\0') != std::string::npos)
					repaired = true;
				else
					out.emplace(id, value.String);
			}
		}

		// Dropping a bad tab must not change the selection when a good tab
		// remains active. Collapse a split only when a damaged child became empty.
		bool RepairTabs(Json& node, bool& repaired)
		{
			const auto& type = Field(node, "type", Json::Type::String).String;
			if (type == "split")
			{
				auto* children = Edit(node, "children");
				Require(children && children->Array.size() >= 2, "Invalid workspace split");
				auto& items = children->Array;
				for (auto it = items.begin(); it != items.end(); )
				{
					if (RepairTabs(*it, repaired)) it = items.erase(it);
					else ++it;
				}
				if (items.empty()) return true;
				if (items.size() == 1)
				{
					auto remaining = std::move(items.front());
					node = std::move(remaining);
				}
				return false;
			}
			auto* panels = Edit(node, "panels");
			Require(type == "tabs" && panels && panels->type == Json::Type::Array, "Invalid workspace tabs");
			auto& items = panels->Array;
			const auto original = items.size();
			auto* active = Edit(node, "active");
			const double selected = active ? active->AsNumber() : 0;
			size_t kept = 0, removedBefore = 0;
			for (size_t i = 0; i < original; ++i)
			{
				if (items[i].type != Json::Type::String || !IsId(items[i].String))
				{
					if (i < selected) ++removedBefore;
					continue;
				}
				if (kept != i) items[kept] = std::move(items[i]);
				++kept;
			}
			items.resize(kept);
			if (items.size() == original) return false;
			repaired = true;
			if (items.empty()) return true;
			if (active) *active = Json::MakeNumber(std::clamp(selected - removedBefore, 0.0, double(items.size() - 1)));
			return false;
		}

		struct Identities
		{
			std::set<std::string> Windows { "main" }, Groups, Panels;
			std::set<std::string> Targets;

			void Visit(const Wui::DockNode& node, bool current)
			{
				if (!node.GroupId.empty())
				{
					Require(!current || node.GroupId.rfind("top:", 0) != 0, "Reserved workspace group ID");
					Require(IsId(node.GroupId) && Groups.insert(node.GroupId).second, "Invalid or duplicate workspace group");
					if (!node.Panels.empty()) Targets.insert(node.GroupId);
				}
				for (const auto& id : node.Panels)
					Require(Panels.insert(id).second, "Duplicate workspace panel");
				for (const auto& child : node.Children) Visit(child, current);
			}
		};

		bool ReadRect(const Json* rect, Wui::WuiRect& out)
		{
			if (!rect || rect->Array.size() != 4) return false;
			const auto& coords = rect->Array;
			for (const auto& n : coords)
				if (n.type != Json::Type::Number || !std::isfinite(n.Number) || std::abs(n.Number) > 1.0e6) return false;
			out = { float(coords[0].Number), float(coords[1].Number), float(coords[2].Number), float(coords[3].Number) };
			return out.W > 0 && out.H > 0;
		}

		void ReadLayout(Json& data, Wui::DockLayout& layout, const std::string& owner, bool current,
			Identities& ids, bool& repaired)
		{
			if (const auto* version = data.Find("version"); version && version->AsNumber() != 2)
				throw OtherVersion();
			auto* root = Edit(data, "root");
			Require(root != nullptr, "Missing workspace dock root");
			if (RepairTabs(*root, repaired))
			{
				auto empty = Parse(Wui::DockLayout {}.Serialize());
				*root = std::move(*Edit(empty, "root"));
			}

			size_t attached = 0;
			for (const auto key : { "floating", "float_memory" })
			{
				auto* list = Edit(data, key);
				if (!list) continue;
				auto& entries = list->Array;
				const auto count = entries.size();
				entries.erase(std::remove_if(entries.begin(), entries.end(), [](const Json& entry) {
					const auto* panel = entry.Find("panel");
					return !panel || !IsId(panel->AsString());
				}), entries.end());
				repaired |= entries.size() != count;
				if (list == data.Find("floating"))
				{
					attached = entries.size();
					// The v2 reader silently ignores extra active flags. Mark the
					// repair so Save cannot publish an ambiguous selection.
					if (current && std::count_if(entries.begin(), entries.end(), [](const Json& entry) {
						const auto* flag = entry.Find("group_active");
						return flag && flag->AsBool();
					}) > 1) repaired = true;
				}
				for (auto& entry : entries)
				{
					Wui::WuiRect rect;
					if (ReadRect(entry.Find("rect"), rect)) continue;
					// Keep the page and let DockLayout supply its safe default rectangle.
					entry.Object.erase(std::remove_if(entry.Object.begin(), entry.Object.end(),
						[](const auto& field) { return field.first == "rect"; }), entry.Object.end());
					repaired = true;
				}
			}
			std::string error;
			if (!Wui::DockLayout::Deserialize(data.Dump(), &layout, &error)) throw std::runtime_error(error);
			// v2 tolerates duplicates in Floating by silently discarding them.
			// A workspace has one owner per view across all trees and strips.
			Require(layout.Floating.size() == attached, "Duplicate attached workspace panel");
			ids.Visit(layout.Root, current);
			for (const auto& page : layout.Floating)
			{
				Require(page.Attached && (current ? page.Group == owner : owner == "main"),
					"Unexpected workspace page owner");
				Require(ids.Panels.insert(page.Panel).second, "Duplicate workspace panel");
			}
		}

		const std::string* FirstSelection(const Wui::DockNode& node)
		{
			if (node.IsTabs()) return node.Active < node.Panels.size() ? &node.Panels[node.Active] : nullptr;
			for (const auto& child : node.Children)
				if (const auto* panel = FirstSelection(child)) return panel;
			return nullptr;
		}

		// Active is authoritative. If its page was damaged, prefer a surviving
		// selected top page, then the tree's own selection, then the first page.
		void RepairActive(Wui::DockLayout& layout, std::string& active, bool main, bool& repaired)
		{
			const auto* tree = FirstSelection(layout.Root);
			const bool showingTree = main ? active.empty() && (tree || layout.Floating.empty())
				: layout.Contains(active);
			if (!showingTree && !layout.IsFloating(active))
			{
				repaired = true;
				active.clear();
				const auto marked = std::find_if(layout.Floating.begin(), layout.Floating.end(),
					[](const auto& page) { return page.GroupActive; });
				if (marked != layout.Floating.end()) active = marked->Panel;
				else if (!tree && !layout.Floating.empty()) active = layout.Floating.front().Panel;
				else if (!main && tree) active = *tree;
			}
			for (auto& page : layout.Floating)
			{
				const bool selected = page.Panel == active;
				if (page.GroupActive != selected) repaired = true;
				page.GroupActive = selected;
			}
		}

		WorkspaceSnapshot Decode(const std::string& text, bool& repaired, int expected = Version)
		{
			auto root = Parse(text);
			const auto* version = root.Find("version");
			Require(version != nullptr, "Missing workspace version");
			const bool current = version->AsNumber() == Version;
			if ((!current && version->AsNumber() != LegacyVersion) ||
				(expected && version->AsNumber() != expected)) throw OtherVersion();
			CheckObjectKeys(root);
			WorkspaceSnapshot result;
			const auto& next = Field(root, "next_id", Json::Type::String).String;
			const auto parsed = std::from_chars(next.data(), next.data() + next.size(), result.NextId);
			Require(parsed.ec == std::errc {} && parsed.ptr == next.data() + next.size() && result.NextId != 0,
				"Invalid workspace ID sequence");
			result.MainClosed = Field(root, "main_closed", Json::Type::Bool).Bool;
			result.Active = Field(root, "active", Json::Type::String).String;
			result.Displays = Field(root, "displays", Json::Type::String).String;
			ReadBindings(root, "sources", result.Sources, repaired);
			ReadBindings(root, "targets", result.Targets, repaired);
			ReadBindings(root, "assets", result.Assets, repaired);
			Identities ids;
			auto* main = Edit(root, "main");
			Require(main != nullptr, "Missing main workspace");
			ReadLayout(*main, result.Main, "main", current, ids, repaired);
			if (!result.MainClosed) ids.Targets.insert("top:main");
			if (current) RepairActive(result.Main, result.Active, true, repaired);
			else if (!result.Active.empty() && !result.Main.IsFloating(result.Active))
			{
				result.Active.clear();
				repaired = true;
			}
			auto* windows = Edit(root, "windows");
			Require(windows && windows->type == Json::Type::Array, "Missing workspace windows");
			for (auto& item : windows->Array)
			{
				WorkspaceWindowSnapshot window;
				window.Key = Field(item, "key", Json::Type::String).String;
				Require(IsId(window.Key) && ids.Windows.insert(window.Key).second, "Invalid or duplicate workspace window");
				window.Active = Field(item, "active", Json::Type::String).String;
				Require(ReadRect(item.Find("rect"), window.Rect), "Invalid workspace rectangle");
				auto* layout = Edit(item, "layout");
				Require(layout != nullptr, "Missing window layout");
				ReadLayout(*layout, window.Layout, window.Key, current, ids, repaired);
				if (window.Layout.FirstPanel().empty() && window.Layout.Floating.empty()) { repaired = true; continue; }
				if (current)
				{
					ids.Targets.insert("top:" + window.Key);
					RepairActive(window.Layout, window.Active, false, repaired);
				}
				else if (!window.Active.empty() && !window.Layout.Contains(window.Active))
				{
					window.Active.clear();
					repaired = true;
				}
				result.Windows.push_back(std::move(window));
			}
			Require(!result.Windows.empty() || (!result.MainClosed && !ids.Panels.empty()), "No usable workspace windows");
			// Resolve after all windows have been visited, including deferred
			// ones. Losing a browser destination must not lose its window.
			if (current)
				for (auto it = result.Targets.begin(); it != result.Targets.end(); )
				{
					if (ids.Panels.count(it->first) && ids.Targets.count(it->second)) ++it;
					else { it = result.Targets.erase(it); repaired = true; }
				}
			return result;
		}

		std::string Read(const fs::path& path)
		{
			Require(fs::is_regular_file(path) && !fs::is_symlink(path), "Invalid workspace file");
			const auto size = fs::file_size(path);
			Require(size <= MaxBytes, "Workspace file is too large");
			std::string text(static_cast<size_t>(size), '\0');
			std::ifstream file(path, std::ios::binary);
			file.read(text.data(), static_cast<std::streamsize>(size));
			Require(file && file.peek() == std::char_traits<char>::eof() && !file.bad(), "Could not read workspace");
			return text;
		}

		fs::path Backup(fs::path path) { return path += ".bak"; }

		bool Damaged(const std::string& text)
		{
			bool repaired = false;
			try { Decode(text, repaired); }
			catch (const OtherVersion&) { throw; }
			catch (const std::runtime_error&) { return true; }
			return repaired;
		}
	}

	bool WorkspaceStore::Load(const fs::path& path, WorkspaceSnapshot* out, std::string* error)
	{
		if (error) error->clear();
		try
		{
			Require(out && !path.empty(), "Missing workspace path or destination");
			bool repaired = false;
			const int expected = FileVersion(path);
			try
			{
				*out = Decode(Read(path), repaired, expected);
				if (error && repaired) *error = "Recovered workspace with damaged panel entries";
			}
			catch (const OtherVersion&) { throw; }
			catch (const std::exception& primary)
			{
				const auto backup = Backup(path);
				if (!fs::exists(backup)) throw;
				*out = Decode(Read(backup), repaired, expected);
				if (error) *error = std::string("Recovered workspace from backup: ") + primary.what();
			}
			return true;
		}
		catch (const std::exception& ex)
		{
			if (error) *error = ex.what();
			return false;
		}
	}

	bool WorkspaceStore::Save(const fs::path& path, const WorkspaceSnapshot& snapshot, std::string* error)
	{
		if (error) error->clear();
		try
		{
			Require(!path.empty(), "Missing workspace path");
			if (FileVersion(path) == LegacyVersion) throw OtherVersion();
			const auto text = Encode(snapshot);
			bool repaired = false;
			const auto check = Decode(text, repaired);
			Require(!repaired && Encode(check) == text, "Workspace failed round-trip validation");

			const auto backup = Backup(path);
			const bool existed = fs::exists(path);
			const auto previous = existed ? Read(path) : std::string {};
			if (previous == text) return true;
			// If the primary disappeared the backup is the only record of
			// its format. Check it before recreating or rotating either file.
			if (fs::exists(backup)) Damaged(Read(backup));
			if (existed)
			{
				if (Damaged(previous))
				{
					// Never evict the last good backup with a damaged primary.
					auto preserved = path;
					preserved += ".invalid-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
					fs::copy_file(path, preserved);
				}
				else if (!Wui::WuiLayoutStore::SaveJson(backup, previous, error)) return false;
			}
			// SaveJson reads the same-directory temporary file back, compares
			// every byte with the validated v4, parses it, then atomically moves it.
			return Wui::WuiLayoutStore::SaveJson(path, text, error, !existed);
		}
		catch (const std::exception& ex)
		{
			if (error) *error = ex.what();
			return false;
		}
	}
}
