#include "wldpch.h"
#include "WUI/Modals/AssetPickerModal.h"
#include "WUI/Common/AssetThumbnailRenderer.h"
#include "WUI/Common/EditorPanel.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiLocalization.h"
#include "World/Utils/Paths.h"
#include "World/Core/KeyCodes.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <unordered_set>

namespace World
{
	namespace
	{
		double GetCurrentTimeSeconds()
		{
			using Clock = std::chrono::steady_clock;
			static const auto start = Clock::now();
			return std::chrono::duration<double>(Clock::now() - start).count();
		}

		bool CaseInsensitiveFind(std::string_view haystack, std::string_view needle)
		{
			if (needle.empty()) return true;
			auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
				[](char ch1, char ch2) {
					return std::tolower(static_cast<unsigned char>(ch1)) == std::tolower(static_cast<unsigned char>(ch2));
				});
			return it != haystack.end();
		}

		Wui::WuiColor CategoryColor(AssetCategory cat, const Wui::WuiTheme& theme)
		{
			switch (cat)
			{
			case AssetCategory::Texture:  return theme.Info;
			case AssetCategory::Material: return theme.Accent;
			case AssetCategory::Mesh:     return theme.Success;
			case AssetCategory::Prefab:   return theme.Warning;
			case AssetCategory::Script:   return theme.Warning;
			case AssetCategory::Audio:    return theme.Info;
			case AssetCategory::Level:    return theme.Danger;
			case AssetCategory::Curve:    return theme.Info;
			case AssetCategory::Shader:   return theme.Accent;
			case AssetCategory::UI:       return theme.Accent;
			case AssetCategory::VFX:      return theme.Warning;
			case AssetCategory::Sequence: return theme.Accent;
			case AssetCategory::Cloth: return theme.Accent;
			case AssetCategory::MotionMatching: return theme.Info;
			default:                      return theme.TextMuted;
			}
		}

