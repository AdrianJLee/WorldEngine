#include "wldpch.h"
#include "WUI/Panels/SpriteAtlasEditorPanel.h"
#include "World/Renderer/SpriteAnimation.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetFavoritesService.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Common/ThemeAssetProtection.h"
#include "World/Core/UUID.h"
#include "World/WUI/WuiLocalization.h"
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
#include <sstream>
#include <iomanip>
#include <cmath>
#include <fstream>
#include <iterator>
#include <stdexcept>
#ifdef _WIN32
#include <Windows.h>
#endif
#include "World/Renderer/Texture/TextureData.h"

namespace World
{
	namespace
	{
		namespace fs = std::filesystem;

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

		std::string ReadSource(const fs::path& file)
		{
			std::ifstream input(file, std::ios::binary);
			std::string bytes((std::istreambuf_iterator<char>(input)), {});
			if (!input.is_open() || input.bad() || bytes.empty()) throw std::runtime_error(AtlasChanged());
			return bytes;
		}

		bool Unchanged(const fs::path& path, const fs::path& original, fs::file_time_type stamp,
			const std::string& bytes)
		{
			std::error_code ec;
			return !original.empty() && fs::canonical(path, ec) == original && !ec
				&& fs::last_write_time(original, ec) == stamp && !ec && ReadSource(original) == bytes;
		}

		// Stage a complete, independently deserialized file on the target volume.
		// A private directory lets a failed replacement retain its recovery copy.
		struct AtlasStage
		{
			fs::path Directory, File;
			explicit AtlasStage(const fs::path& parent)
				: Directory(parent / (".atlas-" + std::to_string(static_cast<uint64_t>(UUID())))),
				  File(Directory / "asset.tmp")
			{
				if (!fs::create_directory(Directory)) throw std::runtime_error(AtlasWriteError());
			}

			~AtlasStage()
			{
				std::error_code ec;
				fs::remove(File, ec);
				fs::remove(Directory, ec); // Non-empty recovery directories are retained.
			}

			template<class Asset>
			void Write(const std::string& bytes)
			{
				std::ofstream output(File, std::ios::binary);
				output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
				output.close();
				if (!output) throw std::runtime_error(AtlasWriteError());
				const auto written = ReadSource(File);
				Asset loaded;
				if (written != bytes || !loaded.DeserializeYaml(written) || loaded.SerializeYaml() != bytes)
					throw std::runtime_error(AtlasWriteError());
			}

			void PublishNew(const fs::path& target)
			{
#ifdef _WIN32
				if (!MoveFileExW(File.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
					throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
#else
				fs::create_hard_link(File, target);
#endif
			}

			void Replace(const fs::path& target, const std::string& previous, const std::string& next)
			{
				const auto backup = Directory / "original.watlas";
				const auto recovery = Wui::Tr("asset.atlas.recovery", "Check the atlas and its retained original") +
					" · " + backup.generic_u8string();
#ifdef _WIN32
				if (!ReplaceFileW(target.c_str(), File.c_str(), backup.c_str(), 0, nullptr, nullptr))
				{
					const std::error_code error(static_cast<int>(GetLastError()), std::system_category());
					if (fs::exists(backup)) throw std::runtime_error(recovery);
					throw std::system_error(error);
				}
#else
				fs::create_hard_link(target, backup);
				fs::rename(File, target);
#endif
				try
				{
					if (ReadSource(backup) != previous || ReadSource(target) != next)
						throw std::runtime_error(recovery);
				}
				catch (const std::exception&) { throw std::runtime_error(recovery); }
				std::error_code ignored;
				fs::remove(backup, ignored);
			}
		};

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
		m_PanelTitle = "Atlas: " + std::filesystem::u8path(m_LogicalPath).filename().generic_u8string();
		Reload();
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
			m_StatusFeedback = m_LogicalPath + " · " + error.what();
			if (message) *message = m_StatusFeedback;
			return false;
		}
		m_AssetHistory.Clear();

