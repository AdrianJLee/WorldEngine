#include "wldpch.h"
#include <glm/vec2.hpp>
#include "WUI/Panels/SoundEventEditorPanel.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetSearchIndex.h"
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
#include <cctype>
#include <cmath>
#include <iomanip>

namespace World
{
	static inline std::string SoundTr(std::string_view key, std::string_view fallback)
	{
		return Wui::Tr(std::string("panel.sound_event.") + std::string(key), fallback);
	}

	namespace
	{
		struct SoundToolbar
		{
			std::string Title = SoundTr("top.workbench", "Sound Event Workbench");
			std::vector<std::string> Modes { SoundTr("top.mode_visual", "Inspector"), SoundTr("top.mode_code", "YAML") };
			std::string Play = SoundTr("top.play", "Audition");
			std::string Stop = SoundTr("top.stop", "Stop");
			std::string Save = SoundTr("top.save", "Save");
			std::string SaveDirty = SoundTr("top.save_dirty", "Save *");
			std::string Locate = SoundTr("top.locate", "Locate");
			Wui::WuiRect TitleRect, PathRect, ModeRect, PlayRect, StopRect, SaveRect, LocateRect;
			float Height = 0.0f;

			SoundToolbar(const Wui::WuiContext& ctx, const Wui::WuiRect& bar, const Wui::WuiTheme& theme)
			{
				const float gap = theme.PadSmall;
				const float height = theme.ControlHeight;
				const float width = std::max(0.0f, bar.W - 2.0f * theme.Pad);
				const float x = bar.X + theme.Pad;
				float y = bar.Y + gap;
				const auto measure = [&](const std::string& text, float size)
				{
					return std::ceil(ctx.MeasureTextWidth(text, size)) + 2.0f * theme.Pad;
				};
				const float titleW = measure(Title, theme.FontSizeBody);
				const float modeW = 2.0f * std::max(measure(Modes[0], theme.FontSizeSmall), measure(Modes[1], theme.FontSizeSmall));
				const float playW = measure(Play, theme.FontSizeTitle);
				const float stopW = measure(Stop, theme.FontSizeTitle);
				const float saveW = std::max(measure(SaveDirty, theme.FontSizeTitle), measure(Save, theme.FontSizeTitle));
				const float locateW = measure(Locate, theme.FontSizeTitle);
				const float buttonsW = playW + stopW + saveW + locateW + 3.0f * gap;
				const float controlsW = modeW + gap + buttonsW;
				const bool inlineTitle = width >= titleW + 120.0f + controlsW + gap;
				const float nameW = inlineTitle ? width - controlsW - gap : width;
				const float titleSpace = nameW > titleW + 96.0f ? titleW : 0.0f;
				TitleRect = { x, y, titleSpace, height };
				PathRect = { x + titleSpace, y, nameW - titleSpace, height };
				if (!inlineTitle) y += height + gap;
				if (controlsW > width)
				{
					ModeRect = { x, y, width, height };
					y += height + gap;
				}
				else
					ModeRect = { x + width - controlsW, y, modeW, height };
				if (buttonsW > width)
				{
					const float half = std::max(0.0f, (width - gap) * 0.5f);
					PlayRect = { x, y, half, height };
					StopRect = { x + half + gap, y, half, height };
					y += height + gap;
					SaveRect = { x, y, half, height };
					LocateRect = { x + half + gap, y, half, height };
				}
				else
				{
					PlayRect = { x + width - buttonsW, y, playW, height };
					StopRect = { PlayRect.X + playW + gap, y, stopW, height };
					SaveRect = { StopRect.X + stopW + gap, y, saveW, height };
					LocateRect = { SaveRect.X + saveW + gap, y, locateW, height };
				}
				Height = y + height + gap - bar.Y;
			}
		};
	}

