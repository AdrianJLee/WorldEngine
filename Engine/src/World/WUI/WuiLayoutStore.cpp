#include "wldpch.h"
#include "World/WUI/WuiLayoutStore.h"
#include "World/WUI/WuiJson.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#ifdef _WIN32
#include <Windows.h>
#else
#include <sys/stat.h>
#endif

namespace World::Wui
{
	namespace
	{
		namespace fs = std::filesystem;

		bool Fail(std::string* error, std::string message)
		{
			if (error) *error = std::move(message);
			return false;
		}

		std::string ProjectIdentity(const fs::path& project)
		{
			if (project.empty()) return "unbound";
			// A manifest ID is copied with a project. A directory ID survives a
			// same-volume move but a separately copied project gets its own ID.
			std::ostringstream id;
			id << std::hex;
#ifdef _WIN32
			const HANDLE directory = CreateFileW(project.c_str(), FILE_READ_ATTRIBUTES,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS, nullptr);
			if (directory != INVALID_HANDLE_VALUE)
			{
				BY_HANDLE_FILE_INFORMATION info {};
				const bool valid = GetFileInformationByHandle(directory, &info) != 0;
				CloseHandle(directory);
				if (valid && (info.nFileIndexHigh || info.nFileIndexLow))
				{
					id << "dir-" << info.dwVolumeSerialNumber << '-' << info.nFileIndexHigh << '-' << info.nFileIndexLow
						<< '-' << info.ftCreationTime.dwHighDateTime << '-' << info.ftCreationTime.dwLowDateTime;
					return id.str();
				}
			}
#else
			struct stat info {};
			if (::stat(project.c_str(), &info) == 0)
			{
				id << "dir-" << info.st_dev << '-' << info.st_ino;
				return id.str();
			}
#endif
			std::error_code ec;
			const auto canonical = fs::weakly_canonical(project, ec);
			uint64_t hash = 14695981039346656037ull;
			for (unsigned char c : (ec ? project.lexically_normal() : canonical).generic_u8string())
				hash = (hash ^ c) * 1099511628211ull;
			id << "path-" << hash;
			return id.str();
		}