		m_EditTexturePath = m_Atlas->GetTexturePath();
		m_EditAtlasW = m_Atlas->GetWidth();
		m_EditAtlasH = m_Atlas->GetHeight();
		m_SelectedIndex = m_Atlas->GetSubTextureCount() > 0 ? 0 : -1;
		SyncFromSelected();
		m_Dirty = false;
		m_StatusFeedback = "Ready: Loaded " + std::to_string(m_Atlas->GetSubTextureCount()) + " sub-sprites";
		if (message) *message = m_StatusFeedback;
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
			m_StatusFeedback = m_LogicalPath + " · " + error.what();
			if (message) *message = m_StatusFeedback;
			return false;
		}
		TextureAtlas::ClearCache();
		Editor::AssetSearch::Invalidate();
		m_Dirty = false;
		m_StatusFeedback = "Atlas saved: " + m_LogicalPath;
		if (message) *message = m_StatusFeedback;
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
		SubTexture2D sub(name, pixelRect, atlasW, atlasH, pivot, border);
		m_Atlas->AddSubTexture(sub);
		m_SelectedIndex = static_cast<int>(m_Atlas->GetSubTextureCount()) - 1;
		SyncFromSelected();
		m_Dirty = true;
		m_StatusFeedback = "Added sub-sprite: " + name;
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
		m_Dirty = true;
		m_StatusFeedback = "Deleted sub-sprite: " + delName;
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
		if (cols <= 0 || rows <= 0) return;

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
		m_Dirty = true;
		m_StatusFeedback = "Auto grid slicing complete: " + std::to_string(count) + " sub-sprites";
	}

