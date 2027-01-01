#include "TextureSettingsPanel_Internal.h"
#include "MaterialEditorPanel_DraftIO.h"
#include "WUI/Common/ThemeAssetProtection.h"

namespace World
{

using namespace TextureSettingsPanelDetail;

namespace
{
	struct TextureActions
	{
		std::string Apply = Wui::Tr("panel.texture.apply", "Apply");
		std::string Reimport = Wui::Tr("panel.texture.reimport", "Reimport");
		std::string ApplyDraft = Wui::Tr("panel.texture.apply_draft", "Apply draft");
		std::string ReimportDraft = Wui::Tr("panel.texture.reimport_draft", "Save and reimport");
		std::string Reset = Wui::Tr("panel.texture.reset", "Reset to Defaults");
		std::string Export = Wui::Tr("panel.texture.export", "Export…");
		int Columns = 4;
		float Width = 0.0f;

		TextureActions(const Wui::WuiContext& ctx, const Wui::WuiTheme& theme, float width)
		{
			const auto measure = [&](const std::string& label)
			{
				return std::ceil(ctx.MeasureTextWidth(label, theme.FontSizeTitle)) + 2.0f * theme.Pad;
			};
			const float available = std::max(0.0f, width - 2.0f * theme.Pad);
			const float minWidth = std::max({ measure(ApplyDraft), measure(Apply), measure(Reimport), measure(ReimportDraft), measure(Export) });
			Width = std::max(0.0f, (available - 3.0f * theme.PadSmall) / 4.0f);
			if (Width < minWidth)
			{
				Columns = 2;
				Width = std::max(0.0f, (available - theme.PadSmall) / 2.0f);
			}
			if (Width < measure(Reset))
				Reset = Wui::Tr("panel.texture.reset.compact", "Reset");
		}
	};

	std::string TextureLockMessage()
	{
		return Wui::Tr("panel.theme.asset_read_only", "This theme asset is read-only. Copy it to a writable project folder to edit it.");
	}

	struct PreparedTexture
	{
		std::vector<uint8_t> Artifact;
		TextureArtifactHeader Header;
		std::string Digest;
	};

	bool MergeTextureFields(const TextureImportSettings& base, const TextureImportSettings& disk,
		TextureImportSettings& local, bool history = false)
	{
		using T = TextureImportSettings;
		const auto merge = [&](auto... fields) {
			const auto equal = [&](const T& a, const T& b) { return ((a.*fields == b.*fields) && ...); };
			if (equal(base, disk) || equal(local, disk)) return true;
			if (!equal(base, local)) return history;
			((local.*fields = disk.*fields), ...);
			return true;
		};
		// Usage changes all three defaults. Keep their explicit flags together
		// with the authored values, even when the effective value is unchanged.
		if (base.Usage != disk.Usage || base.Usage != local.Usage)
		{
			if (!merge(&T::Usage, &T::Srgb, &T::SrgbExplicit, &T::Mipmaps, &T::MipmapsExplicit, &T::Compression))
				return false;
		}
		else if (!merge(&T::Srgb, &T::SrgbExplicit) || !merge(&T::Mipmaps, &T::MipmapsExplicit)
			|| !merge(&T::Compression)) return false;
		return merge(&T::MipFilter) && merge(&T::MaxSize) && merge(&T::Wrap) && merge(&T::Filter)
			&& merge(&T::Anisotropy) && merge(&T::PremultiplyAlpha) && merge(&T::FlipY);
	}

