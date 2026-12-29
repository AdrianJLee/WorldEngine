#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/MaterialEditorPanel_DraftIO.h"
#include "World/Core/KeyCodes.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLocalization.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace World::WorkbenchDraft
{
	inline const char* Text(const char* en, const char* zh)
	{
		return Wui::GetLanguage().rfind("zh", 0) == 0 ? zh : en;
	}

	namespace fs = std::filesystem;

	inline bool Within(const fs::path& file, const fs::path& root, std::string& logical)
	{
		if (root.empty()) return false;
		std::error_code ec;
		const auto rel = fs::relative(file, root, ec);
		if (ec || rel.empty() || rel.is_absolute() || *rel.begin() == ".." || rel == ".") return false;
		logical = rel.generic_u8string();
		return true;
	}

	// The same file can arrive from the browser (logical), a picker (assets/...) or a file dialog.
	inline std::string Normalize(std::string path, const char* extension)
	{
		std::replace(path.begin(), path.end(), '\\', '/');
		if (path.empty() || path.find('\0') != std::string::npos) return {};
		if (path.rfind("assets/", 0) == 0) path.erase(0, 7);
		if (path.rfind("Engine/", 0) == 0) path[0] = 'e';
		if (path.rfind("engine/content/", 0) == 0) path.erase(7, 8);
		const auto p = fs::u8path(path);
		if (p.extension() != extension) return {};
		const bool engine = path.rfind("engine/", 0) == 0;
		const auto root = engine ? Paths::EngineContentRoot() : Paths::AssetRoot();
		const auto physical = p.is_absolute() ? p : root / fs::u8path(engine ? path.substr(7) : path);
		std::string logical;
		if (Within(physical, Paths::AssetRoot(), logical)) return logical;
		if (Within(physical, Paths::EngineContentRoot(), logical)) return "engine/" + logical;
		return {};
	}

	inline fs::path Physical(const std::string& key)
	{
		return key.rfind("engine/", 0) == 0 ? Paths::EngineContentRoot() / fs::u8path(key.substr(7))
			: Paths::AssetRoot() / fs::u8path(key);
	}

	inline bool HistoryKey(uint32_t key, bool ctrl, bool shift, bool alt, bool& redo)
	{
		if (!ctrl || alt || (key != KeyCodes::Z && key != KeyCodes::Y)) return false;
		redo = shift || key == KeyCodes::Y;
		return true;
	}

	// Disk keeps the exact external bytes. Saved is the editor's normalized representation,
	// so a CRLF file or an older asset with implicit defaults does not start out dirty.
	struct Document
	{
		std::string Disk, Saved, Current;
		std::vector<std::string> Undo, Redo;
		uint64_t Revision = 1;
		bool Exists = false;
		bool Dragging = false;

		bool Dirty() const { return Current != Saved || (!Exists && Saved.empty()); }
		void Open(std::string disk, std::string normalized)
		{
			Disk = std::move(disk);
			Exists = true;
			Saved = Current = std::move(normalized);
			Undo.clear();
			Redo.clear();
			Dragging = false;
			++Revision;
		}

		void Record(std::string next, bool dragging = false, bool history = true)
		{
			if (Current != next)
			{
				if (history && !Dragging)
				{
					if (Undo.size() >= 64) Undo.erase(Undo.begin());
					Undo.push_back(std::move(Current));
				}
				Current = std::move(next);
				Redo.clear();
				++Revision;
				Dragging = dragging;
			}
			if (!dragging) Dragging = false;
		}

		bool Step(bool redo)
		{
			auto& from = redo ? Redo : Undo;
			auto& to = redo ? Undo : Redo;
			if (from.empty()) return false;
			to.push_back(std::move(Current));
			Current = std::move(from.back());
			from.pop_back();
			Dragging = false;
			++Revision;
			return true;
		}

		bool Commit(const std::string& key, std::string& error)
		{
			std::string rel;
			const auto file = Physical(key);
			if (key.empty() || key.front() == '@' || !Within(file, Paths::AssetRoot(), rel) || key != rel)
			{
				error = Text("Choose a file in project assets.", "请选择项目资产目录内的文件。");
				return false;
			}
			if (!AssetDraftIO::Write(file, Current, error, Exists ? &Disk : nullptr, !Exists)) return false;
			Disk = Saved = Current;
			Exists = true;
			Dragging = false;
			++Revision;
			return true;
		}

		std::string Snapshot() const
		{
			return AssetDraftIO::Pack({ Exists ? "1" : "0", Disk, Saved, Current });
		}

		bool Restore(const std::string& bytes, std::string& error)
		{
			std::string exists;
			if (!AssetDraftIO::Unpack(bytes, { &exists, &Disk, &Saved, &Current })
				|| (exists != "0" && exists != "1") || (Current == Saved && (exists == "1" || !Saved.empty())))
			{
				error = Text("Invalid draft.", "草稿损坏。");
				return false;
			}
			Exists = exists == "1";
			++Revision;
			return true;
		}
	};

	// Callbacks resolve the key again. A user can save or switch another document while a
	// close request is pending. Never route a hidden document's save through the active panel.
	template<class Map, class Save, class Discard>
	void Collect(Map& docs, std::vector<EditorDraft>& out, Save save, Discard discard)
	{
		for (const auto& pair : docs)
		{
			const auto key = pair.first;
			const auto& doc = pair.second;
			if (!doc.Dirty()) continue;
			out.push_back({ key, key, doc.Revision,
				[key, save](std::string& error) { return save(key, error); },
				[key, discard]() { discard(key); },
				[key, &docs]() {
					auto it = docs.find(key);
					return it == docs.end() ? std::string{} : it->second.Snapshot();
				} });
		}
	}
}