		fs::path PresetPath(const fs::path& directory, const std::string& name)
		{
			if (directory.empty() || name.empty() || name.size() > 96 || name.front() == ' ' || name.back() == ' ' || name.back() == '.' ||
				name.find_first_of("/\\:*?\"<>|") != std::string::npos ||
				std::any_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 32; })) return {};
			return directory / fs::u8path("preset-" + name + ".json");
		}
	}

	WorkspacePaths WuiLayoutStore::PathsFor(const fs::path& local, const fs::path& project, const fs::path& isolated)
	{
		if (!isolated.empty())
		{
			auto siblings = isolated;
			siblings += ".workspaces";
			return { isolated, siblings / "browser.json", siblings / "personal", {} };
		}
		auto base = local / "workspaces";
#ifdef _WIN32
		if (const auto* profile = _wgetenv(L"LOCALAPPDATA"); profile && *profile)
			base = fs::path(profile) / "WorldEngine" / "Editor" / "workspaces";
#endif
		const auto folder = base / "projects" / ProjectIdentity(project);
		return { folder / "layout.json", folder / "browser.json", base / "personal", local / "wui-layout.json" };
	}

	bool WuiLayoutStore::SaveJson(const fs::path& path, const std::string& text, std::string* error, bool createOnly)
	{
		try
		{
			std::string ignored;
			if (!error) error = &ignored;
			if (path.empty()) return Fail(error, "No workspace file selected");
			if (!path.parent_path().empty()) fs::create_directories(path.parent_path());
			static std::atomic_uint64_t sequence { 0 };
			auto temp = path;
			temp += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
				+ "-" + std::to_string(++sequence);
			struct TempFile
			{
				fs::path File;
				~TempFile() { if (!File.empty()) { std::error_code ec; fs::remove(File, ec); } }
			} cleanup { temp };
			{
				std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
				stream.write(text.data(), static_cast<std::streamsize>(text.size()));
				stream.close();
				if (!stream) return Fail(error, "Cannot write workspace: " + path.u8string());
			}
			{
				std::ifstream stream(temp, std::ios::binary);
				const std::string check((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
				if (stream.bad() || check != text || !JsonValue::Parse(check, error))
					return Fail(error, "Workspace did not pass read-back verification");
			}
#ifdef _WIN32
			const DWORD flags = MOVEFILE_WRITE_THROUGH | (createOnly ? 0 : MOVEFILE_REPLACE_EXISTING);
			if (!MoveFileExW(temp.c_str(), path.c_str(), flags))
				return Fail(error, "Could not publish workspace (Win32 " + std::to_string(GetLastError()) + ")");
			cleanup.File.clear();
#else
			if (createOnly) fs::create_hard_link(temp, path);
			else { fs::rename(temp, path); cleanup.File.clear(); }
#endif
			return true;
		}
		catch (const std::exception& ex) { return Fail(error, ex.what()); }
	}

	bool WuiLayoutStore::Save(const fs::path& path, const DockLayout& layout, std::string* error)
	{
		const auto text = layout.Serialize();
		DockLayout check;
		return DockLayout::Deserialize(text, &check, error) && SaveJson(path, text, error);
	}

	bool WuiLayoutStore::Load(const fs::path& path, const DockLayout& fallback, DockLayout* out, std::string* error)
	{
		if (!out) return Fail(error, "No workspace destination");
		*out = fallback;
		try
		{
			if (!fs::exists(path)) return true;
			std::ifstream stream(path, std::ios::binary);
			if (!stream) return Fail(error, "Cannot read workspace: " + path.u8string());
			const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
			if (stream.bad()) return Fail(error, "Incomplete workspace: " + path.u8string());
			return DockLayout::Deserialize(text, out, error);
		}
		catch (const std::exception& ex) { return Fail(error, ex.what()); }
	}

	std::vector<std::string> WuiLayoutStore::ListPresets(const fs::path& directory)
	{
		std::vector<std::string> names;
		std::error_code ec;
		for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
		{
			const auto& path = it->path();
			const auto stem = path.stem().u8string();
			if (!it->is_regular_file(ec) || it->is_symlink(ec) || stem.rfind("preset-", 0) != 0) continue;
			const auto name = stem.substr(7);
			if (PresetPath(directory, name) == path) names.push_back(name);
		}
		std::sort(names.begin(), names.end());
		return names;
	}

	bool WuiLayoutStore::SavePreset(const fs::path& directory, const std::string& name, const DockLayout& layout,
		bool update, std::string* error)
	{
		const auto path = PresetPath(directory, name);
		if (layout.FirstPanel().empty()) return Fail(error, "No docked panels to save.");
		if (path.empty()) return Fail(error, "Choose a valid workspace name (up to 96 UTF-8 bytes).");
		std::error_code ec;
		if (update && (!fs::is_regular_file(path, ec) || fs::is_symlink(path, ec)))
			return Fail(error, "The saved workspace no longer exists.");
		if (!update && fs::exists(path, ec)) return Fail(error, "A workspace with this name already exists.");
		DockLayout portable;
		portable.ApplyWorkspace(layout);
		std::vector<PanelId> panels;
		portable.AllPanels(&panels);
		for (const auto& id : panels)
			if (id.find(':') != std::string::npos || id.rfind("plugin.panel.", 0) == 0)
				return Fail(error, "Personal workspaces cannot reference project documents");
		// A personal preset owns neither project view IDs nor browser targets.
		for (const auto& id : panels)
			if (id.find('#') != std::string::npos) portable.RemoveTab(id);
		if (portable.FirstPanel().empty()) return Fail(error, "No portable panels to save.");
		auto clearGroupIds = [](auto&& self, DockNode& node) -> void {
			node.GroupId.clear();
			for (auto& child : node.Children) self(self, child);
		};
		clearGroupIds(clearGroupIds, portable.Root);
		const auto text = portable.Serialize();
		DockLayout check;
		return DockLayout::Deserialize(text, &check, error) && SaveJson(path, text, error, !update);
	}

	bool WuiLayoutStore::LoadPreset(const fs::path& directory, const std::string& name, DockLayout* out, std::string* error)
	{
		const auto path = PresetPath(directory, name);
		std::error_code ec;
		if (!out || path.empty() || !fs::is_regular_file(path, ec) || fs::is_symlink(path, ec))
			return Fail(error, "Cannot open this personal workspace.");
		DockLayout parsed;
		if (!Load(path, {}, &parsed, error) || parsed.FirstPanel().empty())
			return Fail(error, "The workspace is missing or invalid.");
		out->ApplyWorkspace(parsed);
		return true;
	}
}
