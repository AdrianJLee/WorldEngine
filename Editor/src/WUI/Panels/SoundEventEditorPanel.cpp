#include "wldpch.h"
#include "WUI/Common/EditorViewState.h"
#include <glm/vec2.hpp>
#include "WUI/Panels/SoundEventEditorPanel.h"
#include "WUI/Common/AssetReferenceField.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "World/Audio/AudioSystem.h"
#include "World/Audio/AudioTypes.h"
#include "World/Utils/Paths.h"
#include "World/Core/KeyCodes.h"
#include "World/Core/Application.h"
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

	bool SoundEventEditorPanel::HandleDocumentHistory(bool redo)
	{
		if (m_ReadOnly) return false;
		Capture();
		auto it = m_Documents.find(m_LoadedPath);
		if (it != m_Documents.end() && it->second.Step(redo)) Activate(it->first);
		return true;
	}

	bool SoundEventEditorPanel::OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt)
	{
		if (m_ReadOnly || Wui::WuiTextFocus::Get().BlocksShortcuts()) return false;
		bool redo = false;
		if (WorkbenchDraft::HistoryKey(keyCode, ctrl, shift, alt, redo))
			return HandleDocumentHistory(redo);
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
		const auto key = WorkbenchDraft::Normalize(path, ".wsound");
		if (!key.empty() && key == m_LoadedPath) return;
		auto it = m_Documents.find(key);
		if (it == m_Documents.end())
		{
			std::string source;
			Audio::SoundEvent parsed;
			if (key.empty() || !AssetDraftIO::Read(WorkbenchDraft::Physical(key), source)
				|| !parsed.DeserializeYaml(source))
			{
				m_StatusFeedback = WorkbenchDraft::Text("Cannot load sound event: ", "无法加载声效事件：") + path;
				m_StatusIsError = true;
				return;
			}
			m_Documents[key].Open(source, source);
		}
		Capture();
		Activate(key);
	}

	void SoundEventEditorPanel::ReadInspector()
	{
		m_EventIdBuffer = m_Event.GetId();

		if (!m_Event.GetRootContainer())
		{
			m_Event.GetRootContainer() = std::make_shared<Audio::SoundContainerNode>();
			m_Event.GetRootContainer()->type = Audio::ContainerType::Random;
		}

		m_SelectedBusIndex = static_cast<int>(m_Event.GetBusId());
		if (m_Event.GetBusId() > Audio::kBusAmbience) m_SelectedBusIndex = 6;

		m_MinDist = m_Event.GetSpatial().minDistance;
		m_MaxDist = m_Event.GetSpatial().maxDistance;
		m_AttenuationModelIndex = static_cast<int>(m_Event.GetSpatial().model);
		if (m_AttenuationModelIndex < 0 || m_AttenuationModelIndex >= 4) m_AttenuationModelIndex = 0;

		m_MaxInstances = static_cast<int>(m_Event.GetMaxInstances());
		m_CooldownSeconds = m_Event.GetCooldownSeconds();
		m_StealPolicyIndex = static_cast<int>(m_Event.GetStealPolicy());
		if (m_StealPolicyIndex < 0 || m_StealPolicyIndex >= 4) m_StealPolicyIndex = 0;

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

		m_VisualState = m_Event.SerializeYaml();
	}

	void SoundEventEditorPanel::WriteInspector()
	{
		if (m_EventIdBuffer != m_Event.GetId())
		{
			m_Event.SetId(m_EventIdBuffer);
		}

		if (m_SelectedBusIndex < 6) m_Event.SetBusId(static_cast<Audio::BusId>(m_SelectedBusIndex));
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

	}

	void SoundEventEditorPanel::Activate(const std::string& key)
	{
		StopAudition();
		m_AuditionSource.clear();
		const bool switched = m_LoadedPath != key;
		auto old = m_Documents.find(m_LoadedPath);
		if (switched && old != m_Documents.end())
		{
			old->second.View = m_ViewMode;
			old->second.Buffer = std::move(m_CodeBuffer);
		}
		m_LoadedPath = key;
		auto& doc = m_Documents.at(key);
		if (switched)
		{
			m_ViewMode = doc.View;
			m_SelectedViewModeIndex = static_cast<int>(m_ViewMode);
			m_CodeBuffer = std::move(doc.Buffer);
		}
		if (m_CodeBuffer.Text() != doc.Current || !m_CodeBuffer.LineCount()) m_CodeBuffer.SetText(doc.Current);
		m_CodeStatusIsError = !m_Event.DeserializeYaml(doc.Current);
		if (m_CodeStatusIsError)
		{
			// Invalid text remains editable, even across a switch or a recovery.
			if (!m_Event.DeserializeYaml(doc.Inspector) && !m_Event.DeserializeYaml(doc.Saved))
				m_Event = Audio::SoundEvent(std::filesystem::u8path(key).stem().u8string());
			m_ViewMode = SoundEventViewMode::Code;
			m_SelectedViewModeIndex = 1;
		}
		ReadInspector();
		if (!m_CodeStatusIsError) doc.Inspector = m_VisualState;
		m_Dirty = doc.Dirty();
		m_StatusIsError = m_CodeStatusIsError;
		m_CodeStatusFeedback = m_CodeStatusIsError ? SoundTr("code.status_invalid", "Invalid YAML. Check the syntax.")
			: SoundTr("code.status_synced", "YAML is in sync with the inspector");
		m_StatusFeedback = m_StatusIsError ? m_CodeStatusFeedback : SoundTr("status.loaded", "Loaded sound event: ") + key;
	}

	void SoundEventEditorPanel::Capture(bool dragging)
	{
		auto it = m_Documents.find(m_LoadedPath);
		if (it == m_Documents.end()) return;
		auto& doc = it->second;
		if (m_ViewMode == SoundEventViewMode::Code)
		{
			if (doc.Current != m_CodeBuffer.Text())
			{
				doc.Record(m_CodeBuffer.Text());
				// A simultaneously visible inspector can only edit a projection
				// of the current YAML. Keep invalid source as the active draft.
				Audio::SoundEvent parsed;
				m_CodeStatusIsError = !parsed.DeserializeYaml(doc.Current);
				if (!m_CodeStatusIsError)
				{
					m_Event = std::move(parsed);
					ReadInspector();
					doc.Inspector = m_VisualState;
				}
			}
		}
		else
		{
			WriteInspector();
			auto next = m_Event.SerializeYaml();
			if (next != m_VisualState)
			{
				m_VisualState = next;
				doc.Inspector = next;
				doc.Record(std::move(next), dragging);
				m_CodeBuffer.ReplaceAll(doc.Current);
			}
			if (!dragging) doc.Dragging = false;
		}
		m_Dirty = doc.Dirty();
	}

	bool SoundEventEditorPanel::SaveDocument(const std::string& key, std::string& error)
	{
		const auto it = m_Documents.find(key);
		if (it == m_Documents.end()) return false;
		Audio::SoundEvent validated;
		if (!validated.DeserializeYaml(it->second.Current))
		{
			error = SoundTr("code.status_invalid", "Invalid YAML. Check the syntax.");
			if (m_LoadedPath == key)
			{
				m_CodeStatusFeedback = error;
				m_CodeStatusIsError = true;
			}
			return false;
		}
		if (!it->second.Commit(key, error)) return false;
		// The runtime owns a separately parsed container. Later visual edits cannot mutate it.
		Audio::AudioSystem::Get().RegisterSoundEvent(validated);
		if (key == m_LoadedPath)
		{
			if (m_ViewMode == SoundEventViewMode::Code) { ApplyCodeToEvent(); m_CodeBuffer.MarkSaved(); }
			m_Dirty = false;
		}
		RefreshAvailableFiles();
		return true;
	}

	void SoundEventEditorPanel::SaveEvent()
	{
		Capture();
		std::string error;
		m_StatusIsError = !SaveDocument(m_LoadedPath, error);
		m_StatusFeedback = m_StatusIsError ? SoundTr("status.save_failed", "Could not write file: ") + error
			: SoundTr("status.saved", "Saved sound event: ") + m_LoadedPath;
	}

	void SoundEventEditorPanel::NewEvent()
	{
		Capture();
		size_t suffix = m_AvailableSoundFiles.size();
		std::string id, key;
		std::error_code ec;
		do
		{
			id = "sound_event_" + std::to_string(++suffix);
			key = "audio/events/" + id + ".wsound";
		} while (m_Documents.count(key) || std::filesystem::exists(WorkbenchDraft::Physical(key), ec));
		Audio::SoundEvent fresh(id);
		if (!m_DefaultSlicePath.empty() && Editor::AssetSearch::Normalize(m_DefaultSlicePath, false))
			fresh.GetRootContainer()->variations.push_back({ m_DefaultSlicePath, 1.0f });
		m_Documents[key].Current = fresh.SerializeYaml();
		m_AvailableSoundFiles.push_back(key);
		Activate(key);
		m_StatusFeedback = WorkbenchDraft::Text("New event, not saved: ", "新建事件，尚未保存：") + key;
	}

	bool SoundEventEditorPanel::ApplyCodeToEvent()
	{
		Capture();
		Audio::SoundEvent parsed;
		if (!parsed.DeserializeYaml(m_CodeBuffer.Text()))
		{
			m_StatusFeedback = m_CodeStatusFeedback = SoundTr("code.status_invalid", "Invalid YAML. Check the syntax.");
			m_StatusIsError = m_CodeStatusIsError = true;
			return false;
		}
		m_Event = std::move(parsed);
		ReadInspector();
		if (auto it = m_Documents.find(m_LoadedPath); it != m_Documents.end()) it->second.Inspector = m_VisualState;
		m_CodeStatusFeedback = SoundTr("code.status_valid", "YAML validated and reloaded");
		m_StatusFeedback = SoundTr("code.status_synced", "YAML is in sync with the inspector");
		m_CodeStatusIsError = m_StatusIsError = false;
		return true;
	}

	void SoundEventEditorPanel::SyncCodeFromEvent()
	{
		m_CodeBuffer.ReplaceAll(m_Event.SerializeYaml());
		Capture();
		m_CodeStatusFeedback = SoundTr("code.status_synced", "YAML is in sync with the inspector");
		m_CodeStatusIsError = false;
	}

	void SoundEventEditorPanel::PreviewSlice(const std::string& path, float scale)
	{
		Capture();
		const auto it = m_Documents.find(m_LoadedPath);
		if (it == m_Documents.end()) return;
		if (it->second.Current != m_AuditionSource)
		{
			if (!m_AuditionEvent.DeserializeYaml(it->second.Current))
			{
				m_StatusFeedback = SoundTr("code.status_invalid", "Invalid YAML. Check the syntax.");
				m_StatusIsError = true;
				return;
			}
			m_AuditionSource = it->second.Current;
		}
		auto& audio = Audio::AudioSystem::Get();
		const auto tracks = path.empty() ? m_AuditionEvent.EvaluateTracks({}, {})
			: std::vector<Audio::EvaluatedSoundTrack>{ { path, scale, 0.0f } };
		StopAudition();
		const auto& spatial = m_AuditionEvent.GetSpatial();
		const auto listener = audio.GetListenerPosition();
		const auto volume = m_AuditionEvent.EvaluateRandomVolume();
		const auto pitch = m_AuditionEvent.EvaluateRandomPitch();
		for (const auto& track : tracks)
		{
			const auto buffer = audio.FindAudioBuffer(track.soundAssetPath);
			if (!buffer) continue;
			auto& pool = audio.GetVoicePool();
			const auto voice = pool.AllocateVoice(buffer, m_AuditionEvent.GetBusId(), volume * track.volumeScale,
				pitch, false, 128, Audio::StealPolicy::StealReject);
			if (voice == Audio::kInvalidVoiceHandle) continue;
			m_AuditionVoices.push_back(voice);
			if (auto* v = pool.FindVoice(voice))
			{
				if (spatial.mode == Audio::SpatialMode::Spatial2D)
					v->SetSpatial2DParameters(glm::vec2(listener), glm::vec2(listener), spatial.halfViewWidth,
						spatial.minDistance, spatial.maxDistance, spatial.maxPan);
				else if (spatial.mode == Audio::SpatialMode::Spatial3D)
					v->SetSpatialParameters(listener, audio.GetListenerForward(), spatial.minDistance,
						spatial.maxDistance, spatial.model, spatial.innerAngle, spatial.outerAngle, spatial.outerGain);
			}
		}
		m_StatusIsError = m_AuditionVoices.size() != tracks.size() || tracks.empty();
		if (m_StatusIsError)
			m_StatusFeedback = WorkbenchDraft::Text("Missing audio or no free preview voice.", "音频缺失或无空闲试听声部。");
		else
			m_StatusFeedback = path.empty() ? SoundTr("status.previewing", "Auditioning: ") + m_AuditionEvent.GetId()
				: SoundTr("status.slice_preview", "Auditioning slice: ") + path;
	}

	void SoundEventEditorPanel::PlayAudition()
	{
		if (m_ViewMode == SoundEventViewMode::Code && !ApplyCodeToEvent()) return;
		PreviewSlice({});
	}

	void SoundEventEditorPanel::StopAudition()
	{
		for (auto voice : m_AuditionVoices) Audio::AudioSystem::Get().StopVoice(voice, 0.02f);
		m_AuditionVoices.clear();
		m_StatusFeedback = SoundTr("status.stopped", "Audition stopped.");
		m_StatusIsError = false;
	}

	void SoundEventEditorPanel::CollectDrafts(PanelHost&, std::vector<EditorDraft>& out)
	{
		WorkbenchDraft::Collect(m_Documents, out,
			[this](const auto& key, std::string& error) { return SaveDocument(key, error); },
			[this](const auto& key) {
				m_Documents.erase(key);
				if (m_LoadedPath != key) return;
				StopAudition();
				m_LoadedPath.clear();
				m_Dirty = false;
				m_Event = Audio::SoundEvent("New_SoundEvent");
				ReadInspector();
				m_CodeBuffer.SetText(m_VisualState);
				std::error_code ec;
				if (std::filesystem::is_regular_file(WorkbenchDraft::Physical(key), ec)) LoadEvent(key);
				else m_AvailableSoundFiles.erase(std::remove(m_AvailableSoundFiles.begin(), m_AvailableSoundFiles.end(), key), m_AvailableSoundFiles.end());
			});
	}

	bool SoundEventEditorPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error)
	{
		SoundDocument doc;
		if (key.empty() || WorkbenchDraft::Normalize(key, ".wsound") != key || !doc.Restore(bytes, error)) return false;
		auto it = m_Documents.find(key);
		if (it != m_Documents.end() && it->second.Dirty()) return false;
		m_Documents[key] = std::move(doc);
		Activate(key);
		return true;
	}

	void SoundEventEditorPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_ReadOnly = host.IsReadOnlyMode();
		if (m_CodeStatusIsError && m_ViewMode != SoundEventViewMode::Code)
		{
			m_ViewMode = SoundEventViewMode::Code;
			m_SelectedViewModeIndex = static_cast<int>(m_ViewMode);
		}
		m_PanelTitle = SoundTr("title", "Sound Event Editor");
		const Wui::WuiTheme& theme = host.Theme();
		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		if ((ctx.PanelId().empty() || ctx.PanelId() == Id()) && !s_PendingOpenPath.empty())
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
				for (const auto& [key, doc] : m_Documents)
					if (doc.Dirty() && std::find(m_AvailableSoundFiles.begin(), m_AvailableSoundFiles.end(), key) == m_AvailableSoundFiles.end())
						m_AvailableSoundFiles.push_back(key);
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
		ctx.SetEditBinding(Wui::HashId(m_LoadedPath.c_str()), 0);
		if (showEditor && mainRect.H > 0.0f)
		{
			if (m_LoadedPath.empty())
			{
				if (Wui::ButtonEx(ctx, Wui::HashId("se.empty.new"), { mainRect.X, mainRect.Y, mainRect.W, theme.ControlHeight },
					SoundTr("sidebar.new_event", "+ New event"), theme, !m_ReadOnly, false, {})) NewEvent();
			}
			else if (m_ViewMode == SoundEventViewMode::Code)
				RenderCodeView(ctx, mainRect, theme, host);
			else
				RenderVisualInspector(ctx, mainRect, theme, host);
		}
		Capture(ctx.Input().MouseDown[0]);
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
				theme, !host.IsReadOnlyMode() && !m_LoadedPath.empty(), true, SoundTr("top.save_tip", "Save the sound event (Ctrl+S)")))
			SaveEvent();
		if (Wui::ButtonEx(ctx, Wui::HashId("se.top.stop"), layout.StopRect, layout.Stop, theme, true, false,
				SoundTr("top.stop_tip", "Stop the current audition")))
			StopAudition();
		if (Wui::ButtonEx(ctx, Wui::HashId("se.top.play"), layout.PlayRect, layout.Play, theme, true, false,
				SoundTr("top.play_tip", "Audition with the current volume, pitch and spatial settings")))
			PlayAudition();

		int oldMode = m_SelectedViewModeIndex;
		if (!m_LoadedPath.empty() && Wui::Segmented(ctx, Wui::HashId("se.top.mode_seg"), layout.ModeRect, layout.Modes, m_SelectedViewModeIndex, theme))
		{
			if (m_SelectedViewModeIndex != oldMode)
			{
				if (m_ViewMode == SoundEventViewMode::Code && !ApplyCodeToEvent())
				{
					m_SelectedViewModeIndex = oldMode;
					return;
				}
				Capture();
				m_ViewMode = static_cast<SoundEventViewMode>(m_SelectedViewModeIndex);
				if (m_ViewMode == SoundEventViewMode::Code)
				{
					const auto it = m_Documents.find(m_LoadedPath);
					if (it != m_Documents.end() && m_CodeBuffer.Text() != it->second.Current)
						m_CodeBuffer.SetText(it->second.Current);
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
				host.OpenSoundEventEditor(path);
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
		if (Wui::ButtonEx(ctx, Wui::HashId("se.side.new"), btnNew, SoundTr("sidebar.new_event", "+ New event"), theme, !m_ReadOnly, false, {}))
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
			Wui::SliderFloat(ctx, Wui::HashId(firstId), { bounds.X, bounds.Y, half, bounds.H }, first, low, std::clamp(second, low, high), theme);
			Wui::SliderFloat(ctx, Wui::HashId(secondId), { bounds.X + half + gap, bounds.Y, half, bounds.H }, second, std::clamp(first, low, high), high, theme);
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
		std::vector<std::string> busOptions = {
			SoundTr("bus.master", "Master"),
			SoundTr("bus.music", "Music"),
			SoundTr("bus.sfx", "SFX"),
			SoundTr("bus.voice", "Voice"),
			SoundTr("bus.ui", "UI"),
			SoundTr("bus.ambience", "Ambience")
		};
		if (m_Event.GetBusId() > Audio::kBusAmbience)
			busOptions.push_back("#" + std::to_string(m_Event.GetBusId()));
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
			WorkbenchDraft::Text("Lowest priority", "最低优先级"),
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
			SoundTr("spatial.atten_linear", "Linear"),
			SoundTr("spatial.atten_log", "Logarithmic"),
			SoundTr("spatial.atten_inv_sq", "Inverse square"),
			WorkbenchDraft::Text("Custom curve", "自定义曲线")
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
					PreviewSlice(vars[vi].soundAssetPath);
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
						PreviewSlice(p);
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
						PreviewSlice(p);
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
						PreviewSlice(p, root->layerChildren[li].first);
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
		options.ReadOnly = host.IsReadOnlyMode();
		options.GetClipboard = [](std::string& text) {
			if (!Application::HasInstance()) return false;
			text = Application::Get().GetWindow().GetClipboardText();
			return true;
		};
		options.SetClipboard = [](std::string_view text) {
			if (!Application::HasInstance()) return false;
			Application::Get().GetWindow().SetClipboardText(std::string(text));
			return true;
		};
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
		const auto result = Wui::CodeEditor(ctx, editorStateId, codeBox, m_CodeBuffer, options);
		if (result.Changed)
		{
			Capture();
			m_CodeStatusFeedback = m_CodeStatusIsError ? SoundTr("code.status_invalid", "Invalid YAML. Check the syntax.")
				: WorkbenchDraft::Text("Changed — validate before auditioning.", "已修改，试听前将先校验。");
		}
		if (result.SaveRequested && !host.IsReadOnlyMode()) SaveEvent();
		if (ctx.Focus() == editorStateId && ctx.Input().Ctrl && ctx.WasKeyPressed(KeyCodes::Enter))
			ApplyCodeToEvent();
	}
}

namespace World
{
	void SoundEventEditorPanel::BindDocumentView(EditorViewState& view)
	{
		view.Text(m_CodeBuffer);
		view.Copy(m_ViewMode, m_SelectedViewModeIndex, m_SidebarWidth, m_VisualScrollY, m_SearchFilter,
			m_SelectedSlicePath, m_DefaultSlicePath, m_NewBranchName, m_NewBlendThreshold);
	}
}
