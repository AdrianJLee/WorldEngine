#pragma once

#include "WUI/Common/EditorPanel.h"
#include "World/Animation/Sequencer.h"

#include <string>
#include <vector>

namespace World
{
	class SequencerPanel final : public EditorPanel
	{
	public:
		const char* Id() const override { return "sequencer_panel"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		static void RequestOpenAsset(const std::string& path);
		void LoadAsset(const std::string& path);
		void SaveAsset();
		void NewSequence(PanelHost& host);
		void OpenSequencePicker(PanelHost& host);

		const std::string& GetLoadedPath() const noexcept { return m_LoadedPath; }
		const SequenceAssetData& GetSequence() const noexcept { return m_Sequence; }
		bool IsDirty() const noexcept { return m_Dirty; }

	private:
		void BindToSceneEntity(PanelHost& host);
		void SpawnPlayerInScene(PanelHost& host);
		void EvaluateScene(PanelHost& host, float prevTime, float currTime, bool isPlaying);

		void AddTransformTrack(const std::string& entityName, PanelHost& host);
		void AddMorphTrack(const std::string& entityName, uint32_t slot);
		void AddClipSpan(const std::string& entityName, const std::string& clipPath, float start, float end);
		void AddCameraTrack(const std::string& entityName, float fov);
		void AddLightTrack(const std::string& entityName, float intensity, const glm::vec3& color);
		void AddEventCue(float time, const std::string& name, const std::string& payload);

		std::string m_PanelTitle { "Sequencer 时序动画编辑器" };

		static std::string s_PendingOpenPath;
		std::string m_LoadedPath;
		SequenceAssetData m_Sequence;
		bool m_Dirty = false;
		bool m_Playing = false;
		float m_CurrentTime = 0.0f;
		float m_PlaybackSpeed = 1.0f;
		std::string m_StatusFeedback;

		float m_ScrollY = 0.0f;
		bool m_AddTrackPopupOpen = false;

		// Track expansion state
		bool m_ExpandTransforms = true;
		bool m_ExpandMorphs = true;
		bool m_ExpandClips = true;
		bool m_ExpandCameras = true;
		bool m_ExpandLights = true;
		bool m_ExpandEvents = true;
	};
}
