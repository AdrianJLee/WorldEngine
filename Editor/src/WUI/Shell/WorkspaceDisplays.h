#pragma once

#include "WindowPlacement.h"
#include "World/WUI/WuiJson.h"

#include <cstdint>
#include <map>
#include <utility>

namespace World
{
	class Window;

	// Display memory belongs to one project session. Only normal rectangles,
	// never HWNDs, launch-time indices or the minimized sentinel, go to disk.
	class WorkspaceDisplays
	{
		using Memory = EditorShellDetail::WindowPlacement::Memory;
		using Position = EditorShellDetail::WindowPlacement::Position;
		using Desktop = EditorShellDetail::WindowPlacement::Desktop;
		using Json = Wui::JsonValue;

	public:
		enum class Mode { Capture, Recover, Restore };
		struct Target
		{
			std::string Key;
			Window* Native = nullptr;
			uint64_t Generation = 0;
		};

		static Wui::WuiRect FitToDesktop(Wui::WuiRect rect, float userScale);
		bool Sync(const std::vector<Target>& targets, Mode mode);

		const Memory* Find(const std::string& key) const
		{
			const auto it = m_Records.find(key);
			return it == m_Records.end() ? nullptr : &it->second;
		}

		void Remember(const std::string& key, Memory memory)
		{
			m_Records.insert_or_assign(key, std::move(memory));
		}

		std::string Serialize() const
		{
			Json windows;
			windows.type = Json::Type::Array;
			for (const auto& [key, entry] : m_Records)
			{
				Json item;
				item.type = Json::Type::Object;
				item.Object = {
					{ "key", Json::MakeString(key) },
					{ "screens", Json::MakeNumber(entry.HomeDisplayCount) },
					{ "home", WritePosition(entry.Home) },
					{ "current", WritePosition(entry.Current) },
					{ "user", entry.User ? WritePosition(*entry.User) : Json::Null() }
				};
				windows.Array.push_back(std::move(item));
			}
			Json root;
			root.type = Json::Type::Object;
			root.Object.emplace_back("version", Json::MakeNumber(1));
			root.Object.emplace_back("windows", std::move(windows));
			return root.Dump();
		}

		bool Deserialize(const std::string& text)
		{
			if (text.size() > 8u * 1024u * 1024u) return false;
			// The WUI reader is recursive. The v1 payload has at most four
			// containers (root, windows, record, position), even for long paths.
			int depth = 0;
			bool quoted = false;
			for (size_t i = 0; i < text.size(); ++i)
			{
				const char c = text[i];
				if (quoted && c == '\\') { ++i; continue; }
				if (c == '"') quoted = !quoted;
				else if (!quoted && (c == '{' || c == '[') && ++depth > 4) return false;
				else if (!quoted && (c == '}' || c == ']') && --depth < 0) return false;
			}
			if (quoted || depth) return false;
			std::string error;
			const auto root = Json::Parse(text, &error);
			const auto* version = root ? root->Find("version") : nullptr;
			const auto* windows = root ? root->Find("windows") : nullptr;
			if (!version || version->AsNumber() != 1 || !windows || windows->type != Json::Type::Array ||
				windows->Array.size() > 4096 || root->Object.size() != 2) return false;

			decltype(m_Records) records;
			for (const auto& item : windows->Array)
			{
				const auto* key = item.Find("key");
				const auto* count = item.Find("screens");
				const auto* user = item.Find("user");
				Memory entry;
				if (item.Object.size() != 5 || !key || key->String.empty() || key->String.size() > 32768 ||
					key->String.find('\0') != std::string::npos || !count || !Integer(*count, 1, 256) ||
					!ReadPosition(item.Find("home"), entry.Home) ||
					!ReadPosition(item.Find("current"), entry.Current) || !user) return false;
				if (user->type != Json::Type::Null && !ReadPosition(user, entry.User.emplace())) return false;
				entry.HomeDisplayCount = static_cast<unsigned>(count->Number);
				if (!records.emplace(key->String, std::move(entry)).second) return false;
			}
			m_Records.swap(records);
			m_Mounts.clear();
			return true;
		}

	private:
		static bool Integer(const Json& node, double low, double high)
		{
			return node.type == Json::Type::Number && node.Number >= low && node.Number <= high &&
				std::floor(node.Number) == node.Number;
		}

		static Json WritePosition(const Position& position)
		{
			Json node;
			node.type = Json::Type::Array;
			node.Array.push_back(Json::MakeString(position.Screen.Id));
			node.Array.push_back(Json::MakeNumber(position.Screen.Dpi));
			for (const auto& rect : { position.Screen.Work, position.Normal })
				for (float value : { rect.X, rect.Y, rect.W, rect.H })
					node.Array.push_back(Json::MakeNumber(value));
			node.Array.push_back(Json::MakeBool(position.Maximized));
			return node;
		}

		static bool ReadPosition(const Json* node, Position& position)
		{
			if (!node || node->type != Json::Type::Array || node->Array.size() != 11) return false;
			const auto& a = node->Array;
			if (a[0].type != Json::Type::String || a[0].String.size() > 2048 ||
				a[0].String.find('\0') != std::string::npos || !Integer(a[1], 48, 960) ||
				a[10].type != Json::Type::Bool) return false;
			position.Screen.Id = a[0].String;
			position.Screen.Dpi = static_cast<unsigned>(a[1].Number);
			position.Maximized = a[10].Bool;
			const auto rect = [&](size_t n, Wui::WuiRect& result) {
				if (!Integer(a[n], -1e6, 1e6) || !Integer(a[n + 1], -1e6, 1e6) ||
					!Integer(a[n + 2], 1, 65536) || !Integer(a[n + 3], 1, 65536)) return false;
				result = { static_cast<float>(a[n].Number), static_cast<float>(a[n + 1].Number),
					static_cast<float>(a[n + 2].Number), static_cast<float>(a[n + 3].Number) };
				return true;
			};
			return rect(2, position.Screen.Work) && rect(6, position.Normal);
		}

		struct Mount
		{
			void* Handle = nullptr;
			uint64_t Generation = 0;
			Desktop Screens;
			bool RestoreOnResume = false;
		};
		std::map<std::string, Memory> m_Records;
		std::map<std::string, Mount> m_Mounts;
	};
}
