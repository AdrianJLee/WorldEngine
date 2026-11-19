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
			m_StatusFeedback = PMatTr("loaded_ok", "已成功加载物理材质: ") + normalized;
			WLD_CORE_INFO("[physmat] Loaded physics material asset: {0}", normalized);
		}
		else
		{
			m_StatusFeedback = PMatTr("load_failed", "加载物理材质失败: ") + normalized;
			WLD_CORE_WARN("[physmat] Failed to load physics material asset: {0}", normalized);
		}
	}

	void PhysicsMaterialEditorPanel::SaveAsset()
	{
		if (m_LoadedPath.empty())
		{
			m_StatusFeedback = PMatTr("no_save_path", "未指定保存路径。");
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
			m_StatusFeedback = PMatTr("saved_ok", "已成功保存物理材质: ") + m_LoadedPath;
			WLD_CORE_INFO("[physmat] Saved physics material: {0}", target.string());
		}
		else
		{
			m_StatusFeedback = PMatTr("save_failed", "保存物理材质失败: ") + target.string();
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
		m_PanelTitle = PMatTr("title", "物理材质编辑器");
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

		float curY = rect.Y + 8.0f;
		const float padX = 12.0f;
		const float contentW = rect.W - padX * 2.0f;

		// 1. Top Bar: Title & Save/Explorer Actions
		const Wui::WuiRect topBar { rect.X + padX, curY, contentW, 36.0f };
		Wui::BarSurface(ctx, topBar, theme.PanelHeader, theme.Border);

		Wui::Label(ctx, { topBar.X + 12.0f, topBar.Y + 9.0f }, PMatTr("title", "物理材质编辑器"), theme.Accent, 13.5f);

		std::string titleTag = m_LoadedPath.empty() ? PMatTr("no_asset", "[未选择资产]") : (m_LoadedPath + (m_Dirty ? " *" : ""));
		Wui::Label(ctx, { topBar.X + 180.0f, topBar.Y + 10.0f }, PMatTr("current_file", "当前文件: ") + titleTag, m_Dirty ? theme.Warning : theme.TextMuted, 11.5f);

		// Save Button
		const float btnW = 90.0f;
		const Wui::WuiRect saveBtnRect { topBar.X + topBar.W - btnW * 2.0f - 16.0f, topBar.Y + 6.0f, btnW, 24.0f };
		Wui::Tooltip(ctx, saveBtnRect, "(Ctrl+S)");
		if (Wui::Button(ctx, Wui::HashId("pmat.btn.save"), saveBtnRect, m_Dirty ? "Save Asset *" : "Save Asset", theme))
		{
			SaveAsset();
		}

		// Explorer Button
		const Wui::WuiRect expBtnRect { topBar.X + topBar.W - btnW - 8.0f, topBar.Y + 6.0f, btnW, 24.0f };
		Wui::Tooltip(ctx, expBtnRect, "Windows");
		if (Wui::Button(ctx, Wui::HashId("pmat.btn.explorer"), expBtnRect, "Locate File", theme))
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
			m_StatusFeedback = "Revealed in the asset browser: " + full.string();
		}

		curY += 44.0f;

		// 2. Main Parameter Configuration Card
		const float cardW = contentW;
		const Wui::WuiRect cardRect { rect.X + padX, curY, cardW, 145.0f };
		Wui::PanelBackground(ctx, cardRect, theme.ContentBg, 6.0f);

		float rowY = cardRect.Y + 12.0f;
		const float labelX = cardRect.X + 16.0f;
		const float fieldX = cardRect.X + 180.0f;
		const float fieldW = cardW - 200.0f;

		// Row 1: Friction
		std::ostringstream ssF;
		ssF << std::fixed << std::setprecision(2) << m_Material.Friction;
		std::string fText = PMatTr("friction_label", "摩擦力 (Friction): ") + ssF.str();
		Wui::Label(ctx, { labelX, rowY + 3.0f }, fText, theme.Text, 12.0f);
		const Wui::WuiRect fSliderRect { fieldX, rowY, fieldW, 22.0f };
		Wui::Tooltip(ctx, fSliderRect, PMatTr("friction_tip", "表面摩擦因数 (0.0 = 无摩擦冰面, 0.5 = 常规表面, 1.0+ = 高阻尼粗糙表面)"));
		float beforeF = m_Material.Friction;
		Wui::SliderFloat(ctx, Wui::HashId("pmat.slider.f"), fSliderRect, m_Material.Friction, 0.0f, 2.0f, theme);
		if (std::abs(m_Material.Friction - beforeF) > 1e-4f)
		{
			m_Dirty = true;
		}
		rowY += 32.0f;

		// Row 2: Restitution
		std::ostringstream ssR;
		ssR << std::fixed << std::setprecision(2) << m_Material.Restitution;
		std::string rText = PMatTr("restitution_label", "弹性系数 (Restitution): ") + ssR.str();
		Wui::Label(ctx, { labelX, rowY + 3.0f }, rText, theme.Text, 12.0f);
		const Wui::WuiRect rSliderRect { fieldX, rowY, fieldW, 22.0f };
		Wui::Tooltip(ctx, rSliderRect, PMatTr("restitution_tip", "弹性恢复因数 (0.0 = 完全非弹性碰撞, 1.0 = 无损完全弹性回弹)"));
		float beforeR = m_Material.Restitution;
		Wui::SliderFloat(ctx, Wui::HashId("pmat.slider.r"), rSliderRect, m_Material.Restitution, 0.0f, 1.0f, theme);
		if (std::abs(m_Material.Restitution - beforeR) > 1e-4f)
		{
			m_Dirty = true;
		}
		rowY += 32.0f;

		// Row 3: Friction Combine Mode
		Wui::Label(ctx, { labelX, rowY + 3.0f }, PMatTr("friction_combine", "摩擦力综合准则:"), theme.Text, 12.0f);
		const Wui::WuiRect fcComboRect { fieldX, rowY, fieldW, 22.0f };
		const std::vector<std::string> combineOptions = {
			PMatTr("combine_average", "平均值 (Average: (A + B) / 2)"),
			PMatTr("combine_minimum", "取最小值 (Minimum)"),
			PMatTr("combine_multiply", "乘积相乘 (Multiply: A * B)"),
			PMatTr("combine_maximum", "取最大值 (Maximum)")
		};
		int curFc = static_cast<int>(m_Material.FrictionCombine);
		int beforeFc = curFc;
		if (Wui::Combo(ctx, Wui::HashId("pmat.combo.fc"), fcComboRect, "FrictionCombine", combineOptions, curFc, theme) && curFc != beforeFc)
		{
			m_Material.FrictionCombine = static_cast<PhysMatCombineMode>(curFc);
			m_Dirty = true;
		}
		rowY += 32.0f;

		// Row 4: Restitution Combine Mode
		Wui::Label(ctx, { labelX, rowY + 3.0f }, PMatTr("restitution_combine", "弹性系数综合准则:"), theme.Text, 12.0f);
		const Wui::WuiRect rcComboRect { fieldX, rowY, fieldW, 22.0f };
		int curRc = static_cast<int>(m_Material.RestitutionCombine);
		int beforeRc = curRc;
		if (Wui::Combo(ctx, Wui::HashId("pmat.combo.rc"), rcComboRect, "RestitutionCombine", combineOptions, curRc, theme) && curRc != beforeRc)
		{
			m_Material.RestitutionCombine = static_cast<PhysMatCombineMode>(curRc);
			m_Dirty = true;
		}

		curY += 155.0f;

		// 3. Live Collision Simulation & Audition Card
		const Wui::WuiRect simCard { rect.X + padX, curY, contentW, 115.0f };
		Wui::PanelBackground(ctx, simCard, theme.ContentBg, 6.0f);

		Wui::Label(ctx, { simCard.X + 16.0f, simCard.Y + 10.0f }, PMatTr("sim_card_title", "碰撞响应实时试算 (Collision Response):"), theme.Accent, 12.5f);

		float simY = simCard.Y + 34.0f;
		Wui::Label(ctx, { simCard.X + 16.0f, simY + 3.0f }, PMatTr("target_surface", "对碰接触面 B 预设:"), theme.TextMuted, 11.5f);
		const Wui::WuiRect simComboRect { simCard.X + 180.0f, simY, 260.0f, 22.0f };
		const std::vector<std::string> otherOptions = {
			PMatTr("preset_default", "常规表面 (F=0.5, R=0.0)"),
			PMatTr("preset_ice", "光滑冰面 (F=0.05, R=0.05)"),
			PMatTr("preset_rubber", "高弹橡胶 (F=0.8, R=0.9)"),
			PMatTr("preset_rough", "粗糙地面 (F=1.0, R=0.0)")
		};
		int beforeOther = m_OtherSurfacePreset;
		if (Wui::Combo(ctx, Wui::HashId("pmat.sim.other"), simComboRect, "SurfaceB", otherOptions, m_OtherSurfacePreset, theme) && m_OtherSurfacePreset != beforeOther)
		{
			if (m_OtherSurfacePreset == 0) { m_OtherFriction = 0.5f; m_OtherRestitution = 0.0f; }
			else if (m_OtherSurfacePreset == 1) { m_OtherFriction = 0.05f; m_OtherRestitution = 0.05f; }
			else if (m_OtherSurfacePreset == 2) { m_OtherFriction = 0.8f; m_OtherRestitution = 0.9f; }
			else if (m_OtherSurfacePreset == 3) { m_OtherFriction = 1.0f; m_OtherRestitution = 0.0f; }
		}

		simY += 32.0f;
		float effF = PhysicsMaterial::Combine(m_Material.FrictionCombine, m_Material.Friction, m_OtherFriction);
		float effR = PhysicsMaterial::Combine(m_Material.RestitutionCombine, m_Material.Restitution, m_OtherRestitution);

		std::ostringstream ssEff;
		ssEff << PMatTr("eff_friction", "▶ 综合等效摩擦力 = ") << std::fixed << std::setprecision(3) << effF
		      << PMatTr("eff_restitution", "    |    ▶ 综合等效弹性系数 = ") << std::fixed << std::setprecision(3) << effR;
		Wui::Label(ctx, { simCard.X + 16.0f, simY + 3.0f }, ssEff.str(), theme.Success, 12.0f);

		curY += 125.0f;

		// 4. Project Materials Quick Switcher
		if (!m_AvailableAssets.empty())
		{
			const Wui::WuiRect switchBar { rect.X + padX, curY, contentW, 30.0f };
			Wui::Label(ctx, { switchBar.X + 4.0f, switchBar.Y + 7.0f }, PMatTr("quick_switch", "工程物理材质快速切换:"), theme.TextMuted, 11.0f);
			float sX = switchBar.X + 180.0f;
			for (size_t i = 0; i < m_AvailableAssets.size() && i < 5; ++i)
			{
				std::filesystem::path p(m_AvailableAssets[i]);
				std::string stem = p.stem().string();
				bool isCurrent = (m_LoadedPath == m_AvailableAssets[i]);
				const Wui::WuiRect btnS { sX, switchBar.Y + 3.0f, 110.0f, 22.0f };
				std::string label = isCurrent ? ("• " + stem) : stem;
				if (Wui::Button(ctx, Wui::HashId(("pmat.sw." + std::to_string(i)).c_str()), btnS, label, theme))
				{
					LoadAsset(m_AvailableAssets[i]);
				}
				sX += 116.0f;
			}
			const Wui::WuiRect btnRescan { sX, switchBar.Y + 3.0f, 85.0f, 22.0f };
			if (Wui::Button(ctx, Wui::HashId("pmat.sw.rescan"), btnRescan, PMatTr("scan_btn", "↻ 刷新资产"), theme))
			{
				RefreshAvailableAssets();
			}
			curY += 34.0f;
		}

		// 5. Bottom Status Feedback
		if (!m_StatusFeedback.empty())
		{
			const Wui::WuiRect statusRect { rect.X + padX, curY, contentW, 24.0f };
			Wui::Label(ctx, { statusRect.X + 4.0f, statusRect.Y + 4.0f }, m_StatusFeedback, theme.TextMuted, 11.0f);
		}
	}
}