		const char* CategoryShortName(AssetCategory cat)
		{
			switch (cat)
			{
			case AssetCategory::Texture:  return "TEX";
			case AssetCategory::Material: return "MAT";
			case AssetCategory::Mesh:     return "3D";
			case AssetCategory::Prefab:   return "PREFAB";
			case AssetCategory::Script:   return "LUA";
			case AssetCategory::Audio:    return "AUDIO";
			case AssetCategory::Level:    return "LEVEL";
			case AssetCategory::Curve:    return "CURVE";
			case AssetCategory::Shader:   return "SHADER";
			case AssetCategory::UI:       return "UI";
			case AssetCategory::VFX:      return "VFX";
			case AssetCategory::Sequence: return "SEQ";
			case AssetCategory::Cloth: return "CLO";
			case AssetCategory::MotionMatching: return "MM";
			default:                      return "MISC";
			}
		}
	}

	AssetPickerModal::AssetPickerModal()
		: m_CategoryNames({
			"(All)",
			"(Texture)",
			"(Material)",
			"(Mesh)",
			"(Prefab)",
			"(Script)",
			"(Audio)",
			"(Level)",
			"(Curve)",
			"(Shader)",
			"(UI)",
			"(VFX)",
			"(Sequence)",
			"(MotionMatch)",
			"(Cloth)"
		})
	{
		PopulateProjectAssets();
	}

	void AssetPickerModal::PopulateProjectAssets()
	{
		m_AllAssets.clear();
		std::error_code ec;
		struct SearchRoot
		{
			std::filesystem::path Path;
			bool IsEngineContent = false;
		};
		std::vector<SearchRoot> searchRoots;

		std::filesystem::path primary = World::Paths::AssetRoot();
		if (!primary.empty() && std::filesystem::exists(primary, ec))
			searchRoots.push_back({ primary, false });

		std::filesystem::path engineRoot = World::Paths::EngineContentRoot();
		if (!engineRoot.empty() && std::filesystem::exists(engineRoot, ec))
			searchRoots.push_back({ engineRoot, true });

		if (searchRoots.empty())
			return;

		auto& thumbCache = AssetThumbnailCache::Get();
		std::unordered_set<std::string> seenPaths;

		for (const auto& root : searchRoots)
		{
			std::error_code iterEc;
			for (const auto& entry : std::filesystem::recursive_directory_iterator(root.Path,
				std::filesystem::directory_options::skip_permission_denied, iterEc))
			{
				if (iterEc)
					break;
				std::error_code entryEc;
				if (!entry.is_regular_file(entryEc))
					continue;

				const std::filesystem::path rel = std::filesystem::relative(entry.path(), root.Path, entryEc);
				if (entryEc || rel.empty())
					continue;

				std::string logical = root.IsEngineContent ? ("engine/" + rel.generic_string()) : rel.generic_string();
				if (seenPaths.count(logical))
					continue;
				seenPaths.insert(logical);

				std::string ext = entry.path().extension().string();
				std::transform(ext.begin(), ext.end(), ext.begin(),
					[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (ext == ".gltf" || ext == ".glb" || ext == ".obj" || ext == ".fbx"
					|| ext == ".png" || ext == ".jpg" || ext == ".jpeg"
					|| ext == ".tga" || ext == ".bmp" || ext == ".wtexc")
					continue;
				AssetCategory cat = AssetThumbnailCache::DetectCategory(logical);
				if (cat == AssetCategory::Unknown && ext == ".wpsd")
					cat = AssetCategory::MotionMatching;
				if (cat == AssetCategory::Unknown)
					continue;

				AssetItem item;
				item.Path = logical;
				item.Name = rel.filename().string();
				item.Category = cat;
				m_AllAssets.push_back(std::move(item));

				thumbCache.GetOrCreateThumbnail(logical);
			}
		}

		std::sort(m_AllAssets.begin(), m_AllAssets.end(), [](const AssetItem& a, const AssetItem& b) {
			if (a.Category != b.Category)
				return static_cast<int>(a.Category) < static_cast<int>(b.Category);
			return a.Name < b.Name;
		});
	}

	void AssetPickerModal::Open(std::string_view title, AssetCategory filterCat, std::function<void(const std::string&)> onSelect)
	{
		PopulateProjectAssets();
		m_IsOpen = true;
		m_Title = title.empty() ? Wui::Tr("modal.asset_picker.title", "Select Asset") : std::string(title);
		m_FilterCategory = filterCat;
		m_OnSelect = std::move(onSelect);
		m_SearchQuery.clear();
		m_SelectedItem.clear();
		m_LastClickedItem.clear();
		m_LastClickTime = 0.0;
		m_ScrollOffset = 0.0f;

		if (m_FilterCategory != AssetCategory::Unknown)
		{
			const int idx = static_cast<int>(m_FilterCategory);
			m_SelectedCategoryIndex = (idx >= 0 && idx < static_cast<int>(m_CategoryNames.size())) ? idx : 0;
		}
		else
		{
			m_SelectedCategoryIndex = 0; // All
		}
	}

	void AssetPickerModal::Close()
	{
		m_IsOpen = false;
		m_SelectedItem.clear();
		m_LastClickedItem.clear();
	}

	bool AssetPickerModal::MatchesFilter(const AssetItem& item) const
	{
		const bool wantsPsdOnly = (m_SelectedCategoryIndex == 0 && m_FilterCategory == AssetCategory::Unknown)
			&& (CaseInsensitiveFind(m_Title, "PoseSpaceDeformer") || CaseInsensitiveFind(m_Title, ".wpsd"));
		if (wantsPsdOnly)
		{
			std::string ext = std::filesystem::path(item.Path).extension().string();
			std::transform(ext.begin(), ext.end(), ext.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (ext != ".wpsd")
				return false;
		}
		else if (m_SelectedCategoryIndex > 0)
		{
			AssetCategory targetCat = static_cast<AssetCategory>(m_SelectedCategoryIndex);
			if (item.Category != targetCat)
				return false;
		}

		if (!m_SearchQuery.empty())
		{
			if (!CaseInsensitiveFind(item.Name, m_SearchQuery) &&
				!CaseInsensitiveFind(item.Path, m_SearchQuery))
			{
				return false;
			}
		}

		return true;
	}

	void AssetPickerModal::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		if (!m_IsOpen)
			return;

		const Wui::WuiTheme& theme = host.Theme();
		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float rowH = theme.ControlHeight;
		Wui::WuiId baseId = 0x530000;

		auto snap4 = [](float v) { return std::ceil(v / 4.0f) * 4.0f; };
		auto measureBtn = [&](const std::string& lbl, float minW)
		{
			return std::max(minW, snap4(ctx.MeasureTextWidth(lbl, theme.FontSizeSmall) + 24.0f));
		};

		auto commitSelection = [this, &host]()
		{
			if (m_SelectedItem.empty())
				return;
			if (m_OnSelect)
				m_OnSelect(m_SelectedItem);
			else
				host.OpenAsset(m_SelectedItem);
			Close();
		};

		if (ctx.IsKeyPressed(KeyCodes::Escape))
		{
			Close();
			return;
		}
		if (ctx.IsKeyPressed(KeyCodes::Enter) && !m_SelectedItem.empty())
		{
			commitSelection();
			return;
		}

		ctx.PushOverlay();

		Wui::PanelBackground(ctx, rect, theme.ModalBackdrop, 0.0f);
		ctx.RegisterOverlayRect(rect);

		const float modalW = std::min(rect.W - 32.0f, 744.0f);
		const float modalH = std::min(rect.H - 32.0f, 540.0f);
		const float modalX = rect.X + (rect.W - modalW) * 0.5f;
		const float modalY = rect.Y + (rect.H - modalH) * 0.5f;
		const Wui::WuiRect modalRect { modalX, modalY, modalW, modalH };

		Wui::DrawPanelSurface(ctx, modalRect, theme);
		ctx.RegisterOverlayRect(modalRect);

		const float innerX = modalRect.X + 16.0f;
		const float innerW = modalRect.W - 32.0f;
		float curY = modalRect.Y + 12.0f;

		// Header: Title + Close button
		Wui::Label(ctx, { innerX, curY + 2.0f }, m_Title, theme.Text, theme.FontSizeTitle);
		const Wui::WuiRect closeBtnRect { modalRect.X + modalRect.W - 36.0f, curY, 24.0f, 24.0f };
		if (Wui::ButtonEx(ctx, baseId++, closeBtnRect, "×", theme, true, false,
			Wui::Tr("modal.asset_picker.close.tip", "Close asset picker (Esc).")))
		{
			Close();
			ctx.PopOverlay();
			return;
		}
		curY += 32.0f;

		// Row 1: Search bar + View mode toggle
		const std::string viewLbl = m_ViewMode == 0
			? Wui::Tr("modal.asset_picker.view.grid", "Grid View")
			: Wui::Tr("modal.asset_picker.view.list", "List View");
		const float viewToggleW = measureBtn(viewLbl, 88.0f);
		const float searchW = std::max(140.0f, innerW - viewToggleW - pad);
		const Wui::WuiRect searchRect { innerX, curY, searchW, rowH };
		const Wui::WuiId searchId = baseId++;
		Wui::SearchField(ctx, searchId, searchRect, m_SearchQuery,
			Wui::Tr("modal.asset_picker.search.placeholder", "Search assets by name or path..."), theme);
		if (ctx.Focus() == searchId)
			ctx.SetTextInputActive(true);

		const Wui::WuiRect viewToggleRect { innerX + searchW + pad, curY, viewToggleW, rowH };
		if (Wui::ButtonEx(ctx, baseId++, viewToggleRect, viewLbl, theme, true, false,
			Wui::Tr("modal.asset_picker.view.tip", "Switch between thumbnail grid view and detailed list view.")))
		{
			m_ViewMode = 1 - m_ViewMode;
		}
		curY += rowH + pad;

		// Rows 2-3: Clean 2x7 Category Filter Pills (zero text clipping, real Accent highlight)
		const std::vector<std::string> catLabels = {
			Wui::Tr("modal.asset_picker.cat.all", "All"),
			Wui::Tr("modal.asset_picker.cat.texture", "Texture"),
			Wui::Tr("modal.asset_picker.cat.material", "Material"),
			Wui::Tr("modal.asset_picker.cat.mesh", "Model"),
			Wui::Tr("modal.asset_picker.cat.prefab", "Prefab"),
			Wui::Tr("modal.asset_picker.cat.script", "Script"),
			Wui::Tr("modal.asset_picker.cat.audio", "Audio"),
			Wui::Tr("modal.asset_picker.cat.level", "Level"),
			Wui::Tr("modal.asset_picker.cat.curve", "Curve"),
			Wui::Tr("modal.asset_picker.cat.shader", "Shader"),
			Wui::Tr("modal.asset_picker.cat.ui", "UI"),
			Wui::Tr("modal.asset_picker.cat.vfx", "VFX"),
			Wui::Tr("modal.asset_picker.cat.sequence", "Sequence"),
			Wui::Tr("modal.asset_picker.cat.motion_matching", "Motion")
		};
		constexpr int kPerRow = 7;
		const float pillH = 24.0f;
		const float pillW = (innerW - gap * static_cast<float>(kPerRow - 1)) / static_cast<float>(kPerRow);
		for (int i = 0; i < static_cast<int>(catLabels.size()); ++i)
		{
			const int row = i / kPerRow;
			const int col = i % kPerRow;
			const Wui::WuiRect pillRect {
				innerX + static_cast<float>(col) * (pillW + gap),
				curY + static_cast<float>(row) * (pillH + gap),
				pillW,
				pillH
			};
			const bool isSelected = (m_SelectedCategoryIndex == i);
			if (Wui::ButtonEx(ctx, baseId++, pillRect, catLabels[static_cast<size_t>(i)], theme, true, isSelected))
			{
				m_SelectedCategoryIndex = i;
				m_ScrollOffset = 0.0f;
			}
		}
		curY += (pillH + gap) * 2.0f + gap;

		// Content Area
		const float footerH = rowH + 20.0f;
		const float listAreaHeight = std::max(100.0f, modalRect.Y + modalRect.H - footerH - curY - gap);
		const Wui::WuiRect listRect { innerX, curY, innerW, listAreaHeight };

		Wui::PanelBackground(ctx, listRect, theme.ContentBg, theme.Radius);
		Wui::HighlightOutline(ctx, listRect, theme.Border, theme.Radius, 1.0f);

		std::vector<const AssetItem*> visibleAssets;
		for (const auto& item : m_AllAssets)
		{
			if (MatchesFilter(item))
				visibleAssets.push_back(&item);
		}

		if (visibleAssets.empty())
		{
			Wui::EmptyState(ctx, listRect, "DIR",
				Wui::Tr("modal.asset_picker.empty.title", "No Matching Assets"),
				Wui::Tr("modal.asset_picker.empty.hint", "Try a different search keyword or switch to the All category."),
				"", 0, theme);
		}
		else if (m_ViewMode == 0)
		{
			const float cardW = 96.0f;
			const float cardH = 92.0f;
			const int cols = std::max(1, static_cast<int>((listRect.W - pad) / (cardW + pad)));
			const size_t rowCount = (visibleAssets.size() + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols);
			const float totalContentH = pad + static_cast<float>(rowCount) * (cardH + pad);

			Wui::BeginScrollArea(ctx, listRect, totalContentH, m_ScrollOffset, theme);

			const float startX = listRect.X + pad;
			const float startY = listRect.Y + pad;

			for (size_t i = 0; i < visibleAssets.size(); ++i)
			{
				const int col = static_cast<int>(i) % cols;
				const int row = static_cast<int>(i) / cols;
				const float itemX = startX + static_cast<float>(col) * (cardW + pad);
				const float itemY = startY + static_cast<float>(row) * (cardH + pad) - m_ScrollOffset;

				if (itemY + cardH < listRect.Y || itemY > listRect.Y + listRect.H)
					continue;

				const auto* item = visibleAssets[i];
				const bool isSelected = (m_SelectedItem == item->Path);
				const Wui::WuiRect cardRect { itemX, itemY, cardW, cardH };
				const bool hovered = ctx.IsHovered(cardRect);

				Wui::PanelBackground(ctx, cardRect, isSelected ? theme.Selection : (hovered ? theme.HoverBg : theme.ButtonBg), theme.Radius);

				const Wui::WuiRect imgRect { itemX + 5.0f, itemY + 5.0f, cardW - 10.0f, 56.0f };
				Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, imgRect, item->Path, item->Category, theme);

				const std::string cardLabel = Wui::EllipsizeMiddleToWidth(ctx, item->Name, cardW - 12.0f, theme.FontSizeCaption);
				Wui::Label(ctx, { itemX + 6.0f, itemY + 66.0f }, cardLabel, isSelected ? theme.TextBright : theme.TextMuted, theme.FontSizeCaption);

				if (hovered && ctx.Input().MouseClicked[0])
					m_SelectedItem = item->Path;
				if (hovered && ctx.Input().MouseDoubleClicked[0])
				{
					m_SelectedItem = item->Path;
					commitSelection();
					Wui::EndScrollArea(ctx);
					ctx.PopOverlay();
					return;
				}

				if (isSelected)
				{
					Wui::Badge(ctx, { itemX + cardW - 22.0f, itemY + 4.0f, 18.0f, 16.0f },
						"✓", theme.Accent, theme.TextBright, theme, 9.0f);
				}

				Wui::HighlightOutline(ctx, cardRect, isSelected ? theme.Accent : (hovered ? theme.BorderStrong : theme.Border),
					theme.Radius, isSelected ? 2.0f : 1.0f);
				Wui::Tooltip(ctx, cardRect, item->Path);
			}

			Wui::EndScrollArea(ctx);
		}
		else
		{
			const float itemRowH = 26.0f;
			const float totalContentH = static_cast<float>(visibleAssets.size()) * (itemRowH + 2.0f) + 4.0f;

			Wui::BeginScrollArea(ctx, listRect, totalContentH, m_ScrollOffset, theme);

			float rowY = listRect.Y + 4.0f - m_ScrollOffset;
			for (const auto* item : visibleAssets)
			{
				if (rowY + itemRowH >= listRect.Y && rowY <= listRect.Y + listRect.H)
				{
					const bool isSelected = (m_SelectedItem == item->Path);
					const Wui::WuiRect rowRect { listRect.X + 4.0f, rowY, listRect.W - 8.0f, itemRowH };
					const bool hovered = ctx.IsHovered(rowRect);

					if (isSelected)
						Wui::PanelBackground(ctx, rowRect, theme.Selection, 2.0f);
					else if (hovered)
						Wui::PanelBackground(ctx, rowRect, theme.HoverBg, 2.0f);

					const Wui::WuiColor badgeCol = CategoryColor(item->Category, theme);
					Wui::Badge(ctx, { rowRect.X + 4.0f, rowY + 3.0f, 52.0f, 20.0f },
						CategoryShortName(item->Category), badgeCol, theme.TextBright, theme, 10.0f);

					Wui::Label(ctx, { rowRect.X + 64.0f, rowY + 5.0f },
						Wui::EllipsizeMiddleToWidth(ctx, item->Name, 180.0f, theme.FontSizeSmall),
						isSelected ? theme.TextBright : theme.Text, theme.FontSizeSmall);
					Wui::Label(ctx, { rowRect.X + 252.0f, rowY + 6.0f },
						Wui::EllipsizeMiddleToWidth(ctx, item->Path, std::max(80.0f, rowRect.W - 260.0f), theme.FontSizeCaption),
						theme.TextDisabled, theme.FontSizeCaption);

					if (hovered && ctx.Input().MouseClicked[0])
						m_SelectedItem = item->Path;
					if (hovered && ctx.Input().MouseDoubleClicked[0])
					{
						m_SelectedItem = item->Path;
						commitSelection();
						Wui::EndScrollArea(ctx);
						ctx.PopOverlay();
						return;
					}

					if (isSelected)
						Wui::LineSegment(ctx, { rowRect.X, rowY }, { rowRect.X, rowY + itemRowH }, theme.Accent, 2.0f);

					Wui::Tooltip(ctx, rowRect, item->Path);
				}
				rowY += itemRowH + 2.0f;
			}

			Wui::EndScrollArea(ctx);
		}

		// Footer (right-aligned dynamically measured buttons)
		const float footerY = modalRect.Y + modalRect.H - rowH - 12.0f;
		Wui::LineSegment(ctx, { innerX, footerY - 8.0f }, { innerX + innerW, footerY - 8.0f }, theme.Border, 1.0f);

		const std::string selectBtnLabel = m_OnSelect
			? Wui::Tr("modal.asset_picker.confirm", "Select")
			: Wui::Tr("modal.asset_picker.open", "Open Asset");
		const std::string cancelBtnLabel = Wui::Tr("modal.asset_picker.cancel", "Cancel");
		const std::string locateBtnLabel = Wui::Tr("modal.asset_picker.locate", "Locate File");

		const float selectBtnW = measureBtn(selectBtnLabel, 84.0f);
		const float cancelBtnW = measureBtn(cancelBtnLabel, 72.0f);
		const float locateBtnW = measureBtn(locateBtnLabel, 84.0f);

		float rightX = innerX + innerW;
		const Wui::WuiRect selectRect { rightX - selectBtnW, footerY, selectBtnW, rowH };
		rightX -= selectBtnW + pad;
		const Wui::WuiRect cancelRect { rightX - cancelBtnW, footerY, cancelBtnW, rowH };
		rightX -= cancelBtnW + pad;
		const Wui::WuiRect revealRect { rightX - locateBtnW, footerY, locateBtnW, rowH };

		const float statusAvailW = std::max(80.0f, (m_SelectedItem.empty() ? cancelRect.X : revealRect.X) - innerX - pad);
		const std::string statusText = m_SelectedItem.empty()
			? Wui::Tr("modal.asset_picker.hint", "Click or double-click an asset to select it")
			: Wui::TrFormat("modal.asset_picker.selected", "Selected: {path}", { { "path", m_SelectedItem } });
		Wui::Label(ctx, { innerX, footerY + (rowH - theme.FontSizeSmall) * 0.5f },
			Wui::EllipsizeMiddleToWidth(ctx, statusText, statusAvailW, theme.FontSizeSmall),
			m_SelectedItem.empty() ? theme.TextMuted : theme.Text, theme.FontSizeSmall);

		if (!m_SelectedItem.empty())
		{
			if (Wui::ButtonEx(ctx, baseId++, revealRect, locateBtnLabel, theme, true, false,
				Wui::Tr("modal.asset_picker.locate.tip", "Reveal the selected asset in the Content Browser or File Explorer.")))
			{
				if (host.RevealAssetInContentBrowser(m_SelectedItem))
				{
					host.Notify(Wui::TrFormat("modal.asset_picker.notify.revealed_cb", "Revealed in Content Browser: {path}", { { "path", m_SelectedItem } }));
				}
				else
				{
					std::error_code resolveEc;
					std::filesystem::path full;
					if (m_SelectedItem.rfind("engine/", 0) == 0 || m_SelectedItem.rfind("Engine/", 0) == 0)
						full = World::Paths::EngineContentRoot() / std::filesystem::path(m_SelectedItem.substr(7));
					else if (m_SelectedItem.rfind("Engine/content/", 0) == 0 || m_SelectedItem.rfind("engine/content/", 0) == 0)
						full = World::Paths::EngineContentRoot() / std::filesystem::path(m_SelectedItem.substr(15));
					else
					{
						full = World::Paths::AssetRoot() / std::filesystem::path(m_SelectedItem);
						if (!std::filesystem::exists(full, resolveEc))
							full = World::Paths::ProjectDir() / std::filesystem::path(m_SelectedItem);
					}
#ifdef _WIN32
					std::filesystem::path target = std::filesystem::absolute(full, resolveEc);
					if (!resolveEc && std::filesystem::exists(target, resolveEc) && !std::filesystem::is_directory(target, resolveEc))
					{
						const std::wstring params = L"/select,\"" + target.wstring() + L"\"";
						ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
					}
					else
					{
						std::filesystem::path dir = std::filesystem::is_directory(target, resolveEc) ? target : target.parent_path();
						if (!dir.empty() && std::filesystem::exists(dir, resolveEc))
							ShellExecuteW(nullptr, L"open", dir.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
					}
#else
					(void)full;
#endif
					host.Notify(Wui::TrFormat("modal.asset_picker.notify.revealed_fs", "Revealed in File Explorer: {path}", { { "path", m_SelectedItem } }));
				}
			}
		}

		if (Wui::ButtonEx(ctx, baseId++, cancelRect, cancelBtnLabel, theme, true, false,
			Wui::Tr("modal.asset_picker.cancel.tip", "Cancel without changing the asset reference (Esc).")))
		{
			Close();
			ctx.PopOverlay();
			return;
		}

		const bool canCommit = !m_SelectedItem.empty();
		if (Wui::ButtonEx(ctx, baseId++, selectRect, selectBtnLabel, theme, canCommit, canCommit,
			canCommit ? Wui::Tr("modal.asset_picker.confirm.tip", "Confirm the selected asset (Enter).")
				: Wui::Tr("modal.asset_picker.confirm.disabled", "Select an asset from the list first.")))
		{
			commitSelection();
			ctx.PopOverlay();
			return;
		}

		ctx.PopOverlay();
	}
}
