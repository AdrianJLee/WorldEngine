#pragma once

#include "World/WUI/WuiLocalization.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>

namespace World::AssetDraftIO
{
	// Length prefixes allow arbitrary binary asset payloads and multiline source.
	inline std::string Pack(std::initializer_list<std::string_view> fields)
	{
		std::string result = "WED1";
		for (const auto field : fields)
		{
			result += std::to_string(field.size()) + '\n';
			result.append(field.data(), field.size());
		}
		return result;
	}

	inline bool Unpack(std::string_view bytes, std::initializer_list<std::string*> fields)
	{
		if (bytes.substr(0, 4) != "WED1") return false;
		bytes.remove_prefix(4);
		for (auto* field : fields)
		{
			const size_t end = bytes.find('\n');
			if (end == std::string_view::npos) return false;
			size_t size = 0;
			const auto parsed = std::from_chars(bytes.data(), bytes.data() + end, size);
			if (parsed.ec != std::errc() || parsed.ptr != bytes.data() + end) return false;
			bytes.remove_prefix(end + 1);
			if (bytes.size() < size) return false;
			field->assign(bytes.data(), size);
			bytes.remove_prefix(size);
		}
		return bytes.empty();
	}

	inline bool Read(const std::filesystem::path& file, std::string& bytes)
	{
		std::ifstream input(file, std::ios::binary | std::ios::ate);
		const std::streamoff size = input.tellg();
		if (size < 0) return false;
		input.seekg(0);
		std::string data(static_cast<size_t>(size), '\0');
		if (!input.read(data.data(), size) || input.peek() != std::char_traits<char>::eof() || input.bad())
			return false;
		bytes.swap(data);
		return true;
	}

	// Commit only a complete staged file. Never unlink the old file on failure.
	inline bool Write(const std::filesystem::path& target, std::string_view bytes,
		std::string& error, const std::string* baseline = nullptr, bool createOnly = false)
	{
		static std::atomic<uint64_t> serial { 0 };
		auto temporary = target;
		temporary += ".draft-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
			+ "-" + std::to_string(++serial);
		struct Cleanup
		{
			const std::filesystem::path& File;
			~Cleanup() { std::error_code ec; std::filesystem::remove(File, ec); }
		} cleanup { temporary };
		std::error_code ec;
		if (!target.parent_path().empty()) std::filesystem::create_directories(target.parent_path(), ec);
		if (ec) { error = ec.message(); return false; }
		std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
		stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		stream.close();
		std::string actual;
		if (!stream || !Read(temporary, actual) || std::string_view(actual) != bytes)
		{
			error = Wui::Tr("notice.draft.staged", "Cannot verify staged file") + " · " + target.u8string();
			return false;
		}
		if (baseline && (!Read(target, actual) || actual != *baseline))
		{
			error = Wui::Tr("notice.draft.conflict", "File changed on disk. Draft retained.") + " · " + target.u8string();
			return false;
		}
		if (createOnly)
			std::filesystem::create_hard_link(temporary, target, ec);
		else
			std::filesystem::rename(temporary, target, ec);
		if (ec) { error = target.u8string() + ": " + ec.message(); return false; }
		if (!Read(target, actual) || std::string_view(actual) != bytes)
		{
			error = Wui::Tr("notice.draft.verify", "Cannot verify saved file") + " · " + target.u8string();
			return false;
		}
		return true;
	}
}