	bool WriteTexture(const std::filesystem::path& target, TextureAssetFile& asset, const std::string* baseline,
		PreparedTexture& prepared, std::string& error)
	{
		std::vector<uint8_t> bytes;
		TextureAssetFile verify;
		if (!SerializeTextureAssetBytes(asset.Settings, asset.Payload, bytes, error, &asset.Settings.Identity)
			|| !ParseTextureAssetBytes(bytes, verify, error) || verify.Payload != asset.Payload)
			return false;
		// Decode and encode the actual candidate, including every mip, before either
		// disk file is touched. Publish these bytes without a second source read.
		if (!TextureCompiler::BakeBytes(verify.Payload, verify.Settings, prepared.Artifact, prepared.Header, error))
			return false;
		prepared.Digest = Crypto::Sha256Hex(bytes);
		const std::string_view data(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		const auto expected = verify.Settings.Serialize();
		return AssetDraftIO::Write(target, data, error, baseline, !baseline)
			&& LoadTextureAssetFile(target, verify, error) && verify.Payload == asset.Payload
			&& verify.Settings.Serialize() == expected;
	}

	bool ProtectedTextureOutput(const std::filesystem::path& source)
	{
		return !source.empty() && (Editor::IsProtectedThemeAsset(source)
			|| Editor::IsProtectedThemeAsset(ArtifactPathForSource(source))
			|| Editor::IsProtectedThemeAsset(LegacyArtifactPathForSource(source)));
	}
}

namespace TextureSettingsPanelDetail
{
	float TextureActionBarHeight(const Wui::WuiContext& ctx, const Wui::WuiTheme& theme, float width)
	{
		const int rows = 4 / TextureActions(ctx, theme, width).Columns;
		return 2.0f * theme.Pad + rows * theme.ControlHeight + (rows - 1) * theme.PadSmall;
	}
}

float TextureSettingsPanel::DrawStatusLine(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect, float y){
		const float x = rect.X;
		const float width = std::max(0.0f, rect.W);
		const auto line = [&](const std::string& text, const Wui::WuiColor& color)
		{
			const float lineHeight = theme.FontSizeSmall + 3.0f;
			Wui::LiteralLabel(ctx, { x, y, width, lineHeight }, text, color, theme.FontSizeSmall);
			y += lineHeight;
		};
		line(ArtifactSummary(), m_Artifact.State == Editor::TextureArtifactState::Fresh ? theme.Text : theme.Warning);
		if (m_Dirty && !ctx.Persist<bool>(Wui::HashId("texture.theme.read_only"), false))
			line(Wui::Tr("panel.texture.status.dirty", "Edited — Apply saves the .wtex and re-bakes the artifact."), theme.Accent);
		if (m_DiskChanged)
			line(Wui::Tr("panel.texture.status.disk_changed",
				"The .wtex changed on disk. Your edits were kept."), theme.Warning);
		if (!m_Status.empty())
			line(m_Status, m_StatusIsError ? theme.Danger : theme.Success);
		return y;
	}


void TextureSettingsPanel::ExportTexture(PanelHost& host){
		if (m_AssetLogical.empty())
			return;
		EnsureContentRoot();
		const std::filesystem::path assetRel(m_AssetLogical);
		const std::string defaultName = assetRel.stem().string() + ".png";
		const std::string picked = FileDialogs::SaveFile(
			"PNG (*.png)\0*.png\0TGA (*.tga)\0*.tga\0JPEG (*.jpg;*.jpeg)\0*.jpg;*.jpeg\0BMP (*.bmp)\0*.bmp\0*.*\0*.*\0",
			defaultName, "png");
		if (picked.empty())
			return;
		if (Editor::IsProtectedThemeAsset(std::filesystem::path(picked)))
		{
			m_Status = TextureLockMessage();
			m_StatusIsError = true;
			host.Notify(m_Status);
			return;
		}

		TextureExportOptions opts;
		opts.SearchRoots = { m_ContentRoot, World::Paths::AssetRoot(), World::Paths::EngineContentRoot() };
		TextureExportResult res;
		std::string exportError;
		if (!ExportTextureFile(m_AssetLogical, std::filesystem::path(picked), opts, &res, &exportError))
		{
			m_Status = Wui::TrFormat("panel.texture.status.export_failed",
				"Export failed: {detail}", { { "detail", exportError } });
			m_StatusIsError = true;
			return;
		}
		m_Status = Wui::TrFormat("panel.texture.status.exported",
			"Exported {width}×{height} -> {path}",
			{
				{ "width", std::to_string(res.Width) },
				{ "height", std::to_string(res.Height) },
				{ "path", picked }
			});
		m_StatusIsError = false;
		host.Notify(m_Status);
		if (m_Ctx)
			m_Ctx->RecordOp("texture", "export", m_AssetLogical, picked);
	}


void TextureSettingsPanel::DrawActions(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host, const Wui::WuiRect& rect){
		Wui::DrawPanelSurface(ctx, rect, theme);
		const TextureActions actions(ctx, theme, rect.W);
		const auto cell = [&](int index)
		{
			return Wui::WuiRect {
				rect.X + theme.Pad + (index % actions.Columns) * (actions.Width + theme.PadSmall),
				rect.Y + theme.Pad + (index / actions.Columns) * (theme.ControlHeight + theme.PadSmall),
				actions.Width, theme.ControlHeight };
		};
		const bool readOnly = ctx.Persist<bool>(Wui::HashId("texture.theme.read_only"), false);
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.apply"), cell(0),
				m_Dirty ? actions.ApplyDraft : actions.Apply, theme, m_Loaded && !readOnly, true,
				readOnly ? TextureLockMessage() : Wui::Tr("panel.texture.apply.tooltip",
					"Save the .wtex asset and re-bake <stem>.wtexc in the content root (the live artifact "
					"the running game reads), then flush the material texture cache.")))
			SaveAndBake(false, host);
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.reimport"), cell(1),
				m_Dirty ? actions.ReimportDraft : actions.Reimport,
				theme, m_Loaded && !readOnly, false,
				readOnly ? TextureLockMessage() : Wui::Tr("panel.texture.reimport.tooltip",
					"Save the current draft and re-bake the runtime texture with these settings.")))
			SaveAndBake(true, host);
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.reset"), cell(2), actions.Reset,
				theme, m_AssetFileExists && !readOnly, false,
				readOnly ? TextureLockMessage() : m_AssetFileExists
					? (m_Container
						? Wui::Tr("panel.texture.reset.tooltip.container",
							"Reset import settings to engine defaults (usage = color, BC7) while keeping the embedded image bytes and AssetId, then re-bake.")
						: Wui::Tr("panel.texture.reset.tooltip",
							"Delete this .wtex asset: the source image goes back to the engine defaults "
							"(usage = color). The artifact is re-baked with those defaults."))
					: Wui::Tr("panel.texture.reset.tooltip.none",
						"Nothing to reset: this asset has no .wtex file (defaults are already in effect).")))
		{
			m_ResetConfirmOpen = true;
			ctx.SetModal(Wui::HashId("texture.reset.modal"));
			host.SetPanelModalOwner(ctx.PanelId());
			ctx.RecordOp("texture", "reset-ask", m_AssetLogical,
				m_Container ? "confirm reset container settings" : "confirm delete .wtex");
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.export"), cell(3),
				actions.Export, theme, !m_AssetLogical.empty(), false,
				Wui::Tr("panel.texture.export.tooltip",
					"Export this texture asset to an external image (.png / .tga / .jpg / .bmp).")))
		{
			ExportTexture(host);
		}
	}


