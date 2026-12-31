#pragma once

#include "WUI/Common/GameplayDraft.h"
#include "World/Core/Sha256.h"
#include "WUI/Panels/SoundEventEditorPanel_Drafts.h"
#include "WUI/Panels/TextureSettingsPanel.h"
#include "WUI/Panels/NetworkRulesEditor.h"
#include <cstring>
#include <sstream>

namespace World::Editor
{
	// Inspect only the portable snapshot. Opening a document or switching its
	// active view here would replace editing state before the user confirms.
	struct DraftComparison
	{
		std::string Status, DiskLine, DraftLine;
		bool Conflict = false;
		std::string DiskSummary, DraftSummary;
	};

	inline DraftComparison CompareRecovery(const std::string& key, const std::string& snapshot)
	{
		using WorkbenchDraft::Text;
		const auto invalid = [] {
			return DraftComparison { Text("Comparison unavailable. The copy is intact.", "无法比较版本，恢复副本仍保留。"), {}, {}, true };
		};
		if (key.empty() || snapshot.empty()) return invalid();
		if (key.front() == '@') return { Text("Unsaved asset. No file on disk.", "未命名资产，磁盘上尚无原件。") };
		const bool network = key == "network.protocol.json" || key == "network.services.json";
		const auto path = network ? Paths::ProjectFile(key) : WorkbenchDraft::Physical(key);
		std::string relative;
		if (network && !WorkbenchDraft::Within(path, Paths::ProjectDir(), relative)) return invalid();
		if (!network && !WorkbenchDraft::Within(path, Paths::AssetRoot(), relative) &&
			!WorkbenchDraft::Within(path, Paths::EngineContentRoot(), relative)) return invalid();
		const auto ext = path.extension().u8string();
		std::error_code ec;
		const bool exists = std::filesystem::is_regular_file(path, ec);
		if (ec && ec != std::errc::no_such_file_or_directory) return invalid();
		const auto status = [](bool changed) {
			return changed ? Text("Disk changed since editing began. Recovery keeps both.", "磁盘版本已变化。恢复后会保留双方内容。")
				: Text("The disk version still matches the original.", "磁盘版本与开始编辑时一致。");
		};
		if (snapshot.rfind("WorldEnginePrefabDraft1\n", 0) == 0)
		{
			const auto begin = snapshot.find('\n') + 1, end = snapshot.find('\n', begin);
			if (end == std::string::npos) return invalid();
			const bool changed = !exists || Level::LevelPackage::DiskVersion(path) != snapshot.substr(begin, end - begin);
			return { status(changed), {}, {}, changed };
		}
		if (exists && std::filesystem::file_size(path, ec) > 512ull * 1024 * 1024) return invalid();
		std::string base, draft, disk, error, aux;
		bool hadFile = true;
		bool changed = false;
		if (ext == ".wtex")
		{
			std::string original, source, buffer, view, present, payload;
			if (!AssetDraftIO::Unpack(snapshot, { &base, &draft, &original, &source, &buffer, &view, &present, &payload })) return invalid();
			auto file = LoadTextureAssetDocument(Paths::AssetRoot(), key);
			if (!file.Valid) return invalid();
			const auto diskSource = file.Settings.Source;
			file.Settings.Source.clear();
			disk = file.Settings.Serialize();
			changed = (present == "1") != file.Exists || (file.Exists && (disk != base || diskSource != original ||
				file.Payload.size() != payload.size() || (!payload.empty() && std::memcmp(file.Payload.data(), payload.data(), payload.size()))));
			disk += "\nSource: " + diskSource;
			draft += "\nSource: " + source;
		}
		else
		{
			if (exists && !AssetDraftIO::Read(path, disk)) return invalid();
			if (network)
			{
				if (!NetworkRulesEditor::ReadDraft(key, snapshot, hadFile, base, draft)) return invalid();
			}
			else if (ext == ".wmodel" || ext == ".wclip" || ext == ".wskeleton")
			{
				std::string header;
				if (!AssetDraftIO::Unpack(snapshot, {&header, &base, &draft, &aux})) return invalid();
				if (ext == ".wmodel")
				{
					if (base.size() == 64)
					{
						changed = !exists || Crypto::Sha256Hex(Crypto::Sha256(
							reinterpret_cast<const uint8_t*>(disk.data()), disk.size())) != base;
						return {status(changed), {}, {}, changed};
					}
					unsigned fields; bool renumbered;
					std::filesystem::file_time_type::duration::rep stamp;
					if (!(std::istringstream(header) >> fields >> renumbered >> stamp)) return invalid();
					changed = !exists || std::filesystem::last_write_time(path, ec).time_since_epoch().count() != stamp || ec;
					return { Text("Model timestamp check. ", "按模型修改时间比较。") + std::string(status(changed)), {}, {}, changed };
				}
			}
			else if (snapshot.rfind("WED1", 0) != 0)
			{
				GameplayDraft::Baseline baseline;
				if (!baseline.Unpack(snapshot, draft, error)) return invalid();
				hadFile = baseline.Exists;
				base = std::move(baseline.Bytes);
			}
			else if (ext == ".wsound" || ext == ".wphysmat" || ext == ".wseq" || ext == ".wcurve" || ext == ".wvfx")
			{
				WorkbenchDraft::Document doc;
				std::string inner;
				if (ext == ".wsound" && !AssetDraftIO::Unpack(snapshot, { &inner, &aux })) return invalid();
				if (!doc.Restore(ext == ".wsound" ? inner : snapshot, error)) return invalid();
				hadFile = doc.Exists;
				base = std::move(doc.Disk);
				draft = std::move(doc.Current);
			}
			else if (ext == ".wanimgraph")
			{
				std::string expression, detail;
				if (!AssetDraftIO::Unpack(snapshot, { &base, &draft, &aux, &expression, &detail })) return invalid();
			}
			else if (!AssetDraftIO::Unpack(snapshot, {&base, &draft})) return invalid();
			changed = exists != hadFile || (exists && base != disk);
		}

		DraftComparison result {status(changed), {}, {}, changed};
		if (!exists) result.DiskLine = Text("No source file", "没有源文件");
		if (disk.find('\0') != std::string::npos || draft.find('\0') != std::string::npos)
		{
			result.DiskLine = std::to_string(disk.size()) + " B";
			result.DraftLine = std::to_string(draft.size()) + " B";
			return result;
		}
		// A single line pair fits the compact dialog. Compare logical lines so
		// differences in CRLF and LF do not hide the edited field.
		size_t a = 0, b = 0;
		auto line = [](std::string_view text, size_t& offset) {
			if (offset >= text.size()) return std::string_view{};
			const auto end = text.find('\n', offset);
			auto part = text.substr(offset, end - offset);
			if (!part.empty() && part.back() == '\r') part.remove_suffix(1);
			offset = end == text.npos ? text.size() : end + 1;
			return part;
		};
		for (size_t number = 1; a < disk.size() || b < draft.size(); ++number)
		{
			auto lhs = line(disk, a), rhs = line(draft, b);
			if (lhs == rhs) continue;
			const auto prefix = std::to_string(number) + "  ";
			result.DiskLine = prefix + std::string(lhs.substr(0, 1024));
			result.DraftLine = prefix + std::string(rhs.substr(0, 1024));
			break;
		}
		return result;
	}
}