	static constexpr const char* kSliceExtensions = ".waudio|.wav|.ogg|.mp3";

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
		Editor::AssetSearch::Invalidate();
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
			m_StatusFeedback = SoundTr("status.loaded", "Loaded sound event: ") + m_LoadedPath;
			m_StatusIsError = false;
		}
		else
		{
			std::string stem = p.stem().string();
			m_Event = Audio::SoundEvent(stem.empty() ? "New_SoundEvent" : stem, Audio::kBusSfx);
			m_StatusFeedback = SoundTr("status.new_event", "New sound event: ") + m_LoadedPath;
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
			m_StatusFeedback = SoundTr("status.saved", "Saved sound event: ") + outPath.generic_string();
			m_StatusIsError = false;
			m_Dirty = false;
			RefreshAvailableFiles();
			SyncCodeFromEvent();
		}
		else
		{
			m_StatusFeedback = SoundTr("status.save_failed", "Could not write file: ") + outPath.generic_string();
			m_StatusIsError = true;
		}
	}

	void SoundEventEditorPanel::NewEvent()
	{
		size_t suffix = m_AvailableSoundFiles.size() + 1;
		std::string newId = "sound_event_" + std::to_string(suffix);
		std::string newPath = "audio/events/" + newId + ".wsound";
		std::error_code ec;
		while (std::find(m_AvailableSoundFiles.begin(), m_AvailableSoundFiles.end(), newPath) != m_AvailableSoundFiles.end()
			|| std::filesystem::exists(Paths::AssetRoot() / newPath, ec))
		{
			++suffix;
			newId = "sound_event_" + std::to_string(suffix);
			newPath = "audio/events/" + newId + ".wsound";
		}
		m_Event = Audio::SoundEvent(newId, Audio::kBusSfx);
		m_LoadedPath = newPath;
		m_EventIdBuffer = newId;
		if (!m_DefaultSlicePath.empty() && Editor::AssetSearch::Normalize(m_DefaultSlicePath, false))
			m_Event.GetRootContainer()->variations.push_back({ m_DefaultSlicePath, 1.0f });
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
			m_CodeStatusFeedback = SoundTr("code.status_valid", "YAML validated and reloaded");
			m_CodeStatusIsError = false;
			m_StatusFeedback = SoundTr("code.status_synced", "YAML is in sync with the inspector");
			m_StatusIsError = false;
			m_Dirty = true;
		}
		else
		{
			m_CodeStatusFeedback = SoundTr("code.status_invalid", "Invalid YAML. Check the syntax.");
			m_CodeStatusIsError = true;
		}
	}

	void SoundEventEditorPanel::SyncCodeFromEvent()
	{
		std::string yaml = m_Event.SerializeYaml();
		m_CodeBuffer.SetText(yaml);
		m_CodeStatusFeedback = SoundTr("code.status_synced", "YAML is in sync with the inspector");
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
		m_StatusFeedback = SoundTr("status.previewing", "Auditioning: ") + m_Event.GetId();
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
		m_StatusFeedback = SoundTr("status.stopped", "Audition stopped.");
		m_StatusIsError = false;
	}

	void SoundEventEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_PanelTitle = SoundTr("title", "Sound Event Editor");
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		if (!s_PendingOpenPath.empty())
		{
			std::string p = s_PendingOpenPath;
			s_PendingOpenPath.clear();
			LoadEvent(p);
		}

		const auto catalog = Editor::AssetSearch::Current();
		if (m_AudioIndexGeneration != catalog.Generation)
		{
			m_AudioIndexGeneration = catalog.Generation;
			m_AvailableSoundFiles.clear();
			m_DefaultSlicePath.clear();
			if (!catalog.Data)
			{
				m_SelectedSlicePath.clear();
				m_InitialScanDone = false;
			}
			else
			{
				for (const auto& file : catalog.Data->Files)
				{
					if (file.Engine) continue;
					if (file.Extension == ".wsound") m_AvailableSoundFiles.push_back(file.Path);
					else if (m_DefaultSlicePath.empty() && Editor::AssetSearch::Matches(file.Path, kSliceExtensions))
						m_DefaultSlicePath = file.Path;
				}
				std::sort(m_AvailableSoundFiles.begin(), m_AvailableSoundFiles.end());
				if (!m_InitialScanDone)
				{
					if (m_SelectedSlicePath.empty()) m_SelectedSlicePath = m_DefaultSlicePath;
					if (!m_Dirty && m_LoadedPath.empty() && !m_AvailableSoundFiles.empty())
						LoadEvent(m_AvailableSoundFiles.front());
					m_InitialScanDone = true;
				}
			}
		}

		if (!m_Event.GetRootContainer())
		{
			m_Event.GetRootContainer() = std::make_shared<Audio::SoundContainerNode>();
			m_Event.GetRootContainer()->type = Audio::ContainerType::Random;
		}

		const float pad = theme.Pad;
		const float gap = theme.PadSmall;
		float width = rect.W - 2.0f * pad;
		if (width <= 2.0f * pad || rect.H <= 0.0f)
			return;
		Wui::ClipScope panelClip(ctx, rect);
		Wui::WuiRect topBarRect { rect.X + pad, rect.Y + pad, width, 0.0f };
		topBarRect.H = SoundToolbar(ctx, topBarRect, theme).Height;
		// In short windows keep the tabs, sidebar and editor at a usable height.
		// Scroll the entire page so even a wrapped toolbar cannot hide the tabs.
		constexpr float minMainHeight = 152.0f;
		const float frameHeight = 2.0f * (pad + gap) + theme.ControlHeight;
		const bool shortPage = rect.H < frameHeight + topBarRect.H + minMainHeight;
		float pageHeight = rect.H;
		auto& pageScroll = ctx.Persist<float>(Wui::HashId("se.page.offset"), 0.0f);
		if (shortPage)
		{
			const float rail = 12.0f;
			width -= rail;
			topBarRect.W = width;
			topBarRect.H = SoundToolbar(ctx, topBarRect, theme).Height;
			pageHeight = frameHeight + topBarRect.H + minMainHeight + theme.ControlHeight + gap;
			Wui::ScrollBar(ctx, Wui::HashId("se.page.bar"), {rect.X + rect.W - rail, rect.Y, rail, rect.H},
				pageHeight, rect.H, pageScroll, theme, false);
			topBarRect.Y -= pageScroll;
		}
		else
			pageScroll = 0.0f;
		RenderTopBar(ctx, topBarRect, theme, host);

		const Wui::WuiRect statusRect { rect.X + pad, rect.Y + pageHeight - pageScroll - theme.ControlHeight - pad,
			width, theme.ControlHeight };
		const float workY = topBarRect.Y + topBarRect.H + gap;
		Wui::WuiRect mainRect { topBarRect.X, workY, width, std::max(0.0f, statusRect.Y - gap - workY) };
		constexpr float minSidebar = 192.0f;
		constexpr float minInspector = 480.0f;
		const float maxSidebar = std::min(400.0f, width - minInspector - pad);
		bool showEditor = true;
		auto& listScroll = ctx.Persist<float>(Wui::HashId("se.side.offset"), 0.0f);
		const float oldListScroll = listScroll, oldVisualScroll = m_VisualScrollY;
		if (maxSidebar >= minSidebar && !shortPage)
		{
			float sidebar = std::clamp(m_SidebarWidth, minSidebar, maxSidebar);
			RenderSidebar(ctx, { mainRect.X, workY, sidebar, mainRect.H }, theme, host);
			const Wui::WuiRect splitter { mainRect.X + sidebar, workY, pad, mainRect.H };
			mainRect.X += sidebar + pad;
			mainRect.W -= sidebar + pad;
			if (Wui::Splitter(ctx, Wui::HashId("se.split.sidebar"), splitter, true, sidebar, minSidebar, maxSidebar, theme))
				m_SidebarWidth = sidebar;
		}
		else
		{
			auto& tab = ctx.Persist<int>(Wui::HashId("se.narrow.active"), 0);
			const std::vector<std::string> pages { SoundTr("top.editor", "Editor"), SoundTr("sidebar.title", "Sound events") };
			Wui::TabBar(ctx, Wui::HashId("se.narrow.tabs"),
				{ mainRect.X, workY, mainRect.W, theme.ControlHeight }, pages, tab, theme);
			mainRect.Y += theme.ControlHeight + gap;
			mainRect.H -= theme.ControlHeight + gap;
			if (tab == 1)
			{
				RenderSidebar(ctx, mainRect, theme, host);
				showEditor = false;
			}
		}
		if (showEditor && mainRect.H > 0.0f)
		{
			if (m_ViewMode == SoundEventViewMode::Code)
				RenderCodeView(ctx, mainRect, theme, host);
			else
				RenderVisualInspector(ctx, mainRect, theme, host);
		}
		Wui::BarSurface(ctx, statusRect, theme.PanelHeader, theme.Border);
		const auto message = m_StatusFeedback.empty()
			? SoundTr("status.ready", "Ready. Switch between the inspector and YAML source.") : m_StatusFeedback;
		Wui::LiteralLabel(ctx, { statusRect.X + pad, statusRect.Y, width - 2.0f * pad, statusRect.H }, message,
			m_StatusFeedback.empty() ? theme.TextMuted : m_StatusIsError ? theme.Danger : theme.Accent, theme.FontSizeSmall);
		// Let the active child consume the wheel first, then scroll past its boundary.
		if (shortPage && ctx.IsHovered(rect) && ctx.Input().Wheel != 0.0f
			&& oldListScroll == listScroll && oldVisualScroll == m_VisualScrollY
			&& !(showEditor && m_ViewMode == SoundEventViewMode::Code && ctx.IsHovered(mainRect)))
			pageScroll = std::clamp(pageScroll - ctx.Input().Wheel * 40.0f, 0.0f, pageHeight - rect.H);
	}

	void SoundEventEditorPanel::RenderTopBar(Wui::WuiContext& ctx, const Wui::WuiRect& barRect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		Wui::BarSurface(ctx, barRect, theme.PanelHeader, theme.Border);

		const SoundToolbar layout(ctx, barRect, theme);
		Wui::LiteralLabel(ctx, layout.TitleRect, layout.Title, theme.Accent, theme.FontSizeBody);
		const auto path = m_LoadedPath.empty() ? SoundTr("top.no_event", "(No event selected)") : m_LoadedPath;
		Wui::LiteralLabel(ctx, layout.PathRect, path + (m_Dirty ? " *" : ""),
			m_Dirty ? theme.Warning : theme.TextMuted, theme.FontSizeSmall);

		if (Wui::ButtonEx(ctx, Wui::HashId("se.top.explorer"), layout.LocateRect, layout.Locate, theme, true, false,
				SoundTr("top.locate_tip", "Locate the current event in File Explorer")))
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

		if (Wui::ButtonEx(ctx, Wui::HashId("se.top.save"), layout.SaveRect, m_Dirty ? layout.SaveDirty : layout.Save,
				theme, true, true, SoundTr("top.save_tip", "Save the sound event (Ctrl+S)")))
			SaveEvent();
		if (Wui::ButtonEx(ctx, Wui::HashId("se.top.stop"), layout.StopRect, layout.Stop, theme, true, false,
				SoundTr("top.stop_tip", "Stop the current audition")))
			StopAudition();
		if (Wui::ButtonEx(ctx, Wui::HashId("se.top.play"), layout.PlayRect, layout.Play, theme, true, false,
				SoundTr("top.play_tip", "Audition with the current volume, pitch and spatial settings")))
			PlayAudition();

		int oldMode = m_SelectedViewModeIndex;
		if (Wui::Segmented(ctx, Wui::HashId("se.top.mode_seg"), layout.ModeRect, layout.Modes, m_SelectedViewModeIndex, theme))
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

		std::string headerText = SoundTr("sidebar.title", "Sound events") + " (" + std::to_string(m_AvailableSoundFiles.size()) + ")";
		Wui::LiteralLabel(ctx, { rect.X + padX, curY, w, theme.ControlHeight }, headerText, theme.Accent, theme.FontSizeSmall);
		curY += 24.0f;

		const Wui::WuiRect searchRect { rect.X + padX, curY, w, 24.0f };
		Wui::TextField(ctx, Wui::HashId("se.side.search"), searchRect, m_SearchFilter, theme);
		curY += 28.0f;

		const float listH = std::max(0.0f, rect.Y + rect.H - curY - 36.0f);
		const Wui::WuiRect listRect { rect.X + padX, curY, w, listH };
		Wui::BarSurface(ctx, listRect, theme.PanelBg, theme.Border);
		const float itemH = theme.ControlHeight + theme.PadSmall;
		const auto lowerAscii = [](std::string value)
		{
			std::transform(value.begin(), value.end(), value.begin(),
				[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			return value;
		};
		const auto filter = lowerAscii(m_SearchFilter);
		auto& scroll = ctx.Persist<float>(Wui::HashId("se.side.offset"), 0.0f);
		std::vector<size_t> matches;
		if (!filter.empty())
			for (size_t i = 0; i < m_AvailableSoundFiles.size(); ++i)
				if (lowerAscii(std::filesystem::u8path(m_AvailableSoundFiles[i]).stem().u8string()).find(filter) != std::string::npos)
					matches.push_back(i);
		const size_t count = filter.empty() ? m_AvailableSoundFiles.size() : matches.size();
		const float contentH = theme.PadSmall + itemH * static_cast<float>(count);
		const float rail = contentH > listH ? theme.Pad : 0.0f;
		Wui::BeginScrollArea(ctx, listRect, contentH, scroll, theme, Wui::HashId("se.side.scroll"));
		for (size_t row = static_cast<size_t>(scroll / itemH); row < count; ++row)
		{
			const float itemY = listRect.Y + theme.PadSmall + static_cast<float>(row) * itemH - scroll;
			if (itemY >= listRect.Y + listRect.H) break;
			const size_t i = filter.empty() ? row : matches[row];
			const auto& path = m_AvailableSoundFiles[i];
			const auto stem = std::filesystem::u8path(path).stem().u8string();
			const Wui::WuiRect itemRect { listRect.X + theme.PadSmall, itemY,
				std::max(0.0f, listRect.W - rail - 2.0f * theme.PadSmall), theme.ControlHeight };
			if (Wui::ButtonEx(ctx, Wui::HashId(("se.side.item." + std::to_string(i)).c_str()), itemRect, stem, theme,
					true, m_LoadedPath == path || m_Event.GetId() == stem, path))
				LoadEvent(path);
		}
		Wui::EndScrollArea(ctx);
		if (rail > 0.0f)
			Wui::ScrollBar(ctx, Wui::HashId("se.side.bar"), { listRect.X + listRect.W - rail, listRect.Y, rail, listH },
				contentH, listH, scroll, theme, false);

		const float botY = rect.Y + rect.H - 32.0f;
		const auto refresh = SoundTr("sidebar.refresh_btn", "Refresh");
		const float refreshW = std::min(w * 0.5f, std::ceil(ctx.MeasureTextWidth(refresh, theme.FontSizeTitle)) + 2.0f * theme.Pad);
		const Wui::WuiRect btnNew { rect.X + padX, botY, std::max(0.0f, w - refreshW - theme.PadSmall), theme.ControlHeight };
		Wui::Tooltip(ctx, btnNew, SoundTr("sidebar.new_event_tip", "Create a sound event (.wsound) under audio/events/."));
		if (Wui::Button(ctx, Wui::HashId("se.side.new"), btnNew, SoundTr("sidebar.new_event", "+ New event"), theme))
		{
			NewEvent();
		}

		const Wui::WuiRect btnRef { rect.X + rect.W - padX - refreshW, botY, refreshW, theme.ControlHeight };
		Wui::Tooltip(ctx, btnRef, SoundTr("sidebar.refresh_tip", "Refresh the project audio asset list (.wsound, .waudio, .wav, etc.)."));
		if (Wui::Button(ctx, Wui::HashId("se.side.refresh"), btnRef, refresh, theme))
		{
			RefreshAvailableFiles();
			m_StatusFeedback = SoundTr("sidebar.refreshed", "Refreshed the project audio asset list.");
		}
	}

	void SoundEventEditorPanel::RenderVisualInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		const auto root = m_Event.GetRootContainer();
		if (!root || rect.W <= 0.0f || rect.H <= 0.0f) return;
		const float gap = theme.PadSmall;
		const float pad = theme.Pad;
		const float padX = 12.0f;
		const float cardW = rect.W - padX * 2.0f;
		const float innerW = cardW - 2.0f * padX;
		if (innerW <= 0.0f) return;
		const float left = rect.X + 2.0f * padX;
		const float right = left + innerW;
		const float line = theme.ControlHeight + gap;
		const bool stackLabels = innerW < 320.0f;
		const bool stackPairs = innerW < 480.0f;
		const bool stackSlices = innerW < 520.0f;
		const bool stackActions = innerW < 320.0f;
		const float row = stackLabels ? 2.0f * line : line;
		const float cardHead = 2.0f * pad + theme.ControlHeight;
		const float c1H = cardHead + 4.0f * row;
		const float c2H = cardHead + (stackPairs ? 3.0f : 2.0f) * row;
		const float c3H = cardHead + (stackPairs ? 4.0f : 3.0f) * row;
		const float containerTop = c1H + c2H + c3H + 4.0f * pad;
		const float sliceH = line * (1 + int(stackSlices) + int(stackActions));
		const auto field = [&](float& y, const std::string& label, float offset = 116.0f)
		{
			const float labelW = stackLabels ? innerW : std::min(offset, innerW * 0.55f);
			Wui::LiteralLabel(ctx, { left, y, labelW, theme.ControlHeight }, label, theme.TextMuted, theme.FontSizeSmall);
			const float x = stackLabels ? left : left + labelW + gap;
			const Wui::WuiRect bounds { x, stackLabels ? y + line : y, right - x, theme.ControlHeight };
			y += row;
			return bounds;
		};
		const auto choice = [&](const char* key, const std::string& label, const std::vector<std::string>& options,
			int& value, float& y)
		{
			const auto bounds = field(y, label);
			float required = 0.0f;
			for (const auto& option : options)
				required = std::max(required, ctx.MeasureTextWidth(option, theme.FontSizeSmall) + 2.0f * pad);
			if (required * static_cast<float>(options.size()) > bounds.W)
				return Wui::Combo(ctx, Wui::HashId(key), bounds, label, options, value, theme);
			return Wui::Segmented(ctx, Wui::HashId(key), bounds, options, value, theme);
		};
		const auto cardTitle = [&](const Wui::WuiRect& card, const std::string& text)
		{
			Wui::LiteralLabel(ctx, { left, card.Y + pad, innerW, theme.ControlHeight }, text, theme.Accent, theme.FontSizeBody);
			return card.Y + pad + theme.ControlHeight;
		};
		const auto range = [&](float& y, const std::string& label, const char* firstId, const char* secondId,
			float& first, float& second, float low, float high)
		{
			const auto bounds = field(y, label, 196.0f);
			const float half = std::max(0.0f, (bounds.W - gap) * 0.5f);
			Wui::SliderFloat(ctx, Wui::HashId(firstId), { bounds.X, bounds.Y, half, bounds.H }, first, low, high, theme);
			Wui::SliderFloat(ctx, Wui::HashId(secondId), { bounds.X + half + gap, bounds.Y, half, bounds.H }, second, low, high, theme);
		};
		const auto slider = [&](float& y, const std::string& label, const char* key, float& value, float min, float max, int index)
		{
			Wui::WuiRect bounds;
			if (stackPairs) bounds = field(y, label, 136.0f);
			else
			{
				const float half = (innerW - pad) * 0.5f;
				const float x = left + index * (half + pad);
				const float labelWidth = std::min(half - 80.0f, std::ceil(ctx.MeasureTextWidth(label, theme.FontSizeSmall)) + gap);
				Wui::LiteralLabel(ctx, { x, y, labelWidth, theme.ControlHeight }, label, theme.TextMuted, theme.FontSizeSmall);
				bounds = { x + labelWidth + gap, y, half - labelWidth - gap, theme.ControlHeight };
				if (index == 1) y += row;
			}
			Wui::SliderFloat(ctx, Wui::HashId(key), bounds, value, min, max, theme);
		};
		const auto sliceCount = m_SelectedContainerType == 3 ? root->switchBranches.size()
			: m_SelectedContainerType == 4 ? root->blendPoints.size()
			: m_SelectedContainerType == 5 ? root->layerChildren.size() : root->variations.size();
		// Keep every reference and the add row reachable even in a short dock.
		const float c4H = std::max({ 220.0f, cardHead + 3.0f * row + line * (1 + int(stackActions)) + sliceH * static_cast<float>(sliceCount), rect.H - containerTop - 10.0f });
		const float contentH = containerTop + c4H + 10.0f;
		Wui::BeginScrollArea(ctx, rect, contentH, m_VisualScrollY, theme, Wui::HashId("se.visual.scroll"));
		float curY = rect.Y + 8.0f - m_VisualScrollY;

		// 1. General & Bus Routing
		const Wui::WuiRect c1Rect { rect.X + padX, curY, cardW, c1H };
		Wui::BarSurface(ctx, c1Rect, theme.ContentBg, theme.Border);

		float c1Y = cardTitle(c1Rect, SoundTr("card.general", "General and bus routing"));

		const auto idFieldRect = field(c1Y, SoundTr("card.id", "Event ID"));
		if (Wui::TextField(ctx, Wui::HashId("se.prop.id"), idFieldRect, m_EventIdBuffer, theme))
			m_Dirty = true;
		const std::vector<std::string> busOptions = {
			SoundTr("bus.master", "Master"),
			SoundTr("bus.music", "Music"),
			SoundTr("bus.sfx", "SFX"),
			SoundTr("bus.voice", "Voice"),
			SoundTr("bus.ui", "UI"),
			SoundTr("bus.ambience", "Ambience")
		};
		if (choice("se.prop.bus", SoundTr("card.bus", "Output bus"), busOptions, m_SelectedBusIndex, c1Y))
			m_Dirty = true;
		char limits[96];
		std::snprintf(limits, sizeof(limits), " [%.2f ~ %.2f]", m_MinVolume, m_MaxVolume);
		range(c1Y, SoundTr("card.volume_range", "Volume") + limits, "se.prop.vmin", "se.prop.vmax",
			m_MinVolume, m_MaxVolume, 0.0f, 1.5f);
		std::snprintf(limits, sizeof(limits), " [%.1f st ~ %.1f st]", m_MinPitchSemi, m_MaxPitchSemi);
		range(c1Y, SoundTr("card.pitch_range", "Pitch") + limits, "se.prop.pmin", "se.prop.pmax",
			m_MinPitchSemi, m_MaxPitchSemi, -12.0f, 12.0f);

		curY += c1H + 8.0f;

		// 2. Concurrency & Steal Policy
		const Wui::WuiRect c2Rect { rect.X + padX, curY, cardW, c2H };
		Wui::BarSurface(ctx, c2Rect, theme.ContentBg, theme.Border);

		float c2Y = cardTitle(c2Rect, SoundTr("card.concurrency", "Concurrency and voice stealing"));

		float fInst = static_cast<float>(m_MaxInstances);
		slider(c2Y, SoundTr("card.max_voices", "Max voices") + " " + std::to_string(m_MaxInstances),
			"se.prop.maxinst", fInst, 1.0f, 32.0f, 0);
		m_MaxInstances = static_cast<int>(fInst);
		std::snprintf(limits, sizeof(limits), " %.2f s", m_CooldownSeconds);
		slider(c2Y, SoundTr("card.cooldown", "Cooldown") + limits, "se.prop.cd", m_CooldownSeconds, 0.0f, 1.0f, 1);

		const std::vector<std::string> stealOptions = {
			SoundTr("steal.oldest", "Steal oldest"),
			SoundTr("steal.quiet", "Steal quietest"),
			SoundTr("steal.reject", "Reject new")
		};
		choice("se.prop.steal", SoundTr("card.steal_policy", "Voice stealing"), stealOptions, m_StealPolicyIndex, c2Y);

		curY += c2H + 8.0f;

		// 3. 3D Spatialization & Attenuation
		const Wui::WuiRect c3Rect { rect.X + padX, curY, cardW, c3H };
		Wui::BarSurface(ctx, c3Rect, theme.ContentBg, theme.Border);

		float c3Y = cardTitle(c3Rect, SoundTr("card.spatial", "Spatialization and attenuation"));

		const std::vector<std::string> spatialOptions = {
			SoundTr("spatial.pan2d", "2D pan"),
			SoundTr("spatial.spatial3d", "3D world"),
			SoundTr("spatial.center", "Centered")
		};
		choice("se.prop.spatial", SoundTr("spatial.mode_label", "Spatial mode"), spatialOptions, m_SpatialModeIndex, c3Y);
		const std::vector<std::string> attenOptions = {
			SoundTr("spatial.atten_inv_sq", "Inverse square"),
			SoundTr("spatial.atten_linear", "Linear"),
			SoundTr("spatial.atten_log", "Logarithmic")
		};
		choice("se.prop.atten", SoundTr("spatial.atten_label", "Attenuation"), attenOptions, m_AttenuationModelIndex, c3Y);
		std::snprintf(limits, sizeof(limits), " %.1f m", m_MinDist);
		slider(c3Y, SoundTr("spatial.min_dist", "Full volume") + limits, "se.prop.mind", m_MinDist, 0.1f, 15.0f, 0);
		std::snprintf(limits, sizeof(limits), " %.1f m", m_MaxDist);
		slider(c3Y, SoundTr("spatial.max_dist", "Silent at") + limits, "se.prop.maxd", m_MaxDist, 1.0f, 100.0f, 1);

		curY += c3H + 8.0f;

		// 4. Container Architecture & Slices
		const Wui::WuiRect c4Rect { rect.X + padX, curY, cardW, c4H };
		Wui::BarSurface(ctx, c4Rect, theme.ContentBg, theme.Border);

		float c4Y = cardTitle(c4Rect, SoundTr("card.container", "Container and audio slices"));

		const std::vector<std::string> containerTypes = {
			SoundTr("container.single", "Single"),
			SoundTr("container.random", "Random"),
			SoundTr("container.sequence", "Sequence"),
			SoundTr("container.switch", "Switch"),
			SoundTr("container.blend", "Blend"),
			SoundTr("container.layer", "Layer")
		};
		if (choice("se.prop.cnt_type", SoundTr("container.mode_label", "Container"), containerTypes, m_SelectedContainerType, c4Y))
		{
			if (m_Event.GetRootContainer())
				m_Event.GetRootContainer()->type = static_cast<Audio::ContainerType>(m_SelectedContainerType);
			m_Dirty = true;
		}


		const auto sliceLabel = SoundTr("container.slice", "Audio slice");
		const auto sliceOwner = m_LoadedPath + "/" + std::to_string(reinterpret_cast<uintptr_t>(root.get()))
			+ "/" + std::to_string(m_SelectedContainerType);
		const auto drawSlice = [&](const std::string& field, const Wui::WuiRect& bounds, std::string& path,
			const std::string& child, bool pending = false) {
			Editor::AssetFieldOptions options;
			options.Extensions = kSliceExtensions;
			options.Owner = sliceOwner + "/" + child;
			options.Enabled = !host.IsReadOnlyMode();
			options.AllowEngine = false;
			options.AllowClear = pending;
			options.EmptyLabel = SoundTr("container.no_sound", "(No audio assigned)");
			options.Tooltip = SoundTr("container.pick_slice_tip", "Choose an audio slice from this project.");
			return Editor::AssetReferenceField(ctx, Wui::HashId(field.c_str()), bounds, sliceLabel, path, options, host);
		};
		const auto drawChildSlice = [&](const std::string& field, const Wui::WuiRect& bounds,
			std::shared_ptr<Audio::SoundContainerNode>& child) {
			std::string path = child && !child->variations.empty() ? child->variations.front().soundAssetPath : std::string();
			if (drawSlice(field, bounds, path, field + "/" + std::to_string(reinterpret_cast<uintptr_t>(child.get()))))
			{
				if (!child)
				{
					child = std::make_shared<Audio::SoundContainerNode>();
					child->type = Audio::ContainerType::Single;
				}
				if (child->variations.empty()) child->variations.push_back({ path, 1.0f });
				else child->variations.front().soundAssetPath = path;
				m_Dirty = true;
			}
			return path;
		};
		const auto validPendingSlice = [&] {
			if (host.IsReadOnlyMode()) return false;
			auto path = m_SelectedSlicePath;
			if (!path.empty() && Editor::AssetSearch::Matches(path, kSliceExtensions)
				&& Editor::AssetSearch::Normalize(path, false))
				return true;
			m_StatusFeedback = SoundTr("container.invalid_slice", "Choose an available project audio slice first.");
			m_StatusIsError = true;
			return false;
		};

		struct SliceLayout
		{
			Wui::WuiRect Picker, Caption, Amount, Preview, Remove;
		};
		const auto previewLabel = SoundTr("container.preview_slice", "Play");
		const auto removeLabel = SoundTr("container.btn_delete", "Delete");
		const float previewW = std::ceil(ctx.MeasureTextWidth(previewLabel, theme.FontSizeTitle)) + 2.0f * pad;
		const float removeW = std::ceil(ctx.MeasureTextWidth(removeLabel, 13.0f)) + 2.0f * pad;
		const auto sliceLayout = [&](bool numeric)
		{
			SliceLayout bounds;
			const float controlY = c4Y + (stackSlices ? line : 0.0f);
			const float actionsY = controlY + (stackActions ? line : 0.0f);
			const float half = std::max(0.0f, (innerW - gap) * 0.5f);
			const float deleteW = stackActions ? half : removeW;
			const float playW = stackActions ? half : previewW;
			bounds.Remove = { right - deleteW, actionsY, deleteW, theme.ControlHeight };
			bounds.Preview = { bounds.Remove.X - gap - playW, actionsY, playW, theme.ControlHeight };
			const float dataRight = stackActions ? right : bounds.Preview.X - gap;
			const float dataLeft = stackSlices ? left : dataRight - (numeric ? 200.0f : 144.0f);
			const float dataW = std::max(0.0f, dataRight - dataLeft);
			const float captionW = numeric ? std::min(124.0f, dataW * 0.6f) : dataW;
			bounds.Caption = { dataLeft, controlY, captionW, theme.ControlHeight };
			bounds.Amount = { dataLeft + captionW + gap, controlY, std::max(0.0f, dataW - captionW - gap), theme.ControlHeight };
			bounds.Picker = { left, c4Y, stackSlices ? innerW : std::max(0.0f, dataLeft - left - gap), theme.ControlHeight };
			Wui::PanelBackground(ctx, { left, c4Y, innerW, sliceH - gap }, theme.PanelBg, theme.Radius);
			return bounds;
		};
		const auto addSlice = [&](const char* pickerId, const std::string& owner, const char* buttonId, const std::string& label)
		{
			const float buttonW = std::ceil(ctx.MeasureTextWidth(label, 13.0f)) + 2.0f * pad;
			const Wui::WuiRect picker { left, c4Y, stackActions ? innerW : std::max(0.0f, innerW - buttonW - gap), theme.ControlHeight };
			drawSlice(pickerId, picker, m_SelectedSlicePath, owner, true);
			const Wui::WuiRect add { stackActions ? left : right - buttonW, c4Y + (stackActions ? line : 0.0f),
				stackActions ? innerW : buttonW, theme.ControlHeight };
			return Wui::ActionButton(ctx, Wui::HashId(buttonId), add, label, theme, !host.IsReadOnlyMode());
		};

		// Sub-View: Random / Single / Sequence
		if (m_SelectedContainerType == 1 || m_SelectedContainerType == 0 || m_SelectedContainerType == 2)
		{
			if (m_SelectedContainerType == 1)
			{
				const Wui::WuiRect chkShuffle { left, c4Y, innerW, theme.ControlHeight };
				Wui::Checkbox(ctx, Wui::HashId("se.prop.shuffle"), chkShuffle, SoundTr("container.shuffle", "Shuffle without repeats"), m_ShuffleNoRepeat, theme);
				root->shuffleNoRepeat = m_ShuffleNoRepeat;
				c4Y += line;
			}

			auto& vars = root->variations;
			float totalWeight = 0.0f;
			for (const auto& v : vars) totalWeight += v.weight;
			if (totalWeight < 1e-4f) totalWeight = 1.0f;

			int removeIdx = -1;
			for (size_t vi = 0; vi < vars.size(); ++vi)
			{
				if (c4Y + sliceH > c4Rect.Y + c4Rect.H) break;
				const auto bounds = sliceLayout(true);

				if (drawSlice("se.v.pick." + std::to_string(vi),
					bounds.Picker,
					vars[vi].soundAssetPath, std::to_string(vi) + "/" + std::to_string(vars.size())))
					m_Dirty = true;

				float pct = (vars[vi].weight / totalWeight) * 100.0f;
				char wStr[64];
				std::snprintf(wStr, sizeof(wStr), "%s %.1f (%.0f%%)", SoundTr("container.weight", "Weight").c_str(), vars[vi].weight, pct);
				Wui::LiteralLabel(ctx, bounds.Caption, wStr, theme.TextMuted, theme.FontSizeSmall);

				const auto& wSlider = bounds.Amount;
				Wui::SliderFloat(ctx, Wui::HashId(("se.v.w." + std::to_string(vi)).c_str()), wSlider, vars[vi].weight, 0.1f, 5.0f, theme);

				const auto& btnPreview = bounds.Preview;
				if (Wui::Button(ctx, Wui::HashId(("se.v.play." + std::to_string(vi)).c_str()), btnPreview, previewLabel, theme))
				{
					StopAudition();
					auto buf = EnsureSliceBuffer(vars[vi].soundAssetPath, vi);
					m_CurrentAuditionVoice = Audio::AudioSystem::Get().GetVoicePool().AllocateVoice(
						buf, static_cast<Audio::BusId>(m_SelectedBusIndex), 1.0f, 1.0f, false);
					m_StatusFeedback = SoundTr("status.slice_preview", "Auditioning slice: ") + vars[vi].soundAssetPath;
				}

				const auto& btnDelete = bounds.Remove;
				Wui::Tooltip(ctx, btnDelete, SoundTr("container.del_slice_tip", "Remove this slice from the container."));
				if (Wui::ActionButton(ctx, Wui::HashId(("se.v.del." + std::to_string(vi)).c_str()), btnDelete, removeLabel, theme, !host.IsReadOnlyMode()))
				{
					removeIdx = static_cast<int>(vi);
				}

				c4Y += sliceH;
			}

			if (removeIdx >= 0 && removeIdx < static_cast<int>(vars.size()))
			{
				vars.erase(vars.begin() + removeIdx);
				m_Dirty = true;
			}

			// Add variation toolbar
			if (c4Y + 28.0f <= c4Rect.Y + c4Rect.H)
			{
				if (addSlice("se.add.combo", "add", "se.btn.add",
					SoundTr("container.add_selected", "+ Add selected slice"))
					&& validPendingSlice())
				{
					vars.push_back({ m_SelectedSlicePath, 1.0f });
					m_Dirty = true;
				}
			}
		}
		else if (m_SelectedContainerType == 3)
		{
			const auto paramField = field(c4Y, SoundTr("switch.param_label", "Switch parameter"));
			Wui::TextField(ctx, Wui::HashId("se.switch.param"), paramField, root->switchParamName, theme);

			std::string removeBranch;
			int bIdx = 0;
			for (auto& [bName, bNode] : root->switchBranches)
			{
				if (c4Y + sliceH > c4Rect.Y + c4Rect.H) break;
				const auto bounds = sliceLayout(false);

				std::string branchLabel = SoundTr("switch.branch_prefix", "Branch") + " [" + bName + "]:";
				Wui::LiteralLabel(ctx, bounds.Caption, branchLabel, theme.Accent, theme.FontSizeSmall);

				const auto p = drawChildSlice("se.sw.pick." + bName,
					bounds.Picker, bNode);

				const auto& btnPreview = bounds.Preview;
				if (Wui::Button(ctx, Wui::HashId(("se.sw.play." + std::to_string(bIdx)).c_str()), btnPreview, previewLabel, theme))
				{
					if (!p.empty())
					{
						StopAudition();
						auto buf = EnsureSliceBuffer(p, bIdx);
						m_CurrentAuditionVoice = Audio::AudioSystem::Get().GetVoicePool().AllocateVoice(
							buf, static_cast<Audio::BusId>(m_SelectedBusIndex), 1.0f, 1.0f, false);
						m_StatusFeedback = SoundTr("status.slice_preview", "Auditioning slice: ") + p;
					}
				}

				const auto& btnDel = bounds.Remove;
				Wui::Tooltip(ctx, btnDel, SoundTr("container.del_slice_tip", "Remove this slice from the container."));
				if (Wui::ActionButton(ctx, Wui::HashId(("se.sw.del." + std::to_string(bIdx)).c_str()), btnDel, removeLabel, theme, !host.IsReadOnlyMode()))
				{
					removeBranch = bName;
				}

				c4Y += sliceH;
				bIdx++;
			}

			if (!removeBranch.empty())
			{
				root->switchBranches.erase(removeBranch);
				m_Dirty = true;
			}

			if (c4Y + 28.0f <= c4Rect.Y + c4Rect.H)
			{
				const auto branchField = field(c4Y, SoundTr("switch.new_name", "New branch"));
				Wui::TextField(ctx, Wui::HashId("se.sw.new_name"), branchField, m_NewBranchName, theme);

				if (addSlice("se.sw.new_combo", "new-branch/" + m_NewBranchName, "se.sw.btn_add",
					SoundTr("switch.add_branch", "+ Add branch")))
				{
					if (!m_NewBranchName.empty() && validPendingSlice())
					{
						auto sub = std::make_shared<Audio::SoundContainerNode>();
						sub->type = Audio::ContainerType::Single;
						sub->variations.push_back({ m_SelectedSlicePath, 1.0f });
						root->switchBranches[m_NewBranchName] = sub;
						m_Dirty = true;
					}
				}
			}
		}
		else if (m_SelectedContainerType == 4)
		{
			const auto paramField = field(c4Y, SoundTr("blend.param_label", "Blend parameter"));
			Wui::TextField(ctx, Wui::HashId("se.blend.param"), paramField, root->blendParamName, theme);

			int removePtIdx = -1;
			for (size_t pi = 0; pi < root->blendPoints.size(); ++pi)
			{
				if (c4Y + sliceH > c4Rect.Y + c4Rect.H) break;
				const auto bounds = sliceLayout(false);

				char thStr[48];
				std::snprintf(thStr, sizeof(thStr), "%s: %.1f", SoundTr("blend.threshold", "Threshold").c_str(), root->blendPoints[pi].first);
				Wui::LiteralLabel(ctx, bounds.Caption, thStr, theme.Accent, theme.FontSizeSmall);

				const auto p = drawChildSlice("se.bl.pick." + std::to_string(pi),
					bounds.Picker, root->blendPoints[pi].second);

				const auto& btnPreview = bounds.Preview;
				if (Wui::Button(ctx, Wui::HashId(("se.bl.play." + std::to_string(pi)).c_str()), btnPreview, previewLabel, theme))
				{
					if (!p.empty())
					{
						StopAudition();
						auto buf = EnsureSliceBuffer(p, pi);
						m_CurrentAuditionVoice = Audio::AudioSystem::Get().GetVoicePool().AllocateVoice(
							buf, static_cast<Audio::BusId>(m_SelectedBusIndex), 1.0f, 1.0f, false);
						m_StatusFeedback = SoundTr("status.slice_preview", "Auditioning slice: ") + p;
					}
				}

				const auto& btnDel = bounds.Remove;
				Wui::Tooltip(ctx, btnDel, SoundTr("container.del_slice_tip", "Remove this slice from the container."));
				if (Wui::ActionButton(ctx, Wui::HashId(("se.bl.del." + std::to_string(pi)).c_str()), btnDel, removeLabel, theme, !host.IsReadOnlyMode()))
				{
					removePtIdx = static_cast<int>(pi);
				}

				c4Y += sliceH;
			}

			if (removePtIdx >= 0 && removePtIdx < static_cast<int>(root->blendPoints.size()))
			{
				root->blendPoints.erase(root->blendPoints.begin() + removePtIdx);
				m_Dirty = true;
			}

			if (c4Y + 28.0f <= c4Rect.Y + c4Rect.H)
			{
				char thEditStr[48];
				std::snprintf(thEditStr, sizeof(thEditStr), "%s: %.1f", SoundTr("blend.threshold", "Threshold").c_str(), m_NewBlendThreshold);
				const auto sTh = field(c4Y, thEditStr);
				Wui::SliderFloat(ctx, Wui::HashId("se.bl.new_th"), sTh, m_NewBlendThreshold, 0.0f, 8000.0f, theme);

				if (addSlice("se.bl.new_combo", "new-blend", "se.bl.btn_add",
					SoundTr("blend.add_point", "+ Add blend point")))
				{
					if (validPendingSlice())
					{
						auto sub = std::make_shared<Audio::SoundContainerNode>();
						sub->type = Audio::ContainerType::Single;
						sub->variations.push_back({ m_SelectedSlicePath, 1.0f });
						root->blendPoints.push_back({ m_NewBlendThreshold, sub });
						std::sort(root->blendPoints.begin(), root->blendPoints.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
						m_Dirty = true;
					}
				}
			}
		}
		else if (m_SelectedContainerType == 5)
		{
			Wui::LiteralLabel(ctx, { left, c4Y, innerW, theme.ControlHeight }, SoundTr("layer.header", "All child tracks play together."), theme.TextMuted, theme.FontSizeSmall);
			c4Y += line;

			int removeLayerIdx = -1;
			for (size_t li = 0; li < root->layerChildren.size(); ++li)
			{
				if (c4Y + sliceH > c4Rect.Y + c4Rect.H) break;
				const auto bounds = sliceLayout(true);

				char lNum[48];
				std::snprintf(lNum, sizeof(lNum), "%s #%d", SoundTr("layer.layer_prefix", "Layer").c_str(), static_cast<int>(li + 1));


				const auto p = drawChildSlice("se.lay.pick." + std::to_string(li),
					bounds.Picker, root->layerChildren[li].second);

				char volStr[48];
				std::snprintf(volStr, sizeof(volStr), "%s %.2f", SoundTr("layer.volume", "Volume").c_str(), root->layerChildren[li].first);
				Wui::LiteralLabel(ctx, bounds.Caption, std::string(lNum) + " " + volStr, theme.TextMuted, theme.FontSizeSmall);

				const auto& sVol = bounds.Amount;
				Wui::SliderFloat(ctx, Wui::HashId(("se.lay.v." + std::to_string(li)).c_str()), sVol, root->layerChildren[li].first, 0.0f, 2.0f, theme);

				const auto& btnPreview = bounds.Preview;
				if (Wui::Button(ctx, Wui::HashId(("se.lay.play." + std::to_string(li)).c_str()), btnPreview, previewLabel, theme))
				{
					if (!p.empty())
					{
						StopAudition();
						auto buf = EnsureSliceBuffer(p, li);
						m_CurrentAuditionVoice = Audio::AudioSystem::Get().GetVoicePool().AllocateVoice(
							buf, static_cast<Audio::BusId>(m_SelectedBusIndex), root->layerChildren[li].first, 1.0f, false);
						m_StatusFeedback = SoundTr("status.slice_preview", "Auditioning slice: ") + p;
					}
				}

				const auto& btnDel = bounds.Remove;
				Wui::Tooltip(ctx, btnDel, SoundTr("container.del_slice_tip", "Remove this slice from the container."));
				if (Wui::ActionButton(ctx, Wui::HashId(("se.lay.del." + std::to_string(li)).c_str()), btnDel, removeLabel, theme, !host.IsReadOnlyMode()))
				{
					removeLayerIdx = static_cast<int>(li);
				}

				c4Y += sliceH;
			}

			if (removeLayerIdx >= 0 && removeLayerIdx < static_cast<int>(root->layerChildren.size()))
			{
				root->layerChildren.erase(root->layerChildren.begin() + removeLayerIdx);
				m_Dirty = true;
			}

			if (c4Y + 28.0f <= c4Rect.Y + c4Rect.H)
			{
				if (addSlice("se.lay.new_combo", "new-layer", "se.lay.btn_add",
					SoundTr("layer.add_layer", "+ Add layer")))
				{
					if (validPendingSlice())
					{
						auto sub = std::make_shared<Audio::SoundContainerNode>();
						sub->type = Audio::ContainerType::Single;
						sub->variations.push_back({ m_SelectedSlicePath, 1.0f });
						root->layerChildren.push_back({ 1.0f, sub });
						m_Dirty = true;
					}
				}
			}
		}
		Wui::EndScrollArea(ctx);
		if (contentH > rect.H)
			Wui::ScrollBar(ctx, Wui::HashId("se.visual.bar"), { rect.X + rect.W - 12.0f, rect.Y, 12.0f, rect.H },
				contentH, rect.H, m_VisualScrollY, theme);
	}

	void SoundEventEditorPanel::RenderCodeView(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host)
	{
		(void)host;
		const float gap = theme.PadSmall;
		const float pad = theme.Pad;
		const auto apply = SoundTr("code.apply", "Apply (Ctrl+Enter)");
		const auto revert = SoundTr("code.revert", "Regenerate from inspector");
		const float width = std::max(0.0f, rect.W - 2.0f * pad);
		const float applyWidth = std::ceil(ctx.MeasureTextWidth(apply, theme.FontSizeTitle)) + 2.0f * pad;
		const float revertWidth = std::ceil(ctx.MeasureTextWidth(revert, theme.FontSizeTitle)) + 2.0f * pad;
		const bool stackButtons = width < applyWidth + gap + revertWidth;
		const bool stackStatus = width < applyWidth + gap + revertWidth + pad + 128.0f;
		const float row = theme.ControlHeight + gap;
		const float subBarH = gap + row * (1 + int(stackButtons) + int(stackStatus));
		const Wui::WuiRect subBar { rect.X, rect.Y, rect.W, subBarH };
		Wui::BarSurface(ctx, subBar, theme.PanelHeader, theme.Border);
		const Wui::WuiRect btnApply { rect.X + pad, rect.Y + gap, stackButtons ? width : applyWidth, theme.ControlHeight };
		const Wui::WuiRect btnRevert { stackButtons ? btnApply.X : btnApply.X + applyWidth + gap,
			stackButtons ? btnApply.Y + row : btnApply.Y, stackButtons ? width : revertWidth, theme.ControlHeight };
		if (Wui::ButtonEx(ctx, Wui::HashId("se.code.apply"), btnApply, apply, theme, true, true,
				SoundTr("code.apply_tip", "Validate YAML and reload the event (Ctrl+Enter)")))
			ApplyCodeToEvent();
		if (Wui::ButtonEx(ctx, Wui::HashId("se.code.revert"), btnRevert, revert, theme, true, false,
				SoundTr("code.revert_tip", "Discard source edits and regenerate YAML from the inspector")))
			SyncCodeFromEvent();
		const float statusX = stackStatus ? btnApply.X : btnRevert.X + btnRevert.W + pad;
		Wui::LiteralLabel(ctx, { statusX, rect.Y + subBarH - row, rect.X + rect.W - pad - statusX, theme.ControlHeight },
			m_CodeStatusFeedback.empty() ? SoundTr("code.status_synced", "YAML is in sync with the inspector") : m_CodeStatusFeedback,
			m_CodeStatusFeedback.empty() ? theme.TextMuted : m_CodeStatusIsError ? theme.Danger : theme.Accent, theme.FontSizeSmall);
		if (rect.H <= subBarH)
			return;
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
