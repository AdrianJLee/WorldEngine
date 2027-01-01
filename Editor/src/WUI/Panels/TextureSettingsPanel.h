#pragma once

#include "WUI/Common/EditorPanel.h"

#include "Texture/TextureArtifactBaker.h"

#include "World/RHI/Rhi.h"
#include "World/Renderer/Texture/TextureArtifact.h"
#include "World/Renderer/Texture/TextureImportSettings.h"

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <future>
#include <glm/glm.hpp>
#include <memory>
#include <mutex>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace World
{
	//
	//
	namespace Editor
	{
		enum class TextureArtifactState : uint8_t
		{
			NoSource = 0,
			NoArtifact,
			Stale,
			Fresh,
			Invalid,
		};

		struct TextureArtifactStatus
		{
			TextureArtifactState State = TextureArtifactState::NoArtifact;
			TextureArtifactHeader Header {};
			std::string SourceLogical;
			std::string Detail;
		};

		std::filesystem::path ResolveTextureDiskPath(const std::filesystem::path& contentRoot,
			const std::string& logicalPath);

		bool ResolveTextureSourceLogical(const std::filesystem::path& contentRoot,
			const std::string& logicalPath, const TextureImportSettings& settings,
			std::string& outSourceLogical, std::string& outError);

		//
		//
		//     ---payload
		//
		struct TextureAssetDocument
		{
			bool Exists = false;
			bool Container = false;
			bool Valid = true;
			TextureImportSettings Settings;
			std::vector<uint8_t> Payload;
			std::string LegacySource;
			std::string Error;
		};
		TextureAssetDocument LoadTextureAssetDocument(const std::filesystem::path& contentRoot,
			const std::string& logicalPath);

		struct TextureSourceResolution
		{
			std::string BytesLogical;
			std::string ImportSourceLogical;
			bool Embedded = false;
			bool AssetExists = false;
			bool Container = false;
			std::string Error;
		};
		bool ResolveTextureSource(const std::filesystem::path& contentRoot, const std::string& logicalPath,
			const TextureImportSettings& settings, TextureSourceResolution& out);

		TextureArtifactStatus InspectTextureArtifact(const std::filesystem::path& contentRoot,
			const std::string& sourceLogical, const TextureImportSettings* settingsOverride);

		bool CreateTextureAssetForSource(const std::filesystem::path& contentRoot,
			const std::string& sourceLogical, std::string* outAssetLogical, std::string& outError);

		bool EnsureTextureAssetForSource(const std::filesystem::path& contentRoot,
			const std::string& sourceLogical, std::string* outAssetLogical, bool* outCreated,
			std::string& outError);

		bool ValidateTextureSourceText(const std::filesystem::path& contentRoot, const std::string& text,
			std::string& outError);

		class TextureSettingsRequests
		{
		public:
			enum class Kind : uint8_t
			{
				Open = 0,
				ResetDefaults,
			};

			static TextureSettingsRequests& Get();

			void Request(const std::string& logicalPath, Kind kind);
			bool Take(std::string& outLogicalPath, Kind& outKind);

		private:
			std::string m_Logical;
			Kind m_Kind = Kind::Open;
			bool m_Pending = false;
		};
	}

	// Only authoring data belongs to the document. GPU resources and workers
	// stay on the panel and are invalidated whenever the active document changes.
	struct EditorTextureEditSession
	{
		enum class PreviewChannel : uint8_t { Rgb = 0, Red, Green, Blue, Alpha };
		std::string m_AssetLogical;
		std::string m_SourceLogical;
		TextureImportSettings m_Settings;
		std::string m_SourceBuffer;
		struct SourceInput
		{
			std::string Text, Baseline, Error;
			bool Pending = false;
		} m_SourceInput;
		std::string m_SourceError;
		bool m_Loaded = false;
		bool m_Dirty = false;
		bool m_AssetFileExists = false;
		std::vector<uint8_t> m_Payload;
		bool m_Container = false;
		bool m_LegacyAsset = false;
		std::string m_ImportSourceLogical;
		std::string m_LoadedSourceText;
		std::string m_AssetFormNote;
		std::string m_LoadError;
		std::string m_Status;
		bool m_StatusIsError = false;
		std::filesystem::file_time_type m_AssetStamp {};
		bool m_AssetStampValid = false;
		bool m_DiskChanged = false;
		PreviewChannel m_Channel = PreviewChannel::Rgb;
		float m_ZoomFactor = 1.0f;
		float m_ZoomAbsolute = 1.0f;
		float m_CenterU = 0.5f;
		float m_CenterV = 0.5f;
		float m_Scroll = 0.0f;

		uint64_t m_EditRevision = 1;
		TextureImportSettings m_Baseline;
		std::string m_BaselineDigest;
		TextureImportSettings m_HistoryHead;
		std::vector<TextureImportSettings> m_Undo, m_Redo;
	};

	class TextureSettingsPanel final : public EditorPanel, private EditorTextureEditSession
	{
		friend class EditorDocumentSession;
		void BindDocumentView(class EditorViewState& view);

	private:
		std::string m_PanelTitle { "纹理设置" };
	public:
		using PreviewChannel = EditorTextureEditSession::PreviewChannel;

		TextureSettingsPanel();
		~TextureSettingsPanel() override;

		const char* Id() const override { return "texture_settings"; }
		const char* Title() const override { return m_PanelTitle.c_str(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override;

		void RequestOpenAsset(const std::string& logicalPath, bool resetConfirm = false);
		void CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out) override;
		bool RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error) override;
		bool CanDocumentHistory(bool redo) const override;
		bool HandleDocumentHistory(bool redo) override;
		bool OnShortcut(uint32_t keyCode, bool ctrl, bool shift, bool alt) override;
		const std::string& AssetLogicalPath() const { return m_AssetLogical; }

	private:
		enum class PreviewState : uint8_t
		{
			Idle = 0,
			Pending,
			Encoding,
			Baked,
			Failed,
		};

		struct PreviewRegistration
		{
			uint64_t Id = 0;
			uint32_t Generation = ~0u;
			~PreviewRegistration();
		};

		struct PreviewSlot
		{
			Rhi::Handle<Rhi::Texture> Texture;
			std::shared_ptr<PreviewRegistration> Registration;
			uint32_t HostEpoch = ~0u;
			std::string SourceLogical;
			uint32_t Width = 0;
			uint32_t Height = 0;
			std::string FormatName;        // "rgba8" / "bc7" / "bc5" …
			uint32_t MipCount = 0;
			bool VerticalFlip = false;
			bool Capped = false;
			bool FromArtifact = false;
			int Channel = 0;
			uint64_t Revision = 0;
			bool Valid = false;
		};

		struct PreviewBakeRequest
		{
			uint64_t Serial = 0;
			std::string AbsoluteSource;
			std::vector<uint8_t> Bytes;
			TextureImportSettings Settings;
		};
		struct PreviewBakeResult
		{
			uint64_t Serial = 0;
			bool Success = false;
			std::string Error;
			std::vector<uint8_t> Bytes;
			double ElapsedMs = 0.0;
		};

		std::filesystem::path m_ContentRoot;
		std::map<std::string, EditorTextureEditSession> m_Inactive;
		void MoveHistory(bool redo);
		bool CheckTextureBaseline(std::string* verifiedBytes = nullptr, TextureImportSettings* mergeBase = nullptr);
		bool PreviewEmbedded() const;
		std::filesystem::path PreviewInputPath() const;
		void SetTextureBaseline(bool clearHistory);
		void ResetTexturePreview();

		Editor::TextureArtifactStatus m_Artifact;
		std::filesystem::file_time_type m_ArtifactSourceStamp {};
		std::filesystem::file_time_type m_ArtifactAssetStamp {};
		std::filesystem::file_time_type m_ArtifactArtifactStamp {};
		uint64_t m_ArtifactSettingsHash = 0;
		bool m_ArtifactStampsValid = false;
		bool m_ArtifactArtifactExists = false;
		uint32_t m_SourceWidth = 0;
		uint32_t m_SourceHeight = 0;

		std::string m_PreviewSourceLogical;
		std::vector<uint8_t> m_PreviewSourcePixels;
		uint32_t m_PreviewSourceWidth = 0;
		uint32_t m_PreviewSourceHeight = 0;
		bool m_PreviewSourceValid = false;
		std::filesystem::file_time_type m_PreviewSourceStamp {};
		bool m_PreviewSourceStampValid = false;
		bool m_PreviewSourceEmbedded = false;

		bool m_PanActive = false;
		glm::vec2 m_PanLast { 0.0f, 0.0f };
		PreviewSlot m_Draft;
		PreviewSlot m_ArtifactPreview;
		PreviewSlot m_Shown;
		bool m_DraftDirty = true;
		uint32_t m_PreviewGeneration = ~0u;
		uint32_t m_PreviewEpoch = ~0u;
		uint32_t m_HostTextureEpoch = 0;

		uint64_t m_PreviewRevision = 0;
		uint64_t m_BakedRevision = 0;
		double m_BakeDueSeconds = 0.0;
		bool m_BakeInFlight = false;
		bool m_LoadDiskArtifactRequested = false;
		PreviewState m_PreviewState = PreviewState::Idle;
		std::string m_PreviewDetail;
		uint64_t m_BakeSerial = 0;
		std::thread m_BakeThread;
		std::mutex m_BakeMutex;
		std::condition_variable m_BakeCv;
		bool m_BakeThreadStop = false;
		bool m_BakeRequestPending = false;
		PreviewBakeRequest m_BakeRequest;
		PreviewBakeResult m_BakeResult;
		bool m_BakeResultReady = false;

		struct AsyncSourceDecodeResult
		{
			uint64_t Revision = 0;
			std::string SourceLogical;
			bool Embedded = false;
			std::filesystem::file_time_type Stamp {};
			bool StampValid = false;
			uint32_t SourceWidth = 0;
			uint32_t SourceHeight = 0;
			uint32_t KeptWidth = 0;
			uint32_t KeptHeight = 0;
			std::vector<uint8_t> Pixels;
			bool Valid = false;
		};
		struct AsyncArtifactInspectResult
		{
			uint64_t Revision = 0;
			std::string SourceLogical;
			uint64_t SettingsHash = 0;
			bool ArtifactExists = false;
			std::filesystem::file_time_type SourceStamp {};
			std::filesystem::file_time_type AssetStamp {};
			std::filesystem::file_time_type ArtifactStamp {};
			Editor::TextureArtifactStatus Status;
		};
		std::future<AsyncSourceDecodeResult> m_AsyncSourceFuture;
		bool m_AsyncSourceRunning = false;
		std::string m_AsyncSourceLogical;
		std::future<AsyncArtifactInspectResult> m_AsyncArtifactFuture;
		bool m_AsyncArtifactRunning = false;
		std::string m_AsyncArtifactLogical;
		double m_NextSyncCheck = 0.0;
		double m_NextArtifactCheck = 0.0;

		bool m_ResetConfirmOpen = false;
		bool m_PendingResetConfirm = false;
		uint64_t m_LastRenderFrame = 0;
		bool m_RenderedOnce = false;
		Wui::WuiContext* m_Ctx = nullptr;

		void EnsureContentRoot();
		void SyncWithDisk(const Wui::WuiContext& ctx);
		void ReloadFromDisk(bool keepStatus);
		void PollAsyncTextureWork();
		void RefreshArtifactState(bool force = false);
		void RefreshPreviewSource();
		void EnsureDraftPreview();
		void PumpPreviewBake();
		void DispatchPreviewBake();
		bool CurrentSourceBytes(std::vector<uint8_t>& outBytes, std::string& outAbsoluteSource,
			bool& outEmbedded) const;
		void PreviewBakeWorkerLoop();
		bool UploadArtifactPreview(const std::vector<uint8_t>& bytes, uint64_t revision);
		bool UploadArtifactFromDisk();
		void UploadRgba8Draft(const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height,
			bool capped);
		void PublishPreviewSlot(PreviewSlot& target, const PreviewSlot& incoming);
		void ReleasePreviewSlot(PreviewSlot& slot);
		void InvalidatePreviewTextures();
		void SelectShownPreview();
		void TouchPreviewRevision();
		void MarkSettingsDirty(const char* field);
		bool CommitSourceInput();
		void SaveAndBake(bool force, PanelHost& host);
		void ExportTexture(PanelHost& host);
		void ResetAssetToDefaults();
		std::string ArtifactSummary() const;
		std::string PreviewSummary() const;
		std::string PreviewStateText() const;
		std::string SourceAbsolutePath() const;
		std::string ArtifactAbsolutePath() const;
		std::string AssetAbsolutePath() const;

		void DrawHeader(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host,
			const Wui::WuiRect& rect, float& y);
		void DrawPreviewArea(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host,
			const Wui::WuiRect& rect);
		void DrawPreviewImage(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect);
		void DrawPreviewStatus(Wui::WuiContext& ctx, const Wui::WuiTheme& theme,
			const Wui::WuiRect& rect, float& y);
		void DrawPropertiesColumn(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host,
			const Wui::WuiRect& rect);
		float DrawSourceRow(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect,
			float y);
		float DrawFields(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect,
			float y);
		float DrawStatusLine(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect,
			float y);
		void DrawActions(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host,
			const Wui::WuiRect& rect);
		void DrawResetConfirmModal(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host);
		float FieldRowHeight(const Wui::WuiTheme& theme) const;
	};
}
