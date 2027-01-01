#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/SoundEventEditorPanel_Drafts.h"
#include "World/Animation/Sequencer.h"

#include <chrono>
#include <string>
#include <vector>

namespace World
{
	class SequencerPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		SequencerPanel();
		~SequencerPanel() override;

		const char* Id() const override { return "sequencer_panel"; }
		const char* Title() const override;

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		bool CanDocumentHistory(bool redo) const override
		{
			if (m_HostReadOnly) return false;
			auto it = m_Documents.find(m_Key);
			return it != m_Documents.end() && !(redo ? it->second.Redo : it->second.Undo).empty();
		}
		bool HandleDocumentHistory(bool redo) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		static void RequestOpenAsset(const std::string& path);
		void LoadAsset(const std::string& path);
		void SaveAsset();
		void NewSequence(PanelHost& host);
		void OpenSequencePicker(PanelHost& host);

		bool IsAutoKeyEnabled() const noexcept { return m_AutoKey; }
		void SetAutoKeyEnabled(bool enabled) noexcept { m_AutoKey = enabled; }
		bool IsEditorControlYielded() const noexcept { return m_YieldedToComponents; }
		void SetEditorControlYielded(bool yielded) noexcept
		{
			m_YieldedToComponents = yielded;
			if (yielded)
			{
				m_Playing = false;
				m_HasPlayTick = false;
			}
		}
		bool HasLoadedSequence() const noexcept { return !m_LoadedPath.empty() || m_Sequence.TotalTrackCount() > 0; }
		bool ShouldControlEditScene() const noexcept { return HasLoadedSequence() && !m_YieldedToComponents; }
		float GetCurrentTime() const noexcept { return m_CurrentTime; }
		void SetCurrentTime(float time, PanelHost* host = nullptr);

		struct PosedBoneCapture
		{
			std::string BoneName;
			glm::vec3 LocalTranslation { 0.0f };
			glm::quat LocalRotation { 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 LocalScale { 1.0f };
		};

		bool RecordTransformKeyForEntity(Entity entity, PanelHost* host = nullptr);
		bool RecordPoseKeyForEntity(Entity entity, float timeOpt = -1.0f, PanelHost* host = nullptr,
			const std::vector<PosedBoneCapture>* posedBones = nullptr);
		static SequencerPanel* GetActiveInstance() noexcept { return s_ActiveInstance; }
		static bool RecordEntityPoseKeyframe(Scene& scene, entt::entity entityHandle, float timeOpt = -1.0f,
			PanelHost* host = nullptr, const std::vector<PosedBoneCapture>* posedBones = nullptr);
		void SelectTrackForEntity(const std::string& entityName);
		std::string GetSelectedTrackEntityName() const;

		const std::string& GetLoadedPath() const noexcept { return m_LoadedPath; }
		const SequenceAssetData& GetSequence() const noexcept { return m_Sequence; }
		bool IsDirty() const noexcept { return m_Dirty; }

	private:
		enum class TrackKind : uint8_t
		{
			None = 0,
			Transform,
			Morph,
			ClipSpan,
			Camera,
			Light,
			Event,
			BonePose
		};

		enum class ClipDragMode : uint8_t
		{
			None = 0,
			Move,
			ResizeStart,
			ResizeEnd
		};

		void BindToSceneEntity(PanelHost& host, bool useSaved = false);
		void SpawnPlayerInScene(PanelHost& host, bool useSaved = false);
		bool PrepareApplication(bool useSaved, SequenceAssetData& saved);
		void EvaluateScene(PanelHost& host, float prevTime, float currTime, bool isPlaying);

		void AddTransformTrack(const std::string& entityName, PanelHost& host);
		void AddMorphTrack(const std::string& entityName, uint32_t slot);
		void AddClipSpan(const std::string& entityName, const std::string& clipPath, float start, float end);
		void AddCameraTrack(const std::string& entityName, float fov);
		void AddLightTrack(const std::string& entityName, float intensity, const glm::vec3& color);
		void AddEventCue(float time, const std::string& name, const std::string& payload);

		void EnsureValidSelection();
		void SyncTrackSelectionToScene(PanelHost& host, const std::string& targetName);
		void ResetViewRange();
		void SetStatus(const std::string& message, bool isError, bool isSuccess);
		bool DeleteSelectedKeyOrItem(bool allowDeleteWholeTrack);
		void SortKeysAndFollowSelection(TrackKind kind, size_t trackIndex, size_t& keyIndex);
		void OpenEditPopover(Wui::WuiContext& ctx, const glm::vec2& position, TrackKind kind, size_t trackIndex, size_t keyIndex);

