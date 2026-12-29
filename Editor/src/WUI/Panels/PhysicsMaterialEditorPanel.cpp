#include "wldpch.h"
#include <glm/vec2.hpp>
#include "WUI/Panels/PhysicsMaterialEditorPanel.h"
#include "World/WUI/WuiLocalization.h"

#include "World/Core/Log.h"
#include "World/Utils/Paths.h"
#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <sstream>

namespace World
{
	static inline std::string PMatTr(std::string_view key, std::string_view fallback)
	{
		return Wui::Tr(std::string("panel.physics_material.") + std::string(key), fallback);
	}

	std::string PhysicsMaterialEditorPanel::s_PendingOpenPath;

	void PhysicsMaterialEditorPanel::RequestOpenAsset(const std::string& path)
	{
		s_PendingOpenPath = path;
	}

	static void OpenInExplorer(const std::filesystem::path& path)
	{
#ifdef _WIN32
		std::error_code ec;
		std::filesystem::path target = std::filesystem::absolute(path);
		if (std::filesystem::exists(target, ec) && !std::filesystem::is_directory(target, ec))
		{
			const std::wstring parameters = L"/select,\"" + target.wstring() + L"\"";
			ShellExecuteW(nullptr, L"open", L"explorer.exe", parameters.c_str(), nullptr, SW_SHOWNORMAL);
		}
		else
		{
			std::filesystem::path parent = target.parent_path();
			if (std::filesystem::exists(parent, ec))
			{
				ShellExecuteW(nullptr, L"open", parent.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			}
		}
#else
		(void)path;
#endif
	}

	void PhysicsMaterialEditorPanel::RefreshAvailableAssets()
	{
		m_AvailableAssets.clear();
		std::error_code ec;
		const std::filesystem::path assetRoot = World::Paths::AssetRoot();
		if (!std::filesystem::exists(assetRoot, ec))
			return;

		for (const auto& entry : std::filesystem::recursive_directory_iterator(assetRoot, ec))
		{
			if (entry.is_regular_file(ec) && entry.path().extension() == ".wphysmat")
			{
				std::error_code relEc;
				std::filesystem::path rel = std::filesystem::relative(entry.path(), assetRoot, relEc);
				m_AvailableAssets.push_back(relEc ? entry.path().generic_string() : rel.generic_string());
			}
		}
	}

	void PhysicsMaterialEditorPanel::LoadAsset(const std::string& path)
	{
		std::string normalized = path;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');

		std::filesystem::path target(normalized);
		if (!target.is_absolute() && !std::filesystem::exists(target))
		{
			if (normalized.rfind("engine/content/", 0) == 0 || normalized.rfind("Engine/content/", 0) == 0)
			{
				std::filesystem::path eng = World::Paths::EngineContentRoot() / normalized.substr(15);
				if (std::filesystem::exists(eng))
					target = eng;
			}
			else if (normalized.rfind("engine/", 0) == 0 || normalized.rfind("Engine/", 0) == 0)
			{
				std::filesystem::path eng = World::Paths::EngineContentRoot() / normalized.substr(7);
				if (std::filesystem::exists(eng))
					target = eng;
			}
			else
			{
				std::filesystem::path full = World::Paths::AssetRoot() / target;
				if (std::filesystem::exists(full))
					target = full;
				else if (normalized.rfind("assets/", 0) == 0 || normalized.rfind("assets\\", 0) == 0)
				{
					std::filesystem::path stripped = World::Paths::AssetRoot() / normalized.substr(7);
					if (std::filesystem::exists(stripped))
						target = stripped;
				}
			}
		}

		PhysicsMaterial loaded;
		if (PhysicsMaterial::LoadFromFile(target.string(), loaded))
		{
			m_Material = loaded;
			m_LoadedPath = normalized;
			m_Dirty = false;
			m_StatusFeedback = PMatTr("loaded_ok", "Loaded physics material: ") + normalized;
			WLD_CORE_INFO("[physmat] Loaded physics material asset: {0}", normalized);
		}
		else
		{
			m_StatusFeedback = PMatTr("load_failed", "Failed to load physics material: ") + normalized;
			WLD_CORE_WARN("[physmat] Failed to load physics material asset: {0}", normalized);
		}
	}

	void PhysicsMaterialEditorPanel::SaveAsset()
	{
		if (m_LoadedPath.empty())
		{
			m_StatusFeedback = PMatTr("no_save_path", "No save path specified.");
			return;
		}

		std::filesystem::path target(m_LoadedPath);
		if (!target.is_absolute())
		{
			if (m_LoadedPath.rfind("engine/", 0) == 0 || m_LoadedPath.rfind("Engine/", 0) == 0)
				target = World::Paths::EngineContentRoot() / m_LoadedPath.substr(7);
			else if (m_LoadedPath.rfind("engine/content/", 0) == 0 || m_LoadedPath.rfind("Engine/content/", 0) == 0)
				target = World::Paths::EngineContentRoot() / m_LoadedPath.substr(15);
			else if (m_LoadedPath.rfind("assets/", 0) == 0 || m_LoadedPath.rfind("assets\\", 0) == 0)
				target = World::Paths::AssetRoot() / m_LoadedPath.substr(7);
			else
				target = World::Paths::AssetRoot() / target;
		}

		std::error_code ec;
		std::filesystem::create_directories(target.parent_path(), ec);

		if (m_Material.SaveToFile(target.string()))
		{
			m_Dirty = false;
			m_StatusFeedback = PMatTr("saved_ok", "Saved physics material: ") + m_LoadedPath;
			WLD_CORE_INFO("[physmat] Saved physics material: {0}", target.string());
		}
		else
		{
			m_StatusFeedback = PMatTr("save_failed", "Failed to save physics material: ") + target.string();
			WLD_CORE_ERROR("[physmat] Failed to save physics material: {0}", target.string());
		}
	}

	bool PhysicsMaterialEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		(void)shift;
		(void)alt;
		if (ctrl && keyCode == KeyCodes::S)
		{
			SaveAsset();
			return true;
		}
		return false;
	}

