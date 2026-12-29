#include "wldpch.h"
#include "WUI/Panels/SavePanel.h"

#include "World/Gameplay/Framework/SaveService.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <ctime>

namespace World
{
	namespace
	{
		constexpr uint32_t kSlotCount = 5;

		std::string FormatTimestamp(uint64_t seconds)
		{
			if (seconds == 0)
				return "-";
			const std::time_t raw = static_cast<std::time_t>(seconds);
			std::tm local {};
			if (localtime_s(&local, &raw) != 0)
				return "-";
			char buffer[32] = {};
			std::strftime(buffer, sizeof(buffer), "%m-%d %H:%M", &local);
			return buffer;
		}
	}

	void SavePanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		const Wui::WuiTheme& theme = host.Theme();
		Gameplay::SaveService* saves = host.GetSaveService();
		if (!saves)
		{
			Wui::LabelWrapped(ctx, { rect.X + theme.Pad, rect.Y + theme.Pad },
				Wui::Tr("panel.save.service_unavailable",
					"Save service unavailable (needs project manifest and active scene)."),
				std::max(0.0f, rect.W - theme.Pad * 2.0f), theme.TextMuted, theme.FontSizeBody, theme);
			return;
		}

		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const std::string level = host.GetOpenDocumentPath();
		const auto modeName = [zh](const std::string& mode) {
			if (mode == "edit") return zh ? "编辑" : "Edit";
			if (mode == "play") return zh ? "播放" : "Play";
			if (mode == "simulate") return zh ? "模拟" : "Simulate";
			return zh ? "来源未知" : "Unknown source";
		};
		std::unordered_map<uint32_t, Gameplay::SaveSlotInfo> bySlot;
		for (const Gameplay::SaveSlotInfo& info : saves->ListSaves())
			bySlot[info.Slot] = info;

		const float width = std::max(0.0f, rect.W - 2.0f * theme.Pad);
		const float left = rect.X + theme.Pad;
		const float gap = theme.PadSmall;
		const std::string saveLabel = Wui::Tr("panel.save.action.save", "Save");
		const std::string loadLabel = Wui::Tr("panel.save.action.load", "Load");
		const std::string deleteLabel = Wui::Tr("panel.save.action.delete", "Delete");
		const float actionW = std::min(std::max(0.0f, (width - gap * 4.0f) / 3.0f),
			std::max({ ctx.MeasureTextWidth(saveLabel, theme.FontSizeTitle),
				ctx.MeasureTextWidth(loadLabel, theme.FontSizeTitle),
				ctx.MeasureTextWidth(deleteLabel, theme.FontSizeTitle) }) + theme.Pad * 2.0f);
		const float actionsW = actionW * 3.0f + gap * 2.0f;
		const bool stacked = width < actionsW + 200.0f;
		const float rowH = theme.ControlHeight + gap * 2.0f + (stacked ? 20.0f : 0.0f);
		const float headerH = 28.0f;
		const float footerH = 48.0f;
		const float bodyH = bySlot.empty() ? std::max(104.0f, rect.H - headerH - footerH - theme.Pad)
			: kSlotCount * (rowH + gap);
		const float contentH = theme.Pad + headerH + bodyH + footerH;
		float& scroll = ctx.Persist<float>(Wui::HashId("save.scroll.offset"), 0.0f);
		Wui::BeginScrollArea(ctx, rect, contentH, scroll, theme, Wui::HashId("save.scroll"));
		float y = rect.Y + theme.Pad - scroll;
		Wui::LiteralLabel(ctx, { left, y, width, theme.ControlHeight },
			Wui::Tr("panel.save.slots", "Save Slots") + "   " + (level.empty() ? (zh ? "请先保存关卡" : "Save this level first") : level), theme.Text, theme.FontSizeTitle);
		y += headerH;

		const auto drawFooter = [&]()
		{
			if (!m_Status.empty() && static_cast<double>(ctx.Frame()) < m_StatusUntil)
				Wui::LiteralLabel(ctx, { left, y, width, 20.0f }, m_Status, theme.TextMuted, theme.FontSizeSmall);
			Wui::LiteralLabel(ctx, { left, std::max(y + 20.0f, rect.Y + rect.H - 28.0f), width, 20.0f },
				Wui::Tr("panel.save.dir", "Directory: ") + saves->GetSaveRoot().u8string(), theme.TextMuted, theme.FontSizeSmall);
			Wui::EndScrollArea(ctx);
		};

		if (bySlot.empty())
		{
			const Wui::WuiRect emptyRect { left, y, width, bodyH };
			const bool saveRequested = Wui::EmptyState(ctx, emptyRect, std::string(),
				Wui::Tr("panel.save.empty.title", "No saves yet"),
				Wui::Tr("panel.save.empty.hint",
					"Save the current scene to create the first save slot."),
				Wui::Tr("panel.save.empty.action", "Save to Slot 0"),
				Wui::HashId("save.empty.create"), theme);
			if (saveRequested)
			{
				if (saves->Save(0, level))
				{
					const std::string slotText = std::to_string(0);
					m_Status = Wui::TrFormat("panel.save.status.saved", "Saved to slot {slot}",
						{ { "slot", slotText } });
				}
				else
					m_Status = Wui::Tr("panel.save.status.save_failed", "Save failed: ") + saves->GetLastError();
				m_StatusUntil = static_cast<double>(ctx.Frame()) + 300.0;
			}
			y += bodyH;
			drawFooter();
			return;
		}

