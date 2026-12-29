#pragma once

#include "MaterialEditorPanel_DraftIO.h"
#include "WUI/Common/EditorPanel.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiLocalization.h"

#include <filesystem>
#include <map>
#include <memory>
#include <sstream>

namespace World
{
	// Terrain and foliage are shared renderer assets. Keep their editing state
	// independent of the selected entity, scene lifetime and renderer dirty bit.
	template<class Data>
	class WorldAssetDraft
	{
		using Path = std::filesystem::path;
		struct Document
		{
			Path File;
			std::shared_ptr<Data> Asset;
			std::string Baseline, Initial;
			uint64_t SavedRevision = 0;

			bool Dirty() const { return Asset->AuthoringRevision() != SavedRevision; }

			static std::string Encode(const Data& asset)
			{
				std::ostringstream stream(std::ios::binary | std::ios::out);
				return asset.WriteToStream(stream) ? stream.str() : std::string{};
			}

			static bool Decode(Data& asset, const std::string& bytes)
			{
				std::istringstream input(bytes, std::ios::binary | std::ios::in);
				return asset.ReadFromStream(input);
			}

			bool Commit(const Data& candidate, std::string& error)
			{
				const auto text = Encode(candidate);
				Data check;
				std::error_code ec;
				const auto resolved = std::filesystem::weakly_canonical(File, ec);
				if (ec || resolved != File || text.empty() || !Decode(check, text))
				{
					error = File.u8string();
					return false;
				}
				if (!AssetDraftIO::Write(File, text, error, Baseline.empty() ? nullptr : &Baseline, Baseline.empty()))
				{
					error = (Wui::GetLanguage().rfind("zh", 0) == 0 ? "写入失败，已保留修改。 " : "Write failed. Edits kept. ")
						+ File.u8string() + " · " + error;
					return false;
				}
				Baseline = text;
				Initial.clear();
				SavedRevision = candidate.AuthoringRevision();
				return true;
			}

			void Discard()
			{
				// Prefer a newer valid disk version. Never publish a partial decode.
				std::string bytes;
				if (AssetDraftIO::Read(File, bytes) && Decode(*Asset, bytes))
					Baseline = std::move(bytes);
				else if (!Decode(*Asset, Baseline.empty() ? Initial : Baseline))
					return;
				SavedRevision = Asset->AuthoringRevision();
			}
		};
		std::map<std::string, std::shared_ptr<Document>> m_Documents;

	public:
		bool Observe(const std::shared_ptr<Data>& asset, const Path& file)
		{
			if (!asset || file.empty()) return false;
			const auto relative = file.lexically_relative(Paths::AssetRoot());
			if (relative.empty() || *relative.begin() == ".." || relative.is_absolute()) return false;
			const auto key = relative.generic_u8string();
			auto& current = m_Documents[key];
			if (current && current->Asset == asset) return true;
			if (current && current->Dirty()) return false;
			auto doc = std::make_shared<Document>();
			doc->File = file;
			doc->Asset = asset;
			doc->SavedRevision = asset->AuthoringRevision();
			std::error_code ec;
			if (std::filesystem::exists(file, ec))
			{
				if (!AssetDraftIO::Read(file, doc->Baseline) || doc->Baseline.empty()) return false;
			}
			else
			{
				if (ec) return false;
				doc->Initial = Document::Encode(*asset);
				if (doc->Initial.empty()) return false;
			}
			current = std::move(doc);
			return true;
		}

		void Refresh(const std::shared_ptr<Data>& asset, const Path& file)
		{
			m_Documents.erase(file.lexically_relative(Paths::AssetRoot()).generic_u8string());
			Observe(asset, file);
		}

		bool Dirty(const std::shared_ptr<Data>& asset) const
		{
			for (const auto& pair : m_Documents)
				if (pair.second && pair.second->Asset == asset) return pair.second->Dirty();
			return false;
		}

		bool Save(const std::shared_ptr<Data>& asset, const Path& path, const Data& candidate, std::string& error)
		{
			if (!Observe(asset, path)) { error = path.u8string(); return false; }
			return m_Documents.at(path.lexically_relative(Paths::AssetRoot()).generic_u8string())->Commit(candidate, error);
		}

		void Collect(std::vector<EditorDraft>& out)
		{
			for (auto it = m_Documents.begin(); it != m_Documents.end();)
			{
				const auto doc = it->second;
				if (!doc || (!doc->Dirty() && doc->Asset.use_count() == 1))
				{
					it = m_Documents.erase(it);
					continue;
				}
				const auto& key = it->first;
				if (doc->Dirty())
				{
					out.push_back({key, key, doc->Asset->AuthoringRevision(),
						[doc](std::string& error) { return doc->Commit(*doc->Asset, error); },
						[doc] { doc->Discard(); },
						[doc] {
							const auto data = Document::Encode(*doc->Asset);
							return data.empty() ? std::string{} : AssetDraftIO::Pack({doc->Baseline, data});
						}});
				}
				++it;
			}
		}

		bool Restore(const std::shared_ptr<Data>& asset, const Path& file, const std::string& key,
			const std::string& bytes, std::string& error)
		{
			std::string baseline, current;
			if (!asset || file.empty() || key != file.lexically_relative(Paths::AssetRoot()).generic_u8string()
				|| Dirty(asset) || !AssetDraftIO::Unpack(bytes, {&baseline, &current})
				|| !Observe(asset, file) || !Document::Decode(*asset, current))
			{
				error = (Wui::GetLanguage().rfind("zh", 0) == 0 ? "无法恢复资产 " : "Cannot restore asset ") + key;
				return false;
			}
			m_Documents.at(key)->Baseline = std::move(baseline);
			asset->NoteAssetEdit();
			return true;
		}
	};
}
