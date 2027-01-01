#pragma once

#include "WUI/Common/EditorPanel.h"
#include "WUI/UiDocumentSession.h"

#include "World/Script/Tooling/LuauCompletion.h"
#include "World/Script/Tooling/LuauHighlighter.h"
#include "World/WUI/WuiCodeEditor.h"
#include "World/WUI/WuiTextBuffer.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace World
{
	//
	//
	class ScriptEditorPanel final : public EditorPanel
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	public:
		explicit ScriptEditorPanel(std::string logicalPath);

		const char* Id() const override { return m_PanelId.c_str(); }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;
		bool CanDocumentHistory(bool redo) const override;
		bool HandleDocumentHistory(bool redo) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;

		const std::string& LogicalPath() const { return m_LogicalPath; }
		bool IsDiskBacked() const { return m_DiskBacked; }
		bool ReadUiScriptDraft(const std::filesystem::path& path, std::string& source, std::string& error) const;
		const std::string& StatusText() const { return m_Status; }
		// Layout sources have a separate owner (UiDocumentSession).
		bool Dirty() const { return !m_Layout && (m_DiskBacked || m_RecoveryOnly) && m_Buffer.Dirty(); }
		bool Save(PanelHost& host, std::string* error = nullptr);
		void Discard();
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost& host, const std::string& key, const std::string& bytes, std::string& error) override;
		void LoadFromDisk();
		void SyncLayoutPath();
		bool RelocateSource(const std::string& logical);
		static void RequestSourceLocation(const std::string& logicalPath, size_t byteOffset);

	private:
		float RenderScriptTree(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host, bool& showTreeButton);
		void PollExternalChange();
		void SyncLayoutSource();
		void AdoptSourcePath(const std::filesystem::path& current, const std::string& logical);
		void PublishLayoutSource();

		UiDocumentSession::Ptr m_Layout;
		uint64_t m_LayoutRevision = 0;
		uint64_t m_PublishedBufferRevision = 0;
		void ApplySave(PanelHost& host, bool overwriteCompared = false);
		bool CheckDiskVersion(bool overwriteCompared);
		void SetConflict(std::string disk);
		void SaveCopy();
		void ApplyReloadFromDisk(PanelHost& host);

		void EnsureCompletionReady();
		void RefreshEngineTypes();
		void ApplyFormat();
		void SetStatus(std::string text, bool error);

		std::string m_PanelId;
		std::string m_ViewId;
		const std::string& ViewId() const { return m_ViewId.empty() ? m_PanelId : m_ViewId; }
		std::string m_PanelTitle;
		std::string m_LogicalPath;
		std::filesystem::path m_DiskPath;
		bool m_IsScript = false;
		bool m_RevealScript = true;
		bool m_FocusAfterSwitch = false;
		uint64_t m_TreeFrame = 0;
		float m_TreeScroll = 0.0f;
		bool m_DiskBacked = false;
		bool m_RecoveryOnly = false;
		bool m_HistoryReadOnly = true;
		Wui::WuiTextBuffer m_Buffer;
		LuauHighlightCache m_Highlight;
		World::LuauEngineTypeSet m_EngineTypes;
		std::string m_DiskBaseline;
		Wui::WuiTextBuffer m_DiskComparison;
		bool m_Comparing = false;
		uint64_t m_ComparedRevision = 0;
		bool m_DiskUnreadable = false;
		bool m_ExternalConflict = false;
		double m_NextDiskCheck = 0.0;
		std::string m_Status;
		bool m_StatusIsError = false;
		World::LuauCompletionIndex m_Completion;
		uint64_t m_CompletionFileRevision = ~0ull;
		bool m_CompletionStubReady = false;
		bool m_CompletionStubFailed = false;
		float m_FontSize = 14.0f;
		float m_PreferenceFontSize = -1.0f;
		float m_SessionZoom = 1.0f;
		double m_ZoomIndicatorUntil = 0.0;
		int m_ErrorLine = 0;
		uint64_t m_SyntaxCheckedRevision = ~0ull;
		uint64_t m_SyntaxDueFrame = 0;
		bool m_SyntaxScheduled = false;
		bool m_StatusIsSyntax = false;
		bool m_PendingFormat = false;
		bool m_PendingSave = false;
		bool m_PendingReload = false;
	};
}
