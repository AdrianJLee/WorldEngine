#include "ContentBrowserPanel_Internal.h"
#include "WUI/Common/AssetThumbnailRenderer.h"

namespace World
{

using namespace ContentBrowserPanelDetail;

namespace ContentBrowserPanelDetail
{
	constexpr Wui::WuiColor kAnimGraphIconTint { 0.36f, 0.84f, 0.78f, 1.0f };
bool IsPluginManifestPath(const std::filesystem::path& path){
			return path.filename() == "plugin.we.yaml";
		}


void RegisterDisabledMenuItem(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect, const std::string& label, const std::string& reason){
			if (ctx.IsHovered(rect))
				ctx.SetTooltip(reason);
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "menu-item";
			node.Label = label;
			node.Tooltip = reason;
			node.Rect = rect;
			node.Enabled = false;
			node.Interactive = true;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}


std::string FormatBytes(size_t bytes){
			const char* units[] = { "B", "KB", "MB", "GB", "TB" };
			double value = static_cast<double>(bytes);
			int unit = 0;
			while (value >= 1024 && unit < 4)
			{
				value /= 1024;
				++unit;
			}
			char buffer[64];
			std::snprintf(buffer, sizeof(buffer), "%.2f %s", value, units[unit]);
			return buffer;
		}


std::string TextureArtifactBadgeText(Editor::TextureArtifactState state){
			switch (state)
			{
				case Editor::TextureArtifactState::Fresh:
					return Wui::Tr("panel.content_browser.badge.texture_baked", "Baked");
				case Editor::TextureArtifactState::Stale:
					return Wui::Tr("panel.content_browser.badge.texture_needs_bake", "Needs bake");
				case Editor::TextureArtifactState::NoSource:
				case Editor::TextureArtifactState::Invalid:
					return Wui::Tr("panel.content_browser.badge.texture_unreadable", "Unreadable");
				case Editor::TextureArtifactState::NoArtifact:
				default:
					return Wui::Tr("panel.content_browser.badge.texture_unbaked", "Unbaked");
			}
		}


const char* TextureArtifactBadgeCode(Editor::TextureArtifactState state){
			switch (state)
			{
				case Editor::TextureArtifactState::Fresh: return "baked";
				case Editor::TextureArtifactState::Stale: return "needs-rebake";
				case Editor::TextureArtifactState::NoSource: return "no-source";
				case Editor::TextureArtifactState::Invalid: return "unreadable";
				case Editor::TextureArtifactState::NoArtifact:
				default: return "unbaked";
			}
		}


bool IsWithinOrEqual(const std::filesystem::path& candidate, const std::filesystem::path& root){
			if (candidate == root)
				return true;
			const std::filesystem::path relative = candidate.lexically_relative(root);
			const std::string text = relative.generic_string();
			return !text.empty() && text.rfind("..", 0) != 0;
		}


bool IsHiddenContentArtifact(const std::filesystem::path& path){
			const std::string ext = LowerExtension(path);
			if (ext == ".wtexc")
				return true;
			std::string name = path.filename().string();
			std::transform(name.begin(), name.end(), name.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (name.size() > 9 && name.compare(name.size() - 9, 9, ".wmat.png") == 0)
				return true;
			if (name.size() > 11 && name.compare(name.size() - 11, 11, ".wmodel.png") == 0)
				return true;
			return false;
		}


std::filesystem::path MakeUniqueFileName(const std::filesystem::path& dir, const std::string& fileName){
			const std::filesystem::path name(fileName);
			std::filesystem::path candidate = dir / name;
			int counter = 1;
			std::error_code existsError;
			while (std::filesystem::exists(candidate, existsError))
				candidate = dir / (UiAssetOperations::Stem(name).string() + "-" + std::to_string(counter++)
					+ UiAssetOperations::Extension(name).string());
			return candidate;
		}


bool IsTextureSourcePath(const std::filesystem::path& path){
			return DescribeAssetType(path, false).Kind == EditorAssetKind::TextureSource;
		}


void AppendInjectedDroppedFiles(std::vector<std::string>& dropped){
			static bool injected = false;
			if (injected)
				return;
			const char* inject = std::getenv("WLD_DROP_FILES");
			if (inject == nullptr || *inject == '\0')
				return;
			if (const char* trigger = std::getenv("WLD_DROP_TRIGGER"); trigger != nullptr && *trigger != '\0')
			{
				std::error_code triggerError;
				if (!std::filesystem::exists(std::filesystem::path(trigger), triggerError))
					return;
			}
			injected = true;
			const std::string list(inject);
			size_t start = 0;
			size_t added = 0;
			while (start <= list.size())
			{
				const size_t end = list.find(';', start);
				const std::string item = list.substr(start,
					end == std::string::npos ? std::string::npos : end - start);
				if (!item.empty())
				{
					dropped.push_back(item);
					++added;
				}
				if (end == std::string::npos)
					break;
				start = end + 1;
			}
			WLD_CORE_INFO("[switch] WLD_DROP_FILES: injected {0} path(s) into the content browser drop queue",
				added);
		}


std::string RenameNameWithExtension(const std::filesystem::path& target, const std::string& stemEdit){
			return UiAssetOperations::RenamedFile(target, std::filesystem::u8path(stemEdit)).u8string();
		}


bool EqualsNoCaseAscii(const std::string& left, const std::string& right){
			if (left.size() != right.size())
				return false;
			for (size_t index = 0; index < left.size(); ++index)
			{
				const auto lower = [](unsigned char value) -> unsigned char
				{
					return value >= 'A' && value <= 'Z'
						? static_cast<unsigned char>(value - 'A' + 'a') : value;
				};
				if (lower(static_cast<unsigned char>(left[index]))
					!= lower(static_cast<unsigned char>(right[index])))
					return false;
			}
			return true;
		}


std::string RenameErrorFor(const std::filesystem::path& target, const std::string& newName){
			if (newName.empty())
				return Wui::Tr("panel.content_browser.rename.error.empty", "Name cannot be empty");
			for (const char character : newName)
			{
				if (character == '\\' || character == '/' || character == ':' || character == '*'
					|| character == '?' || character == '"' || character == '<' || character == '>'
					|| character == '|')
					return Wui::Tr("panel.content_browser.rename.error.illegal",
						"Name contains illegal characters (\\ / : * ? \" < > |)");
			}
			const auto finalName = RenameNameWithExtension(target, newName);
			if (newName == "." || newName == ".." || newName.back() == ' ' || newName.back() == '.')
				return Wui::Tr("panel.content_browser.rename.error.invalid", "Choose a valid file name");
			if (!EqualsNoCaseAscii(finalName, target.filename().u8string()))
			{
				std::error_code existsError;
				if (std::filesystem::exists(target.parent_path() / std::filesystem::u8path(finalName), existsError))
					return Wui::Tr("panel.content_browser.rename.error.duplicate",
						"An item with this name already exists in this folder");
				if (existsError) return existsError.message();
			}
			return {};
		}

}

void ContentBrowserPanel::RenderGridSlices(Wui::WuiContext& ctx, const Wui::WuiRect& area, const Wui::WuiTheme& theme, const std::vector<BrowserSlice>& slices, const std::function<void(const std::filesystem::path&, const Wui::WuiRect&, bool)>& interact, bool treeRenameDrawn){
		const float gap = theme.Pad;
		const int columns = std::max(1, static_cast<int>((area.W + gap) / (kSliceMinSize + gap)));
		const float cellW = std::max(kSliceMinSize,
			(area.W - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
		const float cellH = std::max(kSliceMinSize, cellW);
		const size_t rowCount = (slices.size() + static_cast<size_t>(columns) - 1) / static_cast<size_t>(columns);
		const float contentHeight = gap + static_cast<float>(rowCount) * (cellH + gap);
		if (!m_Favorites.Reveal.empty())
		{
			const auto found = std::find_if(slices.begin(), slices.end(),
				[this](const auto& slice) { return slice.Path == m_Favorites.Reveal; });
			if (found != slices.end())
				m_Model.ContentScroll = gap + (found - slices.begin()) / columns * (cellH + gap)
					- std::max(0.0f, (area.H - cellH) * 0.5f);
			m_Favorites.Reveal.clear();
		}
		Wui::BeginScrollArea(ctx, area, contentHeight, m_Model.ContentScroll, theme);
		const float nameSize = theme.FontSizeBody;
		const float infoSize = theme.FontSizeCaption;
		const float textBudget = std::max(0.0f, cellW - gap * 2.0f);
		for (size_t i = 0; i < slices.size(); ++i)
		{
			const BrowserSlice& slice = slices[i];
			const int column = static_cast<int>(i % static_cast<size_t>(columns));
			const int rowIndex = static_cast<int>(i / static_cast<size_t>(columns));
			const Wui::WuiRect cell {
				area.X + (cellW + gap) * static_cast<float>(column),
				area.Y + gap + (cellH + gap) * static_cast<float>(rowIndex) - m_Model.ContentScroll,
				cellW, cellH };
			if (cell.Y + cell.H < area.Y || cell.Y > area.Y + area.H)
				continue;
			RegisterSliceNode(slice, ctx.ClippedRect(cell));
			const bool selected = m_Model.Selected.find(slice.Path) != m_Model.Selected.end();
			const bool hovered = ctx.IsHovered(cell);

			const float iconSize = kSliceIconSize * (hovered ? kSliceHoverIconScale : 1.0f);
			const Wui::WuiRect thumbRect { cell.X + cell.W * 0.5f - iconSize * 0.5f,
					cell.Y + gap - (iconSize - kSliceIconSize) * 0.5f, iconSize, iconSize };
			if (!slice.IsDir)
			{
				Editor::AssetThumbnailRenderer::DrawThumbnail(ctx, thumbRect,
					slice.ThumbnailPath, slice.ThumbCategory, theme);
			}
			else if (m_DirIconId != 0)
			{
				Wui::Icon(ctx, thumbRect, m_DirIconId, { 0, 1, 1, -1 }, theme.TextBright, theme);
			}

			if (slice.Kind == EditorAssetKind::Shader)
			{
				const Wui::LocalizedLabel badge =
					Wui::TrLabel("asset.file.shader", "Material Shader");
				const float badgeSize = infoSize;
				const float badgeW = ctx.MeasureTextWidth(badge.Text, badgeSize) + theme.PadSmall * 2.0f;
				const float badgeH = badgeSize + 4.0f;
				Wui::Badge(ctx, { cell.X + gap, cell.Y + gap, badgeW, badgeH }, badge.Text,
					kShaderBadgeFill, kShaderBadgeText, theme, badgeSize);
			}

			if (slice.Kind == EditorAssetKind::AnimGraph)
			{
				const Wui::LocalizedLabel badge = Wui::TrLabel("asset.file.animgraph", "Animation Graph");
				const float badgeSize = infoSize;
				const float badgeW = ctx.MeasureTextWidth(badge.Text, badgeSize) + theme.PadSmall * 2.0f;
				const float badgeH = badgeSize + 4.0f;
				Wui::Badge(ctx, { cell.X + gap, cell.Y + gap, badgeW, badgeH }, badge.Text,
					kAnimGraphIconTint, theme.WindowBg, theme, badgeSize);
			}
			if (slice.Extension == ".wprefab")
			{
				const Wui::LocalizedLabel badge = Wui::TrLabel("asset.type.prefab", "Prefab");
				const float badgeSize = infoSize;
				const float badgeW = ctx.MeasureTextWidth(badge.Text, badgeSize) + theme.PadSmall * 2.0f;
				const float badgeH = badgeSize + 4.0f;
				Wui::Badge(ctx, { cell.X + gap, cell.Y + gap, badgeW, badgeH }, badge.Text,
					theme.Accent, theme.TextBright, theme, badgeSize);
			}

			if (slice.Kind == EditorAssetKind::UiDocument)
			{
				const Wui::LocalizedLabel badge = Wui::TrLabel("asset.file.ui", "UI Document");
				const float badgeSize = infoSize;
				const float badgeW = ctx.MeasureTextWidth(badge.Text, badgeSize) + theme.PadSmall * 2.0f;
				const float badgeH = badgeSize + 4.0f;
				Wui::Badge(ctx, { cell.X + gap, cell.Y + gap, badgeW, badgeH }, badge.Text,
					kUiBadgeFill, kUiBadgeText, theme, badgeSize);
			}

			if (slice.GeneratedSource)
			{
				const std::string badgeText = Wui::Tr("asset.badge.generated", "Generated");
				const float badgeSize = infoSize;
				const float badgeW = ctx.MeasureTextWidth(badgeText, badgeSize) + theme.PadSmall * 2.0f;
				const float badgeH = badgeSize + 4.0f;
				Wui::Badge(ctx, { cell.X + gap, cell.Y + gap, badgeW, badgeH }, badgeText,
					theme.Warning, theme.TextBright, theme, badgeSize);
				RegisterGeneratedBadgeNode(slice, { cell.X + gap, cell.Y + gap, badgeW, badgeH });
			}

			if (slice.UnexpectedSourceInContent)
			{
				const std::string badgeText = Wui::Tr("panel.content_browser.badge.unexpected_source",
					"Source in Content");
				const float badgeSize = infoSize;
				const float badgeW = ctx.MeasureTextWidth(badgeText, badgeSize) + theme.PadSmall * 2.0f;
				const float badgeH = badgeSize + 4.0f;
				const Wui::WuiRect badgeRect { cell.X + gap, cell.Y + gap, badgeW, badgeH };
				Wui::Badge(ctx, badgeRect, badgeText,
					theme.Warning, theme.TextBright, theme, badgeSize);
				RegisterUnexpectedSourceBadgeNode(slice, badgeRect);
			}

			if (slice.TextureArtifactKnown)
			{
				const float badgeSize = infoSize;
				const float badgeH = badgeSize + 4.0f;
				float badgeX = cell.X + gap;
				const std::string assetText = slice.HasTextureAsset
					? Wui::Tr("panel.content_browser.badge.texture_asset", "Asset")
					: Wui::Tr("panel.content_browser.badge.texture_defaults", "Defaults");
				const float assetW = ctx.MeasureTextWidth(assetText, badgeSize) + theme.PadSmall * 2.0f;
				Wui::Badge(ctx, { badgeX, cell.Y + gap, assetW, badgeH }, assetText,
					slice.HasTextureAsset ? theme.Accent : theme.ActiveBg, theme.Text, theme, badgeSize);
				badgeX += assetW + theme.PadSmall;
				const std::string artifactText = TextureArtifactBadgeText(slice.TextureArtifact);
				const float artifactW = ctx.MeasureTextWidth(artifactText, badgeSize) + theme.PadSmall * 2.0f;
				const bool fresh = slice.TextureArtifact == Editor::TextureArtifactState::Fresh;
				const bool broken = slice.TextureArtifact == Editor::TextureArtifactState::Invalid
					|| slice.TextureArtifact == Editor::TextureArtifactState::NoSource;
				Wui::Badge(ctx, { badgeX, cell.Y + gap, artifactW, badgeH }, artifactText,
					fresh ? theme.Success : (broken ? theme.Danger : (slice.TextureArtifact == Editor::TextureArtifactState::Stale
						? theme.Warning : theme.ActiveBg)),
					theme.TextBright, theme, badgeSize);
				badgeX += artifactW;
				RegisterTextureBadgeNode(slice,
					{ cell.X + gap, cell.Y + gap, std::max(1.0f, badgeX - cell.X - gap), badgeH });
			}

			const float infoY = cell.Y + cell.H - gap - infoSize;
			const float nameY = infoY - theme.PadSmall - nameSize;
			const float uiScale = Wui::UiScale();
			if (std::abs(slice.CachedGridBudget - textBudget) > 0.5f || slice.CachedGridUiScale != uiScale)
			{
				slice.CachedShownName = EllipsizeToWidth(ctx, slice.Name, textBudget, nameSize);
				slice.CachedShownNameW = ctx.MeasureTextWidth(slice.CachedShownName, nameSize);
				const uintmax_t bytes = slice.IsDir ? 0 : (slice.SizeKnown ? slice.Size : FileSize(slice.Path));
				const std::string info = slice.IsDir
					? Wui::Tr("panel.content_browser.slice.folder", "Folder")
					: ((slice.Extension == ".gltf" || slice.Extension == ".glb" || slice.Extension == ".wprefab"
							|| slice.Extension == ".slang" || slice.Kind == EditorAssetKind::CppHeader
							|| slice.Kind == EditorAssetKind::CppSource || slice.PluginManifest
							|| slice.Kind == EditorAssetKind::UiDocument)
						? slice.TypeLabel
						: (slice.Extension.empty() ? slice.TypeLabel : slice.Extension)) + " · "
						+ FormatBytes(static_cast<size_t>(bytes));
				slice.CachedShownInfo = EllipsizeToWidth(ctx, info, textBudget, infoSize);
				slice.CachedShownInfoW = ctx.MeasureTextWidth(slice.CachedShownInfo, infoSize);
				slice.CachedGridBudget = textBudget;
				slice.CachedGridUiScale = uiScale;
			}
			const std::string& nameText = slice.CachedShownName;
			const float nameW = slice.CachedShownNameW;
			const float nameX = cell.X + (cell.W - nameW) * 0.5f;
			if (selected)
				Wui::PanelBackground(ctx,
					{ nameX - theme.PadSmall, nameY - 1.0f, nameW + theme.PadSmall * 2.0f, nameSize + 4.0f },
					theme.Selection, theme.Radius);
			if (!nameText.empty())
				Wui::LiteralLabel(ctx, { nameX, nameY, nameW, nameSize }, nameText, theme.Text, nameSize);

			const std::string& infoText = slice.CachedShownInfo;
			if (!infoText.empty())
				Wui::Label(ctx,
					{ cell.X + (cell.W - slice.CachedShownInfoW) * 0.5f, infoY },
					infoText, theme.TextMuted, infoSize);

			Wui::WuiColor stroke = theme.Border;
			float thickness = 1.0f;
			if (selected)
			{
				stroke = hovered
					? MixColor(theme.Accent, theme.TextBright, kSelectedHoverLighten)
					: theme.Accent;
				thickness = 2.0f;
			}
			else if (hovered)
				stroke = theme.BorderStrong;
			Wui::HighlightOutline(ctx, cell, stroke, theme.Radius, thickness);

			interact(slice.Path, cell, slice.IsDir);
			if (SupportsFavorites())
				RenderFavoriteStar(ctx, { cell.X + cell.W - 24.0f, cell.Y + gap + kSliceIconSize - 20.0f, 20.0f, 20.0f },
					slice.ThumbnailPath, slice.IsDir, "grid", theme);
			if (!treeRenameDrawn && m_Model.RenameTarget == slice.Path)
				RenderRenameField(ctx, slice.Path,
					{ cell.X + gap, nameY - 1.0f, textBudget, nameSize + 4.0f }, theme);
		}
		Wui::EndScrollArea(ctx);
	}


void ContentBrowserPanel::RenderListSlices(Wui::WuiContext& ctx, const Wui::WuiRect& area, const Wui::WuiTheme& theme, const std::vector<BrowserSlice>& slices, int& sortColumn, bool& sortAscending, const std::function<void(const std::filesystem::path&, const Wui::WuiRect&, bool)>& interact, bool treeRenameDrawn){
		const float typeW = std::min(kListTypeColumnWidth, std::max(theme.Pad * 4.0f, area.W * kListColumnShare));
		const float sizeW = std::min(kListSizeColumnWidth, std::max(theme.Pad * 4.0f, area.W * kListColumnShare));
		const float nameW = std::max(theme.Pad * 10.0f, area.W - typeW - sizeW);
		const std::vector<std::string> columns {
			Wui::Tr("panel.content_browser.column.name", "Name"),
			Wui::Tr("panel.content_browser.column.type", "Type"),
			Wui::Tr("panel.content_browser.column.size", "Size") };
		const std::vector<float> columnWidths { nameW, typeW, sizeW };
		Wui::TableHeader(ctx, Wui::HashId("browser.list.header"),
			{ area.X, area.Y, area.W, kTableHeaderHeight }, columns, columnWidths, sortColumn, sortAscending, theme);

		const Wui::WuiRect body { area.X, area.Y + kTableHeaderHeight, area.W,
			std::max(0.0f, area.H - kTableHeaderHeight) };
		const float contentHeight = theme.PadSmall * 2.0f + kListRowHeight * static_cast<float>(slices.size());
		if (!m_Favorites.Reveal.empty())
		{
			const auto found = std::find_if(slices.begin(), slices.end(),
				[this](const auto& slice) { return slice.Path == m_Favorites.Reveal; });
			if (found != slices.end())
				m_Model.ContentScroll = theme.PadSmall + (found - slices.begin()) * kListRowHeight
					- std::max(0.0f, (body.H - kListRowHeight) * 0.5f);
			m_Favorites.Reveal.clear();
		}
		Wui::BeginScrollArea(ctx, body, contentHeight, m_Model.ContentScroll, theme);
		const float typeX = body.X + nameW;
		const float sizeX = typeX + typeW;
		const float smallSize = theme.FontSizeSmall;
		for (size_t i = 0; i < slices.size(); ++i)
		{
			const BrowserSlice& slice = slices[i];
			const Wui::WuiRect row { body.X,
				body.Y + theme.PadSmall + kListRowHeight * static_cast<float>(i) - m_Model.ContentScroll,
				body.W, kListRowHeight };
			if (row.Y + row.H < body.Y || row.Y > body.Y + body.H)
				continue;
			RegisterSliceNode(slice, ctx.ClippedRect(row));
			const bool selected = m_Model.Selected.find(slice.Path) != m_Model.Selected.end();
			const bool hovered = ctx.IsHovered(row);
			if (selected)
			{
				Wui::PanelBackground(ctx, row, theme.Selection, theme.Radius);
				Wui::PanelBackground(ctx, { row.X, row.Y + 1.0f, 2.0f, row.H - 2.0f }, theme.Accent, 1.0f);
			}
			else if (hovered)
				Wui::PanelBackground(ctx, row, theme.HoverBg, theme.Radius);

			const uint64_t icon = slice.IsDir ? m_DirIconId : m_FileIconId;
			if (icon != 0)
				Wui::Icon(ctx,
					{ row.X + theme.PadSmall, row.Y + (row.H - kListIconSize) * 0.5f, kListIconSize, kListIconSize },
					icon, { 0, 1, 1, -1 },
					slice.Kind == EditorAssetKind::AnimGraph ? kAnimGraphIconTint
						: (slice.Kind == EditorAssetKind::Shader ? kShaderIconTint : theme.TextBright), theme);

			const float nameX = row.X + theme.PadSmall * 2.0f + kListIconSize;
			const bool showStar = SupportsFavorites() && nameW >= 64.0f;
			const float nameBudget = std::max(0.0f, nameW - (nameX - row.X) - theme.PadSmall - (showStar ? 24.0f : 0.0f));
			const std::string nameText = EllipsizeToWidth(ctx, slice.Name, nameBudget, theme.FontSizeBody);
			if (!nameText.empty())
				Wui::LiteralLabel(ctx, { nameX, row.Y, nameBudget, row.H }, nameText, theme.Text, theme.FontSizeBody);

			std::string typeLabel = slice.TypeLabel;
			if (slice.TextureArtifactKnown)
			{
				typeLabel += " · "
					+ (slice.HasTextureAsset
						? Wui::Tr("panel.content_browser.badge.texture_asset", "Asset")
						: Wui::Tr("panel.content_browser.badge.texture_defaults", "Defaults"))
					+ " · " + TextureArtifactBadgeText(slice.TextureArtifact);
				RegisterTextureBadgeNode(slice, { typeX, row.Y, typeW, row.H });
			}
			if (slice.GeneratedSource)
			{
				typeLabel += " · " + Wui::Tr("asset.badge.generated", "Generated");
				RegisterGeneratedBadgeNode(slice, { typeX, row.Y, typeW, row.H });
			}
			if (slice.UnexpectedSourceInContent)
			{
				typeLabel += " · " + Wui::Tr("panel.content_browser.badge.unexpected_source",
					"Source in Content");
				RegisterUnexpectedSourceBadgeNode(slice, { typeX, row.Y, typeW, row.H });
			}
			const std::string typeText = EllipsizeToWidth(ctx, typeLabel,
				std::max(0.0f, typeW - theme.PadSmall * 2.0f), smallSize);
			if (!typeText.empty())
				Wui::Label(ctx, { typeX + theme.PadSmall, row.Y + (row.H - smallSize) * 0.5f },
					typeText, theme.TextMuted, smallSize);

			const std::string sizeText = slice.IsDir
				? std::string("-")
				: FormatBytes(static_cast<size_t>(slice.SizeKnown ? slice.Size : FileSize(slice.Path)));
			const std::string sizeShown = EllipsizeToWidth(ctx, sizeText,
				std::max(0.0f, sizeW - theme.PadSmall * 2.0f), smallSize);
			if (!sizeShown.empty())
				Wui::Label(ctx, { sizeX + theme.PadSmall, row.Y + (row.H - smallSize) * 0.5f },
					sizeShown, theme.TextMuted, smallSize);

			interact(slice.Path, row, slice.IsDir);
			if (showStar)
				RenderFavoriteStar(ctx, { typeX - 24.0f, row.Y + (row.H - 20.0f) * 0.5f, 20.0f, 20.0f },
					slice.ThumbnailPath, slice.IsDir, "list", theme);
			if (!treeRenameDrawn && m_Model.RenameTarget == slice.Path)
				RenderRenameField(ctx, slice.Path, { nameX, row.Y + 1.0f, nameBudget, row.H - 2.0f }, theme);
		}
		Wui::EndScrollArea(ctx);
	}

	void ContentBrowserPanel::NotifyAssetWritten(const std::filesystem::path& absolute)
	{
		std::string logical;
		if (!LogicalPathFor(absolute, &logical) || logical.empty())
			return;
		m_Host.RefreshAssetCatalog(logical);
	}
}