		for (uint32_t slot = 0; slot < kSlotCount; ++slot)
		{
			const auto found = bySlot.find(slot);
			const bool exists = found != bySlot.end();
			const bool valid = exists && found->second.Valid;

			const Wui::WuiRect row { left, y, width, rowH };
			Wui::PanelBackground(ctx, row, theme.PanelHeader, 1.0f);

			std::string label = Wui::TrFormat("panel.save.slot", "Slot {slot}",
				{ { "slot", std::to_string(slot) } }) + "  ";
			if (!exists)
				label += Wui::Tr("panel.save.empty_slot", "(empty)");
			else if (!valid)
				label += Wui::TrFormat("panel.save.invalid_slot", "(invalid: {reason})",
					{ { "reason", found->second.Error } });
			else
				label += (found->second.Header.LevelId.empty() || found->second.Header.LevelId == "current" ?
					std::string(zh ? "来源未知" : "Unknown source") :
					found->second.Header.LevelId + "  [" + modeName(found->second.Header.SceneMode) + "]") + "  v" + std::to_string(found->second.Header.Version)
					+ "  " + FormatTimestamp(found->second.Header.Timestamp);
			const float buttonY = row.Y + row.H - theme.ControlHeight - gap;
			float buttonX = row.X + row.W - actionsW - gap;
			const float labelW = stacked ? row.W - theme.Pad * 2.0f : buttonX - row.X - theme.Pad - gap;
			Wui::LiteralLabel(ctx, { row.X + theme.Pad, row.Y + gap, labelW, stacked ? 20.0f : theme.ControlHeight },
				label, valid ? theme.Text : theme.TextMuted, theme.FontSizeSmall);

			if (Button(ctx, Wui::HashId(("save.slot." + std::to_string(slot)).c_str()),
				{ buttonX, buttonY, actionW, theme.ControlHeight }, saveLabel, theme))
			{
				if (saves->Save(slot, level))
				{
					const std::string slotText = std::to_string(slot);
					m_Status = Wui::TrFormat("panel.save.status.saved", "Saved to slot {slot}",
						{ { "slot", slotText } });
				}
				else
					m_Status = Wui::Tr("panel.save.status.save_failed", "Save failed: ") + saves->GetLastError();
				m_StatusUntil = static_cast<double>(ctx.Frame()) + 300.0;
			}
			buttonX += actionW + gap;
			const bool matches = valid && saves->MatchesSource(found->second.Header);
			if (Wui::ButtonEx(ctx, Wui::HashId(("load.slot." + std::to_string(slot)).c_str()),
				{ buttonX, buttonY, actionW, theme.ControlHeight }, loadLabel, theme, matches, false,
				matches ? (zh ? "恢复到当前关卡" : "Restore into the active level") :
					(zh ? "请打开同一关卡并切换到存档时的模式。旧档来源未知，无法合并。" :
						"Open the same level and mode. Saves of unknown origin cannot be merged.")))
			{
				if (!exists)
					m_Status = Wui::Tr("panel.save.status.empty_slot", "Slot ") + std::to_string(slot)
						+ Wui::Tr("panel.save.status.empty_slot_suffix", " is empty");
				else if (saves->Load(slot))
				{
					if (!host.IsReadOnlyMode()) host.MarkDocumentDirty();
					const Gameplay::SaveLoadReport& report = saves->GetLastLoadReport();
					m_Status = Wui::Tr("panel.save.status.loaded", "Loaded slot ") + std::to_string(slot)
						+ Wui::Tr("panel.save.status.loaded_stats", ": updated ") + std::to_string(report.EntitiesUpdated)
						+ Wui::Tr("panel.save.status.loaded_created", " / created ") + std::to_string(report.EntitiesCreated)
						+ Wui::TrPlural("panel.save.status.loaded_components",
							report.ComponentsApplied == 1 ? " / component {count}" : " / components {count}",
							static_cast<long long>(report.ComponentsApplied))
						+ (report.ComponentsFailed ? Wui::Tr("panel.save.status.loaded_failed", " / failed ")
							+ std::to_string(report.ComponentsFailed) : "");
				}
				else
					m_Status = Wui::Tr("panel.save.status.load_failed", "Load failed: ") + saves->GetLastError();
				m_StatusUntil = static_cast<double>(ctx.Frame()) + 300.0;
			}
			buttonX += actionW + gap;
			if (Button(ctx, Wui::HashId(("delete.slot." + std::to_string(slot)).c_str()),
				{ buttonX, buttonY, actionW, theme.ControlHeight }, deleteLabel, theme))
			{
				m_Status = saves->Delete(slot)
					? Wui::Tr("panel.save.status.deleted", "Deleted slot ") + std::to_string(slot)
					: Wui::Tr("panel.save.status.delete_failed", "Delete failed (slot is empty)");
				m_StatusUntil = static_cast<double>(ctx.Frame()) + 300.0;
			}
			y += rowH + gap;
		}

		drawFooter();
	}
}
