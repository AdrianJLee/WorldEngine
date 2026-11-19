#include "wldpch.h"
#include <glm/vec2.hpp>
#include "WUI/Panels/SoundEventEditorPanel.h"
#include "World/Audio/AudioCooker.h"
#include "World/Audio/AudioSystem.h"
#include "World/Audio/AudioTypes.h"
#include "World/Audio/AudioBuffer.h"
#include "World/Utils/Paths.h"
#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/WUI/WuiLocalization.h"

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

#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <iomanip>

namespace World
{
	static inline std::string SoundTr(std::string_view key, std::string_view fallback)
	{
		return Wui::Tr(std::string("panel.sound_event.") + std::string(key), fallback);
	}

	std::string SoundEventEditorPanel::s_PendingOpenPath;

	void SoundEventEditorPanel::RequestOpenEvent(const std::string& path)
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
			std::filesystem::path dir = target;
			if (!std::filesystem::is_directory(target, ec))
			{
				dir = target.parent_path();
			}
			if (!std::filesystem::exists(dir, ec))
			{
				std::filesystem::create_directories(dir, ec);
			}
			const std::wstring parameters = L"\"" + dir.wstring() + L"\"" ;
			ShellExecuteW(nullptr, L"open", L"explorer.exe", parameters.c_str(), nullptr, SW_SHOWNORMAL);
		}