void TextureSettingsPanel::SaveAndBake(bool force, PanelHost& host){
		if (m_AssetLogical.empty())
			return;
		EnsureContentRoot();
		const auto destination = Editor::ResolveTextureDiskPath(m_ContentRoot, m_AssetLogical);
		if (ProtectedTextureOutput(destination))
		{
			m_Status = TextureLockMessage();
			m_StatusIsError = true;
			host.Notify(m_Status);
			return;
		}

		// An explicit Apply in this view can commit its own edit. A save from
		// the shell must never use the text of an unfinished control.
		if (m_Ctx && !CommitSourceInput()) return;
		const std::string trimmedSource = TrimAscii(m_SourceBuffer);
		std::string sourceTextError;
		if (!Editor::ValidateTextureSourceText(m_ContentRoot, trimmedSource, sourceTextError))
		{
			m_SourceError = sourceTextError;
			m_Status = Wui::TrFormat("panel.texture.status.source_invalid",
				"Cannot apply: fix the source path first ({detail})",
				{ { "detail", sourceTextError } });
			m_StatusIsError = true;
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "apply-rejected", m_AssetLogical, sourceTextError);
			return;
		}
		m_SourceError.clear();
		const bool sourceChanged = m_Settings.Source != trimmedSource;
		m_Settings.Source = trimmedSource;
		m_SourceBuffer = trimmedSource;
		if (sourceChanged)
			TouchPreviewRevision();

		std::vector<uint8_t> payload = m_Payload;
		const bool sourceEdited = trimmedSource != m_LoadedSourceText;
		if (!trimmedSource.empty() && (payload.empty() || sourceEdited))
		{
			const std::filesystem::path declaredSource(trimmedSource);
			const std::filesystem::path imported = declaredSource.is_absolute()
				? declaredSource : Editor::ResolveTextureDiskPath(m_ContentRoot, trimmedSource);
			std::vector<uint8_t> bytes;
			std::string readError;
			if (!ReadFileBytes(imported, bytes, readError) || bytes.empty())
			{
				m_Status = Wui::TrFormat("panel.texture.status.import_failed",
					"Cannot import '{path}': {detail}",
					{ { "path", trimmedSource }, { "detail", readError.empty()
							? Wui::Tr("panel.texture.status.empty_file", "empty file") : readError } });
				m_StatusIsError = true;
				m_SourceError = readError;
				if (m_Ctx)
					m_Ctx->RecordOp("texture", "apply-failed", m_AssetLogical, readError);
				return;
			}
			payload = std::move(bytes);
		}
		if (payload.empty())
		{
			m_Status = Wui::Tr("panel.texture.status.no_bytes",
				"Cannot apply: this asset has no embedded source bytes yet — set an import source "
				"(.png/.jpg/.jpeg/.tga/.bmp) or re-import the image, then Apply again.");
			m_StatusIsError = true;
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "apply-rejected", m_AssetLogical, "no embedded payload");
			return;
		}

		std::string writeError;
		TextureAssetFile container;
		container.Settings = m_Settings;
		container.Payload = payload;
		std::string baseline;
		TextureImportSettings disk;
		if (!CheckTextureBaseline(&baseline, &disk)) return;
		const bool rebase = disk.Serialize() != m_Baseline.Serialize();
		if (rebase && !MergeTextureFields(m_Baseline, disk, container.Settings))
		{
			m_DiskChanged = true;
			m_Status = Wui::Tr("panel.texture.status.disk_conflict",
				"The same setting changed on disk. Undo your change and apply again, or discard the draft to reload.");
			m_StatusIsError = true;
			return;
		}
		PreparedTexture prepared;
		if (!WriteTexture(destination, container, m_AssetFileExists ? &baseline : nullptr, prepared, writeError))
		{
			m_Status = Wui::TrFormat("panel.texture.status.save_failed", "Cannot save the asset: {detail}",
				{ { "detail", writeError } });
			m_StatusIsError = true;
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "apply-failed", m_AssetLogical, writeError);
			return;
		}
		host.RefreshAssetCatalog(m_AssetLogical);
		m_BaselineDigest = std::move(prepared.Digest);
		m_Payload = std::move(payload);
		if (rebase)
		{
			for (auto& entry : m_Undo) MergeTextureFields(m_Baseline, disk, entry, true);
			for (auto& entry : m_Redo) MergeTextureFields(m_Baseline, disk, entry, true);
			++m_EditRevision;
			TouchPreviewRevision();
			m_PreviewSourceStampValid = false;
		}
		m_Settings = std::move(container.Settings);
		m_Settings.Source.clear();
		m_SourceBuffer.clear();
		m_Container = true;
		m_LegacyAsset = false;
		m_LoadedSourceText.clear();
		m_SourceLogical = m_AssetLogical;
		m_AssetFileExists = true;
		SetTextureBaseline(sourceEdited);
		m_Dirty = true;
		m_DiskChanged = false;
		ResetTexturePreview();
		if (const std::filesystem::path assetFile = AssetAbsolutePath(); !assetFile.empty())
		{
			std::error_code stampError;
			const std::filesystem::file_time_type stamp =
				std::filesystem::last_write_time(assetFile, stampError);
			m_AssetStampValid = !stampError;
			if (!stampError)
				m_AssetStamp = stamp;
		}

		std::string bakeError;
		if (!Editor::CommitTextureArtifact(m_ContentRoot, m_AssetLogical, destination,
			prepared.Artifact, prepared.Header, bakeError))
		{
			m_Status = Wui::TrFormat("panel.texture.status.bake_failed", "Bake failed: {detail}",
				{ { "detail", bakeError } });
			m_StatusIsError = true;
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "bake-failed", m_AssetLogical, bakeError);
			RefreshArtifactState(true);
			return;
		}
		m_Dirty = false;
		m_Status = Wui::TrFormat("panel.texture.status.applied",
			"Saved {asset} and baked {artifact}", { { "asset", m_AssetLogical },
				{ "artifact", std::filesystem::path(ArtifactAbsolutePath()).filename().generic_string() } });
		m_StatusIsError = false;
		Editor::TextureSourceResolution resolution;
		m_ImportSourceLogical.clear();
		if (Editor::ResolveTextureSource(m_ContentRoot, m_AssetLogical, m_Settings, resolution))
			m_ImportSourceLogical = resolution.ImportSourceLogical;
		m_AssetFormNote = Wui::TrFormat("panel.texture.form.container",
			"Single-file asset: {bytes} bytes embedded; the import source is optional.",
			{ { "bytes", std::to_string(m_Payload.size()) } });
		RefreshArtifactState(true);
		if (UploadArtifactFromDisk())
		{
			m_BakedRevision = m_PreviewRevision;
			m_PreviewState = PreviewState::Baked;
			m_PreviewDetail.clear();
		}
		if (m_Ctx)
			m_Ctx->RecordOp("texture", force ? "reimport" : "apply", m_AssetLogical,
				TextureBlockFormatName(m_Artifact.Header.Format));
	}


