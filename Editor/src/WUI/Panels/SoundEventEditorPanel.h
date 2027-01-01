#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/SoundEventEditorPanel_Drafts.h"
#include "World/Audio/SoundEvent.h"
#include "World/Audio/AudioTypes.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/WuiTextBuffer.h"

#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	enum class SoundEventViewMode : uint8_t
	{
		Visual = 0,
		Code = 1
	};

	class SoundEventEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		const char* Id() const override { return "sound_event_editor"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		bool CanDocumentHistory(bool redo) const override
		{
			if (m_ReadOnly) return false;
			auto it = m_Documents.find(m_LoadedPath);
			return it != m_Documents.end() && !(redo ? it->second.Redo : it->second.Undo).empty();
		}
		bool HandleDocumentHistory(bool redo) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		static void RequestOpenEvent(const std::string& path);
		void LoadEvent(const std::string& path);
		void SaveEvent();
		void NewEvent();

		const std::string& GetLoadedPath() const noexcept { return m_LoadedPath; }
		const Audio::SoundEvent& GetEvent() const noexcept { return m_Event; }

	private:
		void RefreshAvailableFiles();
		void ReadInspector();
		void WriteInspector();
		void Capture(bool dragging = false);
		void Activate(const std::string& key);
		bool SaveDocument(const std::string& key, std::string& error);
		void PreviewSlice(const std::string& path, float scale = 1.0f);
		struct SoundDocument : WorkbenchDraft::Document
		{
			std::string Inspector;
			Wui::WuiTextBuffer Buffer;
			SoundEventViewMode View = SoundEventViewMode::Visual;
			std::string Snapshot() const { return AssetDraftIO::Pack({ Document::Snapshot(), Inspector }); }
			bool Restore(const std::string& data, std::string& error)
			{
				std::string content;
				return AssetDraftIO::Unpack(data, { &content, &Inspector }) && Document::Restore(content, error);
			}
		};
		std::map<std::string, SoundDocument> m_Documents;
		bool m_ReadOnly = false;
		std::string m_VisualState;
		std::string m_AuditionSource;
		Audio::SoundEvent m_AuditionEvent;
		void PlayAudition();
		void StopAudition();
		bool ApplyCodeToEvent();
		void SyncCodeFromEvent();

		void RenderSidebar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderTopBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderVisualInspector(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host);
		void RenderCodeView(Wui::WuiContext& ctx, const Wui::WuiRect& rect, const Wui::WuiTheme& theme, PanelHost& host);

		static std::string s_PendingOpenPath;
		std::string m_LoadedPath;
		Audio::SoundEvent m_Event;
		std::string m_StatusFeedback;
		bool m_StatusIsError { false };
		bool m_Dirty { false };

		// View Mode (Visual vs YAML Code)
		SoundEventViewMode m_ViewMode { SoundEventViewMode::Visual };
		int m_SelectedViewModeIndex { 0 };

		// Sidebar & Layout
		float m_SidebarWidth { 230.0f };
		float m_VisualScrollY = 0.0f;
		std::string m_SearchFilter;
		std::vector<std::string> m_AvailableSoundFiles;

		// Code Editor
		Wui::WuiTextBuffer m_CodeBuffer;
		Wui::WuiCodeEditorOptions m_CodeOptions;
		std::string m_CodeStatusFeedback;
		bool m_CodeStatusIsError { false };
		bool m_CodeInitialized { false };

		uint64_t m_AudioIndexGeneration = 0;
		std::string m_SelectedSlicePath;
		std::string m_DefaultSlicePath;
		bool m_InitialScanDone { false };

		// Temporary input buffers for dynamic containers
		std::string m_EventIdBuffer;
		std::string m_NewBranchName { "Default" };
		float m_NewBlendThreshold { 1000.0f };

		// Visual Properties State
		int m_SelectedBusIndex { 2 }; // Default SFX
		float m_MinPitchSemi { -1.5f };
		float m_MaxPitchSemi { 1.5f };
		float m_MinVolume { 0.85f };
		float m_MaxVolume { 1.0f };
		float m_MinDist { 1.0f };
		float m_MaxDist { 25.0f };
		bool m_Is3D { true };
		int m_AttenuationModelIndex { 0 }; // Audio::AttenuationModel

		int m_SelectedContainerType { 1 }; // 0: Single, 1: Random, 2: Sequence, 3: Switch, 4: Blend, 5: Layer
		bool m_ShuffleNoRepeat { true };
		int m_MaxInstances { 8 };
		float m_CooldownSeconds { 0.05f };
		int m_StealPolicyIndex { 0 }; // Audio::StealPolicy
		int m_SpatialModeIndex { 1 }; // 0: 2D Pan, 1: 3D Spatial, 2: None

		std::vector<Audio::VoiceHandle> m_AuditionVoices;
		std::string m_PanelTitle { "声效事件编辑器" };
	};
}