#endif
	}

	static std::shared_ptr<Audio::AudioBuffer> EnsureSliceBuffer(const std::string& path, size_t variationSeed = 0)
	{
		if (path.empty())
			return nullptr;

		auto& audio = Audio::AudioSystem::Get();
		auto buf = audio.FindAudioBuffer(path);
		if (buf) return buf;

		std::string normalized = path;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		std::string strippedAssets = (normalized.rfind("assets/", 0) == 0) ? normalized.substr(7) : normalized;

		std::vector<std::filesystem::path> candidates;
		std::filesystem::path rawPath(normalized);
		if (rawPath.is_absolute())
			candidates.push_back(rawPath);
		if (!Paths::AssetRoot().empty())
		{
			candidates.push_back(Paths::AssetRoot() / strippedAssets);
			if (strippedAssets != normalized)
				candidates.push_back(Paths::AssetRoot() / normalized);
		}
		if (!Paths::ProjectDir().empty())
			candidates.push_back(Paths::ProjectDir() / normalized);

		std::error_code ec;
		for (const auto& c : candidates)
		{
			if (std::filesystem::exists(c, ec) && !std::filesystem::is_directory(c, ec))
			{
				std::string pStr = c.generic_string();
				if (pStr.rfind(".waudio") != std::string::npos)
				{
					buf = Audio::AudioCooker::LoadCookedFile(pStr);
				}
				else
				{
					Audio::AudioBuffer tmp;
					if (Audio::AudioCooker::LoadAudioFile(pStr, tmp))
					{
						buf = std::make_shared<Audio::AudioBuffer>(std::move(tmp));
					}
					else
					{
						buf = Audio::AudioCooker::LoadCookedFile(pStr);
					}
				}
				if (buf) break;
			}
		}

		if (!buf)
		{
			float freq = 440.0f + static_cast<float>(variationSeed) * 60.0f;
			buf = std::make_shared<Audio::AudioBuffer>(
				Audio::AudioBuffer::GenerateSineWave(freq, 0.22f, 0.35f, 48000));
		}

		audio.RegisterAudioBuffer(path, buf);
		return buf;
	}

	bool SoundEventEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		(void)shift;
		(void)alt;
		if (ctrl && keyCode == KeyCodes::S)
		{
			SaveEvent();
			return true;
		}
		if (ctrl && keyCode == KeyCodes::Enter && m_ViewMode == SoundEventViewMode::Code)
		{
			ApplyCodeToEvent();
			return true;
		}
		return false;
	}

	void SoundEventEditorPanel::RefreshAvailableFiles()
	{
		m_AvailableSoundFiles.clear();
		m_AvailableSliceAssets.clear();

		const std::filesystem::path assetRoot = Paths::AssetRoot();
		std::error_code ec;
		if (!assetRoot.empty() && std::filesystem::exists(assetRoot, ec))
		{
			std::error_code iterEc;
			for (const auto& entry : std::filesystem::recursive_directory_iterator(assetRoot,
				std::filesystem::directory_options::skip_permission_denied, iterEc))
			{
				if (iterEc)
					break;
				std::error_code entryEc;
				if (!entry.is_regular_file(entryEc)) continue;
				std::string ext = entry.path().extension().string();
				std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				const std::filesystem::path relPath = std::filesystem::relative(entry.path(), assetRoot, entryEc);
				if (entryEc || relPath.empty()) continue;
				std::string p = relPath.lexically_normal().generic_string();

				if (ext == ".wsound")
				{
					if (std::find(m_AvailableSoundFiles.begin(), m_AvailableSoundFiles.end(), p) == m_AvailableSoundFiles.end())
						m_AvailableSoundFiles.push_back(p);
				}
				else if (ext == ".waudio" || ext == ".wav" || ext == ".ogg" || ext == ".mp3")
				{
					if (std::find(m_AvailableSliceAssets.begin(), m_AvailableSliceAssets.end(), p) == m_AvailableSliceAssets.end())
						m_AvailableSliceAssets.push_back(p);
				}
			}
		}

		std::sort(m_AvailableSoundFiles.begin(), m_AvailableSoundFiles.end());
		std::sort(m_AvailableSliceAssets.begin(), m_AvailableSliceAssets.end());

		const std::string defaultSlice = m_AvailableSliceAssets.empty() ? std::string() : m_AvailableSliceAssets[0];
		m_NewBranchPath = defaultSlice;
		m_NewBlendPath = defaultSlice;
		m_NewLayerPath = defaultSlice;

		if (m_SelectedSliceAssetIndex < 0 || m_SelectedSliceAssetIndex >= static_cast<int>(m_AvailableSliceAssets.size()))
		{
			m_SelectedSliceAssetIndex = 0;
		}
		m_InitialScanDone = true;
	}

	void SoundEventEditorPanel::LoadEvent(const std::string& path)
	{
		if (path.empty()) return;
		m_LoadedPath = path;
		std::replace(m_LoadedPath.begin(), m_LoadedPath.end(), '\\', '/');

		std::string strippedAssets = (m_LoadedPath.rfind("assets/", 0) == 0) ? m_LoadedPath.substr(7) : m_LoadedPath;
		std::filesystem::path p(m_LoadedPath);
		std::vector<std::filesystem::path> candidates;
		if (p.is_absolute())
			candidates.push_back(p);
		if (m_LoadedPath.rfind("engine/", 0) == 0 || m_LoadedPath.rfind("Engine/", 0) == 0)
		{
			if (!Paths::EngineContentRoot().empty())
				candidates.push_back(Paths::EngineContentRoot() / m_LoadedPath.substr(7));
		}
		if (!Paths::AssetRoot().empty())
		{
			candidates.push_back(Paths::AssetRoot() / strippedAssets);
			if (strippedAssets != m_LoadedPath)
				candidates.push_back(Paths::AssetRoot() / p);
		}
		if (!Paths::ProjectDir().empty())
			candidates.push_back(Paths::ProjectDir() / p);

		std::filesystem::path actualPath;
		std::error_code ec;
		for (const auto& c : candidates)
		{
			if (std::filesystem::exists(c, ec) && !std::filesystem::is_directory(c, ec))
			{
				actualPath = c;
				break;
			}
		}

		std::ifstream in(actualPath.empty() ? p : actualPath);
		if (in.is_open())
		{
			std::stringstream ss;
			ss << in.rdbuf();
			m_Event.DeserializeYaml(ss.str());
			m_StatusFeedback = SoundTr("status.loaded", "已加载声效事件: ") + m_LoadedPath;
			m_StatusIsError = false;
		}
		else
		{
			std::string stem = p.stem().string();
			m_Event = Audio::SoundEvent(stem.empty() ? "New_SoundEvent" : stem, Audio::kBusSfx);
			m_StatusFeedback = SoundTr("status.new_event", "新建声效事件: ") + m_LoadedPath;
			m_StatusIsError = false;
		}

		m_EventIdBuffer = m_Event.GetId();

		if (!m_Event.GetRootContainer())
		{
			m_Event.GetRootContainer() = std::make_shared<Audio::SoundContainerNode>();
			m_Event.GetRootContainer()->type = Audio::ContainerType::Random;
		}

		m_SelectedBusIndex = static_cast<int>(m_Event.GetBusId());
		if (m_SelectedBusIndex < 0 || m_SelectedBusIndex >= 6) m_SelectedBusIndex = 2;

		m_MinDist = m_Event.GetSpatial().minDistance;
		m_MaxDist = m_Event.GetSpatial().maxDistance;
		m_AttenuationModelIndex = static_cast<int>(m_Event.GetSpatial().model);
		if (m_AttenuationModelIndex < 0 || m_AttenuationModelIndex >= 3) m_AttenuationModelIndex = 0;

		m_MaxInstances = static_cast<int>(m_Event.GetMaxInstances());
		m_CooldownSeconds = m_Event.GetCooldownSeconds();
		m_StealPolicyIndex = static_cast<int>(m_Event.GetStealPolicy());
		if (m_StealPolicyIndex < 0 || m_StealPolicyIndex >= 3) m_StealPolicyIndex = 0;

		if (m_Event.GetSpatial().mode == Audio::SpatialMode::Spatial2D)
			m_SpatialModeIndex = 0;
		else if (m_Event.GetSpatial().is3D || m_Event.GetSpatial().mode == Audio::SpatialMode::Spatial3D)
			m_SpatialModeIndex = 1;
		else
			m_SpatialModeIndex = 2;

		m_MinVolume = m_Event.GetMinVolume();
		m_MaxVolume = m_Event.GetMaxVolume();
		m_MinPitchSemi = m_Event.GetMinPitchSemitones();
		m_MaxPitchSemi = m_Event.GetMaxPitchSemitones();

		if (m_Event.GetRootContainer())
		{
			m_SelectedContainerType = static_cast<int>(m_Event.GetRootContainer()->type);
			m_ShuffleNoRepeat = m_Event.GetRootContainer()->shuffleNoRepeat;
		}

		m_Dirty = false;
		SyncCodeFromEvent();
		EnsureBuffersForEvent();
	}

	void SoundEventEditorPanel::EnsureBuffersForEvent()
	{
		if (!m_Event.GetRootContainer()) return;
		auto root = m_Event.GetRootContainer();
		for (size_t i = 0; i < root->variations.size(); ++i)
		{
			EnsureSliceBuffer(root->variations[i].soundAssetPath, i);
		}
		for (const auto& [bName, bNode] : root->switchBranches)
		{
			if (bNode && !bNode->variations.empty())
				EnsureSliceBuffer(bNode->variations[0].soundAssetPath, 0);
		}
		for (const auto& pt : root->blendPoints)
		{
			if (pt.second && !pt.second->variations.empty())
				EnsureSliceBuffer(pt.second->variations[0].soundAssetPath, 0);
		}
		for (const auto& lay : root->layerChildren)
		{
			if (lay.second && !lay.second->variations.empty())
				EnsureSliceBuffer(lay.second->variations[0].soundAssetPath, 0);
		}
	}

	void SoundEventEditorPanel::SaveEvent()
	{
		if (m_ViewMode == SoundEventViewMode::Code)
		{
			ApplyCodeToEvent();
		}

		if (m_LoadedPath.empty())
		{
			m_LoadedPath = "audio/events/" + m_Event.GetId() + ".wsound";
		}

		if (!m_EventIdBuffer.empty() && m_EventIdBuffer != m_Event.GetId())
		{
			m_Event.SetId(m_EventIdBuffer);
		}

		m_Event.SetBusId(static_cast<Audio::BusId>(m_SelectedBusIndex));
		m_Event.SetMaxInstances(static_cast<uint32_t>(std::max(1, m_MaxInstances)));
		m_Event.SetCooldownSeconds(std::max(0.0f, m_CooldownSeconds));
		m_Event.SetStealPolicy(static_cast<Audio::StealPolicy>(m_StealPolicyIndex));

		if (m_SpatialModeIndex == 0)
		{
			m_Event.GetSpatial().mode = Audio::SpatialMode::Spatial2D;
			m_Event.GetSpatial().is3D = false;
		}
		else if (m_SpatialModeIndex == 1)
		{
			m_Event.GetSpatial().mode = Audio::SpatialMode::Spatial3D;
			m_Event.GetSpatial().is3D = true;
		}
		else
		{
			m_Event.GetSpatial().mode = Audio::SpatialMode::None;
			m_Event.GetSpatial().is3D = false;
		}

		m_Event.GetSpatial().minDistance = m_MinDist;
		m_Event.GetSpatial().maxDistance = m_MaxDist;
		m_Event.GetSpatial().model = static_cast<Audio::AttenuationModel>(m_AttenuationModelIndex);
		m_Event.SetVolumeRange(m_MinVolume, m_MaxVolume);
		m_Event.SetPitchRangeSemitones(m_MinPitchSemi, m_MaxPitchSemi);

		if (m_Event.GetRootContainer())
		{
			m_Event.GetRootContainer()->type = static_cast<Audio::ContainerType>(m_SelectedContainerType);
			m_Event.GetRootContainer()->shuffleNoRepeat = m_ShuffleNoRepeat;
		}

		std::string normalizedPath = m_LoadedPath;
		std::replace(normalizedPath.begin(), normalizedPath.end(), '\\', '/');
		std::string strippedAssets = (normalizedPath.rfind("assets/", 0) == 0) ? normalizedPath.substr(7) : normalizedPath;
		std::filesystem::path p(normalizedPath);
		std::filesystem::path outPath = p;
		if (!p.is_absolute())
		{
			if (normalizedPath.rfind("engine/", 0) == 0 || normalizedPath.rfind("Engine/", 0) == 0)
			{
				if (!Paths::EngineContentRoot().empty())
					outPath = Paths::EngineContentRoot() / normalizedPath.substr(7);
			}
			else if (!Paths::AssetRoot().empty())
				outPath = Paths::AssetRoot() / strippedAssets;
			else if (!Paths::ProjectDir().empty())
				outPath = Paths::ProjectDir() / p;
		}

		std::error_code ec;
		if (outPath.has_parent_path())
		{
			std::filesystem::create_directories(outPath.parent_path(), ec);
		}

		std::ofstream out(outPath);
		if (out.is_open())
		{
			out << m_Event.SerializeYaml();
			Audio::AudioSystem::Get().RegisterSoundEvent(m_Event);
			m_StatusFeedback = SoundTr("status.saved", "已成功保存声效资产: ") + outPath.generic_string();
			m_StatusIsError = false;
			m_Dirty = false;
			RefreshAvailableFiles();
			SyncCodeFromEvent();
		}
		else
		{
			m_StatusFeedback = SoundTr("status.save_failed", "保存失败：无法写入文件 ") + outPath.generic_string();
			m_StatusIsError = true;
		}
	}

	void SoundEventEditorPanel::NewEvent()
	{
		if (!m_InitialScanDone)
			RefreshAvailableFiles();
		size_t suffix = m_AvailableSoundFiles.size() + 1;
		std::string newId = "sound_event_" + std::to_string(suffix);
		std::string newPath = "audio/events/" + newId + ".wsound";
		while (std::find(m_AvailableSoundFiles.begin(), m_AvailableSoundFiles.end(), newPath) != m_AvailableSoundFiles.end())
		{
			++suffix;
			newId = "sound_event_" + std::to_string(suffix);
			newPath = "audio/events/" + newId + ".wsound";
		}
		m_Event = Audio::SoundEvent(newId, Audio::kBusSfx);
		m_LoadedPath = newPath;
		m_EventIdBuffer = newId;
		if (!m_AvailableSliceAssets.empty())
			m_Event.GetRootContainer()->variations.push_back({ m_AvailableSliceAssets[0], 1.0f });
		SaveEvent();
	}

	void SoundEventEditorPanel::ApplyCodeToEvent()
	{
		std::string codeText = m_CodeBuffer.Text();
		Audio::SoundEvent parsedEvent;
		if (parsedEvent.DeserializeYaml(codeText))
		{
			m_Event = parsedEvent;
			m_EventIdBuffer = m_Event.GetId();
			m_SelectedBusIndex = static_cast<int>(m_Event.GetBusId());
			m_MinVolume = m_Event.GetMinVolume();
			m_MaxVolume = m_Event.GetMaxVolume();
			m_MinPitchSemi = m_Event.GetMinPitchSemitones();
			m_MaxPitchSemi = m_Event.GetMaxPitchSemitones();
			m_MaxInstances = static_cast<int>(m_Event.GetMaxInstances());
			m_CooldownSeconds = m_Event.GetCooldownSeconds();
			m_StealPolicyIndex = static_cast<int>(m_Event.GetStealPolicy());
			m_MinDist = m_Event.GetSpatial().minDistance;
			m_MaxDist = m_Event.GetSpatial().maxDistance;
			m_AttenuationModelIndex = static_cast<int>(m_Event.GetSpatial().model);
			if (m_Event.GetSpatial().mode == Audio::SpatialMode::Spatial2D) m_SpatialModeIndex = 0;
			else if (m_Event.GetSpatial().is3D) m_SpatialModeIndex = 1;
			else m_SpatialModeIndex = 2;
			if (m_Event.GetRootContainer())
			{
				m_SelectedContainerType = static_cast<int>(m_Event.GetRootContainer()->type);
				m_ShuffleNoRepeat = m_Event.GetRootContainer()->shuffleNoRepeat;
			}
			Audio::AudioSystem::Get().RegisterSoundEvent(m_Event);
			EnsureBuffersForEvent();
			m_CodeStatusFeedback = SoundTr("code.status_valid", "YAML 校验通过；运行时已热重载");
			m_CodeStatusIsError = false;
			m_StatusFeedback = SoundTr("code.status_synced", "YAML 源码与检视器已同步");
			m_StatusIsError = false;
			m_Dirty = true;
		}
		else
		{
			m_CodeStatusFeedback = SoundTr("code.status_invalid", "YAML 语法解析失败，请检查格式");
			m_CodeStatusIsError = true;
		}
	}

	void SoundEventEditorPanel::SyncCodeFromEvent()
	{
		std::string yaml = m_Event.SerializeYaml();
		m_CodeBuffer.SetText(yaml);
		m_CodeStatusFeedback = SoundTr("code.status_synced", "YAML 源码与检视器已同步");
		m_CodeStatusIsError = false;
	}

	void SoundEventEditorPanel::PlayAudition()
	{
		if (m_ViewMode == SoundEventViewMode::Code)
		{
			ApplyCodeToEvent();
		}
		else
		{
			SaveEvent();
		}
		EnsureBuffersForEvent();

		auto& audio = Audio::AudioSystem::Get();
		if (m_CurrentAuditionVoice != Audio::kInvalidVoiceHandle)
		{
			audio.StopVoice(m_CurrentAuditionVoice, 0.02f);
			m_CurrentAuditionVoice = Audio::kInvalidVoiceHandle;
		}

		if (m_SpatialModeIndex == 1)
		{
			m_CurrentAuditionVoice = audio.PostEvent(m_Event.GetId(), glm::vec3(0.0f, 0.0f, 0.0f));
		}
		else if (m_SpatialModeIndex == 0)
		{
			m_CurrentAuditionVoice = audio.PostEvent2D(m_Event.GetId(), glm::vec2(0.0f, 0.0f));
		}
		else
		{
			m_CurrentAuditionVoice = audio.PostEvent2D(m_Event.GetId());
		}
		m_StatusFeedback = SoundTr("status.previewing", "正在试听声效事件: ") + m_Event.GetId();
		m_StatusIsError = false;
	}

	void SoundEventEditorPanel::StopAudition()
	{
		auto& audio = Audio::AudioSystem::Get();
		if (m_CurrentAuditionVoice != Audio::kInvalidVoiceHandle)
		{
			audio.StopVoice(m_CurrentAuditionVoice, 0.05f);
			m_CurrentAuditionVoice = Audio::kInvalidVoiceHandle;
		}
		m_StatusFeedback = SoundTr("status.stopped", "试听已停止。");
		m_StatusIsError = false;
	}

	void SoundEventEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_PanelTitle = SoundTr("title", "声效事件编辑器");
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		if (!s_PendingOpenPath.empty())
		{
			std::string p = s_PendingOpenPath;
			s_PendingOpenPath.clear();
			LoadEvent(p);
		}

		if (!m_InitialScanDone)
		{
			RefreshAvailableFiles();
			if (m_LoadedPath.empty() && !m_AvailableSoundFiles.empty())
			{
				LoadEvent(m_AvailableSoundFiles[0]);
			}
		}

		if (!m_Event.GetRootContainer())
		{
			m_Event.GetRootContainer() = std::make_shared<Audio::SoundContainerNode>();
			m_Event.GetRootContainer()->type = Audio::ContainerType::Random;
		}

		const float topBarH = 40.0f;
		const float statusBarH = 26.0f;
		const float pad = 6.0f;

		// 1. Top Bar
		const Wui::WuiRect topBarRect { rect.X + pad, rect.Y + pad, rect.W - pad * 2.0f, topBarH };
		RenderTopBar(ctx, topBarRect, theme, host);

		// 2. Middle Content with Sidebar
		const float workY = topBarRect.Y + topBarH + 4.0f;
		const float workH = rect.H - (topBarH + statusBarH + pad * 3.0f);
		m_SidebarWidth = std::clamp(m_SidebarWidth, 180.0f, 400.0f);

		const Wui::WuiRect sideRect { rect.X + pad, workY, m_SidebarWidth, workH };
		const float splitterW = 5.0f;
		const Wui::WuiRect splitterRect { sideRect.X + sideRect.W, workY, splitterW, workH };
		const Wui::WuiRect mainRect { splitterRect.X + splitterW, workY, rect.W - (m_SidebarWidth + splitterW + pad * 2.0f), workH };

		RenderSidebar(ctx, sideRect, theme, host);
		Wui::Splitter(ctx, Wui::HashId("se.split.sidebar"), splitterRect, true, m_SidebarWidth, 180.0f, 400.0f, theme);

		if (m_ViewMode == SoundEventViewMode::Code)
		{
			RenderCodeView(ctx, mainRect, theme, host);
		}
		else
		{
			RenderVisualInspector(ctx, mainRect, theme, host);
		}

		// 3. Bottom Status Bar
		const Wui::WuiRect statusRect { rect.X + pad, rect.Y + rect.H - statusBarH - pad, rect.W - pad * 2.0f, statusBarH };
		Wui::BarSurface(ctx, statusRect, theme.PanelHeader, theme.Border);
		if (!m_StatusFeedback.empty())
		{
			Wui::Label(ctx, { statusRect.X + 10.0f, statusRect.Y + 6.0f }, m_StatusFeedback,
				m_StatusIsError ? theme.Danger : theme.Accent, 11.5f);
		}
		else
		{
			Wui::Label(ctx, { statusRect.X + 10.0f, statusRect.Y + 6.0f }, SoundTr("status.ready", "就绪。可在属性检视器与 YAML 源码模式之间无缝切换。"),
				theme.TextMuted, 11.0f);
		}
	}

	void SoundEventEditorPanel::RenderTopBar(Wui::WuiContext& ctx, const Wui::WuiRect& barRect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::BarSurface(ctx, barRect, theme.PanelHeader, theme.Border);

		float cx = barRect.X + 12.0f;
		std::string titleStr = SoundTr("top.workbench", "声效事件工作台");
		Wui::Label(ctx, { cx, barRect.Y + 11.0f }, titleStr, theme.Accent, 14.0f);
		cx += 180.0f;

		std::string displayPath = m_LoadedPath.empty() ? SoundTr("top.no_event", "(未选择声效事件)") : m_LoadedPath;
		if (m_Dirty) displayPath += " *";
		Wui::Label(ctx, { cx, barRect.Y + 12.0f }, displayPath, m_Dirty ? theme.Warning : theme.TextMuted, 11.5f);

		float rx = barRect.X + barRect.W - 8.0f;

		rx -= 88.0f;
		const Wui::WuiRect btnExp { rx, barRect.Y + 7.0f, 84.0f, 26.0f };
		Wui::Tooltip(ctx, btnExp, SoundTr("top.locate_tip", "在系统文件资源管理器中定位当前声效文件目录"));
		if (Wui::Button(ctx, Wui::HashId("se.top.explorer"), btnExp, SoundTr("top.locate", "定位目录"), theme))
		{
			std::string norm = m_LoadedPath;
			std::replace(norm.begin(), norm.end(), '\\', '/');
			std::filesystem::path actual;
			if (norm.empty())
				actual = Paths::AssetRoot() / "audio" / "events";
			else if (std::filesystem::path(norm).is_absolute())
				actual = norm;
			else if (norm.rfind("assets/", 0) == 0)
				actual = Paths::AssetRoot() / norm.substr(7);
			else
				actual = Paths::AssetRoot() / norm;
			OpenInExplorer(actual);
		}

		rx -= 94.0f;
		const Wui::WuiRect btnSave { rx, barRect.Y + 7.0f, 90.0f, 26.0f };
		Wui::Tooltip(ctx, btnSave, SoundTr("top.save_tip", "保存声效事件资产文件 (Ctrl+S)"));
		std::string saveLabel = m_Dirty ? SoundTr("top.save_dirty", "保存资产 *") : SoundTr("top.save", "保存资产");
		if (Wui::Button(ctx, Wui::HashId("se.top.save"), btnSave, saveLabel, theme))
		{
			SaveEvent();
		}

		rx -= 74.0f;
		const Wui::WuiRect btnStop { rx, barRect.Y + 7.0f, 70.0f, 26.0f };
		Wui::Tooltip(ctx, btnStop, SoundTr("top.stop_tip", "停止当前试听播放的声音"));
		if (Wui::Button(ctx, Wui::HashId("se.top.stop"), btnStop, SoundTr("top.stop", "停止"), theme))
		{
			StopAudition();
		}

		rx -= 102.0f;
		const Wui::WuiRect btnPlay { rx, barRect.Y + 7.0f, 98.0f, 26.0f };
		Wui::Tooltip(ctx, btnPlay, SoundTr("top.play_tip", "根据当前音量、音高与空间化参数随机试听播放"));
		if (Wui::Button(ctx, Wui::HashId("se.top.play"), btnPlay, SoundTr("top.play", "试听播放"), theme))
		{
			PlayAudition();
		}

		rx -= 196.0f;
		const Wui::WuiRect segMode { rx, barRect.Y + 7.0f, 190.0f, 26.0f };
		const std::vector<std::string> viewModes = {
			SoundTr("top.mode_visual", "可视化检视"),
			SoundTr("top.mode_code", "YAML 源码")
		};
		int oldMode = m_SelectedViewModeIndex;
		if (Wui::Segmented(ctx, Wui::HashId("se.top.mode_seg"), segMode, viewModes, m_SelectedViewModeIndex, theme))
		{
			if (m_SelectedViewModeIndex != oldMode)
			{
				m_ViewMode = static_cast<SoundEventViewMode>(m_SelectedViewModeIndex);
				if (m_ViewMode == SoundEventViewMode::Code)
				{
					SyncCodeFromEvent();
				}
				else
				{
					ApplyCodeToEvent();
				}
			}
		}
	}

	void SoundEventEditorPanel::RenderSidebar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::BarSurface(ctx, rect, theme.ContentBg, theme.Border);

		float curY = rect.Y + 8.0f;
		const float padX = 8.0f;
		const float w = rect.W - padX * 2.0f;

		std::string headerText = SoundTr("sidebar.title", "声效事件资产") + " (" + std::to_string(m_AvailableSoundFiles.size()) + ")";
		Wui::Label(ctx, { rect.X + padX + 2.0f, curY + 2.0f }, headerText, theme.Accent, 12.0f);
		curY += 24.0f;

		const Wui::WuiRect searchRect { rect.X + padX, curY, w, 24.0f };
		Wui::TextField(ctx, Wui::HashId("se.side.search"), searchRect, m_SearchFilter, theme);
		curY += 28.0f;

		const float listH = rect.H - (curY - rect.Y) - 38.0f;
		const Wui::WuiRect listRect { rect.X + padX, curY, w, std::max(60.0f, listH) };
		Wui::BarSurface(ctx, listRect, theme.PanelBg, theme.Border);

		float itemY = listRect.Y + 4.0f;
		const float itemH = 26.0f;

		std::string lowerFilter = m_SearchFilter;
		std::transform(lowerFilter.begin(), lowerFilter.end(), lowerFilter.begin(), ::tolower);

		for (size_t i = 0; i < m_AvailableSoundFiles.size(); ++i)
		{
			if (itemY + itemH > listRect.Y + listRect.H) break;

			const std::string& path = m_AvailableSoundFiles[i];
			std::filesystem::path fp(path);
			std::string stem = fp.stem().string();

			if (!lowerFilter.empty())
			{
				std::string lowerStem = stem;
				std::transform(lowerStem.begin(), lowerStem.end(), lowerStem.begin(), ::tolower);
				if (lowerStem.find(lowerFilter) == std::string::npos) continue;
			}

			bool isSelected = (m_LoadedPath == path || m_Event.GetId() == stem);
			const Wui::WuiRect itemRect { listRect.X + 3.0f, itemY, listRect.W - 6.0f, itemH };

			if (isSelected)
			{
				Wui::PanelBackground(ctx, itemRect, theme.Selection, 3.0f);
			}

			std::string label = stem;
			if (Wui::Button(ctx, Wui::HashId(("se.side.item." + std::to_string(i)).c_str()), itemRect, label, theme))
			{
				LoadEvent(path);
			}

			itemY += itemH + 2.0f;
		}

		const float botY = rect.Y + rect.H - 32.0f;
		const Wui::WuiRect btnNew { rect.X + padX, botY, w - 48.0f, 24.0f };
		Wui::Tooltip(ctx, btnNew, SoundTr("sidebar.new_event_tip", "在 audio/events/ 目录下新建声效事件资产 (.wsound)"));
		if (Wui::Button(ctx, Wui::HashId("se.side.new"), btnNew, SoundTr("sidebar.new_event", "+ 新建声效事件"), theme))
		{
			NewEvent();
		}

		const Wui::WuiRect btnRef { rect.X + rect.W - padX - 44.0f, botY, 44.0f, 24.0f };
		Wui::Tooltip(ctx, btnRef, SoundTr("sidebar.refresh_tip", "重新扫描工程中全部音频资产 (.wsound / .waudio / .wav 等)"));
		if (Wui::Button(ctx, Wui::HashId("se.side.refresh"), btnRef, SoundTr("sidebar.refresh_btn", "刷新"), theme))
		{
			RefreshAvailableFiles();
			m_StatusFeedback = SoundTr("sidebar.refreshed", "已刷新工程音频资产清单。");
		}
	}

	void SoundEventEditorPanel::RenderVisualInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		const float padX = 14.0f;
		const float cardW = rect.W - padX * 2.0f;
		float curY = rect.Y + 8.0f;

		// 1. General & Bus Routing
		const float c1H = 158.0f;
		const Wui::WuiRect c1Rect { rect.X + padX, curY, cardW, c1H };
		Wui::BarSurface(ctx, c1Rect, theme.ContentBg, theme.Border);

		float c1Y = c1Rect.Y + 8.0f;
		Wui::Label(ctx, { c1Rect.X + 12.0f, c1Y }, SoundTr("card.general", "基础参数与总线路由 (General & Bus)"), theme.Accent, 12.5f);
		c1Y += 24.0f;

		Wui::Label(ctx, { c1Rect.X + 14.0f, c1Y + 3.0f }, SoundTr("card.id", "事件标识 ID:"), theme.TextMuted, 11.5f);
		const Wui::WuiRect idFieldRect { c1Rect.X + 105.0f, c1Y, 220.0f, 22.0f };
		if (Wui::TextField(ctx, Wui::HashId("se.prop.id"), idFieldRect, m_EventIdBuffer, theme))
		{
			m_Dirty = true;
		}
		c1Y += 28.0f;

		Wui::Label(ctx, { c1Rect.X + 14.0f, c1Y + 3.0f }, SoundTr("card.bus", "输出总线:"), theme.TextMuted, 11.5f);
		const std::vector<std::string> busOptions = {
			SoundTr("bus.master", "主音量 (Master)"),
			SoundTr("bus.music", "音乐 (Music)"),
			SoundTr("bus.sfx", "音效 (SFX)"),
			SoundTr("bus.voice", "语音 (Voice)"),
			SoundTr("bus.ui", "界面 (UI)"),
			SoundTr("bus.ambience", "环境 (Ambience)")
		};
		const Wui::WuiRect busSegRect { c1Rect.X + 105.0f, c1Y, std::min(580.0f, cardW - 120.0f), 24.0f };
		if (Wui::Segmented(ctx, Wui::HashId("se.prop.bus"), busSegRect, busOptions, m_SelectedBusIndex, theme))
		{
			m_Dirty = true;
		}
		c1Y += 30.0f;

		char vBuf[64];
		std::snprintf(vBuf, sizeof(vBuf), "%s [%.2f ~ %.2f]:", SoundTr("card.volume_range", "音量随机范围:").c_str(), m_MinVolume, m_MaxVolume);
		Wui::Label(ctx, { c1Rect.X + 14.0f, c1Y + 2.0f }, vBuf, theme.TextMuted, 11.0f);
		const float halfSliderW = std::min(170.0f, (cardW - 240.0f) * 0.5f);
		const Wui::WuiRect vMinR { c1Rect.X + 190.0f, c1Y, halfSliderW, 18.0f };
		Wui::SliderFloat(ctx, Wui::HashId("se.prop.vmin"), vMinR, m_MinVolume, 0.0f, 1.5f, theme);
		const Wui::WuiRect vMaxR { c1Rect.X + 198.0f + halfSliderW, c1Y, halfSliderW, 18.0f };
		Wui::SliderFloat(ctx, Wui::HashId("se.prop.vmax"), vMaxR, m_MaxVolume, 0.0f, 1.5f, theme);
		c1Y += 26.0f;

		char pBuf[64];
		std::snprintf(pBuf, sizeof(pBuf), "%s [%.1fst ~ %.1fst]:", SoundTr("card.pitch_range", "音高随机波动:").c_str(), m_MinPitchSemi, m_MaxPitchSemi);
		Wui::Label(ctx, { c1Rect.X + 14.0f, c1Y + 2.0f }, pBuf, theme.TextMuted, 11.0f);
		const Wui::WuiRect pMinR { c1Rect.X + 190.0f, c1Y, halfSliderW, 18.0f };
		Wui::SliderFloat(ctx, Wui::HashId("se.prop.pmin"), pMinR, m_MinPitchSemi, -12.0f, 12.0f, theme);
		const Wui::WuiRect pMaxR { c1Rect.X + 198.0f + halfSliderW, c1Y, halfSliderW, 18.0f };
		Wui::SliderFloat(ctx, Wui::HashId("se.prop.pmax"), pMaxR, m_MaxPitchSemi, -12.0f, 12.0f, theme);

		curY += c1H + 8.0f;

		// 2. Concurrency & Steal Policy
		const float c2H = 92.0f;
		const Wui::WuiRect c2Rect { rect.X + padX, curY, cardW, c2H };
		Wui::BarSurface(ctx, c2Rect, theme.ContentBg, theme.Border);

		float c2Y = c2Rect.Y + 8.0f;
		Wui::Label(ctx, { c2Rect.X + 12.0f, c2Y }, SoundTr("card.concurrency", "并发限制与抢占策略 (Concurrency & Steal)"), theme.Accent, 12.5f);
		c2Y += 24.0f;

		char instStr[64], cdStr[64];
		std::snprintf(instStr, sizeof(instStr), "%s %d", SoundTr("card.max_voices", "最大并发声部:").c_str(), m_MaxInstances);
		Wui::Label(ctx, { c2Rect.X + 14.0f, c2Y + 2.0f }, instStr, theme.TextMuted, 11.0f);
		float fInst = static_cast<float>(m_MaxInstances);
		const Wui::WuiRect sInst { c2Rect.X + 125.0f, c2Y, 100.0f, 18.0f };
		Wui::SliderFloat(ctx, Wui::HashId("se.prop.maxinst"), sInst, fInst, 1.0f, 32.0f, theme);
		m_MaxInstances = static_cast<int>(fInst);

		std::snprintf(cdStr, sizeof(cdStr), "%s %.2fs", SoundTr("card.cooldown", "重发冷却:").c_str(), m_CooldownSeconds);
		Wui::Label(ctx, { c2Rect.X + 245.0f, c2Y + 2.0f }, cdStr, theme.TextMuted, 11.0f);
		const Wui::WuiRect sCd { c2Rect.X + 360.0f, c2Y, 100.0f, 18.0f };
		Wui::SliderFloat(ctx, Wui::HashId("se.prop.cd"), sCd, m_CooldownSeconds, 0.0f, 1.0f, theme);
		c2Y += 26.0f;

		Wui::Label(ctx, { c2Rect.X + 14.0f, c2Y + 3.0f }, SoundTr("card.steal_policy", "声部抢占策略:"), theme.TextMuted, 11.0f);
		const std::vector<std::string> stealOptions = {
			SoundTr("steal.oldest", "抢占最旧 (Steal Oldest)"),
			SoundTr("steal.quiet", "抢占最弱 (Steal Quietest)"),
			SoundTr("steal.reject", "拒绝触发 (Reject New)")
		};
		const Wui::WuiRect stealSegRect { c2Rect.X + 125.0f, c2Y, std::min(480.0f, cardW - 145.0f), 24.0f };
		Wui::Segmented(ctx, Wui::HashId("se.prop.steal"), stealSegRect, stealOptions, m_StealPolicyIndex, theme);

		curY += c2H + 8.0f;

		// 3. 3D Spatialization & Attenuation
		const float c3H = 118.0f;
		const Wui::WuiRect c3Rect { rect.X + padX, curY, cardW, c3H };
		Wui::BarSurface(ctx, c3Rect, theme.ContentBg, theme.Border);

		float c3Y = c3Rect.Y + 8.0f;
		Wui::Label(ctx, { c3Rect.X + 12.0f, c3Y }, SoundTr("card.spatial", "3D 空间化与距离衰减 (3D Spatialization & Attenuation)"), theme.Accent, 12.5f);
		c3Y += 24.0f;

		Wui::Label(ctx, { c3Rect.X + 14.0f, c3Y + 3.0f }, SoundTr("spatial.mode_label", "空间化模式:"), theme.TextMuted, 11.0f);
		const std::vector<std::string> spatialOptions = {
			SoundTr("spatial.pan2d", "2D 平面声像 (2D Pan)"),
			SoundTr("spatial.spatial3d", "3D 全景空间定位 (3D World)"),
			SoundTr("spatial.center", "中心全向 (Center Non-Spatial)")
		};
		const Wui::WuiRect spatSegRect { c3Rect.X + 110.0f, c3Y, std::min(520.0f, cardW - 130.0f), 24.0f };
		Wui::Segmented(ctx, Wui::HashId("se.prop.spatial"), spatSegRect, spatialOptions, m_SpatialModeIndex, theme);
		c3Y += 28.0f;

		Wui::Label(ctx, { c3Rect.X + 14.0f, c3Y + 3.0f }, SoundTr("spatial.atten_label", "距离衰减曲线:"), theme.TextMuted, 11.0f);
		const std::vector<std::string> attenOptions = {
			SoundTr("spatial.atten_inv_sq", "平方反比 (Inverse Square)"),
			SoundTr("spatial.atten_linear", "线性衰减 (Linear)"),
			SoundTr("spatial.atten_log", "对数衰减 (Logarithmic)")
		};
		const Wui::WuiRect attenSegRect { c3Rect.X + 110.0f, c3Y, std::min(520.0f, cardW - 130.0f), 24.0f };
		Wui::Segmented(ctx, Wui::HashId("se.prop.atten"), attenSegRect, attenOptions, m_AttenuationModelIndex, theme);
		c3Y += 28.0f;

		char dMinStr[64], dMaxStr[64];
		std::snprintf(dMinStr, sizeof(dMinStr), "%s %.1fm", SoundTr("spatial.min_dist", "全音量内径:").c_str(), m_MinDist);
		Wui::Label(ctx, { c3Rect.X + 14.0f, c3Y + 2.0f }, dMinStr, theme.TextMuted, 10.5f);
		const Wui::WuiRect rMinD { c3Rect.X + 110.0f, c3Y, 110.0f, 18.0f };
		Wui::SliderFloat(ctx, Wui::HashId("se.prop.mind"), rMinD, m_MinDist, 0.1f, 15.0f, theme);

		std::snprintf(dMaxStr, sizeof(dMaxStr), "%s %.1fm", SoundTr("spatial.max_dist", "静音外径:").c_str(), m_MaxDist);
		Wui::Label(ctx, { c3Rect.X + 245.0f, c3Y + 2.0f }, dMaxStr, theme.TextMuted, 10.5f);
		const Wui::WuiRect rMaxD { c3Rect.X + 335.0f, c3Y, 120.0f, 18.0f };
		Wui::SliderFloat(ctx, Wui::HashId("se.prop.maxd"), rMaxD, m_MaxDist, 1.0f, 100.0f, theme);

		curY += c3H + 8.0f;

		// 4. Container Architecture & Slices
		const float c4H = std::max(220.0f, rect.H - (curY - rect.Y) - 10.0f);
		const Wui::WuiRect c4Rect { rect.X + padX, curY, cardW, c4H };
		Wui::BarSurface(ctx, c4Rect, theme.ContentBg, theme.Border);

		float c4Y = c4Rect.Y + 8.0f;
		Wui::Label(ctx, { c4Rect.X + 12.0f, c4Y }, SoundTr("card.container", "容器架构与音频切片 (Container & Audio Slices)"), { 0.35f, 0.75f, 0.95f, 1.0f }, 12.5f);
		c4Y += 24.0f;

		Wui::Label(ctx, { c4Rect.X + 14.0f, c4Y + 3.0f }, SoundTr("container.mode_label", "容器组织模式:"), theme.TextMuted, 11.0f);
		const std::vector<std::string> containerTypes = {
			SoundTr("container.single", "单音 (Single)"),
			SoundTr("container.random", "随机 (Random)"),
			SoundTr("container.sequence", "顺序 (Sequence)"),
			SoundTr("container.switch", "开关 (Switch)"),
			SoundTr("container.blend", "混合 (Blend)"),
			SoundTr("container.layer", "分层 (Layer)")
		};
		const Wui::WuiRect cTypeSeg { c4Rect.X + 110.0f, c4Y, std::min(620.0f, cardW - 130.0f), 24.0f };
		if (Wui::Segmented(ctx, Wui::HashId("se.prop.cnt_type"), cTypeSeg, containerTypes, m_SelectedContainerType, theme))
		{
			if (m_Event.GetRootContainer())
				m_Event.GetRootContainer()->type = static_cast<Audio::ContainerType>(m_SelectedContainerType);
			m_Dirty = true;
		}
		c4Y += 32.0f;

		auto root = m_Event.GetRootContainer();

		// Sub-View: Random / Single / Sequence
		if (m_SelectedContainerType == 1 || m_SelectedContainerType == 0 || m_SelectedContainerType == 2)
		{
			if (m_SelectedContainerType == 1)
			{
				const Wui::WuiRect chkShuffle { c4Rect.X + 14.0f, c4Y, 240.0f, 20.0f };
				Wui::Checkbox(ctx, Wui::HashId("se.prop.shuffle"), chkShuffle, SoundTr("container.shuffle", "无重复随机洗牌 (Shuffle No-Repeat)"), m_ShuffleNoRepeat, theme);
				root->shuffleNoRepeat = m_ShuffleNoRepeat;
				c4Y += 24.0f;
			}

			auto& vars = root->variations;
			float totalWeight = 0.0f;
			for (const auto& v : vars) totalWeight += v.weight;
			if (totalWeight < 1e-4f) totalWeight = 1.0f;

			int removeIdx = -1;
			for (size_t vi = 0; vi < vars.size(); ++vi)
			{
				if (c4Y + 28.0f > c4Rect.Y + c4Rect.H - 40.0f) break;

				const Wui::WuiRect rowRect { c4Rect.X + 12.0f, c4Y, c4Rect.W - 24.0f, 26.0f };
				Wui::PanelBackground(ctx, rowRect, theme.PanelBg, 3.0f);

				Wui::Label(ctx, { rowRect.X + 8.0f, rowRect.Y + 5.0f }, vars[vi].soundAssetPath, theme.Text, 11.5f);

				float pct = (vars[vi].weight / totalWeight) * 100.0f;
				char wStr[64];
				std::snprintf(wStr, sizeof(wStr), "%s %.1f (%.0f%%)", SoundTr("container.weight", "权重").c_str(), vars[vi].weight, pct);
				Wui::Label(ctx, { rowRect.X + rowRect.W - 310.0f, rowRect.Y + 5.0f }, wStr, theme.TextMuted, 10.5f);

				const Wui::WuiRect wSlider { rowRect.X + rowRect.W - 220.0f, rowRect.Y + 4.0f, 75.0f, 18.0f };
				Wui::SliderFloat(ctx, Wui::HashId(("se.v.w." + std::to_string(vi)).c_str()), wSlider, vars[vi].weight, 0.1f, 5.0f, theme);

				const Wui::WuiRect btnPick { rowRect.X + rowRect.W - 138.0f, rowRect.Y + 3.0f, 32.0f, 20.0f };
				Wui::Tooltip(ctx, btnPick, SoundTr("container.pick_slice_tip", "从工程资产库中选取音频切片替换当前项"));
				if (Wui::Button(ctx, Wui::HashId(("se.v.pick." + std::to_string(vi)).c_str()), btnPick, "...", theme))
				{
					host.OpenAssetPicker(SoundTr("container.picker_title", "选取音频切片资产 (WAV / OGG / MP3 / WAUDIO)"), AssetCategory::Unknown, [this, vi](const std::string& picked) {
						if (m_Event.GetRootContainer() && vi < m_Event.GetRootContainer()->variations.size())
						{
							m_Event.GetRootContainer()->variations[vi].soundAssetPath = picked;
							m_Dirty = true;
						}
					});
				}

				const Wui::WuiRect btnPreview { rowRect.X + rowRect.W - 100.0f, rowRect.Y + 3.0f, 50.0f, 20.0f };
				if (Wui::Button(ctx, Wui::HashId(("se.v.play." + std::to_string(vi)).c_str()), btnPreview, SoundTr("container.preview_slice", "试听"), theme))
				{
					StopAudition();
					auto buf = EnsureSliceBuffer(vars[vi].soundAssetPath, vi);
					m_CurrentAuditionVoice = Audio::AudioSystem::Get().GetVoicePool().AllocateVoice(
						buf, static_cast<Audio::BusId>(m_SelectedBusIndex), 1.0f, 1.0f, false);
					m_StatusFeedback = SoundTr("status.slice_preview", "切片试听: ") + vars[vi].soundAssetPath;
				}

				const Wui::WuiRect btnDelete { rowRect.X + rowRect.W - 44.0f, rowRect.Y + 3.0f, 40.0f, 20.0f };
				Wui::Tooltip(ctx, btnDelete, SoundTr("container.del_slice_tip", "从当前容器中移除此切片项"));
				if (Wui::Button(ctx, Wui::HashId(("se.v.del." + std::to_string(vi)).c_str()), btnDelete, SoundTr("container.btn_delete", "删除"), theme))
				{
					removeIdx = static_cast<int>(vi);
				}

				c4Y += 28.0f;
			}

			if (removeIdx >= 0 && removeIdx < static_cast<int>(vars.size()))
			{
				vars.erase(vars.begin() + removeIdx);
				m_Dirty = true;
			}

			// Add variation toolbar
			if (c4Y + 28.0f <= c4Rect.Y + c4Rect.H)
			{
				const Wui::WuiRect comboField { c4Rect.X + 12.0f, c4Y + 2.0f, std::max(200.0f, cardW - 270.0f), 24.0f };
				Wui::SearchableCombo(ctx, Wui::HashId("se.add.combo"), comboField, "", m_AvailableSliceAssets, m_SelectedSliceAssetIndex, theme);

				const Wui::WuiRect btnAdd { c4Rect.X + cardW - 250.0f, c4Y + 2.0f, 126.0f, 24.0f };
				if (Wui::Button(ctx, Wui::HashId("se.btn.add"), btnAdd, SoundTr("container.add_selected", "+ 添加选定切片"), theme))
				{
					if (m_SelectedSliceAssetIndex >= 0 && m_SelectedSliceAssetIndex < static_cast<int>(m_AvailableSliceAssets.size()))
					{
						vars.push_back({ m_AvailableSliceAssets[m_SelectedSliceAssetIndex], 1.0f });
						m_Dirty = true;
					}
				}

				const Wui::WuiRect btnBrowse { c4Rect.X + cardW - 118.0f, c4Y + 2.0f, 106.0f, 24.0f };
				if (Wui::Button(ctx, Wui::HashId("se.btn.browse"), btnBrowse, SoundTr("container.browse", "浏览资产库..."), theme))
				{
					host.OpenAssetPicker(SoundTr("container.picker_title", "选取音频切片资产 (WAV / OGG / MP3 / WAUDIO)"), AssetCategory::Unknown, [this](const std::string& picked) {
						if (m_Event.GetRootContainer())
						{
							m_Event.GetRootContainer()->variations.push_back({ picked, 1.0f });
							m_Dirty = true;
						}
					});
				}
			}
		}
		else if (m_SelectedContainerType == 3)
		{
			Wui::Label(ctx, { c4Rect.X + 14.0f, c4Y + 3.0f }, SoundTr("switch.param_label", "开关控制参数名 (Switch Param):"), theme.TextMuted, 11.5f);
			const Wui::WuiRect paramField { c4Rect.X + 220.0f, c4Y, 200.0f, 22.0f };
			Wui::TextField(ctx, Wui::HashId("se.switch.param"), paramField, root->switchParamName, theme);
			c4Y += 28.0f;

			std::string removeBranch;
			int bIdx = 0;
			for (auto& [bName, bNode] : root->switchBranches)
			{
				if (c4Y + 28.0f > c4Rect.Y + c4Rect.H - 40.0f) break;

				const Wui::WuiRect rowRect { c4Rect.X + 12.0f, c4Y, c4Rect.W - 24.0f, 26.0f };
				Wui::PanelBackground(ctx, rowRect, theme.PanelBg, 3.0f);

				std::string branchLabel = SoundTr("switch.branch_prefix", "分支") + " [" + bName + "]:";
				Wui::Label(ctx, { rowRect.X + 8.0f, rowRect.Y + 5.0f }, branchLabel, theme.Accent, 11.5f);

				std::string p = (bNode && !bNode->variations.empty()) ? bNode->variations[0].soundAssetPath : SoundTr("container.no_sound", "(未分配音频资产)");
				Wui::Label(ctx, { rowRect.X + 160.0f, rowRect.Y + 5.0f }, p, theme.Text, 11.0f);

				const Wui::WuiRect btnPick { rowRect.X + rowRect.W - 138.0f, rowRect.Y + 3.0f, 32.0f, 20.0f };
				Wui::Tooltip(ctx, btnPick, SoundTr("container.pick_slice_tip", "从工程资产库中选取音频切片替换当前项"));
				if (Wui::Button(ctx, Wui::HashId(("se.sw.pick." + std::to_string(bIdx)).c_str()), btnPick, "...", theme))
				{
					std::string capturedName = bName;
					host.OpenAssetPicker(SoundTr("container.picker_title", "选取音频切片资产 (WAV / OGG / MP3 / WAUDIO)"), AssetCategory::Unknown, [this, capturedName](const std::string& picked) {
						if (m_Event.GetRootContainer() && m_Event.GetRootContainer()->switchBranches.count(capturedName))
						{
							auto node = m_Event.GetRootContainer()->switchBranches[capturedName];
							if (node)
							{
								node->variations.clear();
								node->variations.push_back({ picked, 1.0f });
								m_Dirty = true;
							}
						}
					});
				}

				const Wui::WuiRect btnPreview { rowRect.X + rowRect.W - 100.0f, rowRect.Y + 3.0f, 50.0f, 20.0f };
				if (Wui::Button(ctx, Wui::HashId(("se.sw.play." + std::to_string(bIdx)).c_str()), btnPreview, SoundTr("container.preview_slice", "试听"), theme))
				{
					if (!p.empty() && p != SoundTr("container.no_sound", "(未分配音频资产)"))
					{
						StopAudition();
						auto buf = EnsureSliceBuffer(p, bIdx);
						m_CurrentAuditionVoice = Audio::AudioSystem::Get().GetVoicePool().AllocateVoice(
							buf, static_cast<Audio::BusId>(m_SelectedBusIndex), 1.0f, 1.0f, false);
						m_StatusFeedback = SoundTr("status.slice_preview", "切片试听: ") + p;
					}
				}

				const Wui::WuiRect btnDel { rowRect.X + rowRect.W - 44.0f, rowRect.Y + 3.0f, 40.0f, 20.0f };
				Wui::Tooltip(ctx, btnDel, SoundTr("container.del_slice_tip", "从当前容器中移除此切片项"));
				if (Wui::Button(ctx, Wui::HashId(("se.sw.del." + std::to_string(bIdx)).c_str()), btnDel, SoundTr("container.btn_delete", "删除"), theme))
				{
					removeBranch = bName;
				}

				c4Y += 28.0f;
				bIdx++;
			}

			if (!removeBranch.empty())
			{
				root->switchBranches.erase(removeBranch);
				m_Dirty = true;
			}

			if (c4Y + 28.0f <= c4Rect.Y + c4Rect.H)
			{
				Wui::Label(ctx, { c4Rect.X + 14.0f, c4Y + 3.0f }, SoundTr("switch.new_name", "新建分支名:"), theme.TextMuted, 11.0f);
				const Wui::WuiRect branchField { c4Rect.X + 85.0f, c4Y + 2.0f, 105.0f, 22.0f };
				Wui::TextField(ctx, Wui::HashId("se.sw.new_name"), branchField, m_NewBranchName, theme);

				const Wui::WuiRect comboField { c4Rect.X + 198.0f, c4Y + 2.0f, std::max(160.0f, cardW - 355.0f), 22.0f };
				Wui::SearchableCombo(ctx, Wui::HashId("se.sw.new_combo"), comboField, "", m_AvailableSliceAssets, m_SelectedSliceAssetIndex, theme);

				const Wui::WuiRect btnAdd { c4Rect.X + cardW - 148.0f, c4Y + 2.0f, 136.0f, 22.0f };
				if (Wui::Button(ctx, Wui::HashId("se.sw.btn_add"), btnAdd, SoundTr("switch.add_branch", "+ 添加参数分支"), theme))
				{
					if (!m_NewBranchName.empty() && m_SelectedSliceAssetIndex >= 0 && m_SelectedSliceAssetIndex < static_cast<int>(m_AvailableSliceAssets.size()))
					{
						auto sub = std::make_shared<Audio::SoundContainerNode>();
						sub->type = Audio::ContainerType::Single;
						sub->variations.push_back({ m_AvailableSliceAssets[m_SelectedSliceAssetIndex], 1.0f });
						root->switchBranches[m_NewBranchName] = sub;
						m_Dirty = true;
					}
				}
			}
		}
		else if (m_SelectedContainerType == 4)
		{
			Wui::Label(ctx, { c4Rect.X + 14.0f, c4Y + 3.0f }, SoundTr("blend.param_label", "混合控制参数名 (Blend Param):"), theme.TextMuted, 11.5f);
			const Wui::WuiRect paramField { c4Rect.X + 220.0f, c4Y, 200.0f, 22.0f };
			Wui::TextField(ctx, Wui::HashId("se.blend.param"), paramField, root->blendParamName, theme);
			c4Y += 28.0f;

			int removePtIdx = -1;
			for (size_t pi = 0; pi < root->blendPoints.size(); ++pi)
			{
				if (c4Y + 28.0f > c4Rect.Y + c4Rect.H - 40.0f) break;

				const Wui::WuiRect rowRect { c4Rect.X + 12.0f, c4Y, c4Rect.W - 24.0f, 26.0f };
				Wui::PanelBackground(ctx, rowRect, theme.PanelBg, 3.0f);

				char thStr[48];
				std::snprintf(thStr, sizeof(thStr), "%s: %.1f", SoundTr("blend.threshold", "混合阈值").c_str(), root->blendPoints[pi].first);
				Wui::Label(ctx, { rowRect.X + 8.0f, rowRect.Y + 5.0f }, thStr, theme.Accent, 11.5f);

				auto subNode = root->blendPoints[pi].second;
				std::string p = (subNode && !subNode->variations.empty()) ? subNode->variations[0].soundAssetPath : SoundTr("container.no_sound", "(未分配音频资产)");
				Wui::Label(ctx, { rowRect.X + 140.0f, rowRect.Y + 5.0f }, p, theme.Text, 11.0f);

				const Wui::WuiRect btnPick { rowRect.X + rowRect.W - 138.0f, rowRect.Y + 3.0f, 32.0f, 20.0f };
				Wui::Tooltip(ctx, btnPick, SoundTr("container.pick_slice_tip", "从工程资产库中选取音频切片替换当前项"));
				if (Wui::Button(ctx, Wui::HashId(("se.bl.pick." + std::to_string(pi)).c_str()), btnPick, "...", theme))
				{
					host.OpenAssetPicker(SoundTr("container.picker_title", "选取音频切片资产 (WAV / OGG / MP3 / WAUDIO)"), AssetCategory::Unknown, [this, pi](const std::string& picked) {
						if (m_Event.GetRootContainer() && pi < m_Event.GetRootContainer()->blendPoints.size())
						{
							auto node = m_Event.GetRootContainer()->blendPoints[pi].second;
							if (node)
							{
								node->variations.clear();
								node->variations.push_back({ picked, 1.0f });
								m_Dirty = true;
							}
						}
					});
				}

				const Wui::WuiRect btnPreview { rowRect.X + rowRect.W - 100.0f, rowRect.Y + 3.0f, 50.0f, 20.0f };
				if (Wui::Button(ctx, Wui::HashId(("se.bl.play." + std::to_string(pi)).c_str()), btnPreview, SoundTr("container.preview_slice", "试听"), theme))
				{
					if (!p.empty() && p != SoundTr("container.no_sound", "(未分配音频资产)"))
					{
						StopAudition();
						auto buf = EnsureSliceBuffer(p, pi);
						m_CurrentAuditionVoice = Audio::AudioSystem::Get().GetVoicePool().AllocateVoice(
							buf, static_cast<Audio::BusId>(m_SelectedBusIndex), 1.0f, 1.0f, false);
						m_StatusFeedback = SoundTr("status.slice_preview", "切片试听: ") + p;
					}
				}

				const Wui::WuiRect btnDel { rowRect.X + rowRect.W - 44.0f, rowRect.Y + 3.0f, 40.0f, 20.0f };
				Wui::Tooltip(ctx, btnDel, SoundTr("container.del_slice_tip", "从当前容器中移除此切片项"));
				if (Wui::Button(ctx, Wui::HashId(("se.bl.del." + std::to_string(pi)).c_str()), btnDel, SoundTr("container.btn_delete", "删除"), theme))
				{
					removePtIdx = static_cast<int>(pi);
				}

				c4Y += 28.0f;
			}

			if (removePtIdx >= 0 && removePtIdx < static_cast<int>(root->blendPoints.size()))
			{
				root->blendPoints.erase(root->blendPoints.begin() + removePtIdx);
				m_Dirty = true;
			}

			if (c4Y + 28.0f <= c4Rect.Y + c4Rect.H)
			{
				char thEditStr[48];
				std::snprintf(thEditStr, sizeof(thEditStr), "%s: %.1f", SoundTr("blend.threshold", "混合阈值").c_str(), m_NewBlendThreshold);
				Wui::Label(ctx, { c4Rect.X + 14.0f, c4Y + 3.0f }, thEditStr, theme.TextMuted, 10.5f);
				const Wui::WuiRect sTh { c4Rect.X + 120.0f, c4Y + 2.0f, 95.0f, 18.0f };
				Wui::SliderFloat(ctx, Wui::HashId("se.bl.new_th"), sTh, m_NewBlendThreshold, 0.0f, 8000.0f, theme);

				const Wui::WuiRect comboField { c4Rect.X + 224.0f, c4Y + 2.0f, std::max(160.0f, cardW - 370.0f), 22.0f };
				Wui::SearchableCombo(ctx, Wui::HashId("se.bl.new_combo"), comboField, "", m_AvailableSliceAssets, m_SelectedSliceAssetIndex, theme);

				const Wui::WuiRect btnAdd { c4Rect.X + cardW - 138.0f, c4Y + 2.0f, 126.0f, 22.0f };
				if (Wui::Button(ctx, Wui::HashId("se.bl.btn_add"), btnAdd, SoundTr("blend.add_point", "+ 添加混合采样点"), theme))
				{
					if (m_SelectedSliceAssetIndex >= 0 && m_SelectedSliceAssetIndex < static_cast<int>(m_AvailableSliceAssets.size()))
					{
						auto sub = std::make_shared<Audio::SoundContainerNode>();
						sub->type = Audio::ContainerType::Single;
						sub->variations.push_back({ m_AvailableSliceAssets[m_SelectedSliceAssetIndex], 1.0f });
						root->blendPoints.push_back({ m_NewBlendThreshold, sub });
						std::sort(root->blendPoints.begin(), root->blendPoints.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
						m_Dirty = true;
					}
				}
			}
		}
		else if (m_SelectedContainerType == 5)
		{
			Wui::Label(ctx, { c4Rect.X + 14.0f, c4Y }, SoundTr("layer.header", "多轨并行层 - 每次触发将同时叠加播放全部子音轨:"), theme.TextMuted, 11.5f);
			c4Y += 24.0f;

			int removeLayerIdx = -1;
			for (size_t li = 0; li < root->layerChildren.size(); ++li)
			{
				if (c4Y + 28.0f > c4Rect.Y + c4Rect.H - 40.0f) break;

				const Wui::WuiRect rowRect { c4Rect.X + 12.0f, c4Y, c4Rect.W - 24.0f, 26.0f };
				Wui::PanelBackground(ctx, rowRect, theme.PanelBg, 3.0f);

				char lNum[48];
				std::snprintf(lNum, sizeof(lNum), "%s #%d", SoundTr("layer.layer_prefix", "音轨层").c_str(), static_cast<int>(li + 1));
				Wui::Label(ctx, { rowRect.X + 8.0f, rowRect.Y + 5.0f }, lNum, theme.Accent, 11.5f);

				auto subNode = root->layerChildren[li].second;
				std::string p = (subNode && !subNode->variations.empty()) ? subNode->variations[0].soundAssetPath : SoundTr("container.no_sound", "(未分配音频资产)");
				Wui::Label(ctx, { rowRect.X + 100.0f, rowRect.Y + 5.0f }, p, theme.Text, 11.0f);

				char volStr[48];
				std::snprintf(volStr, sizeof(volStr), "%s %.2f", SoundTr("layer.volume", "音量:").c_str(), root->layerChildren[li].first);
				Wui::Label(ctx, { rowRect.X + rowRect.W - 270.0f, rowRect.Y + 5.0f }, volStr, theme.TextMuted, 10.5f);

				const Wui::WuiRect sVol { rowRect.X + rowRect.W - 200.0f, rowRect.Y + 4.0f, 58.0f, 18.0f };
				Wui::SliderFloat(ctx, Wui::HashId(("se.lay.v." + std::to_string(li)).c_str()), sVol, root->layerChildren[li].first, 0.0f, 2.0f, theme);

				const Wui::WuiRect btnPick { rowRect.X + rowRect.W - 138.0f, rowRect.Y + 3.0f, 32.0f, 20.0f };
				Wui::Tooltip(ctx, btnPick, SoundTr("container.pick_slice_tip", "从工程资产库中选取音频切片替换当前项"));
				if (Wui::Button(ctx, Wui::HashId(("se.lay.pick." + std::to_string(li)).c_str()), btnPick, "...", theme))
				{
					host.OpenAssetPicker(SoundTr("container.picker_title", "选取音频切片资产 (WAV / OGG / MP3 / WAUDIO)"), AssetCategory::Unknown, [this, li](const std::string& picked) {
						if (m_Event.GetRootContainer() && li < m_Event.GetRootContainer()->layerChildren.size())
						{
							auto node = m_Event.GetRootContainer()->layerChildren[li].second;
							if (node)
							{
								node->variations.clear();
								node->variations.push_back({ picked, 1.0f });
								m_Dirty = true;
							}
						}
					});
				}

				const Wui::WuiRect btnPreview { rowRect.X + rowRect.W - 100.0f, rowRect.Y + 3.0f, 50.0f, 20.0f };
				if (Wui::Button(ctx, Wui::HashId(("se.lay.play." + std::to_string(li)).c_str()), btnPreview, SoundTr("container.preview_slice", "试听"), theme))
				{
					if (!p.empty() && p != SoundTr("container.no_sound", "(未分配音频资产)"))
					{
						StopAudition();
						auto buf = EnsureSliceBuffer(p, li);
						m_CurrentAuditionVoice = Audio::AudioSystem::Get().GetVoicePool().AllocateVoice(
							buf, static_cast<Audio::BusId>(m_SelectedBusIndex), root->layerChildren[li].first, 1.0f, false);
						m_StatusFeedback = SoundTr("status.slice_preview", "切片试听: ") + p;
					}
				}

				const Wui::WuiRect btnDel { rowRect.X + rowRect.W - 44.0f, rowRect.Y + 3.0f, 40.0f, 20.0f };
				Wui::Tooltip(ctx, btnDel, SoundTr("container.del_slice_tip", "从当前容器中移除此切片项"));
				if (Wui::Button(ctx, Wui::HashId(("se.lay.del." + std::to_string(li)).c_str()), btnDel, SoundTr("container.btn_delete", "删除"), theme))
				{
					removeLayerIdx = static_cast<int>(li);
				}

				c4Y += 28.0f;
			}

			if (removeLayerIdx >= 0 && removeLayerIdx < static_cast<int>(root->layerChildren.size()))
			{
				root->layerChildren.erase(root->layerChildren.begin() + removeLayerIdx);
				m_Dirty = true;
			}

			if (c4Y + 28.0f <= c4Rect.Y + c4Rect.H)
			{
				const Wui::WuiRect comboField { c4Rect.X + 12.0f, c4Y + 2.0f, std::max(200.0f, cardW - 200.0f), 22.0f };
				Wui::SearchableCombo(ctx, Wui::HashId("se.lay.new_combo"), comboField, "", m_AvailableSliceAssets, m_SelectedSliceAssetIndex, theme);

				const Wui::WuiRect btnAdd { c4Rect.X + cardW - 176.0f, c4Y + 2.0f, 164.0f, 22.0f };
				if (Wui::Button(ctx, Wui::HashId("se.lay.btn_add"), btnAdd, SoundTr("layer.add_layer", "+ 添加并行音轨层"), theme))
				{
					if (m_SelectedSliceAssetIndex >= 0 && m_SelectedSliceAssetIndex < static_cast<int>(m_AvailableSliceAssets.size()))
					{
						auto sub = std::make_shared<Audio::SoundContainerNode>();
						sub->type = Audio::ContainerType::Single;
						sub->variations.push_back({ m_AvailableSliceAssets[m_SelectedSliceAssetIndex], 1.0f });
						root->layerChildren.push_back({ 1.0f, sub });
						m_Dirty = true;
					}
				}
			}
		}
	}

	void SoundEventEditorPanel::RenderCodeView(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		const float subBarH = 34.0f;
		const Wui::WuiRect subBar { rect.X, rect.Y, rect.W, subBarH };
		Wui::BarSurface(ctx, subBar, theme.PanelHeader, theme.Border);

		float cx = subBar.X + 8.0f;
		const Wui::WuiRect btnApply { cx, subBar.Y + 5.0f, 196.0f, 24.0f };
		Wui::Tooltip(ctx, btnApply, SoundTr("code.apply_tip", "校验并热重载 YAML 数据到声效运行时 (Ctrl+Enter)"));
		if (Wui::Button(ctx, Wui::HashId("se.code.apply"), btnApply, SoundTr("code.apply", "应用到运行时 (Ctrl+Enter)"), theme))
		{
			ApplyCodeToEvent();
		}
		cx += 202.0f;

		const Wui::WuiRect btnRevert { cx, subBar.Y + 5.0f, 172.0f, 24.0f };
		Wui::Tooltip(ctx, btnRevert, SoundTr("code.revert_tip", "放弃源码修改，从检视器数据重新序列化 YAML"));
		if (Wui::Button(ctx, Wui::HashId("se.code.revert"), btnRevert, SoundTr("code.revert", "从属性面板重新生成"), theme))
		{
			SyncCodeFromEvent();
		}
		cx += 180.0f;

		if (!m_CodeStatusFeedback.empty())
		{
			Wui::Label(ctx, { cx, subBar.Y + 9.0f }, m_CodeStatusFeedback,
				m_CodeStatusIsError ? theme.Danger : theme.Accent, 11.5f);
		}
		else
		{
			Wui::Label(ctx, { cx, subBar.Y + 9.0f }, SoundTr("code.status_synced", "YAML 源码与检视器已同步"),
				theme.TextMuted, 10.5f);
		}

		// Interactive Code Editor
		const Wui::WuiRect codeBox { rect.X, rect.Y + subBarH, rect.W, rect.H - subBarH };
		Wui::WuiCodeEditorOptions options;
		options.FontSize = 13.5f;
		options.LineHeight = 20.0f;

		// Resilient YAML syntax highlighter
		options.Highlight = [](std::string_view line, std::vector<Wui::WuiCodeToken>& out) {
			size_t i = 0;
			while (i < line.size() && (line[i] == ' ' || line[i] == '	')) i++;
			if (i < line.size() && line[i] == '#')
			{
				out.push_back({ static_cast<uint32_t>(i), static_cast<uint32_t>(line.size()), Wui::WuiCodeTokenKind::Comment });
				return;
			}
			auto colonPos = line.find(':');
			if (colonPos != std::string_view::npos)
			{
				out.push_back({ static_cast<uint32_t>(i), static_cast<uint32_t>(colonPos), Wui::WuiCodeTokenKind::Keyword });
				out.push_back({ static_cast<uint32_t>(colonPos), static_cast<uint32_t>(colonPos + 1), Wui::WuiCodeTokenKind::Operator });
				size_t valStart = colonPos + 1;
				while (valStart < line.size() && (line[valStart] == ' ' || line[valStart] == '	')) valStart++;
				if (valStart < line.size())
				{
					if (line[valStart] == '"')
						out.push_back({ static_cast<uint32_t>(valStart), static_cast<uint32_t>(line.size()), Wui::WuiCodeTokenKind::String });
					else if (std::isdigit(static_cast<unsigned char>(line[valStart])) || line[valStart] == '-' || line[valStart] == '[')
						out.push_back({ static_cast<uint32_t>(valStart), static_cast<uint32_t>(line.size()), Wui::WuiCodeTokenKind::Number });
					else
						out.push_back({ static_cast<uint32_t>(valStart), static_cast<uint32_t>(line.size()), Wui::WuiCodeTokenKind::Default });
				}
			}
		};

		const Wui::WuiId editorStateId = Wui::HashId("se.code.editor_state");
		Wui::CodeEditor(ctx, editorStateId, codeBox, m_CodeBuffer, options);
	}
}