		struct LevelSequenceEntry
		{
			Entity SourceEntity;
			std::string EntityName;
			std::string LogicalPath;
			std::string DisplayName;
			bool Playing = false;
		};

		std::vector<LevelSequenceEntry> CollectLevelSequences(const Ref<Scene>& scene) const;
		void ReclaimEditControl(PanelHost* host);

		void DrawLevelSequencePopover(Wui::WuiContext& ctx, const Wui::WuiRect& anchorRect, PanelHost& host, const Wui::WuiTheme& theme);
		void DrawAddTrackPopover(Wui::WuiContext& ctx, const Wui::WuiRect& anchorRect, PanelHost& host, const Wui::WuiTheme& theme);
		void DrawSettingsPopover(Wui::WuiContext& ctx, const Wui::WuiRect& anchorRect, const Wui::WuiTheme& theme);
		void DrawMorePopover(Wui::WuiContext& ctx, const Wui::WuiRect& anchorRect, PanelHost& host, const Wui::WuiTheme& theme);
		void DrawEditPopover(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme);
		void DrawTimelineContextMenu(Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiTheme& theme);

		mutable std::string m_CachedTitle;

		static SequencerPanel* s_ActiveInstance;
		static std::string s_PendingOpenPath;
		struct SequenceDocument : WorkbenchDraft::Document
		{
			float Time = 0.0f, Start = 0.0f, End = 0.0f, Scroll = 0.0f;
			TrackKind Kind = TrackKind::None;
			size_t Track = 0, Keyframe = 0;
		};
		std::map<std::string, SequenceDocument> m_Documents;
		std::string m_Key = "@untitled.wseq";
		bool m_Changed = false;
		void Capture(bool dragging = false);
		void Activate(const std::string& key, SequenceAssetData next);
		bool SaveDocument(std::string key, std::string& error, bool saveAs = false);
		std::string m_LoadedPath;
		SequenceAssetData m_Sequence;
		bool m_Dirty = false;
		bool m_Playing = false;
		bool m_AutoKey = false;
		bool m_YieldedToComponents = false;
		bool m_HostReadOnly = false;
		bool m_PendingEvaluateOnLoad = false;
		float m_CurrentTime = 0.0f;
		float m_PlaybackSpeed = 1.0f;
		float m_ViewStart = 0.0f;
		float m_ViewEnd = 5.0f;
		float m_OutlinerWidth = 164.0f;
		std::string m_StatusFeedback;
		bool m_StatusIsError = false;
		bool m_StatusIsSuccess = false;
		std::chrono::steady_clock::time_point m_StatusTimestamp {};

		std::chrono::steady_clock::time_point m_LastPlayTick {};
		bool m_HasPlayTick = false;

		float m_ScrollY = 0.0f;
		bool m_ScrubbingRuler = false;
		bool m_PanningTimeline = false;
		float m_PanStartMouseX = 0.0f;
		float m_PanOrigViewStart = 0.0f;
		float m_PanOrigViewEnd = 5.0f;

		bool m_DraggingKey = false;
		TrackKind m_DragKeyKind = TrackKind::None;
		size_t m_DragKeyTrackIdx = 0;
		size_t m_DragKeyIdx = 0;

		ClipDragMode m_ClipDragMode = ClipDragMode::None;
		size_t m_DragClipIdx = 0;
		float m_ClipDragStartMouseTime = 0.0f;
		float m_ClipDragOrigStart = 0.0f;
		float m_ClipDragOrigEnd = 0.0f;

		glm::vec2 m_EditPopoverPos { 0.0f, 0.0f };
		glm::vec2 m_ContextMenuPos { 0.0f, 0.0f };
		TrackKind m_ContextKind = TrackKind::None;
		size_t m_ContextTrackIdx = 0;
		size_t m_ContextKeyIdx = 0;
		bool m_ContextHasKey = false;

		Entity m_LastObservedSelectedEntity {};

		TrackKind m_SelectedKind = TrackKind::None;
		size_t m_SelectedTrackIdx = 0;
		size_t m_SelectedKeyIdx = 0;
	};
}
