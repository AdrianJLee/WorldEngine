#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/AssetInfoPanel.h"
#include "WUI/Common/AssetOpenService.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/Gameplay/Framework/InputSettings.h"
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace World
{
	AssetInfoPanel::AssetInfoPanel(std::string logical)
		: m_Logical(std::move(logical)), m_Id("asset_info:" + m_Logical),
		  m_Title(std::filesystem::u8path(m_Logical).filename().generic_u8string())
	{
		Reload();
	}

	void AssetInfoPanel::Reload()
	{
		m_LanguageGeneration = Wui::LocalizationGeneration();
		m_InputMapping = false;
		m_Lines.clear();
		m_Scroll = 0;
		Editor::AssetOpenTarget target;
		if (!Editor::AssetOpenService::Resolve(m_Logical, target, m_Summary)) return;
		std::ifstream stream(target.File, std::ios::binary | std::ios::ate);
		const auto size = stream.tellg();
		if (!stream || size < 0)
		{
			m_Summary = Wui::Tr("asset.info.failed", "This file cannot be read.");
			return;
		}
		constexpr std::streamoff limit = 64 * 1024;
		std::string sample(static_cast<size_t>(std::min<std::streamoff>(size, limit)), '\0');
		stream.seekg(0);
		if (!stream.read(sample.data(), static_cast<std::streamsize>(sample.size())))
		{
			m_Summary = Wui::Tr("asset.info.failed", "This file cannot be read.");
			return;
		}
		const auto type = target.Type.LocalizationKey ? Wui::Tr(target.Type.LocalizationKey, target.Type.Name)
			: Wui::LocalizeLiteral(target.Type.Name);
		m_InputMapping = target.Type.Kind == EditorAssetKind::Input;
		m_Summary = type + "  " + target.File.extension().u8string() + "  ·  " +
			std::to_string(static_cast<uint64_t>(size)) + " B  ·  " +
			(size > limit ? Wui::Tr("asset.info.truncated", "First 64 KiB") : Wui::Tr("asset.info.complete", "Full file"));
		if (!m_InputMapping) m_Summary += "\n" +
			Wui::Tr("asset.info.read_only", "Read-only preview. No dedicated editor for this type.");
		const bool binary = std::any_of(sample.begin(), sample.end(), [](unsigned char c) {
			return c < 32 && c != '\n' && c != '\t' && c != '\r';
		});
		if (binary)
		{
			for (size_t i = 0; i < sample.size(); i += 16)
			{
				std::ostringstream row;
				row << std::hex << std::setfill('0') << std::setw(8) << i << "    ";
				for (size_t j = i; j < std::min(i + 16, sample.size()); ++j)
					row << std::setw(2) << unsigned(static_cast<unsigned char>(sample[j])) << ' ';
				m_Lines.push_back(row.str());
			}
		}
		else
		{
			std::istringstream text(sample);
			for (std::string line; std::getline(text, line); )
			{
				if (!line.empty() && line.back() == '\r') line.pop_back();
				m_Lines.push_back(std::move(line));
			}
		}
	}

	void AssetInfoPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		using namespace Wui;
		const auto& theme = host.Theme();
		ClipScope clip(ctx, rect);
		const float x = rect.X + 12, y = rect.Y + 12, width = std::max(1.f, rect.W - 24);
		const auto id = [this](const char* key) { return HashId((m_Id + key).c_str()); };
		if (ButtonEx(ctx, id(".locate"), {x, y, 100, 24}, Tr("asset.info.locate", "Locate"), theme))
			host.RevealAssetInContentBrowser(m_Logical);
		if (ButtonEx(ctx, id(".reload"), {x + 108, y, 100, 24}, Tr("asset.info.reload", "Reload"), theme))
			Reload();
		LiteralLabel(ctx, {x + 220, y, std::max(1.f, width - 220), 24}, m_Title, theme.TextBright, theme.FontSizeBody);
		if (m_LanguageGeneration != LocalizationGeneration()) Reload();
		auto summary = m_Summary;
		std::string active;
		if (m_InputMapping)
		{
			active = InputSettings::Get().MapPath;
			if (active.empty()) active = "input.weinput";
			summary += "\n" + (active == m_Logical
				? Tr("asset.info.active", "Read-only preview. Edit the active map in Input Map.")
				: Tr("asset.info.inactive", "Read-only preview. This project uses a different input map. Change it in Project Settings → Input.")) +
				"\n" + Tr("asset.info.active_path", "Active map") + "  " + active;
		}
		const auto height = LabelWrapped(ctx, {x, y + 36}, summary, width, theme.TextMuted, theme.FontSizeSmall, theme);
		WuiAccessNode node;
		node.Id = id(".summary");
		node.Kind = "status";
		node.Label = m_Title;
		node.Value = summary;
		node.Rect = {x, y + 36, width, height};
		node.Interactive = false;
		WuiAccessibility::Get().Register(node);
		float topY = y + 48 + height;
		if (m_InputMapping)
		{
			const float half = std::max(1.f, (width - theme.Pad) * .5f);
			if (ButtonEx(ctx, id(".locate_active"), {x, topY, half, 24}, Tr("asset.info.locate_active", "Locate active map"),
				theme, true, false, active) && !host.RevealAssetInContentBrowser(active))
				host.Notify(Tr("asset.open.failed", "Cannot open asset") + " · " + active);
			if (ButtonEx(ctx, id(".open_active"), {x + half + theme.Pad, topY, half, 24},
				Tr("asset.info.open_active", "Open active map"), theme, true, true, active))
				host.OpenAsset(active);
			topY += 32;
		}
		const WuiRect list { x, topY, width, rect.Y + rect.H - topY - 12 };
		if (list.H < 20) return;
		PanelBackground(ctx, list, theme.ContentBg, theme.Radius);
		BeginScrollArea(ctx, list, m_Lines.size() * 24.f + 8, m_Scroll, theme, id(".data"));
		for (size_t i = static_cast<size_t>(std::max(0.f, m_Scroll) / 24); i < m_Lines.size(); ++i)
		{
			const float top = list.Y + 4 + i * 24.f - m_Scroll;
			if (top >= list.Y + list.H) break;
			LiteralLabel(ctx, {x + 8, top, std::max(1.f, width - 32), 24}, m_Lines[i], theme.Text, theme.FontSizeSmall);
		}
		EndScrollArea(ctx);
	}
}

namespace World
{
	void AssetInfoPanel::BindDocumentView(EditorViewState& view)
	{
		view.Copy(m_Scroll);
	}
}
