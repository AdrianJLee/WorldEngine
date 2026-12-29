#pragma once

#include "World/WUI/WuiLocalization.h"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace World::GameplayDraft
{
	inline const char* Text(const char* en, const char* zh)
	{
		return Wui::GetLanguage().rfind("zh", 0) == 0 ? zh : en;
	}

	// Keep missing, empty and unreadable files distinct. Never treat a read error as a new file.
	struct Baseline
	{
		bool Exists = false;
		std::string Bytes;

		bool Capture(const std::filesystem::path& path)
		{
			std::error_code ec;
			Exists = std::filesystem::exists(path, ec);
			Bytes.clear();
			if (ec || !Exists) return !ec;
			std::ifstream in(path, std::ios::binary);
			if (!in) return false;
			try { Bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
			catch (const std::exception&) { return false; }
			return !in.bad();
		}

		bool Matches(const std::filesystem::path& path, std::string& error, Baseline* observed = nullptr) const
		{
			Baseline buffer;
			auto& disk = observed ? *observed : buffer;
			if (!disk.Capture(path)) disk = {};
			else if (disk.Exists == Exists && disk.Bytes == Bytes) return true;
			error = Text("Disk changed or cannot be read. Draft kept. ", "磁盘版本已更改或无法读取，已保留草稿。 ") + path.u8string();
			return false;
		}

		std::string Pack(const std::string& edits) const
		{
			return std::string(Exists ? "1" : "0") + std::to_string(Bytes.size()) + "\n" + Bytes + edits;
		}

		bool Unpack(const std::string& data, std::string& edits, std::string& error)
		{
			const auto end = data.find('\n');
			size_t length = 0;
			if (end != std::string::npos && end > 1 && (data[0] == '0' || data[0] == '1'))
			{
				const auto parsed = std::from_chars(data.data() + 1, data.data() + end, length);
				if (parsed.ec == std::errc{} && parsed.ptr == data.data() + end && length <= data.size() - end - 1)
				{
					Exists = data[0] == '1';
					Bytes = data.substr(end + 1, length);
					edits = data.substr(end + 1 + length);
					return true;
				}
			}
			error = Text("Invalid draft snapshot.", "草稿快照损坏。");
			return false;
		}
	};
}