	void PhysicsMaterialEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_PanelTitle = PMatTr("title", "Physics Material Editor");
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		if (!s_PendingOpenPath.empty())
		{
			std::string p = s_PendingOpenPath;
			s_PendingOpenPath.clear();
			LoadAsset(p);
		}

		if (m_AvailableAssets.empty())
		{
			RefreshAvailableAssets();
			if (m_LoadedPath.empty() && !m_AvailableAssets.empty())
			{
				LoadAsset(m_AvailableAssets[0]);
			}
		}

		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		const float height = theme.ControlHeight;
		const float width = rect.W - 4.0f * pad;
		if (width <= 0.0f || rect.H <= 2.0f * pad)
			return;

		const std::string saveLabel = m_Dirty ? PMatTr("save_dirty", "Save Asset *") : PMatTr("save", "Save Asset");
		const std::string locateLabel = PMatTr("locate", "Locate File");
		const float buttonWidth = std::min((width - gap) * 0.5f, 2.0f * pad + std::ceil(std::max(
			ctx.MeasureTextWidth(PMatTr("save_dirty", "Save Asset *"), theme.FontSizeTitle),
			ctx.MeasureTextWidth(locateLabel, theme.FontSizeTitle))));
		const float buttonsWidth = 2.0f * buttonWidth + gap;
		const float titleWidth = std::ceil(ctx.MeasureTextWidth(m_PanelTitle, theme.FontSizeBody));
		const bool separateActions = width < titleWidth + buttonsWidth + 2.0f * pad + 120.0f;
		const float headerHeight = 2.0f * pad + height + (separateActions ? height + gap : 0.0f);