void TextureSettingsPanel::ResetAssetToDefaults(){
		if (m_AssetLogical.empty())
			return;
		EnsureContentRoot();
		const auto assetFile = Editor::ResolveTextureDiskPath(m_ContentRoot, m_AssetLogical);
		if (ProtectedTextureOutput(assetFile) || (!m_Container &&
			ProtectedTextureOutput(Editor::ResolveTextureDiskPath(m_ContentRoot, m_SourceLogical))))
		{
			m_Status = TextureLockMessage();
			m_StatusIsError = true;
			return;
		}
		std::string baseline;
		if (!CheckTextureBaseline(&baseline)) return;
		if (m_Container && !m_Payload.empty())
		{
			TextureAssetFile container;
			container.Settings.Identity = m_Settings.Identity;
			container.Payload = m_Payload;
			std::string saveError;
			PreparedTexture prepared;
			if (!WriteTexture(assetFile, container, &baseline, prepared, saveError))
			{
				m_Status = Wui::TrFormat("panel.texture.status.save_failed", "Cannot save the asset: {detail}",
					{ { "detail", saveError } });
				m_StatusIsError = true;
				return;
			}
			m_BaselineDigest = std::move(prepared.Digest);
			m_Settings = container.Settings;
			m_SourceBuffer.clear();
			m_LoadedSourceText.clear();
			m_SourceError.clear();
			SetTextureBaseline(true);
			m_AssetFileExists = true;
			std::error_code stampError;
			const auto stamp = std::filesystem::last_write_time(assetFile, stampError);
			m_AssetStampValid = !stampError;
			if (!stampError)
				m_AssetStamp = stamp;
			m_Dirty = true;
			m_DiskChanged = false;
			m_SourceLogical = m_AssetLogical;
			TouchPreviewRevision();
			std::string bakeError;
			if (!Editor::CommitTextureArtifact(m_ContentRoot, m_AssetLogical, assetFile,
				prepared.Artifact, prepared.Header, bakeError))
			{
				m_Status = Wui::TrFormat("panel.texture.status.bake_failed", "Bake failed: {detail}",
					{ { "detail", bakeError } });
				m_StatusIsError = true;
				RefreshArtifactState(true);
				return;
			}
			m_Dirty = false;
			m_Status = Wui::TrFormat("panel.texture.status.reset_container",
				"Reset {asset} to default settings and re-baked.",
				{ { "asset", m_AssetLogical } });
			m_StatusIsError = false;
			RefreshArtifactState(true);
			if (UploadArtifactFromDisk())
			{
				m_BakedRevision = m_PreviewRevision;
				m_PreviewState = PreviewState::Baked;
				m_PreviewDetail.clear();
			}
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "reset", m_AssetLogical, "reset container settings + rebaked defaults");
			return;
		}

		std::error_code removeError;
		const bool removed = std::filesystem::remove(assetFile, removeError);
		if (!removed && removeError)
		{
			m_Status = Wui::TrFormat("panel.texture.status.reset_failed", "Cannot delete the asset: {detail}",
				{ { "detail", removeError.message() } });
			m_StatusIsError = true;
			return;
		}
		m_Settings = TextureImportSettings {};
		m_Payload.clear();
		m_Container = false;
		m_LegacyAsset = false;
		m_ImportSourceLogical.clear();
		m_AssetFormNote.clear();
		m_SourceBuffer.clear();
		m_LoadedSourceText.clear();
		m_SourceError.clear();
		m_AssetFileExists = false;
		m_BaselineDigest.clear();
		m_AssetStampValid = false;
		m_Dirty = false;
		m_DiskChanged = false;
		SetTextureBaseline(true);
		TouchPreviewRevision();
		std::string resolveError;
		std::string source;
		if (!Editor::ResolveTextureSourceLogical(m_ContentRoot, m_AssetLogical, m_Settings, source,
				resolveError))
		{
			m_SourceLogical.clear();
			m_Status = Wui::TrFormat("panel.texture.status.reset_no_source",
				"Deleted the asset, but no source image: {detail}", { { "detail", resolveError } });
			m_StatusIsError = true;
			RefreshArtifactState(true);
			return;
		}
		m_SourceLogical = source;
		std::string bakeError;
		if (ProtectedTextureOutput(Editor::ResolveTextureDiskPath(m_ContentRoot, m_SourceLogical)))
		{
			m_Status = TextureLockMessage();
			m_StatusIsError = true;
			return;
		}
		if (!Editor::BakeTextureArtifactNow(m_ContentRoot, m_SourceLogical, m_Settings, bakeError))
		{
			m_Status = Wui::TrFormat("panel.texture.status.bake_failed", "Bake failed: {detail}",
				{ { "detail", bakeError } });
			m_StatusIsError = true;
			RefreshArtifactState(true);
			return;
		}
		m_Status = Wui::TrFormat("panel.texture.status.reset",
			"Deleted {asset}: the source is back to the default settings and was re-baked.",
			{ { "asset", m_AssetLogical } });
		m_StatusIsError = false;
		RefreshArtifactState(true);
		if (UploadArtifactFromDisk())
		{
			m_BakedRevision = m_PreviewRevision;
			m_PreviewState = PreviewState::Baked;
			m_PreviewDetail.clear();
		}
		if (m_Ctx)
			m_Ctx->RecordOp("texture", "reset", m_AssetLogical, "deleted .wtex + rebaked defaults");
	}