	void SpriteAtlasEditorPanel::AutoAlphaSlice(float alphaThreshold)
	{
		if (ReadOnly()) return;
		std::string texPath = m_EditTexturePath.empty() ? (m_Atlas ? m_Atlas->GetTexturePath() : "") : m_EditTexturePath;
		if (texPath.empty())
		{
			m_StatusFeedback = ", Alpha";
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
			m_StatusFeedback = "Texture file not found on disk: " + texPath;
			return;
		}

		TextureData texData = LoadTextureData(texPhys.string(), false);
		if (!texData.Valid || texData.Pixels.empty() || texData.Width == 0 || texData.Height == 0)
		{
			m_StatusFeedback = "Failed to decode texture pixels: " + texPhys.filename().string();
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
			m_StatusFeedback = "Alpha (Alpha :" +
				std::to_string(alphaThreshold) + ", filtering out tiny fragments)";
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
		m_Dirty = true;
		m_StatusFeedback = "Alpha :" + std::to_string(count) + " sub-sprites";
	}

	void SpriteAtlasEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		if (m_Atlas)
			m_EditTexturePath = m_Atlas->GetTexturePath();
		EnsureTextureLoaded();

		float curY = rect.Y + 6.0f;

		// 1. Top Bar: Header, logical path, Save button
		const Wui::WuiRect topBar { rect.X + 8.0f, curY, rect.W - 16.0f, 32.0f };
		Wui::BarSurface(ctx, topBar, theme.PanelHeader, theme.Border);
		const bool readOnly = ReadOnly();
		const bool canPlace = m_Atlas && m_SelectedIndex >= 0 && !m_EditName.empty() && !host.IsReadOnlyMode();
		const auto lockedTip = m_OriginallyProtected ? AtlasLocked() : AtlasChanged();
		const float saveW = std::min(120.0f, std::max(0.0f, (topBar.W - 24.0f) * 0.4f));
		const float placeW = std::min(184.0f, std::max(0.0f, topBar.W - saveW - 24.0f));
		const Wui::WuiRect btnSave { topBar.X + topBar.W - saveW - 8, topBar.Y + 4, saveW, 24 };
		const Wui::WuiRect btnInst { btnSave.X - placeW - 8, topBar.Y + 4, placeW, 24 };
		const Wui::WuiRect caption { topBar.X + 8, topBar.Y + 4, btnInst.X - topBar.X - 16, 24 };
		Wui::LiteralLabel(ctx, caption, m_LogicalPath, readOnly ? theme.Warning : theme.Text, theme.FontSizeBody);

		// Both scene references and animation frames must come from the exact
		// saved source. A failed save never falls through to creating an entity.
		const auto savedAtlas = [&]() -> std::shared_ptr<TextureAtlas> {
			if (m_Dirty && !Save()) throw std::runtime_error(m_StatusFeedback);
			if (!Unchanged(ResolvePhysicalPath(), m_OriginalFile, m_OriginalWriteTime, m_OriginalBytes))
				throw std::runtime_error(AtlasChanged());
			auto saved = std::make_shared<TextureAtlas>();
			if (!saved->DeserializeYaml(m_OriginalBytes)) throw std::runtime_error(AtlasChanged());
			return saved;
		};
		const auto reportFailure = [&](const std::exception& error) {
			m_StatusFeedback = error.what();
			host.Notify(m_StatusFeedback);
		};
		const auto placeText = Wui::Tr("asset.atlas.place", "Place in Current Scene");
		if (Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.instantiate"), btnInst,
			Wui::EllipsizeMiddleToWidth(ctx, placeText, placeW - 16, theme.FontSizeBody), theme, canPlace, false, placeText))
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
				m_StatusFeedback = "Created sprite entity in the current scene '" + sprite->Name + "'";
			}
			catch (const std::exception& error) { reportFailure(error); }
		}
		const auto saveText = readOnly ? Wui::Tr("asset.atlas.read_only", "Read-only")
			: Wui::Tr("asset.atlas.save", "Save Atlas") + (m_Dirty ? " *" : "");
		if (Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.save"), btnSave,
			Wui::EllipsizeMiddleToWidth(ctx, saveText, saveW - 16, theme.FontSizeBody),
			theme, !readOnly, false, readOnly ? lockedTip : saveText) && !Save())
			host.Notify(m_StatusFeedback);

		curY += 38.0f;
		const float contentH = rect.H - (curY - rect.Y) - 8.0f;
		const float leftW = std::min(320.0f, rect.W * 0.36f);
		const float rightX = rect.X + 8.0f + leftW + 8.0f;
		const float rightW = rect.W - 16.0f - leftW - 8.0f;

		// 2. Left Column: Texture Configuration, Auto Grid Slicing, Slices List
		const Wui::WuiRect leftCol { rect.X + 8.0f, curY, leftW, contentH };
		Wui::PanelBackground(ctx, leftCol, theme.ContentBg, 4.0f);

		float lY = leftCol.Y + 8.0f;
		Wui::Label(ctx, { leftCol.X + 10.0f, lY }, "Texture Configuration", theme.Text, 12.0f);
		lY += 22.0f;

		const std::string textureLabel = Wui::Tr("panel.atlas.source_texture", "Source texture");
		const float textureLabelW = std::min(ctx.MeasureTextWidth(textureLabel, theme.FontSizeCaption) + 8.0f, leftCol.W * 0.40f);
		Wui::LabelWithTerm(ctx, { leftCol.X + 8.0f, lY + 4.0f }, textureLabel, "", theme.TextMuted,
			theme.FontSizeCaption, theme, textureLabelW - 4.0f);
		const Wui::WuiRect texRect { leftCol.X + 8.0f + textureLabelW, lY, leftCol.W - 16.0f - textureLabelW, 24.0f };
		Editor::AssetFieldOptions textureOptions;
		textureOptions.Extensions = ".wtex";
		textureOptions.Owner = m_PanelId + "/source";
		textureOptions.Enabled = m_Atlas != nullptr && !readOnly;
		const auto setTexture = [this](const std::string& expected, const std::string& replacement)
		{
			if (ReadOnly() || m_Atlas->GetTexturePath() != expected)
				return false;
			m_EditTexturePath = replacement;
			m_Atlas->SetTexturePath(replacement);
			m_Dirty = true;
			EnsureTextureLoaded();
			return true;
		};
		std::string texture = m_EditTexturePath;
		if (Editor::AssetReferenceField(ctx, Wui::HashId(textureOptions.Owner.c_str()), texRect,
			textureLabel, texture, textureOptions, host))
		{
			const std::string previous = m_EditTexturePath;
			if (setTexture(previous, texture))
				m_AssetHistory.Push(textureLabel, previous, texture, setTexture);
		}
		lY += 26.0f;

		if (readOnly)
		{
			const auto size = std::to_string(m_EditAtlasW) + " × " + std::to_string(m_EditAtlasH) + " px";
			Wui::LiteralLabel(ctx, { leftCol.X + 8, lY, leftCol.W - 16, 24 }, size, theme.TextMuted, theme.FontSizeSmall);
			lY += 24;
			Wui::LiteralLabel(ctx, { leftCol.X + 8, lY, leftCol.W - 16, 24 }, lockedTip, theme.Warning, theme.FontSizeSmall);
			lY += 28;
		}
		else
		{
			// Dimensions input
			Wui::Label(ctx, { leftCol.X + 10.0f, lY + 3.0f }, "Sheet size:", theme.TextMuted, 11.0f);
			const float dimW = (leftCol.W - 100.0f) * 0.5f;
			const Wui::WuiRect dimRectW { leftCol.X + 70.0f, lY, dimW, 22.0f };
			const Wui::WuiRect dimRectH { leftCol.X + 74.0f + dimW, lY, dimW, 22.0f };
			int64_t oldW = m_EditAtlasW;
			int64_t oldH = m_EditAtlasH;
			if (Wui::DragInt(ctx, Wui::HashId("atlas.field.tex_w"), dimRectW, m_EditAtlasW, 1, 8192, theme) ||
				Wui::DragInt(ctx, Wui::HashId("atlas.field.tex_h"), dimRectH, m_EditAtlasH, 1, 8192, theme))
			{
				if (m_EditAtlasW != oldW || m_EditAtlasH != oldH)
				{
					if (m_Atlas) m_Atlas->SetDimensions(static_cast<uint32_t>(m_EditAtlasW), static_cast<uint32_t>(m_EditAtlasH));
					m_Dirty = true;
				}
			}
			lY += 30.0f;

			// Auto Grid & Alpha Slicing Box
			const Wui::WuiRect gridBox { leftCol.X + 6.0f, lY, leftCol.W - 12.0f, 84.0f };
			Wui::PanelBackground(ctx, gridBox, theme.PanelBg, 3.0f);
			Wui::Label(ctx, { gridBox.X + 8.0f, gridBox.Y + 5.0f }, "Auto Slicing", theme.Accent, 11.0f);

			// Row 1: Grid Slicing
			float gX = gridBox.X + 8.0f;
			Wui::Label(ctx, { gX, gridBox.Y + 28.0f }, "Cell width:", theme.TextMuted, 10.5f);
			gX += 28.0f;
			const Wui::WuiRect gwRect { gX, gridBox.Y + 26.0f, 38.0f, 20.0f };
			Wui::DragFloat(ctx, Wui::HashId("atlas.field.grid_w"), gwRect, m_GridCellW, 1.0f, 4.0f, 512.0f, theme);
			gX += 42.0f;

			Wui::Label(ctx, { gX, gridBox.Y + 28.0f }, "Height:", theme.TextMuted, 10.5f);
			gX += 18.0f;
			const Wui::WuiRect ghRect { gX, gridBox.Y + 26.0f, 38.0f, 20.0f };
			Wui::DragFloat(ctx, Wui::HashId("atlas.field.grid_h"), ghRect, m_GridCellH, 1.0f, 4.0f, 512.0f, theme);
			gX += 42.0f;

			const Wui::WuiRect btnAutoGrid { gX, gridBox.Y + 25.0f, gridBox.W - (gX - gridBox.X) - 6.0f, 22.0f };
			Wui::Tooltip(ctx, btnAutoGrid, "Slice the atlas into a uniform grid");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.auto_grid"), btnAutoGrid, "⚡ Auto Slice", theme))
			{
				AutoGridSlice(m_GridCellW, m_GridCellH);
			}

			// Row 2: Alpha Slicing
			float aX = gridBox.X + 8.0f;
			Wui::Label(ctx, { aX, gridBox.Y + 56.0f }, "Threshold:", theme.TextMuted, 10.5f);
			aX += 28.0f;
			const Wui::WuiRect thRect { aX, gridBox.Y + 54.0f, 48.0f, 20.0f };
			Wui::DragFloat(ctx, Wui::HashId("atlas.field.alpha_th"), thRect, m_AlphaThreshold, 0.01f, 0.01f, 0.99f, theme);
			aX += 52.0f;

			const Wui::WuiRect btnAutoAlpha { aX, gridBox.Y + 53.0f, gridBox.W - (aX - gridBox.X) - 6.0f, 22.0f };
			Wui::Tooltip(ctx, btnAutoAlpha, "Slice the atlas by transparent regions");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.auto_alpha"), btnAutoAlpha, "✂ Alpha", theme))
			{
				AutoAlphaSlice(m_AlphaThreshold);
			}
			lY += 90.0f;

			// Actions: Add Slice / Delete Slice / Generate Animation (.wanim)
			const float btnHalfW = (leftCol.W - 20.0f) * 0.5f;
			const Wui::WuiRect btnAdd { leftCol.X + 6.0f, lY, btnHalfW, 22.0f };
			Wui::Tooltip(ctx, btnAdd, "Add a new slice");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.add"), btnAdd, "+ Add Slice", theme))
			{
				size_t curCount = m_Atlas ? m_Atlas->GetSubTextureCount() : 0;
				std::string newName = "sprite_" + std::to_string(curCount);
				AddSprite(newName, { 0.0f, 0.0f, 32.0f, 32.0f });
			}

			const Wui::WuiRect btnDel { leftCol.X + 10.0f + btnHalfW, lY, btnHalfW, 22.0f };
			Wui::Tooltip(ctx, btnDel, "Delete the selected slice");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.del"), btnDel, "✖ Delete Slice", theme))
			{
				if (m_SelectedIndex >= 0)
					DeleteSprite(static_cast<size_t>(m_SelectedIndex));
			}
			lY += 26.0f;
		}

		// One-click generate animation (.wanim) from all slices
		const Wui::WuiRect btnMakeAnim { leftCol.X + 6.0f, lY, leftCol.W - 12.0f, 22.0f };
		const auto makeText = Wui::Tr("asset.atlas.make_animation", "Create animation (.wanim)");
		const bool canMake = !readOnly && m_Atlas && m_Atlas->GetSubTextureCount() > 0;
		if (Wui::ButtonEx(ctx, Wui::HashId("atlas.btn.make_anim"), btnMakeAnim,
			Wui::EllipsizeMiddleToWidth(ctx, makeText, btnMakeAnim.W - 16, theme.FontSizeBody),
			theme, canMake, false, readOnly ? lockedTip : makeText))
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
				m_StatusFeedback = "Generated sequence animation: " + target.filename().u8string();
			}
			catch (const std::exception& error) { reportFailure(error); }
		}
		lY += 28.0f;

		// Slices List with ScrollArea
		const float listH = std::max(0.0f, leftCol.H - (lY - leftCol.Y) - 6.0f);
		const Wui::WuiRect listRect { leftCol.X + 6.0f, lY, leftCol.W - 12.0f, listH };
		Wui::PanelBackground(ctx, listRect, theme.PanelBg, 2.0f);

		if (m_Atlas && listH > 0.0f)
		{
			const auto& allSubs = m_Atlas->GetAllSubTextures();
			const auto favoritePath = fs::u8path(m_LogicalPath).is_absolute() || m_OriginallyProtected
				? AtlasLogicalPath(m_OriginalFile) : Editor::AssetSearch::LogicalPath(m_LogicalPath);
			const float totalH = static_cast<float>(allSubs.size()) * 28.0f + 8.0f;
			auto& favorites = Editor::AssetFavoritesService::Get();
			Wui::BeginScrollArea(ctx, listRect, totalH, m_ListScrollY, theme, Wui::HashId("atlas.scroll.list"));
			int select = -1;
			for (size_t i = size_t(std::max(0.f, m_ListScrollY) / 28); i < allSubs.size(); ++i)
			{
				const float itemY = listRect.Y - m_ListScrollY + 4 + 28.f * i;
				if (itemY >= listRect.Y + listRect.H) break;
				const Wui::WuiRect itemRect { listRect.X + 4, itemY, std::max(1.f, listRect.W - 48), 24 };
				const auto& item = allSubs[i];
				const auto key = favoritePath + "#" + item.Name;
				const std::string itemLabel = item.Name + " [" + std::to_string(int(item.PixelRect.z)) + "x"
					+ std::to_string(int(item.PixelRect.w)) + "]";
				const auto id = Wui::HashId(("atlas.item." + key).c_str());
				if (Wui::ButtonEx(ctx, id, itemRect, Wui::EllipsizeMiddleToWidth(ctx, itemLabel,
					std::max(1.f, itemRect.W - 16), 15.f), theme, true, int(i) == m_SelectedIndex))
					select = static_cast<int>(i);
				const bool starred = favorites.Contains(key);
				if (Wui::FavoriteButton(ctx, Wui::HashId(("atlas.star." + key).c_str()),
					{itemRect.X + itemRect.W + 4, itemY, 24, 24}, starred, theme,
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

		// 3. Right Column: Inspector + Visual Preview Canvas
		const Wui::WuiRect rightCol { rightX, curY, rightW, contentH };
		Wui::PanelBackground(ctx, rightCol, theme.ContentBg, 4.0f);

		Wui::Label(ctx, { rightCol.X + 12.0f, rightCol.Y + 8.0f }, "Sprite Inspector", theme.Text, 12.5f);

		float inspY = rightCol.Y + 30.0f;
		if (readOnly && m_SelectedIndex >= 0 && m_Atlas)
		{
			const auto info = [&](const std::string& text) {
				Wui::LiteralLabel(ctx, { rightCol.X + 12, inspY, rightCol.W - 24, 24 }, text, theme.Text, theme.FontSizeSmall);
				inspY += 24;
			};
			info(m_EditName);
			std::ostringstream dimensions, pivot, border;
			dimensions << "X " << m_EditRectX << "   Y " << m_EditRectY << "   " << m_EditRectW << " × " << m_EditRectH << " px";
			pivot << Wui::Tr("asset.atlas.pivot", "Pivot") << "   " << m_EditPivotX << ", " << m_EditPivotY;
			border << Wui::Tr("asset.atlas.border", "Border") << "   " << m_EditBorderL << ", " << m_EditBorderR
				<< ", " << m_EditBorderT << ", " << m_EditBorderB << " px";
			info(dimensions.str());
			info(pivot.str());
			info(border.str());
		}
		else if (!readOnly && m_SelectedIndex >= 0 && m_Atlas && m_SelectedIndex < static_cast<int>(m_Atlas->GetSubTextureCount()))
		{
			bool fieldsChanged = false;

			// Row 1: Name field
			Wui::Label(ctx, { rightCol.X + 12.0f, inspY + 4.0f }, "(Name):", theme.TextMuted, 11.5f);
			const Wui::WuiRect nameRect { rightCol.X + 120.0f, inspY, std::min(260.0f, rightCol.W - 140.0f), 24.0f };
			Wui::Tooltip(ctx, nameRect, "Slice name");
			std::string oldName = m_EditName;
			if (Wui::TextField(ctx, Wui::HashId("atlas.field.name"), nameRect, m_EditName, theme) || m_EditName != oldName)
			{
				fieldsChanged = true;
			}
			inspY += 30.0f;

			// Row 2: Pixel Rect (X, Y, W, H)
			Wui::Label(ctx, { rightCol.X + 12.0f, inspY + 4.0f }, "Rect X/Y/W/H:", theme.TextMuted, 11.5f);
			float fW = std::min(70.0f, (rightCol.W - 150.0f) / 4.0f);
			float fX = rightCol.X + 120.0f;

			const Wui::WuiRect rX { fX, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, rX, "Slice X coordinate");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.x"), rX, m_EditRectX, 1.0f, 0.0f, 8192.0f, theme))
				fieldsChanged = true;
			fX += fW + 4.0f;

			const Wui::WuiRect rY { fX, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, rY, "Slice Y coordinate");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.y"), rY, m_EditRectY, 1.0f, 0.0f, 8192.0f, theme))
				fieldsChanged = true;
			fX += fW + 4.0f;

			const Wui::WuiRect rW { fX, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, rW, "Slice width");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.w"), rW, m_EditRectW, 1.0f, 1.0f, 8192.0f, theme))
				fieldsChanged = true;
			fX += fW + 4.0f;

			const Wui::WuiRect rH { fX, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, rH, "Slice height");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.h"), rH, m_EditRectH, 1.0f, 1.0f, 8192.0f, theme))
				fieldsChanged = true;

			inspY += 30.0f;

			// Row 3: Pivot (X, Y)
			Wui::Label(ctx, { rightCol.X + 12.0f, inspY + 4.0f }, "Pivot:", theme.TextMuted, 11.5f);
			const Wui::WuiRect pX { rightCol.X + 120.0f, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, pX, "Horizontal pivot [0..1]");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.pivot_x"), pX, m_EditPivotX, 0.01f, 0.0f, 1.0f, theme))
				fieldsChanged = true;

			const Wui::WuiRect pY { rightCol.X + 120.0f + fW + 4.0f, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, pY, "Vertical pivot [0..1]");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.pivot_y"), pY, m_EditPivotY, 0.01f, 0.0f, 1.0f, theme))
				fieldsChanged = true;

			inspY += 26.0f;

			// Fast Preset Buttons (2 rows of 3 buttons)
			float preX = rightCol.X + 120.0f;
			const float preW = 85.0f;
			const Wui::WuiRect btnP0 { preX, inspY, preW, 20.0f };
			Wui::Tooltip(ctx, btnP0, "Set geometric center (0.5, 0.5)");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.pivot_center"), btnP0, "Center (0.5, 0.5)", theme))
			{
				m_EditPivotX = 0.5f; m_EditPivotY = 0.5f; fieldsChanged = true;
			}
			preX += preW + 4.0f;

			const Wui::WuiRect btnP1 { preX, inspY, preW, 20.0f };
			Wui::Tooltip(ctx, btnP1, "Set feet center (0.5, 0.0)");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.pivot_bottom"), btnP1, "Feet (0.5, 0.0)", theme))
			{
				m_EditPivotX = 0.5f; m_EditPivotY = 0.0f; fieldsChanged = true;
			}
			preX += preW + 4.0f;

			const Wui::WuiRect btnP2 { preX, inspY, preW, 20.0f };
			Wui::Tooltip(ctx, btnP2, "Set top-left (0.0, 1.0)");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.pivot_topleft"), btnP2, "Top-Left (0.0, 1.0)", theme))
			{
				m_EditPivotX = 0.0f; m_EditPivotY = 1.0f; fieldsChanged = true;
			}

			inspY += 24.0f;

			preX = rightCol.X + 120.0f;
			const Wui::WuiRect btnP3 { preX, inspY, preW, 20.0f };
			Wui::Tooltip(ctx, btnP3, "Set top-right (1.0, 1.0)");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.pivot_topright"), btnP3, "Top-Right (1.0, 1.0)", theme))
			{
				m_EditPivotX = 1.0f; m_EditPivotY = 1.0f; fieldsChanged = true;
			}
			preX += preW + 4.0f;

			const Wui::WuiRect btnP4 { preX, inspY, preW, 20.0f };
			Wui::Tooltip(ctx, btnP4, "Set bottom-left (0.0, 0.0)");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.pivot_bottomleft"), btnP4, "Bottom-Left (0.0, 0.0)", theme))
			{
				m_EditPivotX = 0.0f; m_EditPivotY = 0.0f; fieldsChanged = true;
			}
			preX += preW + 4.0f;

			const Wui::WuiRect btnP5 { preX, inspY, preW, 20.0f };
			Wui::Tooltip(ctx, btnP5, "Set bottom-right (1.0, 0.0)");
			if (Wui::Button(ctx, Wui::HashId("atlas.btn.pivot_bottomright"), btnP5, "Bottom-Right (1.0, 0.0)", theme))
			{
				m_EditPivotX = 1.0f; m_EditPivotY = 0.0f; fieldsChanged = true;
			}

			inspY += 28.0f;

			// Row 4: 9-Slice Border (L, R, T, B)
			Wui::Label(ctx, { rightCol.X + 12.0f, inspY + 4.0f }, "Border:", theme.TextMuted, 11.5f);
			float bX = rightCol.X + 120.0f;

			const Wui::WuiRect bL { bX, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, bL, "Left border");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.border_l"), bL, m_EditBorderL, 1.0f, 0.0f, 512.0f, theme))
				fieldsChanged = true;
			bX += fW + 4.0f;

			const Wui::WuiRect bR { bX, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, bR, "Right border");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.border_r"), bR, m_EditBorderR, 1.0f, 0.0f, 512.0f, theme))
				fieldsChanged = true;
			bX += fW + 4.0f;

			const Wui::WuiRect bT { bX, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, bT, "Top border");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.border_t"), bT, m_EditBorderT, 1.0f, 0.0f, 512.0f, theme))
				fieldsChanged = true;
			bX += fW + 4.0f;

			const Wui::WuiRect bB { bX, inspY, fW, 24.0f };
			Wui::Tooltip(ctx, bB, "Bottom border");
			if (Wui::DragFloat(ctx, Wui::HashId("atlas.field.border_b"), bB, m_EditBorderB, 1.0f, 0.0f, 512.0f, theme))
				fieldsChanged = true;

			if (fieldsChanged)
			{
				m_Dirty = true;
				CommitToSelected();
			}
			inspY += 30.0f;
		}
		else
		{
			Wui::LiteralLabel(ctx, { rightCol.X + 12, inspY + 8, rightCol.W - 24, 24 },
				readOnly ? lockedTip : "Select a slice in the list on the left, or click [+ Add Slice]", theme.TextMuted, theme.FontSizeSmall);
			inspY += 60.0f;
		}

		// 4. Visual Slice & 9-Slice Preview Canvas
		float canvasY = inspY + 8.0f;
		float canvasH = (rightCol.Y + rightCol.H - 26.0f) - canvasY;
		if (canvasH > 50.0f)
		{
			const Wui::WuiRect canvasBox { rightCol.X + 8.0f, canvasY, rightCol.W - 16.0f, canvasH };
			Wui::PanelBackground(ctx, canvasBox, theme.PanelBg, 3.0f);

			std::string sliceName = (m_SelectedIndex >= 0 && !m_EditName.empty()) ? m_EditName : "(none)";
			Wui::Label(ctx, { canvasBox.X + 10.0f, canvasBox.Y + 6.0f }, "Slice Preview · " + sliceName, theme.Accent, 12.0f);

			const Wui::WuiRect innerCanvas { canvasBox.X + 6.0f, canvasBox.Y + 24.0f, canvasBox.W - 12.0f, canvasBox.H - 30.0f };
			Wui::DrawPanelSurface(ctx, innerCanvas, theme);

			if (m_SelectedIndex >= 0 && m_Atlas)
			{
				const float sliceW = m_EditRectW > 0.0f ? m_EditRectW : 32.0f;
				const float sliceH = m_EditRectH > 0.0f ? m_EditRectH : 32.0f;

				const float maxDrawW = innerCanvas.W - 24.0f;
				const float maxDrawH = innerCanvas.H - 24.0f;
				float scale = std::min(maxDrawW / sliceW, maxDrawH / sliceH);
				if (scale > 1.0f) scale = std::floor(scale);
				scale = std::max(scale, 0.1f);

				const float drawW = sliceW * scale;
				const float drawH = sliceH * scale;
				const Wui::WuiRect imgRect {
					innerCanvas.X + (innerCanvas.W - drawW) * 0.5f,
					innerCanvas.Y + (innerCanvas.H - drawH) * 0.5f,
					drawW,
					drawH
				};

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
					const Wui::WuiColor guideCol { 0.25f, 0.95f, 0.40f, 0.85f };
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
				const Wui::WuiColor pvCol { 0.15f, 0.95f, 0.95f, 1.0f };
				Wui::LineSegment(ctx, { pvScreenX - 8.0f, pvScreenY }, { pvScreenX + 8.0f, pvScreenY }, pvCol, 1.5f);
				Wui::LineSegment(ctx, { pvScreenX, pvScreenY - 8.0f }, { pvScreenX, pvScreenY + 8.0f }, pvCol, 1.5f);

				// Bottom Tag
				std::ostringstream tagStr;
				tagStr << static_cast<int>(sliceW) << " x " << static_cast<int>(sliceH) << " px ("
					   << static_cast<int>(scale) << "x scale) - anchor: (" << std::fixed << std::setprecision(2) << m_EditPivotX
					   << ", " << m_EditPivotY << ")";
				if (m_EditBorderL > 0.0f || m_EditBorderR > 0.0f || m_EditBorderT > 0.0f || m_EditBorderB > 0.0f)
				{
					tagStr << " - 9-slice: [" << static_cast<int>(m_EditBorderL) << ", " << static_cast<int>(m_EditBorderR)
						   << ", " << static_cast<int>(m_EditBorderT) << ", " << static_cast<int>(m_EditBorderB) << "]";
				}
				Wui::Label(ctx, { innerCanvas.X + 8.0f, innerCanvas.Y + innerCanvas.H - 16.0f }, tagStr.str(), theme.TextMuted, 10.0f);
			}
		}

		// Status Feedback Bar
		const Wui::WuiRect statusRect { rightCol.X + 12.0f, rightCol.Y + rightCol.H - 22.0f, rightCol.W - 24.0f, 18.0f };
		Wui::LiteralLabel(ctx, statusRect, m_StatusFeedback, theme.TextMuted, theme.FontSizeCaption);
	}
}