		const auto friction = PMatTr("friction_label", "Friction: ");
		const auto restitution = PMatTr("restitution_label", "Restitution: ");
		const auto frictionCombine = PMatTr("friction_combine", "Friction combine");
		const auto restitutionCombine = PMatTr("restitution_combine", "Restitution combine");
		const auto surface = PMatTr("target_surface", "Surface B");
		float labelWidth = 0.0f;
		for (const auto& label : { friction + "0.00", restitution + "0.00", frictionCombine, restitutionCombine, surface })
			labelWidth = std::max(labelWidth, std::ceil(ctx.MeasureTextWidth(label, theme.FontSizeSmall)));
		const bool stacked = width < labelWidth + pad + 176.0f;
		const float rowHeight = height + pad + (stacked ? height : 0.0f);
		const float cardHeight = 4.0f * rowHeight + pad;
		const float simHeight = 2.0f * pad + height + rowHeight + (stacked ? 2.0f : 1.0f) * height;
		const int count = static_cast<int>(std::min<size_t>(m_AvailableAssets.size(), 5));
		const int columns = std::clamp(static_cast<int>((width + gap) / (120.0f + gap)), 1, count + 1);
		const int switchRows = (count + columns) / columns;
		const float switchHeight = height + switchRows * (height + gap);
		const float contentHeight = 5.0f * pad + headerHeight + cardHeight + simHeight + switchHeight + height;
		auto& scroll = ctx.Persist<float>(Wui::HashId("pmat.scroll.position"), 0.0f);
		Wui::BeginScrollArea(ctx, rect, contentHeight, scroll, theme, Wui::HashId("pmat.scroll"));
		float curY = rect.Y + pad - scroll;
		const float x = rect.X + 2.0f * pad;
		const Wui::WuiRect topBar { rect.X + pad, curY, rect.W - 2.0f * pad, headerHeight };
		Wui::BarSurface(ctx, topBar, theme.PanelHeader, theme.Border);
		const float lineWidth = separateActions ? width : width - buttonsWidth - pad;
		const bool showTitle = lineWidth > titleWidth + pad + 96.0f;
		const float titleSpace = showTitle ? titleWidth + pad : 0.0f;
		if (showTitle)
			Wui::LiteralLabel(ctx, { x, curY + pad, titleWidth, height }, m_PanelTitle, theme.Accent, theme.FontSizeBody);
		const std::string titleTag = m_LoadedPath.empty() ? PMatTr("no_asset", "[No asset selected]") : m_LoadedPath;
		Wui::LiteralLabel(ctx, { x + titleSpace, curY + pad, lineWidth - titleSpace, height },
			PMatTr("current_file", "Current file: ") + titleTag, m_Dirty ? theme.Warning : theme.TextMuted, theme.FontSizeSmall);
		const float buttonY = curY + headerHeight - pad - height;
		const Wui::WuiRect saveBtnRect { x + width - buttonsWidth, buttonY, buttonWidth, height };
		if (Wui::ButtonEx(ctx, Wui::HashId("pmat.btn.save"), saveBtnRect, saveLabel, theme, !m_LoadedPath.empty(),
				true, PMatTr("save_tip", "Save the physics material (Ctrl+S)")))
			SaveAsset();
		const Wui::WuiRect expBtnRect { x + width - buttonWidth, buttonY, buttonWidth, height };
		if (Wui::ButtonEx(ctx, Wui::HashId("pmat.btn.explorer"), expBtnRect, locateLabel, theme, !m_LoadedPath.empty(),
				false, PMatTr("locate_tip", "Locate the physics material in File Explorer")))
		{
			std::filesystem::path full = m_LoadedPath;
			if (!full.is_absolute())
			{
				if (m_LoadedPath.rfind("assets/", 0) == 0 || m_LoadedPath.rfind("assets\\", 0) == 0)
					full = World::Paths::AssetRoot() / m_LoadedPath.substr(7);
				else
					full = World::Paths::AssetRoot() / full;
			}
			OpenInExplorer(full);
			m_StatusFeedback = PMatTr("revealed", "Located in File Explorer: ") + full.string();
		}

		curY += headerHeight + pad;
		const Wui::WuiRect cardRect { topBar.X, curY, topBar.W, cardHeight };
		Wui::PanelBackground(ctx, cardRect, theme.ContentBg, theme.Radius);
		float rowY = curY + pad;
		const auto field = [&](const std::string& label)
		{
			const float offset = stacked ? 0.0f : labelWidth + pad;
			Wui::LiteralLabel(ctx, { x, rowY, stacked ? width : labelWidth, height }, label, theme.Text, theme.FontSizeSmall);
			const Wui::WuiRect control { x + offset, rowY + (stacked ? height : 0.0f), width - offset, height };
			rowY += rowHeight;
			return control;
		};
		const auto number = [](float value, int digits)
		{
			std::ostringstream text;
			text << std::fixed << std::setprecision(digits) << value;
			return text.str();
		};
		const auto fSliderRect = field(friction + number(m_Material.Friction, 2));
		Wui::Tooltip(ctx, fSliderRect, PMatTr("friction_tip", "Surface friction. 0 = frictionless, 0.5 = standard, 1 or more = rough."));
		float beforeF = m_Material.Friction;
		Wui::SliderFloat(ctx, Wui::HashId("pmat.slider.f"), fSliderRect, m_Material.Friction, 0.0f, 2.0f, theme);
		if (std::abs(m_Material.Friction - beforeF) > 1e-4f)
		{
			m_Dirty = true;
		}
		const auto rSliderRect = field(restitution + number(m_Material.Restitution, 2));
		Wui::Tooltip(ctx, rSliderRect, PMatTr("restitution_tip", "Restitution. 0 = no bounce, 1 = perfectly elastic."));
		float beforeR = m_Material.Restitution;
		Wui::SliderFloat(ctx, Wui::HashId("pmat.slider.r"), rSliderRect, m_Material.Restitution, 0.0f, 1.0f, theme);
		if (std::abs(m_Material.Restitution - beforeR) > 1e-4f)
		{
			m_Dirty = true;
		}
		const auto fcComboRect = field(frictionCombine);
		const std::vector<std::string> combineOptions = {
			PMatTr("combine_average", "Average ((A + B) / 2)"),
			PMatTr("combine_minimum", "Minimum"),
			PMatTr("combine_multiply", "Multiply (A × B)"),
			PMatTr("combine_maximum", "Maximum")
		};
		int curFc = static_cast<int>(m_Material.FrictionCombine);
		int beforeFc = curFc;
		if (Wui::Combo(ctx, Wui::HashId("pmat.combo.fc"), fcComboRect, frictionCombine, combineOptions, curFc, theme) && curFc != beforeFc)
		{
			m_Material.FrictionCombine = static_cast<PhysMatCombineMode>(curFc);
			m_Dirty = true;
		}
		const auto rcComboRect = field(restitutionCombine);
		int curRc = static_cast<int>(m_Material.RestitutionCombine);
		int beforeRc = curRc;
		if (Wui::Combo(ctx, Wui::HashId("pmat.combo.rc"), rcComboRect, restitutionCombine, combineOptions, curRc, theme) && curRc != beforeRc)
		{
			m_Material.RestitutionCombine = static_cast<PhysMatCombineMode>(curRc);
			m_Dirty = true;
		}