void TextureSettingsPanel::DrawResetConfirmModal(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host){
		const Wui::WuiId modalId = Wui::HashId("texture.reset.modal");
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId;
		frameDesc.Title = Wui::Tr("panel.texture.reset.title", "Reset to default settings?");
		frameDesc.Size = { 520.0f, 210.0f };
		Wui::WuiRect frame;
		bool escapePressed = false;
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, theme))
		{
			m_ResetConfirmOpen = false;
			host.SetPanelModalOwner(std::string());
			return;
		}
		const float x = frame.X + 16.0f;
		const float width = frame.W - 32.0f;
		Wui::Label(ctx, { x, frame.Y + 52.0f },
			EllipsizeToWidth(ctx,
				m_Container
					? Wui::TrFormat("panel.texture.reset.body_container", "Reset {asset} settings to defaults?",
						{ { "asset", m_AssetLogical } })
					: Wui::TrFormat("panel.texture.reset.body", "Delete {asset}?",
						{ { "asset", m_AssetLogical } }),
				width, 14.0f),
			theme.Text, 14.0f);
		Wui::LabelWrapped(ctx, { x, frame.Y + 78.0f },
				m_Container
					? Wui::Tr("panel.texture.reset.body2_container",
						"Resets usage/compression/sampling settings to engine defaults (usage = color, BC7) while keeping the embedded image bytes and AssetId, then re-bakes.")
					: Wui::Tr("panel.texture.reset.body2",
						"The source image keeps working with the engine defaults (usage = color, BC7); the "
						"artifact is re-baked and the material texture cache is flushed."),
			width, theme.TextMuted, theme.FontSizeSmall, theme);
		const Wui::ModalResult result = Wui::ModalFooter(ctx, frame,
			m_Container
				? Wui::Tr("panel.texture.reset.confirm_container", "Reset Settings")
				: Wui::Tr("panel.texture.reset.confirm", "Delete .wtex"),
			Wui::Tr("panel.texture.reset.cancel", "Cancel"),
			Wui::HashId("texture.reset.ok"), Wui::HashId("texture.reset.cancel"), true, theme);
		const bool confirmed = result == Wui::ModalResult::Confirm;
		const bool cancelled = result == Wui::ModalResult::Cancel || escapePressed;
		if (confirmed || cancelled)
			m_ResetConfirmOpen = false;
		Wui::EndModalFrame(ctx);
		if (confirmed)
		{
			if (ctx.Modal() == modalId)
				ctx.ClearModal();
			host.SetPanelModalOwner(std::string());
			ResetAssetToDefaults();
		}
		else if (cancelled)
		{
			if (ctx.Modal() == modalId)
				ctx.ClearModal();
			host.SetPanelModalOwner(std::string());
		}
	}

}
