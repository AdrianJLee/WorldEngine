#include "wldpch.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "AiControl/UiArtJobs.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiTextureRegistry.h"
#include "World/Renderer/Texture/TextureLibrary.h"
#include <algorithm>

namespace World
{
	void UiDesignerPanel::PublishArtSelection()
	{
		UiArtJobs::Poll();
		if (!m_Session || !m_Session->Valid() || m_ReadOnly)
		{
			UiArtJobs::SetSelection({}, {});
			return;
		}
		std::vector<std::string> keys;
		for (const auto& alias : EffectiveSelection())
			if (const auto* node = m_Document.FindNode(alias))
			{
				const auto& key = node->NodeKey.empty() ? node->Id : node->NodeKey;
				if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
			}
		UiArtJobs::SetSelection(m_Session->File(), keys);
	}

	void UiDesignerPanel::DrawImageProperties(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, float& y)
	{
		const auto& theme = host.Theme();
		const bool available = m_Session && m_Session->Valid() && !m_Session->HasConflicts() && !m_ReadOnly;
		const auto current = UiArtJobs::CurrentJobId();
		auto& observed = ctx.Persist<std::string>(Wui::HashId("ui.art.observed"), "");
		if (current != observed)
		{
			observed = current;
			m_ArtJob = current;
			m_ArtMessage.clear();
		}
		auto& page = ctx.Persist<bool>(Wui::HashId("ui.art.whole"), false);
		auto& image = ctx.Persist<std::string>(Wui::HashId("ui.art.candidate"), "");
		const float width = std::max(0.0f, rect.W - 24);
		if (width < 48 || rect.H < 24) return;
		const float x = rect.X + 8;
		Wui::PropertyGroupHeaderDesc group;
		group.Label = group.A11yLabel = Wui::Tr("panel.ui_art.images", "Images and backgrounds");
		group.Open = m_ShowImages;
		const auto header = Wui::PropertyGroupHeader(ctx, Wui::HashId("ui.images.group"),
			{ x, y, width, 24 }, group, theme);
		y += 28;
		if (header.Toggled) m_ShowImages = !m_ShowImages;
		if (!m_ShowImages) return;
		const auto line = [&](const std::string& text, const Wui::WuiColor& color) {
			y += Wui::LabelWrapped(ctx, {x, y}, text, width, color, theme.FontSizeBody, theme, 4) + 8;
		};
		const auto row = [&]() {
			const Wui::WuiRect r {x, y, width, 28}; y += 36; return r;
		};
		const auto button = [&](const char* id, const std::string& label, bool enabled, bool primary = false) {
			return Wui::ButtonEx(ctx, Wui::HashId(id), row(), label, theme, enabled, primary);
		};
		const auto field = [&](const char* id, const std::string& label, std::string& buffer) {
			Wui::TextFieldA11y a11y{label, label};
			const auto key = Wui::HashId(id);
			Wui::TextField(ctx, key, row(), buffer, theme, nullptr, &a11y);
			if (ctx.Focus() == key) ctx.SetTextInputActive(true);
		};
		const auto run = [&](const std::string& cmd, UiArtJobs::Args args) {
			std::string result;
			m_ArtMessage.clear();
			if (!UiArtJobs::Execute(cmd, args, result, m_ArtMessage)) return;
			if (cmd == "ui.art.request") m_ArtJob = UiArtJobs::CurrentJobId();
			if (cmd == "ui.art.apply")
			{
				m_ArtMessage = Wui::Tr("panel.ui_art.applied", "Applied to draft. Review, undo or save in the designer.");
				m_ScreenDirty = true;
			}
		};
		const auto jobs = UiArtJobs::ProjectJobs();
		if (!jobs.empty())
		{
			std::vector<std::string> labels;
			int active = -1;
			for (const auto& id : jobs)
			{
				if (id == m_ArtJob) active = static_cast<int>(labels.size());
				labels.push_back(UiArtJobs::TargetLabel(id) + " / " + UiArtJobs::Status(id) + " / " + id.substr(0, 6));
			}
			const auto label = Wui::Tr("panel.ui_art.history", "Image deliveries");
			if (Wui::Combo(ctx, Wui::HashId("ui.art.history"), row(), label, labels, active, theme)
				&& active >= 0 && static_cast<size_t>(active) < jobs.size())
			{
				m_ArtJob = jobs[active];
				m_ArtMessage.clear();
			}
		}
		const auto status = UiArtJobs::Status(m_ArtJob);
		const bool running = status == "queued";
		const bool ready = status == "ready";
		line(Wui::Tr("panel.ui_art.target", "Target") + "  /  " + m_Document.Screen, theme.TextBright);
		Wui::Checkbox(ctx, Wui::HashId("ui.art.scope"), row(), Wui::Tr("panel.ui_art.page", "Page background only"), page, theme);
		const auto selected = EffectiveSelection();
		if (!page)
		{
			std::string names;
			for (const auto& id : selected)
			{
				if (!names.empty()) names += ", ";
				names += id;
			}
			line(names.empty() ? Wui::Tr("panel.ui_art.select", "Choose one or more controls.") : names, theme.TextMuted);
		}
		if (button("ui.images.choose", Wui::Tr("panel.ui_art.choose", "Choose a project image"),
			available && !running && (page || !selected.empty())))
		{
			CommitNodeEdit();
			PublishArtSelection();
			run("ui.art.request", {{"scope", page ? "page" : "selection"}});
		}
		if (!m_ArtJob.empty())
		{
			line(m_ArtJob + "  /  " + status, theme.Text);
			line(UiArtJobs::TargetLabel(m_ArtJob), theme.TextMuted);
			if (status == "queued")
			{
				line(Wui::Tr("panel.ui_art.path", "PNG or JPEG path relative to assets"), theme.TextMuted);
				field("ui.art.path", Wui::Tr("panel.ui_art.path", "PNG or JPEG path relative to assets"), image);
				if (button("ui.art.submit", Wui::Tr("panel.ui_art.submit", "Submit candidate"), !image.empty()))
					run("ui.art.submit", {{"jobId", m_ArtJob}, {"image", image}});
			}
			if (ready)
			{
				const auto path = UiArtJobs::PreviewPath(m_ArtJob);
				if (!path.empty())
				{
					const auto texture = TextureLibrary::Get().Get(path.generic_u8string(), true);
					if (texture)
					{
						const auto extent = texture->GetDesc().Extent;
						const float scale = std::min(width / std::max(1u, extent.Width), 240.0f / std::max(1u, extent.Height));
						const float w = extent.Width * scale, h = extent.Height * scale;
						Wui::Image(ctx, { x + (width - w) * 0.5f, y, w, h },
							Wui::WuiTextureRegistry::Get().Register(texture), {0,0,1,1}, theme);
						y += h + 8;
					}
				}
				if (button("ui.art.apply", Wui::Tr("panel.ui_art.apply", "Apply to draft"), available, true))
					run("ui.art.apply", {{"jobId", m_ArtJob}});
			}
			if ((running || ready) && button("ui.art.cancel", Wui::Tr("panel.ui_art.cancel", "Cancel job"), true))
				run("ui.art.cancel", {{"jobId", m_ArtJob}});
			const auto diagnostic = UiArtJobs::Diagnostic(m_ArtJob);
			if (!diagnostic.empty()) line(diagnostic, theme.Warning);
		}
		if (!m_ArtMessage.empty()) line(m_ArtMessage, theme.Text);
	}
}
