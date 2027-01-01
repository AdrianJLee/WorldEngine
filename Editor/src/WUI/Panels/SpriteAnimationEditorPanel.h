#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/Panels/AssetBindingHistory.h"
#include "World/Renderer/SpriteAnimation.h"
#include "World/Renderer/TextureAtlas.h"
#include "World/RHI/Rhi.h"
#include <string>
#include <vector>
#include <memory>
#include <chrono>

namespace World
{
	class SpriteAnimationEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		explicit SpriteAnimationEditorPanel(std::string logicalPath);
		~SpriteAnimationEditorPanel() override = default;

		const char* Id() const override { return m_PanelId.c_str(); }
		const char* Title() const override;

		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool CanDocumentHistory(bool redo) const override { return m_AssetHistory.Can(redo); }
		bool HandleDocumentHistory(bool redo) override { return m_AssetHistory.Replay(redo); }
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override
		{
			return m_AssetHistory.OnShortcut(keyCode, ctrl, shift, alt);
		}

		const std::string& LogicalPath() const noexcept { return m_LogicalPath; }
		bool HasUnsavedChanges() const noexcept { return m_Dirty; }

		bool Reload(std::string* message = nullptr);
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		bool Save(std::string* message = nullptr);

		void Play();
		void Stop();
		void Reset();
		void PrevFrame();
		void NextFrame();

		void AddFrame(const std::string& subTexture, float duration = 0.0833f, const std::string& eventTag = "");
		bool DeleteFrame(size_t index);
		void ImportAllAtlasSlices();

		std::shared_ptr<SpriteAnimation> GetAnimation() const noexcept { return m_Animation; }

	private:
		void SyncFromSelectedFrame();
		void CommitToSelectedFrame();
		std::filesystem::path ResolvePhysicalPath() const;
		void EnsureAnimationAtlasLoaded(std::shared_ptr<TextureAtlas> validated = {});

		Editor::AssetBindingHistory m_AssetHistory;
		std::string m_LogicalPath;
		std::filesystem::path m_OriginalFile;
		std::string m_OriginalBytes;
		std::string m_PanelId;
		mutable std::string m_PanelTitle;
		mutable uint32_t m_TitleGeneration = 0;
		float m_BodyScroll = 0;

		std::shared_ptr<SpriteAnimation> m_Animation;
		bool m_IsPlaying { false };
		float m_PlayheadTime { 0.0f };
		int m_SelectedFrameIndex { 0 };
		uint32_t m_ActiveSampledFrame { 0 };
		bool m_Dirty { false };
		uint64_t m_Revision = 0;
		uint64_t m_ViewRevision = 0;
		void MarkEdited() { ++m_Revision; m_Dirty = true; }
		void ResetAfterLoad();
		bool m_ChooseVersion = false;
		bool m_ConfirmImport = false;
		std::string m_StatusFeedback;

		std::chrono::steady_clock::time_point m_LastFrameTime {};

		std::string m_EditAtlasPath;
		float m_FrameRate { 12.0f };
		AnimationLoopMode m_LoopMode { AnimationLoopMode::Loop };

		std::string m_EditFrameSub;
		float m_EditFrameDuration { 0.0833f };
		std::string m_EditFrameEvent;

		float m_ListScrollY { 0.0f };
		uint64_t m_UiTextureId { 0 };
		Rhi::Handle<Rhi::Texture> m_GpuTexture { nullptr };
		std::shared_ptr<TextureAtlas> m_Atlas { nullptr };
		std::string m_LoadedAtlasPath;
	};
}
