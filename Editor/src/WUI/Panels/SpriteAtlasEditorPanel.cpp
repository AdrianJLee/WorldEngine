#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/SpriteAssetSafety.h"
#include "WUI/Panels/MaterialEditorPanel_DraftIO.h"
#include "WUI/Panels/SpriteAtlasEditorPanel.h"
#include "World/Renderer/SpriteAnimation.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Common/ThemeAssetProtection.h"
#include "World/Core/UUID.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/Scene/Components.h"
#include "World/Core/Log.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/Core/StringPool.h"

#include <filesystem>
#include <algorithm>
#include <array>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#ifdef _WIN32
#include <Windows.h>
#endif
#include "World/Renderer/Texture/TextureData.h"

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

		struct SliceConflicts
		{
			std::unordered_set<size_t> Rows;
			std::string Reason;
		};

		SliceConflicts CheckSliceNames(const TextureAtlas& atlas)
		{
			SliceConflicts result;
			std::unordered_map<std::string, size_t> names;
			for (size_t i = 0; i < atlas.GetSubTextureCount(); ++i)
			{
				const auto& name = atlas.GetSubTexture(i)->Name;
				if (name.find_first_not_of(" \t\r\n") == std::string::npos)
				{
					result.Rows.insert(i);
					result.Reason = SpriteFiles::Text("切片名称不能为空", "A slice name is empty");
					continue;
				}
				const auto [it, inserted] = names.emplace(name, i);
				if (inserted) continue;
				result.Rows.insert(i);
				result.Rows.insert(it->second);
				result.Reason = SpriteFiles::Text("切片重名 ", "Duplicate slice name ") + name
					+ " (#" + std::to_string(it->second + 1) + ", #" + std::to_string(i + 1) + ")";
			}
			return result;
		}

		std::string AtlasLocked()
		{
			return Wui::Tr("asset.atlas.locked", "This theme atlas is read-only. Copy the theme to the project first.");
		}

		std::string AtlasChanged()
		{
			return Wui::Tr("asset.atlas.changed", "The atlas was moved or changed on disk. Reload it before continuing.");
		}

		std::string AtlasWriteError()
		{
			return Wui::Tr("asset.atlas.write_error", "Cannot write or verify the asset.");
		}

		std::function<std::string()> AtlasFailure(const std::exception& error, std::string path = {})
		{
			// Native filesystem errors are not necessarily UTF-8 on Windows.
			if (const auto* system = dynamic_cast<const std::system_error*>(&error))
				return [path, code = std::to_string(system->code().value())] {
					return Wui::TrFormat("panel.atlas.file_error", "File operation failed (error {code}) · {path}",
						{{"code", code}, {"path", path}});
				};
			return [path, reason = std::string(error.what())] {
				return path.empty() ? reason : reason + " · " + path;
			};
		}

		using SpriteFiles::ReadSource;
		using SpriteFiles::Unchanged;
		using AtlasStage = SpriteFiles::Stage;

		std::string AtlasLogicalPath(const fs::path& file)
		{
			for (const auto* root : { &Paths::AssetRoot(), &Paths::EngineContentRoot() })
			{
				if (root->empty()) continue;
				std::error_code ec;
				const auto relative = fs::relative(file, *root, ec);
				if (ec || relative.empty() || relative.has_root_path() || *relative.begin() == "..") continue;
				return (root == &Paths::EngineContentRoot() ? "engine/" : "") + relative.generic_u8string();
			}
			return {};
		}
	}

	SpriteAtlasEditorPanel::SpriteAtlasEditorPanel(std::string logicalPath)
		: m_LogicalPath(std::move(logicalPath))
	{
		std::replace(m_LogicalPath.begin(), m_LogicalPath.end(), '\\', '/');
		m_PanelId = "atlas:" + m_LogicalPath;
		Reload();
	}

	const char* SpriteAtlasEditorPanel::Title() const
	{
		const auto generation = Wui::LocalizationGeneration();
		if (m_PanelTitle.empty() || m_TitleGeneration != generation)
		{
			m_PanelTitle = Wui::Tr("panel.atlas_prefix", "Atlas: ") + fs::u8path(m_LogicalPath).filename().generic_u8string();
			m_TitleGeneration = generation;
		}
		return m_PanelTitle.c_str();
	}

	std::filesystem::path SpriteAtlasEditorPanel::ResolvePhysicalPath() const
	{
		const auto p = std::filesystem::u8path(m_LogicalPath);
		if (p.is_absolute()) return p;
		auto logical = Editor::AssetSearch::LogicalPath(m_LogicalPath);
		const auto lower = Editor::AssetSearch::Lower(logical);
		if (lower.rfind("engine/content/", 0) == 0) logical = "engine/" + logical.substr(15);
		else if (lower.rfind("engine/", 0) == 0) logical.replace(0, 7, "engine/");
		else if (lower.rfind("assets/", 0) == 0) logical.erase(0, 7);
		return Editor::AssetSearch::DiskPath(logical);
	}

	void SpriteAtlasEditorPanel::EnsureTextureLoaded()
	{
		const std::string texPath = m_Atlas ? m_Atlas->GetTexturePath() : std::string();
		if (texPath == m_LoadedTexturePath && m_UiTextureId != 0)
			return;
		m_GpuTexture.reset();
		m_UiTextureId = 0;
		m_LoadedTexturePath.clear();
		if (texPath.empty())
			return;

		std::string logical = texPath;
		if (logical.rfind("assets/", 0) == 0 || logical.rfind("assets\\", 0) == 0)
			logical = logical.substr(7);

		PathId pid = StringPool::Get().InternPath(logical);
		auto gpu = TextureLibrary::Get().Get(pid, true);
		if (gpu)
		{
			m_GpuTexture = gpu;
			m_LoadedTexturePath = texPath;
			m_UiTextureId = Wui::WuiTextureRegistry::Get().Register(gpu);
		}
	}

	bool SpriteAtlasEditorPanel::Reload(std::string* message)
	{
		try
		{
			const auto path = ResolvePhysicalPath();
			const auto file = fs::canonical(path);
			const auto stamp = fs::last_write_time(file);
			auto source = ReadSource(file);
			auto atlas = std::make_shared<TextureAtlas>();
			if (!atlas->DeserializeYaml(source) || fs::last_write_time(file) != stamp)
				throw std::runtime_error(Wui::Tr("asset.open.failed", "Cannot open asset"));
			const bool protectedAsset = Editor::IsProtectedThemeAsset(path) || Editor::IsProtectedThemeAsset(file)
				|| AtlasLogicalPath(file).empty() || Editor::AssetSearch::Lower(file.extension().u8string()) != ".watlas";
			m_OriginalFile = file;
			m_OriginalWriteTime = stamp;
			m_OriginalBytes = std::move(source);
			m_OriginallyProtected = protectedAsset;
			m_Atlas = std::move(atlas);
		}
		catch (const std::exception& error)
		{
			m_StatusFeedback = AtlasFailure(error, m_LogicalPath);
			if (message) *message = m_StatusFeedback();
			return false;
		}
		ResetAfterLoad();
		m_Dirty = false;
		m_StatusFeedback = [count = m_Atlas->GetSubTextureCount()] {
			return Wui::TrPlural("panel.atlas.loaded", "Slices loaded: {count}", count);
		};
		if (message) *message = m_StatusFeedback();
		return true;
	}

	bool SpriteAtlasEditorPanel::SelectSprite(const std::string& name)
	{
		if (!m_Atlas) return false;
		const auto& items = m_Atlas->GetAllSubTextures();
		auto it = std::find_if(items.begin(), items.end(), [&](const auto& sprite) { return sprite.Name == name; });
		if (it == items.end()) return false;
		const int index = static_cast<int>(it - items.begin());
		if (index != m_SelectedIndex)
		{
			CommitToSelected();
			m_SelectedIndex = index;
			SyncFromSelected();
		}
		m_ListScrollY = index * 28.0f;
		return true;
	}

	bool SpriteAtlasEditorPanel::ReadOnly() const
	{
		if (m_OriginallyProtected || !m_Atlas || m_OriginalFile.empty()) return true;
		const auto path = ResolvePhysicalPath();
		std::error_code ec;
		return fs::canonical(path, ec) != m_OriginalFile || ec || Editor::IsProtectedThemeAsset(path);
	}

	void SpriteAtlasEditorPanel::ResetAfterLoad()
	{
		m_AssetHistory.Clear();

		m_EditTexturePath = m_Atlas->GetTexturePath();
		m_EditAtlasW = m_Atlas->GetWidth();
		m_EditAtlasH = m_Atlas->GetHeight();
		m_SelectedIndex = m_Atlas->GetSubTextureCount() > 0 ? 0 : -1;
		SyncFromSelected();
		m_PendingUse = PendingUse::None;
	}

	void SpriteAtlasEditorPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		if (!m_Dirty || !m_Atlas) return;
		out.push_back({m_LogicalPath, m_LogicalPath, m_Revision,
			[this](std::string& message) { return Save(&message); },
			[this] { Reload(); },
			[this] { return AssetDraftIO::Pack({m_OriginalBytes, m_Atlas->SerializeYaml()}); }});
	}

	bool SpriteAtlasEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		std::string baseline, draft;
		auto candidate = std::make_shared<TextureAtlas>();
		if (key != m_LogicalPath || m_Dirty || !m_Atlas || ReadOnly()
			|| !AssetDraftIO::Unpack(bytes, {&baseline, &draft}) || baseline.empty()
			|| !candidate->DeserializeYaml(draft))
		{
			error = SpriteFiles::Text("无法恢复草稿 ", "Cannot restore draft ") + key;
			return false;
		}
		const bool conflict = m_OriginalBytes != baseline;
		m_OriginalBytes = std::move(baseline);
		m_Atlas = std::move(candidate);
		ResetAfterLoad();
		MarkEdited();
		m_StatusFeedback = [conflict] { return conflict ? SpriteFiles::Changed() : SpriteFiles::Text("已恢复草稿", "Draft restored"); };
		return true;
	}

	bool SpriteAtlasEditorPanel::Save(std::string* message)
	{
		try
		{
			const auto path = ResolvePhysicalPath();
			if (AtlasLogicalPath(m_OriginalFile).empty() ||
				!Unchanged(path, m_OriginalFile, m_OriginalWriteTime, m_OriginalBytes))
				throw std::runtime_error(AtlasChanged());
			if (ReadOnly()) throw std::runtime_error(AtlasLocked());
			CommitToSelected();
			const auto conflicts = CheckSliceNames(*m_Atlas);
			if (!conflicts.Rows.empty()) throw std::runtime_error(conflicts.Reason);
			m_Atlas->SetTexturePath(m_EditTexturePath);
			m_Atlas->SetDimensions(static_cast<uint32_t>(std::max<int64_t>(1, m_EditAtlasW)),
				static_cast<uint32_t>(std::max<int64_t>(1, m_EditAtlasH)));
			const auto bytes = m_Atlas->SerializeYaml();
			AtlasStage stage(m_OriginalFile.parent_path());
			stage.Write<TextureAtlas>(bytes);
			if (!Unchanged(path, m_OriginalFile, m_OriginalWriteTime, m_OriginalBytes))
				throw std::runtime_error(AtlasChanged());
			if (ReadOnly()) throw std::runtime_error(AtlasLocked());
			stage.Replace(m_OriginalFile, m_OriginalBytes, bytes);
			m_OriginalWriteTime = fs::last_write_time(m_OriginalFile);
			m_OriginalBytes = bytes;
		}
		catch (const std::exception& error)
		{
			m_StatusFeedback = AtlasFailure(error, m_LogicalPath);
			if (message) *message = m_StatusFeedback();
			return false;
		}
		TextureAtlas::ClearCache();
		Editor::AssetSearch::Invalidate();
		m_Dirty = false;
		m_StatusFeedback = [path = m_LogicalPath] {
			return Wui::TrFormat("panel.atlas.saved", "Atlas saved: {path}", {{"path", path}});
		};
		if (message) *message = m_StatusFeedback();
		return true;
	}

	void SpriteAtlasEditorPanel::SyncFromSelected()
	{
		if (!m_Atlas || m_SelectedIndex < 0 || m_SelectedIndex >= static_cast<int>(m_Atlas->GetSubTextureCount()))
		{
			m_EditName.clear();
			m_EditRectX = m_EditRectY = 0.0f;
			m_EditRectW = m_EditRectH = 32.0f;
			m_EditPivotX = m_EditPivotY = 0.5f;
			m_EditBorderL = m_EditBorderR = m_EditBorderT = m_EditBorderB = 0.0f;
			return;
		}

		const SubTexture2D* sub = m_Atlas->GetSubTexture(static_cast<size_t>(m_SelectedIndex));
		if (!sub) return;

		m_EditName = sub->Name;
		m_EditRectX = sub->PixelRect.x;
		m_EditRectY = sub->PixelRect.y;
		m_EditRectW = sub->PixelRect.z;
		m_EditRectH = sub->PixelRect.w;
		m_EditPivotX = sub->Pivot.x;
		m_EditPivotY = sub->Pivot.y;
		m_EditBorderL = sub->Border.x;
		m_EditBorderR = sub->Border.y;
		m_EditBorderT = sub->Border.z;
		m_EditBorderB = sub->Border.w;
	}

	void SpriteAtlasEditorPanel::CommitToSelected()
	{
		if (ReadOnly()) return;
		if (!m_Atlas || m_SelectedIndex < 0 || m_SelectedIndex >= static_cast<int>(m_Atlas->GetSubTextureCount()))
			return;

		std::vector<SubTexture2D> list = m_Atlas->GetAllSubTextures();
		if (static_cast<size_t>(m_SelectedIndex) >= list.size())
			return;

		const uint32_t atlasW = m_Atlas->GetWidth();
		const uint32_t atlasH = m_Atlas->GetHeight();
		list[static_cast<size_t>(m_SelectedIndex)] = SubTexture2D(
			m_EditName,
			{ m_EditRectX, m_EditRectY, m_EditRectW, m_EditRectH },
			atlasW,
			atlasH,
			{ m_EditPivotX, m_EditPivotY },
			{ m_EditBorderL, m_EditBorderR, m_EditBorderT, m_EditBorderB }
		);

		auto rebuilt = std::make_shared<TextureAtlas>(m_Atlas->GetTexturePath(), atlasW, atlasH);
		for (const auto& s : list)
			rebuilt->AddSubTexture(s);
		m_Atlas = std::move(rebuilt);
	}

	void SpriteAtlasEditorPanel::AddSprite(const std::string& name, const glm::vec4& pixelRect,
		const glm::vec2& pivot, const glm::vec4& border)
	{
		if (ReadOnly()) return;

		CommitToSelected();
		const uint32_t atlasW = m_Atlas->GetWidth();
		const uint32_t atlasH = m_Atlas->GetHeight();
		std::string unique = name;
		for (size_t n = 0; unique.empty() || m_Atlas->FindSubTexture(unique); ++n)
			unique = "sprite_" + std::to_string(n);
		SubTexture2D sub(unique, pixelRect, atlasW, atlasH, pivot, border);
		m_Atlas->AddSubTexture(sub);
		m_SelectedIndex = static_cast<int>(m_Atlas->GetSubTextureCount()) - 1;
		SyncFromSelected();
		MarkEdited();
		m_StatusFeedback = [name = unique] {
			return Wui::TrFormat("panel.atlas.added", "Added slice: {name}", {{"name", name}});
		};
	}

	bool SpriteAtlasEditorPanel::DeleteSprite(size_t index)
	{
		if (ReadOnly()) return false;
		if (!m_Atlas || index >= m_Atlas->GetSubTextureCount())
			return false;

		std::vector<SubTexture2D> list = m_Atlas->GetAllSubTextures();
		std::string delName = list[index].Name;
		list.erase(list.begin() + static_cast<std::ptrdiff_t>(index));

		const uint32_t atlasW = m_Atlas->GetWidth();
		const uint32_t atlasH = m_Atlas->GetHeight();
		auto rebuilt = std::make_shared<TextureAtlas>(m_Atlas->GetTexturePath(), atlasW, atlasH);
		for (const auto& s : list)
			rebuilt->AddSubTexture(s);
		m_Atlas = std::move(rebuilt);

		if (m_Atlas->GetSubTextureCount() == 0)
			m_SelectedIndex = -1;
		else if (m_SelectedIndex >= static_cast<int>(m_Atlas->GetSubTextureCount()))
			m_SelectedIndex = static_cast<int>(m_Atlas->GetSubTextureCount()) - 1;

		SyncFromSelected();
		MarkEdited();
		m_StatusFeedback = [delName] {
			return Wui::TrFormat("panel.atlas.deleted", "Deleted slice: {name}", {{"name", delName}});
		};
		return true;
	}

	void SpriteAtlasEditorPanel::AutoGridSlice(float cellW, float cellH)
	{
		if (ReadOnly()) return;
		if (cellW <= 0.0f || cellH <= 0.0f) return;

		const uint32_t atlasW = m_Atlas->GetWidth();
		const uint32_t atlasH = m_Atlas->GetHeight();
		const int cols = static_cast<int>(atlasW / cellW);
		const int rows = static_cast<int>(atlasH / cellH);
		if (cols <= 0 || rows <= 0)
		{
			m_StatusFeedback = [] { return Wui::Tr("panel.atlas.grid_empty", "The cell is larger than the atlas."); };
			return;
		}

		auto rebuilt = std::make_shared<TextureAtlas>(m_Atlas->GetTexturePath(), atlasW, atlasH);
		int count = 0;
		for (int r = 0; r < rows; ++r)
		{
			for (int c = 0; c < cols; ++c)
			{
				std::string name = "slice_" + std::to_string(count++);
				glm::vec4 rect { static_cast<float>(c) * cellW, static_cast<float>(r) * cellH, cellW, cellH };
				rebuilt->AddSubTexture(SubTexture2D(name, rect, atlasW, atlasH, { 0.5f, 0.5f }));
			}
		}
		m_Atlas = std::move(rebuilt);
		m_SelectedIndex = m_Atlas->GetSubTextureCount() > 0 ? 0 : -1;
		SyncFromSelected();
		MarkEdited();
		m_StatusFeedback = [count] {
			return Wui::TrPlural("panel.atlas.grid_done", "Grid slices created: {count}", count);
		};
	}

	void SpriteAtlasEditorPanel::AutoAlphaSlice(float alphaThreshold)
	{
		if (ReadOnly()) return;
		std::string texPath = m_EditTexturePath.empty() ? (m_Atlas ? m_Atlas->GetTexturePath() : "") : m_EditTexturePath;
		if (texPath.empty())
		{
			m_StatusFeedback = [] { return Wui::Tr("panel.atlas.need_texture", "Choose a source texture before slicing by alpha."); };
			return;
		}

		std::filesystem::path texPhys;
		{
			std::filesystem::path p(texPath);
			if (texPath.rfind("engine/", 0) == 0)
				texPhys = Paths::EngineContentRoot() / std::filesystem::u8path(texPath.substr(7));
			else if (std::filesystem::exists(p))
				texPhys = std::filesystem::absolute(p);
			else if (std::filesystem::exists(Paths::ProjectDir() / p))
				texPhys = std::filesystem::absolute(Paths::ProjectDir() / p);
			else if (std::filesystem::exists(Paths::AssetRoot() / p))
				texPhys = std::filesystem::absolute(Paths::AssetRoot() / p);
			else if (texPath.rfind("assets/", 0) == 0 || texPath.rfind("assets\\", 0) == 0)
			{
				std::filesystem::path stripped = Paths::AssetRoot() / texPath.substr(7);
				if (std::filesystem::exists(stripped))
					texPhys = std::filesystem::absolute(stripped);
			}
			if (texPhys.empty())
			{
				const auto atlasPhys = ResolvePhysicalPath();
				if (!atlasPhys.empty() && std::filesystem::exists(atlasPhys.parent_path() / p))
					texPhys = std::filesystem::absolute(atlasPhys.parent_path() / p);
			}
		}

		if (texPhys.empty() || !std::filesystem::exists(texPhys))
		{
			m_StatusFeedback = [texPath] {
				return Wui::TrFormat("panel.atlas.missing_texture", "Texture file not found: {path}", {{"path", texPath}});
			};
			return;
		}

		TextureData texData = LoadTextureData(texPhys.string(), false);
		if (!texData.Valid || texData.Pixels.empty() || texData.Width == 0 || texData.Height == 0)
		{
			m_StatusFeedback = [file = texPhys.filename().u8string()] {
				return Wui::TrFormat("panel.atlas.decode_error", "Cannot decode texture: {file}", {{"file", file}});
			};
			return;
		}

		const int width = static_cast<int>(texData.Width);
		const int height = static_cast<int>(texData.Height);
		const uint8_t* pixels = texData.Pixels.data();

		const uint8_t minAlpha = static_cast<uint8_t>(std::clamp(alphaThreshold, 0.0f, 1.0f) * 255.0f);
		std::vector<uint8_t> visited(static_cast<size_t>(width) * height, 0);

		struct SliceBox
		{
			int minX = 0;
			int minY = 0;
			int maxX = 0;
			int maxY = 0;
		};
		std::vector<SliceBox> boxes;

		const int dx[8] = { -1,  0,  1, -1, 1, -1, 0, 1 };
		const int dy[8] = { -1, -1, -1,  0, 0,  1, 1, 1 };

		std::vector<std::pair<int, int>> queue;
		queue.reserve(4096);

		for (int y = 0; y < height; ++y)
		{
			for (int x = 0; x < width; ++x)
			{
				const size_t idx = static_cast<size_t>(y) * width + x;
				if (visited[idx]) continue;
				visited[idx] = 1;

				if (pixels[idx * 4 + 3] <= minAlpha) continue;

				SliceBox box { x, y, x, y };
				queue.clear();
				queue.push_back({ x, y });

				size_t head = 0;
				while (head < queue.size())
				{
					const auto [cx, cy] = queue[head++];
					box.minX = std::min(box.minX, cx);
					box.maxX = std::max(box.maxX, cx);
					box.minY = std::min(box.minY, cy);
					box.maxY = std::max(box.maxY, cy);

					for (int dir = 0; dir < 8; ++dir)
					{
						const int nx = cx + dx[dir];
						const int ny = cy + dy[dir];
						if (nx >= 0 && nx < width && ny >= 0 && ny < height)
						{
							const size_t nIdx = static_cast<size_t>(ny) * width + nx;
							if (!visited[nIdx])
							{
								visited[nIdx] = 1;
								if (pixels[nIdx * 4 + 3] > minAlpha)
								{
									queue.push_back({ nx, ny });
								}
							}
						}
					}
				}

				const int bw = box.maxX - box.minX + 1;
				const int bh = box.maxY - box.minY + 1;
				if (bw >= 4 && bh >= 4)
				{
					boxes.push_back(box);
				}
			}
		}


		if (boxes.empty())
		{
			m_StatusFeedback = [alphaThreshold] {
				std::ostringstream value;
				value << alphaThreshold;
				return Wui::TrFormat("panel.atlas.alpha_empty", "No regions of at least 4 x 4 px exceed the alpha threshold ({value}).",
					{{"value", value.str()}});
			};
			return;
		}

		std::sort(boxes.begin(), boxes.end(), [](const SliceBox& a, const SliceBox& b) {
			if (std::abs(a.minY - b.minY) > 8)
				return a.minY < b.minY;
			return a.minX < b.minX;
		});

		const uint32_t atlasW = static_cast<uint32_t>(width);
		const uint32_t atlasH = static_cast<uint32_t>(height);
		m_EditAtlasW = atlasW;
		m_EditAtlasH = atlasH;

		auto rebuilt = std::make_shared<TextureAtlas>(m_EditTexturePath, atlasW, atlasH);
		int count = 0;
		for (const auto& b : boxes)
		{
			std::string name = "slice_" + std::to_string(count++);
			const float sx = static_cast<float>(b.minX);
			const float sy = static_cast<float>(b.minY);
			const float sw = static_cast<float>(b.maxX - b.minX + 1);
			const float sh = static_cast<float>(b.maxY - b.minY + 1);
			glm::vec4 rect { sx, sy, sw, sh };
			rebuilt->AddSubTexture(SubTexture2D(name, rect, atlasW, atlasH, { 0.5f, 0.5f }));
		}

		m_Atlas = std::move(rebuilt);
		m_SelectedIndex = m_Atlas->GetSubTextureCount() > 0 ? 0 : -1;
		SyncFromSelected();
		MarkEdited();
		m_StatusFeedback = [count] {
			return Wui::TrPlural("panel.atlas.alpha_done", "Alpha slices created: {count}", count);
		};
	}

	void SpriteAtlasEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (m_Atlas && m_ViewRevision != m_Revision)
		{
			m_ViewRevision = m_Revision;
			if (m_SelectedIndex >= static_cast<int>(m_Atlas->GetSubTextureCount()))
				m_SelectedIndex = static_cast<int>(m_Atlas->GetSubTextureCount()) - 1;
			SyncFromSelected();
		}
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		if (m_Atlas)
			m_EditTexturePath = m_Atlas->GetTexturePath();
		EnsureTextureLoaded();

		using Wui::WuiRect;
		const bool readOnly = ReadOnly();
		const auto conflicts = m_Atlas ? CheckSliceNames(*m_Atlas) : SliceConflicts{};
		PendingUse confirmed = PendingUse::None;
		if (m_PendingUse != PendingUse::None)
		{
			const auto choice = SpriteFiles::ChooseVersion(ctx, rect, theme, "atlas.version",
				(m_PendingUse == PendingUse::Place ? SpriteFiles::Text("放置精灵", "Place sprite")
				: SpriteFiles::Text("生成动画", "Create animation")) + " · " + m_LogicalPath);
			if (choice == SpriteFiles::Choice::None) return;
			confirmed = m_PendingUse;
			m_PendingUse = PendingUse::None;
			if (choice == SpriteFiles::Choice::Cancel || !conflicts.Rows.empty()) return;
			if (choice == SpriteFiles::Choice::Save && !Save()) { host.Notify(m_StatusFeedback()); return; }
		}
		const bool canPlace = conflicts.Rows.empty() && m_Atlas && m_SelectedIndex >= 0 && !m_EditName.empty() && !host.IsReadOnlyMode();
		const auto lockedTip = m_OriginallyProtected ? AtlasLocked() : AtlasChanged();
		const auto placeText = Wui::Tr("asset.atlas.place", "Place in Current Scene");
		const auto saveText = readOnly ? Wui::Tr("asset.atlas.read_only", "Read-only")
			: Wui::Tr("asset.atlas.save", "Save Atlas") + (m_Dirty ? " *" : "");
		const auto title = Wui::Tr("panel.atlas.editor", "2D Atlas Editor");
		const auto textureLabel = Wui::TrLabel("panel.atlas.source_texture", "Source texture");
		const auto sizeLabel = Wui::TrLabel("panel.atlas.size", "Size (px)");
		const auto gridLabel = Wui::TrLabel("panel.atlas.cell", "Cell size (px)");
		const auto thresholdLabel = Wui::TrLabel("panel.atlas.threshold", "Alpha threshold");
		const auto gridText = Wui::Tr("panel.atlas.grid", "Slice by Grid");
		const auto alphaText = Wui::Tr("panel.atlas.alpha", "Slice by Alpha");
		const auto addText = Wui::Tr("panel.atlas.add", "Add Slice");
		const auto deleteText = Wui::Tr("panel.atlas.delete", "Delete Slice");
		const auto nameLabel = Wui::TrLabel("panel.atlas.name", "Name");
		const auto rectLabel = Wui::TrLabel("panel.atlas.rect", "X/Y/W/H (px)");
		const auto pivotLabel = Wui::TrLabel("asset.atlas.pivot", "Pivot");
		const auto borderLabel = Wui::TrLabel("panel.atlas.border", "9-slice L/R/T/B (px)");
		struct Preset
		{
			const char* Id;
			std::string Label;
			float X, Y;
		};
		const std::array<Preset, 6> presets {{
			{ "atlas.btn.pivot_topleft", Wui::Tr("panel.atlas.top_left", "Top Left"), 0, 1 },
			{ "atlas.btn.pivot_center", Wui::Tr("panel.atlas.center", "Center"), 0.5f, 0.5f },
			{ "atlas.btn.pivot_topright", Wui::Tr("panel.atlas.top_right", "Top Right"), 1, 1 },
			{ "atlas.btn.pivot_bottomleft", Wui::Tr("panel.atlas.bottom_left", "Bottom Left"), 0, 0 },
			{ "atlas.btn.pivot_bottom", Wui::Tr("panel.atlas.bottom", "Bottom Center"), 0.5f, 0 },
			{ "atlas.btn.pivot_bottomright", Wui::Tr("panel.atlas.bottom_right", "Bottom Right"), 1, 0 }
		}};

		const float pad = theme.Pad, gap = theme.PadSmall, height = theme.ControlHeight;
		const float step = height + gap, scrollWidth = pad + gap;
		if (rect.W <= 6 * pad + scrollWidth || rect.H <= 2 * gap) return;
		const auto width = [&](const std::string& text, float size) {
			return std::ceil(ctx.MeasureTextWidth(text, size) / gap) * gap;
		};
		const auto buttonWidth = [&](const std::string& text) { return width(text, theme.FontSizeTitle) + 2 * pad; };
		const auto labelWidth = [&](const Wui::LocalizedLabel& label) { return width(label.Text, theme.FontSizeSmall); };
		const float setupLabelW = std::max(labelWidth(textureLabel), labelWidth(sizeLabel));
		const float autoLabelW = std::max(labelWidth(gridLabel), labelWidth(thresholdLabel));
		const float propertyLabelW = std::max({labelWidth(nameLabel), labelWidth(rectLabel), labelWidth(pivotLabel), labelWidth(borderLabel)});
		const float placeW = buttonWidth(placeText), saveW = buttonWidth(saveText);
		const float titleW = width(title, theme.FontSizeTitle);
		const float sliceButtonW = std::max(buttonWidth(gridText), buttonWidth(alphaText));
		const float editW = std::max(buttonWidth(addText), buttonWidth(deleteText));
		float presetW = 0;
		for (const auto& preset : presets) presetW = std::max(presetW, buttonWidth(preset.Label));

		// Calculate all rows before routing input. Reflow once with a scrollbar gutter
		// if the measured page is too tall, so drawing, hit targets and scrolling agree.
		struct FieldRow
		{
			WuiRect Label;
			std::array<WuiRect, 4> Fields;
		};
		struct Layout
		{
			WuiRect Header, Title, Path, Place, Save;
			WuiRect Left, TextureTitle, SizeInfo, LockInfo, Slicing, SliceTitle, Make, List;
			FieldRow Source, Size, Grid, Threshold, SliceActions, EditActions;
			WuiRect Right, InspectorTitle, Canvas;
			FieldRow Name, Region, Pivot, Border;
			std::array<WuiRect, 6> Presets;
			float Height = 0;
		};
		const float footerH = std::min(height, (rect.H - 2 * gap) * 0.4f);
		const WuiRect viewport {rect.X + pad, rect.Y + gap, rect.W - 2 * pad, rect.H - footerH - 2 * gap};
		const auto measure = [&](float pageW, float top) {
			Layout l {};
			const float x = viewport.X;
			const float headerW = pageW - 2 * pad, actionsW = placeW + gap + saveW;
			const bool wrap = headerW < titleW + 2 * pad + 96 + actionsW;
			float y = top + gap;
			const float captionW = wrap ? headerW : headerW - actionsW - pad;
			const bool splitPath = captionW < titleW + pad + 96;
			l.Title = {x + pad, y, std::min(captionW, titleW), height};
			if (splitPath) y += step;
			const float pathInset = splitPath ? 0.f : titleW + pad;
			l.Path = {x + pad + pathInset, y, captionW - pathInset, height};
			if (wrap) y += step;
			if (headerW >= actionsW)
			{
				l.Save = {x + pageW - pad - saveW, y, saveW, height};
				l.Place = {l.Save.X - gap - placeW, y, placeW, height};
			}
			else
			{
				l.Place = {x + pad, y, headerW, height};
				y += step;
				l.Save = {x + pad, y, headerW, height};
			}
			y += height + gap;
			l.Header = {x, top, pageW, y - top};
			y += pad;

			const float minNumberW = std::max(60.f, width("8192", theme.FontSizeBody) + 2 * pad);
			const float minRightW = 2 * pad + 4 * minNumberW + 3 * gap;
			const float minLeftW = 256;
			const bool stacked = pageW < minLeftW + pad + minRightW;
			const float leftW = stacked ? pageW : std::clamp(pageW * 0.4f, minLeftW, std::min(320.f, pageW - pad - minRightW));
			const float sectionY = y;
			const auto line = [&](float left, float available) {
				const WuiRect row {left, y, available, height};
				y += step;
				return row;
			};
			const auto fields = [&](float left, float available, float labelW, int count, float minW, float maxW) {
				FieldRow row {};
				if (labelW > 0)
				{
					if (available < labelW + pad + count * minW + (count - 1) * gap)
						row.Label = line(left, available);
					else
					{
						row.Label = {left, y, labelW, height};
						left += labelW + pad;
						available -= labelW + pad;
					}
				}
				int columns = count;
				while (columns > 1 && available < columns * minW + (columns - 1) * gap) columns /= 2;
				const float fieldW = std::min(maxW, (available - (columns - 1) * gap) / columns);
				for (int i = 0; i < count; ++i)
					row.Fields[i] = {left + (i % columns) * (fieldW + gap), y + (i / columns) * step, fieldW, height};
				y += (count / columns) * step;
				return row;
			};

			const float lx = x + pad, lw = leftW - 2 * pad;
			y += gap;
			l.TextureTitle = line(lx, lw);
			l.Source = fields(lx, lw, setupLabelW, 1, 128, lw);
			if (readOnly)
			{
				l.SizeInfo = line(lx, lw);
				l.LockInfo = line(lx, lw);
			}
			else
			{
				l.Size = fields(lx, lw, setupLabelW, 2, minNumberW, lw);
				y += gap;
				const float gridTop = y, gx = lx + pad, gw = lw - 2 * pad;
				y += gap;
				l.SliceTitle = line(gx, gw);
				l.Grid = fields(gx, gw, autoLabelW, 2, minNumberW, gw);
				l.Threshold = fields(gx, gw, autoLabelW, 1, minNumberW, gw);
				l.SliceActions = fields(gx, gw, 0, 2, sliceButtonW, gw);
				y += gap;
				l.Slicing = {lx, gridTop, lw, y - gridTop};
				y += pad;
				l.EditActions = fields(lx, lw, 0, 2, editW, lw);
			}
			l.Make = line(lx, lw);
			const float listTop = y + gap;
			const float listBottom = listTop + (stacked ? 4 : 3) * step + 2 * gap + pad;
			const float rightY = stacked ? listBottom + pad : sectionY;
			const float rightX = stacked ? x : x + leftW + pad;
			const float rightW = stacked ? pageW : pageW - leftW - pad;
			const float rx = rightX + pad, rw = rightW - 2 * pad;
			y = rightY + gap;
			l.InspectorTitle = line(rx, rw);
			if (readOnly) y += 4 * step;
			else
			{
				const float inlineW = propertyLabelW + pad + 4 * minNumberW + 3 * gap;
				const float labelW = rw >= inlineW ? propertyLabelW : rw;
				l.Name = fields(rx, rw, labelW, 1, 128, 396);
				l.Region = fields(rx, rw, labelW, 4, minNumberW, 96);
				l.Pivot = fields(rx, rw, labelW, 2, minNumberW, 96);
				const float inset = l.Pivot.Fields[0].X - rx;
				const float groupW = std::min(rw - inset, std::max(396.f, 3 * presetW + 2 * gap));
				const int columns = groupW >= 3 * presetW + 2 * gap ? 3 : groupW >= 2 * presetW + gap ? 2 : 1;
				const float preW = (groupW - (columns - 1) * gap) / columns;
				for (int i = 0; i < 6; ++i)
					l.Presets[i] = {rx + inset + (i % columns) * (preW + gap), y + (i / columns) * step, preW, height};
				y += (6 / columns) * step;
				l.Border = fields(rx, rw, labelW, 4, minNumberW, 96);
			}

			const float canvasTop = y + gap;
			const float bottom = std::max({top + viewport.H, listBottom, canvasTop + 6 * step + pad});
			const float leftBottom = stacked ? listBottom : bottom;
			l.Left = {x, sectionY, leftW, leftBottom - sectionY};
			l.List = {lx, listTop, lw, leftBottom - pad - listTop};
			l.Right = {rightX, rightY, rightW, bottom - rightY};
			l.Canvas = {rx, canvasTop, rw, bottom - pad - canvasTop};
			l.Height = bottom - top;
			return l;
		};

		const bool pageOverflows = measure(viewport.W, 0).Height > viewport.H;
		const float pageW = viewport.W - (pageOverflows ? scrollWidth + gap : 0);
		const auto before = measure(pageW, viewport.Y - m_PageScrollY);
		const float listHeight = (m_Atlas ? m_Atlas->GetSubTextureCount() : 0) * step + 2 * gap;
		const float wheel = ctx.Input().Wheel;
		const bool listWheel = ctx.IsHovered(before.List) && listHeight > before.List.H &&
			((wheel < 0 && m_ListScrollY < listHeight - before.List.H) || (wheel > 0 && m_ListScrollY > 0));
		if (pageOverflows)
			Wui::ScrollBar(ctx, Wui::HashId("atlas.scroll.page.bar"),
				{viewport.X + pageW + gap, viewport.Y, scrollWidth, viewport.H}, before.Height, viewport.H, m_PageScrollY, theme, false);
		// Only the innermost scrollable region consumes a wheel event.
		if (listWheel) ctx.PushHoverBlocker(before.List);
		Wui::BeginScrollArea(ctx, viewport, before.Height, m_PageScrollY, theme, Wui::HashId("atlas.scroll.page"));
		if (listWheel) ctx.PopHoverBlocker();
		const auto layout = measure(pageW, viewport.Y - m_PageScrollY);
		const auto label = [&](const WuiRect& area, const Wui::LocalizedLabel& text) {
			const bool fitsTerm = !text.Term.empty() && ctx.MeasureTextWidth(text.Text, theme.FontSizeSmall)
				+ 6 + ctx.MeasureTextWidth(text.Term, theme.FontSizeCaption) <= area.W;
			Wui::LabelWithTerm(ctx, {area.X, area.Y + (area.H - theme.FontSizeSmall) * 0.5f},
				text.Text, fitsTerm ? text.Term : std::string(), theme.TextMuted, theme.FontSizeSmall, theme, area.W);
			if (!fitsTerm && !text.Term.empty() && Wui::ShowTermHints())
				Wui::Tooltip(ctx, area, text.Text + " (" + text.Term + ")");
		};
		const auto describe = [&](Wui::WuiId id, const WuiRect& area, const std::string& name, const std::string& tip) {
			Wui::Tooltip(ctx, area, tip);
			auto& access = Wui::WuiAccessibility::Get();
			if (access.Enabled())
				if (const auto* control = access.Find(id))
				{
					auto node = *control;
					node.Label = name;
					node.Tooltip = tip;
					node.Localized = true;
					access.Register(node);
				}
		};
		const auto number = [&](const char* key, const WuiRect& area, float& value, float speed, float low, float high,
			const std::string& name, const std::string& tip) {
			const auto id = Wui::HashId(key);
			const bool changed = Wui::DragFloat(ctx, id, area, value, speed, low, high, theme);
			describe(id, area, name, tip);
			return changed;
		};

		Wui::BarSurface(ctx, layout.Header, theme.PanelHeader, theme.Border);
		Wui::LiteralLabel(ctx, layout.Title, title, theme.Accent, theme.FontSizeTitle);
		Wui::LiteralLabel(ctx, layout.Path, m_LogicalPath, readOnly ? theme.Warning : theme.TextMuted, theme.FontSizeSmall);

		// Both scene references and animation frames must come from the exact
		// saved source. A failed save never falls through to creating an entity.
		const auto savedAtlas = [&]() -> std::shared_ptr<TextureAtlas> {
			if (!conflicts.Rows.empty()) throw std::runtime_error(conflicts.Reason);
			if (!Unchanged(ResolvePhysicalPath(), m_OriginalFile, m_OriginalWriteTime, m_OriginalBytes))
				throw std::runtime_error(AtlasChanged());
			auto saved = std::make_shared<TextureAtlas>();
			if (!saved->DeserializeYaml(m_OriginalBytes) || !CheckSliceNames(*saved).Rows.empty()) throw std::runtime_error(AtlasChanged());
			return saved;
		};
		const auto reportFailure = [&](const std::exception& error) {
			m_StatusFeedback = AtlasFailure(error, dynamic_cast<const std::system_error*>(&error) ? m_LogicalPath : std::string{});
			host.Notify(m_StatusFeedback());
		};
		const bool placeNow = Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.instantiate"), layout.Place, placeText, theme, canPlace, false,
			!conflicts.Reason.empty() ? conflicts.Reason : canPlace ? placeText : Wui::Tr("panel.atlas.place_disabled", "Select a named slice and open an editable scene."));
		if (placeNow && m_Dirty) m_PendingUse = PendingUse::Place;
		if (canPlace && ((placeNow && !m_Dirty) || confirmed == PendingUse::Place))
		{
			try
			{
				const auto scene = host.GetActiveScene();
				if (!scene || host.IsReadOnlyMode())
					throw std::runtime_error(Wui::Tr("asset.atlas.no_scene", "Open an editable scene to place a sprite."));
				const auto saved = savedAtlas();
				const auto* sprite = saved->FindSubTexture(m_EditName);
				const auto logical = AtlasLogicalPath(m_OriginalFile);
				if (!sprite || logical.empty()) throw std::runtime_error(AtlasChanged());
				Entity ent = Entity::CreateEntity(scene.get(), sprite->Name);
				ent.AddComponent<TransformComponent>();
				auto& sc = ent.AddComponent<SpriteComponent>();
				sc.Texture.Path = StringPool::Get().InternPath(logical);
				sc.SubTextureName = StringPool::Get().InternName(sprite->Name);
				sc.Pivot = sprite->Pivot;
				host.SetSelectedEntity(ent);
				host.MarkDocumentDirty();
				m_StatusFeedback = [name = sprite->Name] {
					return Wui::TrFormat("panel.atlas.placed", "Placed sprite in the current scene: {name}", {{"name", name}});
				};
			}
			catch (const std::exception& error) { reportFailure(error); }
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.save"), layout.Save, saveText, theme, !readOnly && conflicts.Rows.empty(), false,
			!conflicts.Reason.empty() ? conflicts.Reason : readOnly ? lockedTip : saveText) && !Save())
			host.Notify(m_StatusFeedback());

		Wui::PanelBackground(ctx, layout.Left, theme.ContentBg, theme.Radius);
		Wui::LiteralLabel(ctx, layout.TextureTitle, Wui::Tr("panel.atlas.texture", "Texture Settings"), theme.Text, theme.FontSizeBody);
		label(layout.Source.Label, textureLabel);
		Editor::AssetFieldOptions textureOptions;
		textureOptions.Extensions = ".wtex";
		textureOptions.Owner = ctx.PanelId() + "/source";
		textureOptions.Enabled = m_Atlas != nullptr && !readOnly;
		const auto setTexture = [this](const std::string& expected, const std::string& replacement)
		{
			if (ReadOnly() || m_Atlas->GetTexturePath() != expected)
				return false;
			m_EditTexturePath = replacement;
			m_Atlas->SetTexturePath(replacement);
			MarkEdited();
			EnsureTextureLoaded();
			return true;
		};
		std::string texture = m_EditTexturePath;
		if (Editor::AssetReferenceField(ctx, Wui::HashId(textureOptions.Owner.c_str()), layout.Source.Fields[0],
			textureLabel.Text, texture, textureOptions, host))
		{
			const std::string previous = m_EditTexturePath;
			if (setTexture(previous, texture))
				m_AssetHistory.Push(textureLabel.Text, previous, texture, setTexture);
		}

		if (readOnly)
		{
			const auto size = std::to_string(m_EditAtlasW) + " x " + std::to_string(m_EditAtlasH) + " px";
			Wui::LiteralLabel(ctx, layout.SizeInfo, size, theme.TextMuted, theme.FontSizeSmall);
			Wui::LiteralLabel(ctx, layout.LockInfo, lockedTip, theme.Warning, theme.FontSizeSmall);
		}
		else
		{
			label(layout.Size.Label, sizeLabel);
			const auto widthId = Wui::HashId("atlas.field.tex_w"), heightId = Wui::HashId("atlas.field.tex_h");
			const bool changedWidth = Wui::DragInt(ctx, widthId, layout.Size.Fields[0], m_EditAtlasW, 1, 8192, theme);
			const bool changedHeight = Wui::DragInt(ctx, heightId, layout.Size.Fields[1], m_EditAtlasH, 1, 8192, theme);
			describe(widthId, layout.Size.Fields[0], Wui::Tr("panel.atlas.width", "Atlas width"),
				Wui::Tr("panel.atlas.width.tip", "Atlas width in pixels (1-8192)."));
			describe(heightId, layout.Size.Fields[1], Wui::Tr("panel.atlas.height", "Atlas height"),
				Wui::Tr("panel.atlas.height.tip", "Atlas height in pixels (1-8192)."));
			if (changedWidth || changedHeight)
			{
				m_Atlas->SetDimensions(static_cast<uint32_t>(m_EditAtlasW), static_cast<uint32_t>(m_EditAtlasH));
				MarkEdited();
			}

			Wui::PanelBackground(ctx, layout.Slicing, theme.PanelBg, theme.Radius);
			Wui::LiteralLabel(ctx, layout.SliceTitle, Wui::Tr("panel.atlas.slicing", "Auto Slicing"), theme.Accent, theme.FontSizeSmall);
			label(layout.Grid.Label, gridLabel);
			number("atlas.field.grid_w", layout.Grid.Fields[0], m_GridCellW, 1, 4, 512,
				Wui::Tr("panel.atlas.cell_width", "Cell width"), Wui::Tr("panel.atlas.cell_width.tip", "Cell width in pixels (4-512, default 64)."));
			number("atlas.field.grid_h", layout.Grid.Fields[1], m_GridCellH, 1, 4, 512,
				Wui::Tr("panel.atlas.cell_height", "Cell height"), Wui::Tr("panel.atlas.cell_height.tip", "Cell height in pixels (4-512, default 64)."));
			label(layout.Threshold.Label, thresholdLabel);
			number("atlas.field.alpha_th", layout.Threshold.Fields[0], m_AlphaThreshold, 0.01f, 0.01f, 0.99f, thresholdLabel.Text,
				Wui::Tr("panel.atlas.threshold.tip", "Keep pixels with alpha above this value (0.01-0.99, default 0.05)."));
			if (Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.auto_grid"), layout.SliceActions.Fields[0], gridText, theme, true, false,
				Wui::Tr("panel.atlas.grid.tip", "Replace the existing slices with a uniform grid.")))
				AutoGridSlice(m_GridCellW, m_GridCellH);
			if (Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.auto_alpha"), layout.SliceActions.Fields[1], alphaText, theme, true, false,
				Wui::Tr("panel.atlas.alpha.tip", "Replace the existing slices with connected regions above the alpha threshold.")))
				AutoAlphaSlice(m_AlphaThreshold);

			if (Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.add"), layout.EditActions.Fields[0], addText, theme, true, false,
				Wui::Tr("panel.atlas.add.tip", "Add a 32 x 32 px slice.")))
				AddSprite("sprite_" + std::to_string(m_Atlas->GetSubTextureCount()), {0, 0, 32, 32});
			if (Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.del"), layout.EditActions.Fields[1], deleteText, theme, m_SelectedIndex >= 0, false,
				Wui::Tr("panel.atlas.delete.tip", "Delete the selected slice.")))
				DeleteSprite(static_cast<size_t>(m_SelectedIndex));
		}

		const auto makeText = Wui::Tr("asset.atlas.make_animation", "Create animation (.wanim)");
		const bool canMake = !readOnly && conflicts.Rows.empty() && m_Atlas && m_Atlas->GetSubTextureCount() > 0;
		const bool makeNow = Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.make_anim"), layout.Make, makeText,
			theme, canMake, false, !conflicts.Reason.empty() ? conflicts.Reason : readOnly ? lockedTip : makeText);
		if (makeNow && m_Dirty) m_PendingUse = PendingUse::Animation;
		if (canMake && ((makeNow && !m_Dirty) || confirmed == PendingUse::Animation))
		{
			try
			{
				if (ReadOnly()) throw std::runtime_error(AtlasLocked());
				const auto saved = savedAtlas();
				const auto logical = AtlasLogicalPath(m_OriginalFile);
				if (logical.empty() || !saved->GetSubTextureCount()) throw std::runtime_error(AtlasChanged());
				const auto dir = m_OriginalFile.parent_path();
				const auto name = m_OriginalFile.stem().u8string();
				const auto base = name + "_anim";
				auto target = dir / fs::u8path(base + ".wanim");
				for (size_t i = 1; fs::exists(target); ++i)
					target = dir / fs::u8path(base + "_" + std::to_string(i) + ".wanim");
				const auto animationKey = AtlasLogicalPath(target);
				if (animationKey.empty() || Editor::IsProtectedThemeAsset(target)) throw std::runtime_error(AtlasLocked());

				SpriteAnimation animation(name, 12.0f, AnimationLoopMode::Loop);
				animation.SetAtlasPath(logical);
				for (const auto& sub : saved->GetAllSubTextures())
				{
					if (sub.Name.empty()) throw std::runtime_error(Wui::Tr("asset.atlas.empty_name", "Name each sprite before creating an animation."));
					animation.AddFrame(SpriteAnimationFrame(sub.Name, 1.0f / 12.0f));
				}
				const auto bytes = animation.SerializeYaml();
				AtlasStage stage(dir);
				stage.Write<SpriteAnimation>(bytes);
				if (!Unchanged(ResolvePhysicalPath(), m_OriginalFile, m_OriginalWriteTime, m_OriginalBytes))
					throw std::runtime_error(AtlasChanged());
				if (ReadOnly() || Editor::IsProtectedThemeAsset(target)) throw std::runtime_error(AtlasLocked());
				stage.PublishNew(target);
				SpriteAnimation reloaded;
				const auto persisted = ReadSource(target);
				if (persisted != bytes || !reloaded.DeserializeYaml(persisted) || reloaded.SerializeYaml() != bytes)
					throw std::runtime_error(AtlasWriteError());
				SpriteAnimation::ClearCache();
				host.RefreshAssetCatalog(animationKey);
				host.OpenAnimationEditor(animationKey);
				m_StatusFeedback = [file = target.filename().u8string()] {
					return Wui::TrFormat("panel.atlas.generated", "Animation created: {file}", {{"file", file}});
				};
			}
			catch (const std::exception& error) { reportFailure(error); }
		}

		Wui::PanelBackground(ctx, layout.List, theme.PanelBg, theme.Radius);
		if (m_Atlas)
		{
			const auto& allSubs = m_Atlas->GetAllSubTextures();
			const auto favoritePath = fs::u8path(m_LogicalPath).is_absolute() || m_OriginallyProtected
				? AtlasLogicalPath(m_OriginalFile) : Editor::AssetSearch::LogicalPath(m_LogicalPath);
			const float totalH = static_cast<float>(allSubs.size()) * step + 2 * gap;
			auto& favorites = Editor::AssetFavoritesService::Get();
			WuiRect listRect = layout.List;
			if (totalH > listRect.H)
			{
				listRect.W -= scrollWidth + gap;
				Wui::ScrollBar(ctx, Wui::HashId("atlas.scroll.list.bar"),
					{listRect.X + listRect.W + gap, listRect.Y, scrollWidth, listRect.H}, totalH, listRect.H, m_ListScrollY, theme, false);
			}
			if (!listWheel && wheel != 0) ctx.PushHoverBlocker(listRect);
			Wui::BeginScrollArea(ctx, listRect, totalH, m_ListScrollY, theme, Wui::HashId("atlas.scroll.list"));
			if (!listWheel && wheel != 0) ctx.PopHoverBlocker();
			int select = -1;
			for (size_t i = size_t(std::max(0.f, m_ListScrollY) / step); i < allSubs.size(); ++i)
			{
				const float itemY = listRect.Y - m_ListScrollY + gap + step * i;
				if (itemY >= listRect.Y + listRect.H) break;
				const Wui::WuiRect itemRect { listRect.X + gap, itemY, std::max(1.f, listRect.W - height - 3 * gap), height };
				const auto& item = allSubs[i];
				const auto key = favoritePath + "#" + item.Name;
				const bool invalid = conflicts.Rows.count(i) != 0;
				const auto identity = invalid ? key + "/" + std::to_string(i) : key;
				const std::string itemLabel = (invalid ? "! #" + std::to_string(i + 1) + " " : std::string{}) + item.Name + " [" + std::to_string(int(item.PixelRect.z)) + "x"
					+ std::to_string(int(item.PixelRect.w)) + "]";
				const auto id = Wui::HashId(("atlas.item." + identity).c_str());
				if (Wui::ButtonEx(ctx, id, itemRect, itemLabel, theme, true, int(i) == m_SelectedIndex, itemLabel))
					select = static_cast<int>(i);
				const bool starred = favorites.Contains(key);
				if (!invalid && Wui::FavoriteButton(ctx, Wui::HashId(("atlas.star." + key).c_str()),
					{itemRect.X + itemRect.W + gap, itemY, height, height}, starred, theme,
					starred ? Wui::Tr("asset.field.unstar", "Remove from favorites") : Wui::Tr("asset.field.star", "Add to favorites"))
					&& !favorites.Toggle(key))
					host.Notify(favorites.Error());
			}
			if (select >= 0 && select != m_SelectedIndex)
			{
				CommitToSelected();
				m_SelectedIndex = select;
				SyncFromSelected();
			}
			Wui::EndScrollArea(ctx);
		}

		Wui::PanelBackground(ctx, layout.Right, theme.ContentBg, theme.Radius);
		Wui::LiteralLabel(ctx, layout.InspectorTitle, Wui::Tr("panel.atlas.inspector", "Sprite Inspector"), theme.Text, theme.FontSizeBody);
		const bool selected = m_Atlas && m_SelectedIndex >= 0 && m_SelectedIndex < static_cast<int>(m_Atlas->GetSubTextureCount());
		WuiRect infoRect = layout.InspectorTitle;
		const auto info = [&](const std::string& text) {
			infoRect.Y += step;
			Wui::LiteralLabel(ctx, infoRect, text, theme.TextMuted, theme.FontSizeSmall);
		};
		if (!selected)
		{
			info(readOnly ? lockedTip : Wui::Tr("panel.atlas.empty", "Select a slice or click Add Slice."));
		}
		else if (readOnly)
		{
			info(m_EditName);
			std::ostringstream dimensions, pivot, border;
			dimensions << "X " << m_EditRectX << "   Y " << m_EditRectY << "   " << m_EditRectW << " x " << m_EditRectH << " px";
			pivot << pivotLabel.Text << "   " << m_EditPivotX << ", " << m_EditPivotY;
			border << borderLabel.Text << "   " << m_EditBorderL << ", " << m_EditBorderR << ", " << m_EditBorderT << ", " << m_EditBorderB;
			info(dimensions.str());
			info(pivot.str());
			info(border.str());
		}
		else
		{
			label(layout.Name.Label, nameLabel);
			const auto nameId = Wui::HashId("atlas.field.name");
			const auto oldName = m_EditName;
			bool fieldsChanged = Wui::TextField(ctx, nameId, layout.Name.Fields[0], m_EditName, theme) || m_EditName != oldName;
			describe(nameId, layout.Name.Fields[0], nameLabel.Text, Wui::Tr("panel.atlas.name.tip", "Slice name used by sprites and animation frames."));

			label(layout.Region.Label, rectLabel);
			fieldsChanged |= number("atlas.field.x", layout.Region.Fields[0], m_EditRectX, 1, 0, 8192,
				Wui::Tr("panel.atlas.x", "Slice X"), Wui::Tr("panel.atlas.x.tip", "Horizontal offset from the left edge in pixels (default 0)."));
			fieldsChanged |= number("atlas.field.y", layout.Region.Fields[1], m_EditRectY, 1, 0, 8192,
				Wui::Tr("panel.atlas.y", "Slice Y"), Wui::Tr("panel.atlas.y.tip", "Vertical offset from the top edge in pixels (default 0)."));
			fieldsChanged |= number("atlas.field.w", layout.Region.Fields[2], m_EditRectW, 1, 1, 8192,
				Wui::Tr("panel.atlas.w", "Slice width"), Wui::Tr("panel.atlas.w.tip", "Slice width in pixels (1-8192, default 32)."));
			fieldsChanged |= number("atlas.field.h", layout.Region.Fields[3], m_EditRectH, 1, 1, 8192,
				Wui::Tr("panel.atlas.h", "Slice height"), Wui::Tr("panel.atlas.h.tip", "Slice height in pixels (1-8192, default 32)."));

			label(layout.Pivot.Label, pivotLabel);
			fieldsChanged |= number("atlas.field.pivot_x", layout.Pivot.Fields[0], m_EditPivotX, 0.01f, 0, 1,
				Wui::Tr("panel.atlas.pivot_x", "Pivot X"), Wui::Tr("panel.atlas.pivot_x.tip", "Horizontal pivot from left (0) to right (1). Default 0.5."));
			fieldsChanged |= number("atlas.field.pivot_y", layout.Pivot.Fields[1], m_EditPivotY, 0.01f, 0, 1,
				Wui::Tr("panel.atlas.pivot_y", "Pivot Y"), Wui::Tr("panel.atlas.pivot_y.tip", "Vertical pivot from bottom (0) to top (1). Default 0.5."));

			const auto coord = [](float value) { return value == 0 ? "0.0" : value == 1 ? "1.0" : "0.5"; };
			for (size_t i = 0; i < presets.size(); ++i)
			{
				const auto& p = presets[i];
				const auto tip = Wui::TrFormat("panel.atlas.preset.tip", "Set pivot to {name} ({x}, {y})",
					{{"name", p.Label}, {"x", coord(p.X)}, {"y", coord(p.Y)}});
				if (Wui::ButtonEx(ctx, Wui::HashId(p.Id), layout.Presets[i], p.Label, theme, true,
					m_EditPivotX == p.X && m_EditPivotY == p.Y, tip))
				{
					m_EditPivotX = p.X;
					m_EditPivotY = p.Y;
					fieldsChanged = true;
				}
			}

			label(layout.Border.Label, borderLabel);
			fieldsChanged |= number("atlas.field.border_l", layout.Border.Fields[0], m_EditBorderL, 1, 0, 512,
				Wui::Tr("panel.atlas.left", "Left border"), Wui::Tr("panel.atlas.left.tip", "Left 9-slice border in pixels (0-512, default 0)."));
			fieldsChanged |= number("atlas.field.border_r", layout.Border.Fields[1], m_EditBorderR, 1, 0, 512,
				Wui::Tr("panel.atlas.right", "Right border"), Wui::Tr("panel.atlas.right.tip", "Right 9-slice border in pixels (0-512, default 0)."));
			fieldsChanged |= number("atlas.field.border_t", layout.Border.Fields[2], m_EditBorderT, 1, 0, 512,
				Wui::Tr("panel.atlas.top", "Top border"), Wui::Tr("panel.atlas.top.tip", "Top 9-slice border in pixels (0-512, default 0)."));
			fieldsChanged |= number("atlas.field.border_b", layout.Border.Fields[3], m_EditBorderB, 1, 0, 512,
				Wui::Tr("panel.atlas.bottom_border", "Bottom border"), Wui::Tr("panel.atlas.bottom_border.tip", "Bottom 9-slice border in pixels (0-512, default 0)."));
			if (fieldsChanged)
			{
				MarkEdited();
				CommitToSelected();
			}
		}

		const auto& canvasBox = layout.Canvas;
		Wui::PanelBackground(ctx, canvasBox, theme.PanelBg, theme.Radius);
		const auto preview = selected && !m_EditName.empty()
			? Wui::TrFormat("panel.atlas.preview_name", "Slice Preview · {name}", {{"name", m_EditName}})
			: Wui::Tr("panel.atlas.preview", "Slice Preview");
		Wui::LiteralLabel(ctx, {canvasBox.X + pad, canvasBox.Y, canvasBox.W - 2 * pad, height}, preview, theme.Accent, theme.FontSizeSmall);
		const WuiRect innerCanvas {canvasBox.X + gap, canvasBox.Y + height, canvasBox.W - 2 * gap, canvasBox.H - 2 * height};
		Wui::DrawPanelSurface(ctx, innerCanvas, theme);

		if (selected && innerCanvas.W > 3 * pad)
		{
			const float sliceW = m_EditRectW > 0.0f ? m_EditRectW : 32.0f;
			const float sliceH = m_EditRectH > 0.0f ? m_EditRectH : 32.0f;

			const float maxDrawW = innerCanvas.W - 3 * pad;
			const float maxDrawH = innerCanvas.H - 3 * pad;
			float scale = std::min(maxDrawW / sliceW, maxDrawH / sliceH);
			if (scale > 1.0f) scale = std::floor(scale);

			const float drawW = sliceW * scale;
			const float drawH = sliceH * scale;
			const Wui::WuiRect imgRect {
				innerCanvas.X + (innerCanvas.W - drawW) * 0.5f,
				innerCanvas.Y + (innerCanvas.H - drawH) * 0.5f,
				drawW,
				drawH
			};

			{
				Wui::ClipScope clip(ctx, innerCanvas);
				if (m_UiTextureId != 0 && m_Atlas->GetWidth() > 0 && m_Atlas->GetHeight() > 0)
				{
					const float invW = 1.0f / static_cast<float>(m_Atlas->GetWidth());
					const float invH = 1.0f / static_cast<float>(m_Atlas->GetHeight());
					const float u0 = m_EditRectX * invW;
					const float v0 = m_EditRectY * invH;
					const float uW = sliceW * invW;
					const float vH = sliceH * invH;

					Wui::Image(ctx, imgRect, m_UiTextureId, { u0, v0, uW, vH }, theme);
				}
				else
				{
					Wui::PanelBackground(ctx, imgRect, theme.PanelBg, 2.0f);
					Wui::HighlightOutline(ctx, imgRect, theme.Accent, 2.0f, 1.0f);
				}

				// 9-Slice Guidelines (green overlay lines)
				if (m_EditBorderL > 0.0f || m_EditBorderR > 0.0f || m_EditBorderT > 0.0f || m_EditBorderB > 0.0f)
				{
					const auto guideCol = theme.Success;
					if (m_EditBorderL > 0.0f)
					{
						float lx = imgRect.X + m_EditBorderL * scale;
						Wui::LineSegment(ctx, { lx, imgRect.Y }, { lx, imgRect.Y + imgRect.H }, guideCol, 1.0f);
					}
					if (m_EditBorderR > 0.0f)
					{
						float rx = imgRect.X + (sliceW - m_EditBorderR) * scale;
						Wui::LineSegment(ctx, { rx, imgRect.Y }, { rx, imgRect.Y + imgRect.H }, guideCol, 1.0f);
					}
					if (m_EditBorderT > 0.0f)
					{
						float ty = imgRect.Y + m_EditBorderT * scale;
						Wui::LineSegment(ctx, { imgRect.X, ty }, { imgRect.X + imgRect.W, ty }, guideCol, 1.0f);
					}
					if (m_EditBorderB > 0.0f)
					{
						float by = imgRect.Y + (sliceH - m_EditBorderB) * scale;
						Wui::LineSegment(ctx, { imgRect.X, by }, { imgRect.X + imgRect.W, by }, guideCol, 1.0f);
					}
				}

				// Pivot Crosshair (cyan cross)
				const float pvScreenX = imgRect.X + m_EditPivotX * imgRect.W;
				const float pvScreenY = imgRect.Y + (1.0f - m_EditPivotY) * imgRect.H;
				const auto pvCol = theme.Info;
				Wui::LineSegment(ctx, { pvScreenX - 8.0f, pvScreenY }, { pvScreenX + 8.0f, pvScreenY }, pvCol, 1.5f);
				Wui::LineSegment(ctx, { pvScreenX, pvScreenY - 8.0f }, { pvScreenX, pvScreenY + 8.0f }, pvCol, 1.5f);
			}

			std::ostringstream zoom, pivot;
			zoom << std::setprecision(3) << scale;
			pivot << std::fixed << std::setprecision(2) << m_EditPivotX << ", " << m_EditPivotY;
			auto tag = Wui::TrFormat("panel.atlas.preview_info", "{width} x {height} px · Zoom {scale}x · Pivot ({pivot})",
				{{"width", std::to_string(static_cast<int>(sliceW))}, {"height", std::to_string(static_cast<int>(sliceH))},
				 {"scale", zoom.str()}, {"pivot", pivot.str()}});
			if (m_EditBorderL > 0 || m_EditBorderR > 0 || m_EditBorderT > 0 || m_EditBorderB > 0)
			{
				std::ostringstream borders;
				borders << m_EditBorderL << ", " << m_EditBorderR << ", " << m_EditBorderT << ", " << m_EditBorderB;
				tag += Wui::TrFormat("panel.atlas.preview_border", " · 9-slice [{border}] px", {{"border", borders.str()}});
			}
			Wui::LiteralLabel(ctx, {canvasBox.X + pad, innerCanvas.Y + innerCanvas.H, canvasBox.W - 2 * pad, height},
				tag, theme.TextMuted, theme.FontSizeSmall);
		}
		Wui::EndScrollArea(ctx);

		const WuiRect statusRect {viewport.X, viewport.Y + viewport.H, viewport.W, footerH};
		Wui::LiteralLabel(ctx, statusRect, conflicts.Reason.empty() ? m_StatusFeedback() : conflicts.Reason,
			conflicts.Reason.empty() ? theme.TextMuted : theme.Danger, theme.FontSizeSmall);
		if (!conflicts.Reason.empty()) Wui::Tooltip(ctx, statusRect, conflicts.Reason);
	}
}

namespace World
{
	void SpriteAtlasEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Copy(m_SelectedIndex, m_GridCellW, m_GridCellH, m_AlphaThreshold, m_EditName,
			m_EditRectX, m_EditRectY, m_EditRectW, m_EditRectH, m_EditPivotX, m_EditPivotY, m_EditBorderL,
			m_EditBorderR, m_EditBorderT, m_EditBorderB, m_ListScrollY, m_PageScrollY);
		view.Init(m_PendingUse, PendingUse::None);
		view.Fresh(m_ViewRevision);
	}
}