		curY += cardHeight + pad;
		const Wui::WuiRect simCard { topBar.X, curY, topBar.W, simHeight };
		Wui::PanelBackground(ctx, simCard, theme.ContentBg, theme.Radius);
		Wui::LiteralLabel(ctx, { x, curY + pad, width, height },
			PMatTr("sim_card_title", "Collision response"), theme.Accent, theme.FontSizeBody);
		rowY = curY + pad + height;
		const auto simComboRect = field(surface);
		const std::vector<std::string> otherOptions = {
			PMatTr("preset_default", "Standard (F=0.5, R=0.0)"),
			PMatTr("preset_ice", "Ice (F=0.05, R=0.05)"),
			PMatTr("preset_rubber", "Rubber (F=0.8, R=0.9)"),
			PMatTr("preset_rough", "Rough ground (F=1.0, R=0.0)")
		};
		int beforeOther = m_OtherSurfacePreset;
		if (Wui::Combo(ctx, Wui::HashId("pmat.sim.other"), simComboRect, surface, otherOptions, m_OtherSurfacePreset, theme) && m_OtherSurfacePreset != beforeOther)
		{
			if (m_OtherSurfacePreset == 0) { m_OtherFriction = 0.5f; m_OtherRestitution = 0.0f; }
			else if (m_OtherSurfacePreset == 1) { m_OtherFriction = 0.05f; m_OtherRestitution = 0.05f; }
			else if (m_OtherSurfacePreset == 2) { m_OtherFriction = 0.8f; m_OtherRestitution = 0.9f; }
			else if (m_OtherSurfacePreset == 3) { m_OtherFriction = 1.0f; m_OtherRestitution = 0.0f; }
		}

		float effF = PhysicsMaterial::Combine(m_Material.FrictionCombine, m_Material.Friction, m_OtherFriction);
		float effR = PhysicsMaterial::Combine(m_Material.RestitutionCombine, m_Material.Restitution, m_OtherRestitution);

		const float resultW = stacked ? width : (width - gap) * 0.5f;
		Wui::LiteralLabel(ctx, { x, rowY, resultW, height }, PMatTr("eff_friction", "Effective friction = ")
			+ number(effF, 3), theme.Success, theme.FontSizeSmall);
		Wui::LiteralLabel(ctx, { stacked ? x : x + resultW + gap, rowY + (stacked ? height : 0.0f), resultW, height },
			PMatTr("eff_restitution", "Effective restitution = ") + number(effR, 3), theme.Success, theme.FontSizeSmall);

		curY += simHeight + pad;
		Wui::LiteralLabel(ctx, { x, curY, width, height }, PMatTr("quick_switch", "Project physics materials"),
			theme.TextMuted, theme.FontSizeSmall);
		const float cellWidth = (width - (columns - 1) * gap) / columns;
		for (int i = 0; i <= count; ++i)
		{
			const Wui::WuiRect button { x + (i % columns) * (cellWidth + gap),
				curY + height + (i / columns) * (height + gap), cellWidth, height };
			if (i == count)
			{
				if (Wui::Button(ctx, Wui::HashId("pmat.sw.rescan"), button, PMatTr("scan_btn", "Refresh assets"), theme))
					RefreshAvailableAssets();
				break;
			}
			const std::string& asset = m_AvailableAssets[static_cast<size_t>(i)];
			if (Wui::ButtonEx(ctx, Wui::HashId(("pmat.sw." + std::to_string(i)).c_str()), button,
					std::filesystem::u8path(asset).stem().u8string(), theme, true, m_LoadedPath == asset, asset))
				LoadAsset(asset);
		}
		curY += switchHeight + pad;
		Wui::LiteralLabel(ctx, { x, curY, width, height }, m_StatusFeedback, theme.TextMuted, theme.FontSizeSmall);
		Wui::EndScrollArea(ctx);
		if (contentHeight > rect.H)
			Wui::ScrollBar(ctx, Wui::HashId("pmat.scrollbar"), { rect.X + rect.W - pad, rect.Y, pad, rect.H },
				contentHeight, rect.H, scroll, theme, false);
	}
}
