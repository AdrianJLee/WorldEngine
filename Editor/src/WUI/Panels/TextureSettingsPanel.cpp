#include "WUI/Common/EditorViewState.h"
#include "TextureSettingsPanel_Internal.h"
#include "MaterialEditorPanel_DraftIO.h"
#include "World/Core/KeyCodes.h"
#include "World/WUI/WuiContext.h"
#include <sstream>
#include "WUI/Common/PanelTargets.h"
#include "WUI/Common/ThemeAssetProtection.h"

namespace World
{

using namespace TextureSettingsPanelDetail;

namespace TextureSettingsPanelDetail
{
float TextureActionBarHeight(const Wui::WuiContext& ctx, const Wui::WuiTheme& theme, float width);

namespace
{
	struct SourceActions
	{
		std::string Label = Wui::Tr("panel.texture.source", "Import source");
		std::string Browse = Wui::Tr("panel.texture.source.browse", "Replace…");
		std::string Reveal = Wui::Tr("panel.texture.source.reveal", "Show in Explorer");
		float BrowseWidth = 0.0f;
		float RevealWidth = 0.0f;
		bool StackLabel = false;
		bool StackButtons = false;

		SourceActions(const Wui::WuiContext& ctx, const Wui::WuiTheme& theme, float width)
		{
			const auto buttonWidth = [&](const std::string& text)
			{
				return std::ceil(ctx.MeasureTextWidth(text, theme.FontSizeTitle)) + 2.0f * theme.Pad;
			};
			BrowseWidth = buttonWidth(Browse);
			RevealWidth = buttonWidth(Reveal);
			const float buttonsWidth = BrowseWidth + theme.PadSmall + RevealWidth;
			StackButtons = buttonsWidth > width;
			StackLabel = buttonsWidth + theme.PadSmall + ctx.MeasureTextWidth(Label, theme.FontSizeBody) > width;
			if (StackButtons)
				BrowseWidth = RevealWidth = width;
			else if (StackLabel)
				BrowseWidth += width - buttonsWidth;
		}
	};

	std::string ThemeReadOnlyHint()
	{
		return Wui::Tr("panel.theme.asset_read_only", "This theme asset is read-only. Copy it to a writable project folder to edit it.");
	}

	void ReadOnlyTextureValue(Wui::WuiContext& ctx, Wui::WuiId id, const Wui::WuiRect& rect,
		const Wui::WuiTheme& theme, const std::string& label, const std::string& value)
	{
		Wui::PanelBackground(ctx, rect, theme.PanelBg, theme.Radius);
		Wui::LiteralLabel(ctx, {rect.X + theme.Pad, rect.Y, std::max(0.f, rect.W - 2 * theme.Pad), rect.H},
			EllipsizeToWidth(ctx, value, rect.W - 2 * theme.Pad, theme.FontSizeBody), theme.TextMuted, theme.FontSizeBody);
		Wui::WuiAccessNode node;
		node.Id = id;
		node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
		node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
		node.Kind = "text";
		node.Label = label;
		node.Value = value;
		node.Tooltip = value + "\n" + ThemeReadOnlyHint();
		node.Rect = rect;
		node.Interactive = node.Enabled = false;
		node.Localized = true;
		Wui::WuiAccessibility::Get().Register(node);
		Wui::Tooltip(ctx, rect, node.Tooltip);
	}
}

double WallClockSeconds(){
			return std::chrono::duration<double>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}


std::string TrimAscii(const std::string& text){
			const auto notSpace = [](unsigned char character) { return std::isspace(character) == 0; };
			std::string trimmed = text;
			trimmed.erase(trimmed.begin(), std::find_if(trimmed.begin(), trimmed.end(), notSpace));
			trimmed.erase(std::find_if(trimmed.rbegin(), trimmed.rend(), notSpace).base(), trimmed.end());
			return trimmed;
		}


bool ReadFileBytes(const std::filesystem::path& path, std::vector<uint8_t>& out, std::string& error){
			std::ifstream input(path, std::ios::binary);
			if (!input.is_open())
			{
				error = "cannot read " + path.generic_string();
				return false;
			}
			out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
			return true;
		}


bool WriteFileBytesAtomic(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, std::string& error){
			if (Editor::IsProtectedThemeAsset(path)) { error = ThemeReadOnlyHint(); return false; }
			std::error_code directoryError;
			if (!path.parent_path().empty())
				std::filesystem::create_directories(path.parent_path(), directoryError);
			const std::filesystem::path temporary = path.string() + ".tmp-write";
			{
				std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
				if (!output.is_open())
				{
					error = "cannot write " + temporary.generic_string();
					return false;
				}
				output.write(reinterpret_cast<const char*>(bytes.data()),
					static_cast<std::streamsize>(bytes.size()));
			}
			std::error_code renameError;
			std::filesystem::rename(temporary, path, renameError);
			if (renameError)
			{
				std::error_code removeError;
				std::filesystem::remove(path, removeError);
				renameError.clear();
				std::filesystem::rename(temporary, path, renameError);
			}
			if (renameError)
			{
				error = "cannot replace " + path.generic_string() + ": " + renameError.message();
				std::error_code cleanupError;
				std::filesystem::remove(temporary, cleanupError);
				return false;
			}
			return true;
		}


bool WriteTextFileAtomic(const std::filesystem::path& path, const std::string& text, std::string& error){
			const std::vector<uint8_t> bytes(text.begin(), text.end());
			return WriteFileBytesAtomic(path, bytes, error);
		}


std::string EllipsizeToWidth(const Wui::WuiContext& ctx, std::string_view text, float maxWidth, float fontSize){
			if (maxWidth <= 0.0f || text.empty())
				return std::string();
			if (ctx.MeasureTextWidth(text, fontSize) <= maxWidth)
				return std::string(text);
			std::string result(text);
			while (!result.empty())
			{
				size_t cut = result.size() - 1;
				while (cut > 0 && (static_cast<unsigned char>(result[cut]) & 0xC0u) == 0x80u)
					--cut;
				result.resize(cut);
				if (ctx.MeasureTextWidth(result + "…", fontSize) <= maxWidth)
					return result + "…";
			}
			return std::string();
		}


std::string UpperAscii(std::string text){
			std::transform(text.begin(), text.end(), text.begin(),
				[](unsigned char c) { return static_cast<char>(std::toupper(c)); });
			return text;
		}


void RevealPathInExplorer(const std::filesystem::path& path){
			if (path.empty())
				return;
			const std::wstring parameters = L"/select,\"" + std::filesystem::absolute(path).wstring() + L"\"";
			const HINSTANCE result = ShellExecuteW(nullptr, L"open", L"explorer.exe", parameters.c_str(),
				nullptr, SW_SHOWNORMAL);
			if (reinterpret_cast<intptr_t>(result) <= 32)
				WLD_CORE_WARN("[texture] cannot reveal '{0}' in Explorer (error {1})", path.string(),
					reinterpret_cast<intptr_t>(result));
		}

}
namespace Editor
{
TextureSettingsRequests& TextureSettingsRequests::Get(){
			static TextureSettingsRequests requests;
			return requests;
		}


void TextureSettingsRequests::Request(const std::string& logicalPath, Kind kind){
			if (logicalPath.empty())
				return;
			m_Logical = logicalPath;
			m_Kind = kind;
			m_Pending = true;
		}


bool TextureSettingsRequests::Take(std::string& outLogicalPath, Kind& outKind){
			if (!m_Pending)
				return false;
			outLogicalPath = m_Logical;
			outKind = m_Kind;
			m_Logical.clear();
			m_Pending = false;
			return true;
		}


std::filesystem::path ResolveTextureDiskPath(const std::filesystem::path& contentRoot, const std::string& logicalPath){
			if (logicalPath.empty())
				return {};
			std::string norm = logicalPath;
			std::replace(norm.begin(), norm.end(), '\\', '/');
			if (norm.rfind("engine/content/", 0) == 0 || norm.rfind("Engine/content/", 0) == 0)
			{
				const std::filesystem::path& engineRoot = World::Paths::EngineContentRoot();
				const std::filesystem::path& base = !engineRoot.empty() ? engineRoot : contentRoot;
				return base / std::filesystem::path(norm.substr(15));
			}
			if (norm.rfind("engine/", 0) == 0 || norm.rfind("Engine/", 0) == 0)
			{
				const std::filesystem::path& engineRoot = World::Paths::EngineContentRoot();
				const std::filesystem::path& base = !engineRoot.empty() ? engineRoot : contentRoot;
				return base / std::filesystem::path(norm.substr(7));
			}
			const std::filesystem::path rel(norm);
			if (rel.is_absolute())
				return rel;
			return contentRoot / rel;
		}


std::string AssetLogicalForTexturePath(const std::string& logicalPath){
			if (IsTextureAssetPath(logicalPath))
				return logicalPath;
			if (TextureCompiler::IsTextureSourceExtension(LowerExtension(logicalPath)))
				return TextureAssetPathForSource(logicalPath);
			return {};
		}


bool ResolveDeclaredSource(const std::string& declaredText, std::string& outLogical, std::string& outError){
			outLogical.clear();
			outError.clear();
			const std::filesystem::path declared(declaredText);
			bool escapes = declared.is_absolute() || declared.has_root_name();
			for (const std::filesystem::path& part : declared)
				if (part == "..")
					escapes = true;
			if (escapes)
			{
				outError = "source must be a content-root relative path without '..'";
				return false;
			}
			if (!TextureCompiler::IsTextureSourceExtension(LowerExtension(declared)))
			{
				outError = "source '" + declaredText + "' is not a supported image extension";
				return false;
			}
			outLogical = declared.generic_string();
			return true;
		}


static TextureAssetDocument ReadTextureDocument(const std::filesystem::path& contentRoot,
		const std::string& logicalPath, std::string* originalBytes){
			if (originalBytes) originalBytes->clear();
			TextureAssetDocument document;
			const std::string assetLogical = AssetLogicalForTexturePath(logicalPath);
			if (assetLogical.empty())
			{
				document.Valid = false;
				document.Error = "'" + logicalPath + "' is not a .wtex asset (or its source image)";
				return document;
			}
			const std::filesystem::path assetFile = ResolveTextureDiskPath(contentRoot, assetLogical);
			std::error_code existsError;
			document.Exists = std::filesystem::is_regular_file(assetFile, existsError);
			if (!document.Exists)
				return document;
			TextureAssetFile file;
			std::string error;
			const bool loaded = originalBytes
				? AssetDraftIO::Read(assetFile, *originalBytes) && ParseTextureAssetBytes(
					std::vector<uint8_t>(originalBytes->begin(), originalBytes->end()), file, error)
				: LoadTextureAssetFile(assetFile, file, error);
			if (!loaded)
			{
				document.Valid = false;
				document.Error = error.empty() ? assetFile.u8string() : error;
				return document;
			}
			document.Settings = file.Settings;
			document.Payload = file.Payload;
			document.Container = !file.Payload.empty();
			document.LegacySource = file.LegacySource;
			return document;
		}


TextureAssetDocument LoadTextureAssetDocument(const std::filesystem::path& contentRoot, const std::string& logicalPath){
			return ReadTextureDocument(contentRoot, logicalPath, nullptr);
		}


bool ResolveTextureSource(const std::filesystem::path& contentRoot, const std::string& logicalPath, const TextureImportSettings& settings, TextureSourceResolution& out){
			out = TextureSourceResolution {};
			if (logicalPath.empty())
			{
				out.Error = "no texture path";
				return false;
			}
			if (!IsTextureAssetPath(logicalPath))
			{
				if (!TextureCompiler::IsTextureSourceExtension(LowerExtension(logicalPath)))
				{
					out.Error = "'" + logicalPath + "' is not a texture asset or a supported image";
					return false;
				}
				out.BytesLogical = logicalPath;
				out.ImportSourceLogical = logicalPath;
				return true;
			}
			const TextureAssetDocument assetLogicalDoc = LoadTextureAssetDocument(contentRoot, logicalPath);
			out.AssetExists = assetLogicalDoc.Exists;
			out.Container = assetLogicalDoc.Container;
			if (!assetLogicalDoc.Valid)
			{
				out.Error = assetLogicalDoc.Error;
				return false;
			}
			if (!settings.Source.empty())
			{
				std::string declared;
				std::string declaredError;
				if (ResolveDeclaredSource(settings.Source, declared, declaredError))
					out.ImportSourceLogical = declared;
				else if (!assetLogicalDoc.Container)
				{
					out.Error = declaredError;
					return false;
				}
			}
			else
			{
				const std::filesystem::path asset(logicalPath);
				for (const char* extension : kSourceCandidates)
				{
					const std::filesystem::path candidate =
						asset.parent_path() / (asset.stem().string() + extension);
					std::error_code existsError;
					if (std::filesystem::is_regular_file(
						ResolveTextureDiskPath(contentRoot, candidate.generic_string()), existsError))
					{
						out.ImportSourceLogical = candidate.generic_string();
						break;
					}
				}
			}
			if (!out.ImportSourceLogical.empty())
			{
				std::error_code existsError;
				if (!std::filesystem::is_regular_file(
					ResolveTextureDiskPath(contentRoot, out.ImportSourceLogical), existsError))
					out.ImportSourceLogical.clear();
			}
			if (assetLogicalDoc.Container)
			{
				out.Embedded = true;
				out.BytesLogical = logicalPath;
				return true;
			}
			if (out.ImportSourceLogical.empty())
			{
				out.Error = "no source image (old-style settings file: re-import it as a single file)";
				return false;
			}
			out.BytesLogical = out.ImportSourceLogical;
			return true;
		}


bool ResolveTextureSourceLogical(const std::filesystem::path& contentRoot, const std::string& logicalPath, const TextureImportSettings& settings, std::string& outSourceLogical, std::string& outError){
			TextureSourceResolution resolution;
			if (!ResolveTextureSource(contentRoot, logicalPath, settings, resolution))
			{
				outSourceLogical.clear();
				outError = resolution.Error;
				return false;
			}
			outSourceLogical = resolution.BytesLogical;
			outError.clear();
			return true;
		}


bool ValidateTextureSourceText(const std::filesystem::path& contentRoot, const std::string& text, std::string& outError){
			outError.clear();
			const std::string trimmed = TrimAscii(text);
			if (trimmed.empty())
				return true;
			const std::filesystem::path declared(trimmed);
			if (!declared.is_absolute())
			{
				bool escapes = declared.has_root_name();
				for (const std::filesystem::path& part : declared)
					if (part == "..")
						escapes = true;
				if (escapes)
				{
					outError = Wui::Tr("panel.texture.source.error.relative",
						"must be a content-root relative path without '..' or a valid external file path");
					return false;
				}
			}
			if (!TextureCompiler::IsTextureSourceExtension(LowerExtension(declared)))
			{
				outError = Wui::Tr("panel.texture.source.error.extension",
					"must be an image (.png / .jpg / .jpeg / .tga / .bmp)");
				return false;
			}
			std::error_code existsError;
			const std::filesystem::path diskPath = declared.is_absolute()
				? declared : ResolveTextureDiskPath(contentRoot, declared.generic_string());
			if (!std::filesystem::is_regular_file(diskPath, existsError))
			{
				outError = Wui::TrFormat("panel.texture.source.error.missing",
					"source image not found: {path}", { { "path", declared.generic_string() } });
				return false;
			}
			return true;
		}


TextureArtifactStatus InspectTextureArtifact(const std::filesystem::path& contentRoot, const std::string& sourceLogical, const TextureImportSettings* settingsOverride){
			TextureArtifactStatus status;
			status.SourceLogical = sourceLogical;
			if (sourceLogical.empty())
			{
				status.State = TextureArtifactState::NoSource;
				status.Detail = "no source image";
				return status;
			}
			const std::filesystem::path sourceFile = ResolveTextureDiskPath(contentRoot, sourceLogical);
			std::error_code existsError;
			if (!std::filesystem::is_regular_file(sourceFile, existsError))
			{
				status.State = TextureArtifactState::NoSource;
				status.Detail = "source image not found: " + sourceLogical;
				return status;
			}

			TextureImportSettings settings;
			TextureAssetDocument document;
			bool container = false;
			if (IsTextureAssetPath(sourceLogical))
			{
				document = LoadTextureAssetDocument(contentRoot, sourceLogical);
				if (!document.Valid)
				{
					status.State = TextureArtifactState::Invalid;
					status.Detail = document.Error;
					return status;
				}
				container = document.Container;
			}
			else
			{
				const std::string siblingAsset = TextureAssetPathForSource(sourceLogical);
				std::error_code siblingError;
				if (std::filesystem::is_regular_file(
					ResolveTextureDiskPath(contentRoot, siblingAsset), siblingError))
					return InspectTextureArtifact(contentRoot, siblingAsset, settingsOverride);
			}
			if (settingsOverride != nullptr)
				settings = *settingsOverride;
			else if (container)
				settings = document.Settings;

			const std::filesystem::path artifactFile = ArtifactPathForSource(sourceFile);
			std::vector<uint8_t> artifactBytes;
			std::string readError;
			if (!ReadFileBytes(artifactFile, artifactBytes, readError)
				&& !ReadFileBytes(LegacyArtifactPathForSource(sourceFile), artifactBytes, readError))
			{
				status.State = TextureArtifactState::NoArtifact;
				status.Detail = "no artifact yet: " + artifactFile.filename().generic_string();
				return status;
			}
			TextureArtifactHeader header;
			std::string parseError;
			if (!ParseTextureArtifactHeader(artifactBytes.data(), artifactBytes.size(), header, parseError))
			{
				status.State = TextureArtifactState::Invalid;
				status.Detail = parseError;
				return status;
			}
			status.Header = header;

			std::vector<uint8_t> sourceBytes;
			if (container)
				sourceBytes = document.Payload;
			else if (!ReadFileBytes(sourceFile, sourceBytes, readError))
			{
				status.State = TextureArtifactState::Invalid;
				status.Detail = readError;
				return status;
			}
			const Crypto::Sha256Digest digest = Crypto::Sha256(sourceBytes);
			if (std::memcmp(digest.Bytes, header.SourceSha256, sizeof(digest.Bytes)) != 0)
			{
				status.State = TextureArtifactState::Stale;
				status.Detail = "source image changed since the last bake";
				return status;
			}
			if (header.SettingsHash != settings.Hash())
			{
				status.State = TextureArtifactState::Stale;
				status.Detail = "settings changed since the last bake";
				return status;
			}
			status.State = TextureArtifactState::Fresh;
			return status;
		}


bool CreateTextureAssetForSource(const std::filesystem::path& contentRoot, const std::string& sourceLogical, std::string* outAssetLogical, std::string& outError){
			outError.clear();
			if (outAssetLogical)
				outAssetLogical->clear();
			const std::string assetLogical = TextureAssetPathForSource(sourceLogical);
			if (assetLogical.empty() || !IsTextureAssetPath(assetLogical))
			{
				outError = "cannot derive a .wtex path from '" + sourceLogical + "'";
				return false;
			}
			const std::filesystem::path sourceFile = ResolveTextureDiskPath(contentRoot, sourceLogical);
			std::error_code existsError;
			if (!std::filesystem::is_regular_file(sourceFile, existsError))
			{
				outError = "source image not found: " + sourceLogical;
				return false;
			}
			const std::filesystem::path assetFile = ResolveTextureDiskPath(contentRoot, assetLogical);
			if (IsProtectedThemeAsset(assetFile))
			{
				outError = ThemeReadOnlyHint();
				return false;
			}
			if (std::filesystem::exists(assetFile, existsError))
			{
				outError = "texture asset already exists: " + assetLogical;
				return false;
			}
			std::vector<uint8_t> payload;
			std::string readError;
			if (!ReadFileBytes(sourceFile, payload, readError) || payload.empty())
			{
				outError = readError.empty() ? ("empty source image: " + sourceLogical) : readError;
				return false;
			}
			TextureAssetFile container;
			container.Settings = TextureImportSettings {};
			container.Payload = std::move(payload);
			std::string saveError;
			if (!SaveTextureAssetFile(assetFile, container, saveError))
			{
				outError = saveError;
				return false;
			}
			if (outAssetLogical)
				*outAssetLogical = assetLogical;
			WLD_CORE_INFO("[texture] created single-file texture asset {0} for {1} ({2} bytes embedded)",
				assetLogical, sourceLogical, container.Payload.size());
			return true;
		}


bool EnsureTextureAssetForSource(const std::filesystem::path& contentRoot, const std::string& sourceLogical, std::string* outAssetLogical, bool* outCreated, std::string& outError){
			outError.clear();
			const std::string assetLogical = TextureAssetPathForSource(sourceLogical);
			if (assetLogical.empty() || !IsTextureAssetPath(assetLogical))
			{
				outError = "cannot derive a .wtex path from '" + sourceLogical + "'";
				return false;
			}
			if (outAssetLogical)
				*outAssetLogical = assetLogical;
			std::error_code existsError;
			if (std::filesystem::is_regular_file(ResolveTextureDiskPath(contentRoot, assetLogical), existsError))
			{
				if (outCreated)
					*outCreated = false;
				return true;
			}
			std::string asset;
			if (!CreateTextureAssetForSource(contentRoot, sourceLogical, &asset, outError))
				return false;
			if (outAssetLogical)
				*outAssetLogical = asset;
			if (outCreated)
				*outCreated = true;
			return true;
		}

}


TextureSettingsPanel::TextureSettingsPanel(){
		m_ContentRoot = World::Paths::AssetRoot();
		m_BakeThread = std::thread([this] { PreviewBakeWorkerLoop(); });
	}


TextureSettingsPanel::~TextureSettingsPanel(){
		if (m_AsyncSourceFuture.valid())
			m_AsyncSourceFuture.wait();
		if (m_AsyncArtifactFuture.valid())
			m_AsyncArtifactFuture.wait();
		{
			std::lock_guard<std::mutex> lock(m_BakeMutex);
			m_BakeThreadStop = true;
		}
		m_BakeCv.notify_all();
		if (m_BakeThread.joinable())
			m_BakeThread.join();
		InvalidatePreviewTextures();
	}


void TextureSettingsPanel::EnsureContentRoot(){
		if (m_ContentRoot.empty())
			m_ContentRoot = World::Paths::AssetRoot();
	}


std::string TextureSettingsPanel::AssetAbsolutePath() const{
		return Editor::ResolveTextureDiskPath(m_ContentRoot, m_AssetLogical).string();
	}


std::string TextureSettingsPanel::SourceAbsolutePath() const{
		return Editor::ResolveTextureDiskPath(m_ContentRoot, m_SourceLogical).string();
	}


std::string TextureSettingsPanel::ArtifactAbsolutePath() const{
		const std::string source = SourceAbsolutePath();
		return source.empty() ? std::string()
			: ArtifactPathForSource(std::filesystem::path(source)).string();
	}


void TextureSettingsPanel::RequestOpenAsset(const std::string& logicalPath, bool resetConfirm){
		EnsureContentRoot();
		std::string normalized = logicalPath;
		std::replace(normalized.begin(), normalized.end(), '\\', '/');
		if (!IsTextureAssetPath(normalized))
		{
			const std::string extension = LowerExtension(normalized);
			for (const char* candidate : kSourceCandidates)
			{
				if (extension == candidate)
				{
					normalized = TextureAssetPathForSource(normalized);
					break;
				}
			}
		}
		normalized = std::filesystem::path(normalized).lexically_normal().generic_string();
		if (normalized.empty())
			return;
		if (normalized != m_AssetLogical)
		{
			auto& active = static_cast<EditorTextureEditSession&>(*this);
			if (!m_AssetLogical.empty() && m_Loaded)
			{
				const std::string previous = m_AssetLogical;
				// Clean documents do not need a copy of the full embedded image.
				if (!m_Dirty)
				{
					std::vector<uint8_t>().swap(m_Payload);
					m_Loaded = false;
				}
				m_Inactive.insert_or_assign(previous, std::move(active));
			}
			auto session = m_Inactive.extract(normalized);
			active = session.empty() ? EditorTextureEditSession {} : std::move(session.mapped());
			m_AssetLogical = normalized;
			m_ResetConfirmOpen = false;
			m_PanActive = false;
			ResetTexturePreview();
		}
		m_PendingResetConfirm = resetConfirm;
		WLD_CORE_INFO("[texture] settings panel: open '{0}'{1}", m_AssetLogical,
			resetConfirm ? " (reset confirm)" : "");
	}


bool TextureSettingsPanel::CanDocumentHistory(bool redo) const{
		return m_Loaded && !m_ResetConfirmOpen && (redo ? !m_Redo.empty() : !m_Undo.empty())
			&& !Editor::IsProtectedThemeAsset(AssetAbsolutePath());
	}


bool TextureSettingsPanel::HandleDocumentHistory(bool redo){
		if (CanDocumentHistory(redo)) MoveHistory(redo);
		return true;
	}


bool TextureSettingsPanel::OnShortcut(uint32_t key, bool ctrl, bool shift, bool alt){
		if (!ctrl || alt || !m_Loaded || Wui::WuiTextFocus::Get().BlocksShortcuts()
			|| Editor::IsProtectedThemeAsset(AssetAbsolutePath())) return false;
		if (key != KeyCodes::Z && key != KeyCodes::Y) return false;
		HandleDocumentHistory(shift || key == KeyCodes::Y);
		return true;
	}


void TextureSettingsPanel::CollectDrafts(PanelHost& host, std::vector<EditorDraft>& out){
		const auto collect = [&](const EditorTextureEditSession& session){
			if (!session.m_Dirty) return;
			const std::string path = session.m_AssetLogical;
			out.push_back({ path, path, session.m_EditRevision,
				[this, path, &host](std::string& error){
					const auto previous = m_AssetLogical;
					if (previous != path) RequestOpenAsset(path);
					m_Ctx = nullptr;
					SaveAndBake(false, host);
					const bool saved = !m_Dirty && !m_StatusIsError;
					if (!saved) error = m_Status;
					if (previous != path) RequestOpenAsset(previous);
					return saved;
				},
				[this, path]{
					if (path != m_AssetLogical) { m_Inactive.erase(path); return; }
					const auto check = Editor::LoadTextureAssetDocument(m_ContentRoot, path);
					if (!check.Valid || (m_AssetFileExists && !check.Exists))
					{
						m_Status = check.Error.empty() ? path : check.Error;
						m_StatusIsError = true;
						return;
					}
					ResetTexturePreview();
					ReloadFromDisk(false);
					SetTextureBaseline(true);
				},
				[this, path]{
					const auto& session = path == m_AssetLogical
						? static_cast<const EditorTextureEditSession&>(*this) : m_Inactive.at(path);
					std::ostringstream view;
					view.precision(9);
					view << static_cast<int>(session.m_Channel) << " " << session.m_ZoomFactor << " "
						<< session.m_CenterU << " " << session.m_CenterV << " " << session.m_BaselineDigest;
					const std::string payload(session.m_Payload.begin(), session.m_Payload.end());
					auto baseline = session.m_Baseline;
					auto draft = session.m_Settings;
					baseline.Source.clear();
					draft.Source.clear();
					return AssetDraftIO::Pack({ baseline.Serialize(), draft.Serialize(), session.m_Baseline.Source,
						session.m_Settings.Source, session.m_SourceBuffer, view.str(), session.m_AssetFileExists ? "1" : "0", payload });
				} });
		};
		collect(*this);
		for (const auto& item : m_Inactive) collect(item.second);
	}


bool TextureSettingsPanel::RestoreDraft(PanelHost&, const std::string& key, const std::string& bytes, std::string& error){
		std::string baseline, settings, originalPath, draftPath, source, view, exists, payload;
		TextureImportSettings original, draft;
		if (!IsTextureAssetPath(key)
			|| !AssetDraftIO::Unpack(bytes, { &baseline, &settings, &originalPath, &draftPath, &source, &view, &exists, &payload })
			|| !TextureImportSettings::Parse(baseline, original, error)
			|| !TextureImportSettings::Parse(settings, draft, error)) return false;
		original.Source = std::move(originalPath);
		draft.Source = std::move(draftPath);
		int channel = 0;
		float zoom = 1, u = 0, v = 0;
		std::istringstream values(view);
		if (!(values >> channel >> zoom >> u >> v) || channel < 0 || channel > 4
			|| !std::isfinite(zoom) || zoom <= 0 || !std::isfinite(u) || !std::isfinite(v)) return false;
		RequestOpenAsset(key);
		ReloadFromDisk(false);
		m_Channel = static_cast<PreviewChannel>(channel);
		m_ZoomFactor = zoom;
		m_CenterU = u;
		m_CenterV = v;
		m_AssetFileExists = exists == "1";
		m_BaselineDigest.clear();
		values >> m_BaselineDigest;
		m_Payload.assign(payload.begin(), payload.end());
		m_Container = !m_Payload.empty();
		m_LegacyAsset = m_AssetFileExists && !m_Container;
		if (m_Container) m_SourceLogical = key;
		m_LoadedSourceText = original.Source;
		m_HistoryHead = m_Baseline = std::move(original);
		m_Settings = std::move(draft);
		m_SourceBuffer = m_Settings.Source;
		m_SourceInput = {};
		if (source != m_SourceBuffer)
			m_SourceInput = { std::move(source), m_SourceBuffer, {}, true };
		m_Loaded = true;
		MarkSettingsDirty("restore");
		m_Dirty = true;
		CheckTextureBaseline();
		ResetTexturePreview();
		return true;
	}


void TextureSettingsPanel::ResetTexturePreview(){
		m_PreviewSourceLogical.clear();
		m_PreviewSourcePixels.clear();
		m_SourceWidth = m_SourceHeight = m_PreviewSourceWidth = m_PreviewSourceHeight = 0;
		m_PreviewSourceValid = m_PreviewSourceStampValid = m_PreviewSourceEmbedded = false;
		m_Artifact = {};
		m_ArtifactStampsValid = false;
		m_NextSyncCheck = m_NextArtifactCheck = 0.0;
		m_BakedRevision = 0;
		m_PreviewState = PreviewState::Idle;
		m_PreviewDetail.clear();
		m_LoadDiskArtifactRequested = !m_Dirty;
		InvalidatePreviewTextures();
		// Never reuse an in-flight serial, even on A -> B -> A.
		TouchPreviewRevision();
	}


void TextureSettingsPanel::SetTextureBaseline(bool clearHistory){
		m_Baseline = m_HistoryHead = m_Settings;
		if (clearHistory)
		{
			m_Undo.clear();
			m_Redo.clear();
		}
	}


bool TextureSettingsPanel::CheckTextureBaseline(std::string* verifiedBytes, TextureImportSettings* mergeBase){
		std::string bytes;
		const auto disk = Editor::ReadTextureDocument(m_ContentRoot, m_AssetLogical, &bytes);
		const bool sameDocument = m_Loaded && disk.Valid && disk.Exists == m_AssetFileExists
			&& (!disk.Exists || (disk.Payload == m_Payload && disk.Settings.Source == m_Baseline.Source));
		const bool settingsChanged = disk.Exists && disk.Settings.Serialize() != m_Baseline.Serialize();
		const bool bytesChanged = disk.Exists && !m_BaselineDigest.empty() && Crypto::Sha256Hex(Crypto::Sha256(
			reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size())) != m_BaselineDigest;
		// Only an Apply may rebase. A Reset or a change to the actual image,
		// identity, source, or unrecognised header bytes requires explicit review.
		const bool canMerge = mergeBase && sameDocument && settingsChanged && disk.Container && m_Container
			&& disk.Settings.Identity.IsValid() && disk.Settings.Identity == m_Baseline.Identity
			&& m_Settings.Identity == m_Baseline.Identity && m_Settings.Source == m_Baseline.Source
			&& bytes.compare(0, bytes.size() - disk.Payload.size(), disk.Settings.Serialize() +
				kTextureAssetPayloadMarker + "\n") == 0;
		if (!sameDocument || ((settingsChanged || bytesChanged) && !canMerge))
		{
			m_DiskChanged = true;
			m_Status = disk.Error.empty() ? Wui::Tr("panel.texture.status.disk_changed",
				"The .wtex changed on disk. Your edits were kept.") : disk.Error;
			m_StatusIsError = true;
			return false;
		}
		if (mergeBase) *mergeBase = canMerge ? disk.Settings : m_Baseline;
		if (verifiedBytes) *verifiedBytes = std::move(bytes);
		return true;
	}


void TextureSettingsPanel::MoveHistory(bool redo){
		auto& from = redo ? m_Redo : m_Undo;
		auto& to = redo ? m_Undo : m_Redo;
		if (from.empty()) return;
		to.push_back(m_Settings);
		m_Settings = std::move(from.back());
		from.pop_back();
		m_Settings.Identity = m_Baseline.Identity;
		++m_EditRevision;
		m_HistoryHead = m_Settings;
		m_SourceBuffer = m_Settings.Source;
		m_SourceError.clear();
		m_Dirty = m_Settings.Serialize() != m_Baseline.Serialize() || m_Settings.Source != m_Baseline.Source;
		m_Status.clear();
		ResetTexturePreview();
	}


void TextureSettingsPanel::ReloadFromDisk(bool keepStatus){
		EnsureContentRoot();
		m_LoadError.clear();
		m_DiskChanged = false;
		if (!keepStatus)
		{
			m_Status.clear();
			m_StatusIsError = false;
		}
		const std::filesystem::path assetFile = AssetAbsolutePath();
		std::string originalBytes;
		const auto document = Editor::ReadTextureDocument(m_ContentRoot, m_AssetLogical, &originalBytes);
		m_AssetFileExists = document.Exists;
		m_BaselineDigest = document.Valid && document.Exists ? Crypto::Sha256Hex(Crypto::Sha256(
			reinterpret_cast<const uint8_t*>(originalBytes.data()), originalBytes.size())) : std::string();
		if (!document.Valid)
		{
			m_LoadError = document.Error;
			m_Loaded = false;
			m_SourceLogical.clear();
			m_SourceBuffer.clear();
			m_Payload.clear();
			m_Container = false;
			m_LegacyAsset = false;
			m_ImportSourceLogical.clear();
			m_AssetFormNote.clear();
			m_Artifact = Editor::TextureArtifactStatus {};
			m_Artifact.State = Editor::TextureArtifactState::Invalid;
			m_Artifact.Detail = document.Error;
			return;
		}
		const bool newBaseline = m_Baseline.Serialize() != document.Settings.Serialize();
		m_Settings = document.Settings;
		SetTextureBaseline(newBaseline);
		m_Payload = document.Payload;
		m_Container = document.Container;
		m_LegacyAsset = document.Exists && !document.Container;
		m_Loaded = true;
		m_Dirty = false;
		m_SourceBuffer = m_Settings.Source;
		m_LoadedSourceText = TrimAscii(m_SourceBuffer);
		m_SourceError.clear();
		if (!m_Settings.Source.empty())
			Editor::ValidateTextureSourceText(m_ContentRoot, m_Settings.Source, m_SourceError);
		m_AssetStampValid = false;
		if (m_AssetFileExists)
		{
			std::error_code stampError;
			const std::filesystem::file_time_type stamp = std::filesystem::last_write_time(assetFile, stampError);
			if (!stampError)
			{
				m_AssetStamp = stamp;
				m_AssetStampValid = true;
			}
		}

		Editor::TextureSourceResolution resolution;
		m_LoadDiskArtifactRequested = true;
		TouchPreviewRevision();
		if (!Editor::ResolveTextureSource(m_ContentRoot, m_AssetLogical, m_Settings, resolution))
		{
			m_ImportSourceLogical.clear();
			m_SourceLogical.clear();
			m_Artifact = Editor::TextureArtifactStatus {};
			m_Artifact.State = Editor::TextureArtifactState::NoSource;
			m_Artifact.Detail = resolution.Error;
			m_AssetFormNote = m_LegacyAsset
				? Wui::Tr("panel.texture.form.legacy_broken",
					"Old-style settings file: no embedded source bytes and no source image — re-import "
					"the image to get a single-file asset.")
				: std::string();
			return;
		}
		m_SourceLogical = resolution.BytesLogical;
		m_ImportSourceLogical = resolution.ImportSourceLogical;
		m_AssetFormNote = resolution.Embedded
			? Wui::TrFormat("panel.texture.form.container",
				"Single-file asset: {bytes} bytes embedded; the import source is optional.",
				{ { "bytes", std::to_string(m_Payload.size()) } })
			: (m_LegacyAsset
				? Wui::Tr("panel.texture.form.legacy",
					"Old-style settings file (no embedded bytes). Press Apply to re-import it as a "
					"single-file asset.")
				: std::string());
		RefreshArtifactState();
	}


void TextureSettingsPanel::PollAsyncTextureWork(){
		using namespace std::chrono_literals;
		if (m_AsyncArtifactFuture.valid()
			&& m_AsyncArtifactFuture.wait_for(0ms) == std::future_status::ready)
		{
			AsyncArtifactInspectResult res = m_AsyncArtifactFuture.get();
			m_AsyncArtifactRunning = false;
			if (res.Revision == m_PreviewRevision && res.SourceLogical == m_SourceLogical && res.SettingsHash == m_Settings.Hash())
			{
				m_ArtifactStampsValid = true;
				m_ArtifactSettingsHash = res.SettingsHash;
				m_ArtifactArtifactExists = res.ArtifactExists;
				m_ArtifactSourceStamp = res.SourceStamp;
				m_ArtifactAssetStamp = res.AssetStamp;
				m_ArtifactArtifactStamp = res.ArtifactStamp;
				m_Artifact = std::move(res.Status);
				if (m_Artifact.State == Editor::TextureArtifactState::Fresh)
					m_LoadDiskArtifactRequested = true;
			}
		}
		if (m_AsyncSourceFuture.valid()
			&& m_AsyncSourceFuture.wait_for(0ms) == std::future_status::ready)
		{
			AsyncSourceDecodeResult res = m_AsyncSourceFuture.get();
			m_AsyncSourceRunning = false;
			const bool currentEmbedded = PreviewEmbedded();
			if (res.Revision == m_PreviewRevision && res.SourceLogical == m_SourceLogical && res.Embedded == currentEmbedded)
			{
				m_PreviewSourceLogical = res.SourceLogical;
				m_PreviewSourceEmbedded = res.Embedded;
				m_PreviewSourceStamp = res.Stamp;
				m_PreviewSourceStampValid = res.StampValid;
				m_SourceWidth = res.SourceWidth;
				m_SourceHeight = res.SourceHeight;
				m_PreviewSourcePixels = std::move(res.Pixels);
				m_PreviewSourceWidth = res.KeptWidth;
				m_PreviewSourceHeight = res.KeptHeight;
				m_PreviewSourceValid = res.Valid;
				WLD_CORE_INFO("[tex-preview] source '{0}'{1}: {2}x{3} (decoded async; {4}x{5} kept for the preview)",
					m_SourceLogical, currentEmbedded ? " (embedded payload)" : "", m_SourceWidth, m_SourceHeight,
					m_PreviewSourceWidth, m_PreviewSourceHeight);
				TouchPreviewRevision();
			}
		}
	}


void TextureSettingsPanel::RefreshArtifactState(bool force){
		if (m_SourceLogical.empty() || m_AsyncArtifactRunning)
			return;
		const double now = WallClockSeconds();
		if (!force && m_ArtifactStampsValid && now < m_NextArtifactCheck
			&& m_ArtifactSettingsHash == m_Settings.Hash())
			return;
		m_NextArtifactCheck = now + 0.5;

		const std::filesystem::path sourceFile = Editor::ResolveTextureDiskPath(m_ContentRoot, m_SourceLogical);
		const std::filesystem::path assetFile =
			Editor::ResolveTextureDiskPath(m_ContentRoot, TextureAssetPathForSource(m_SourceLogical));
		std::error_code stampError;
		const std::filesystem::file_time_type sourceStamp =
			std::filesystem::last_write_time(sourceFile, stampError);
		const bool assetExists = std::filesystem::is_regular_file(assetFile, stampError);
		const std::filesystem::file_time_type assetStamp = assetExists
			? std::filesystem::last_write_time(assetFile, stampError)
			: std::filesystem::file_time_type {};
		std::filesystem::path artifactStampPath = ArtifactPathForSource(sourceFile);
		if (!std::filesystem::is_regular_file(artifactStampPath, stampError))
			artifactStampPath = LegacyArtifactPathForSource(sourceFile);
		const bool artifactExists = std::filesystem::is_regular_file(artifactStampPath, stampError);
		const std::filesystem::file_time_type artifactStamp = artifactExists
			? std::filesystem::last_write_time(artifactStampPath, stampError)
			: std::filesystem::file_time_type {};
		const uint64_t settingsHash = m_Settings.Hash();
		if (!force && m_ArtifactStampsValid && m_ArtifactSettingsHash == settingsHash
			&& m_ArtifactArtifactExists == artifactExists && m_ArtifactSourceStamp == sourceStamp
			&& m_ArtifactAssetStamp == assetStamp && m_ArtifactArtifactStamp == artifactStamp)
			return;

		m_AsyncArtifactLogical = m_SourceLogical;
		m_AsyncArtifactRunning = true;
		const std::filesystem::path contentRoot = m_ContentRoot;
		const std::string sourceLogical = m_SourceLogical;
		const bool hasOverride = m_Dirty;
		const TextureImportSettings settingsCopy = m_Settings;
		m_AsyncArtifactFuture = std::async(std::launch::async,
			[revision = m_PreviewRevision, contentRoot, sourceLogical, hasOverride, settingsCopy, settingsHash,
			 artifactExists, sourceStamp, assetStamp, artifactStamp]() -> AsyncArtifactInspectResult
			{
				AsyncArtifactInspectResult res;
				res.Revision = revision;
				res.SourceLogical = sourceLogical;
				res.SettingsHash = settingsHash;
				res.ArtifactExists = artifactExists;
				res.SourceStamp = sourceStamp;
				res.AssetStamp = assetStamp;
				res.ArtifactStamp = artifactStamp;
				res.Status = Editor::InspectTextureArtifact(contentRoot, sourceLogical,
					hasOverride ? &settingsCopy : nullptr);
				return res;
			});
	}


void TextureSettingsPanel::TouchPreviewRevision(){
		++m_PreviewRevision;
		m_BakeDueSeconds = 0.0;
		m_DraftDirty = true;
	}


void TextureSettingsPanel::MarkSettingsDirty(const char* field){
		++m_EditRevision;
		m_Undo.push_back(m_HistoryHead);
		if (m_Undo.size() > 128) m_Undo.erase(m_Undo.begin());
		m_Redo.clear();
		if (m_Settings.EffectiveSrgb() != m_HistoryHead.EffectiveSrgb() || m_Settings.Source != m_HistoryHead.Source)
			m_PreviewSourceStampValid = false;
		m_HistoryHead = m_Settings;
		m_Dirty = m_Settings.Serialize() != m_Baseline.Serialize() || m_SourceBuffer != m_Baseline.Source;
		m_LoadDiskArtifactRequested = false;
		m_Status.clear();
		TouchPreviewRevision();
		RefreshArtifactState();
		if (m_Ctx)
			m_Ctx->RecordOp("texture", "edit", m_AssetLogical, field ? field : "");
	}


bool TextureSettingsPanel::PreviewEmbedded() const{
		return m_Container && !m_Payload.empty()
			&& (m_Settings.Source.empty() || m_Settings.Source == m_LoadedSourceText);
	}


std::filesystem::path TextureSettingsPanel::PreviewInputPath() const{
		if (PreviewEmbedded()) return Editor::ResolveTextureDiskPath(m_ContentRoot, m_AssetLogical);
		if (!m_Settings.Source.empty() && m_Settings.Source != m_LoadedSourceText)
			return m_ContentRoot / std::filesystem::path(m_Settings.Source);
		return m_SourceLogical.empty() ? std::filesystem::path()
			: Editor::ResolveTextureDiskPath(m_ContentRoot, m_SourceLogical);
	}


bool TextureSettingsPanel::CurrentSourceBytes(std::vector<uint8_t>& outBytes, std::string& outAbsoluteSource, bool& outEmbedded) const{
		outBytes.clear();
		outAbsoluteSource.clear();
		outEmbedded = false;
		if (PreviewEmbedded())
		{
			outBytes = m_Payload;
			outEmbedded = true;
			return true;
		}
		outAbsoluteSource = PreviewInputPath().string();
		return !outAbsoluteSource.empty();
	}


void TextureSettingsPanel::RefreshPreviewSource(){
		if (m_AsyncSourceRunning)
			return;
		const bool embedded = PreviewEmbedded();
		const auto bytesFile = PreviewInputPath();
		std::error_code stampError;
		const std::filesystem::file_time_type stamp = bytesFile.empty()
			? std::filesystem::file_time_type {}
			: std::filesystem::last_write_time(bytesFile, stampError);
		if (m_PreviewSourceStampValid && !stampError && m_PreviewSourceLogical == m_SourceLogical
			&& m_PreviewSourceEmbedded == embedded && stamp == m_PreviewSourceStamp)
			return;

		m_PreviewSourcePixels.clear();
		m_PreviewSourceWidth = 0;
		m_PreviewSourceHeight = 0;
		m_PreviewSourceValid = false;
		m_SourceWidth = 0;
		m_SourceHeight = 0;
		m_PreviewSourceStampValid = false;
		if (bytesFile.empty())
		{
			m_PreviewSourceLogical = m_SourceLogical;
			m_PreviewSourceEmbedded = embedded;
			m_PreviewSourceStamp = stamp;
			m_PreviewSourceStampValid = !stampError;
			TouchPreviewRevision();
			return;
		}

		m_AsyncSourceLogical = m_SourceLogical;
		m_AsyncSourceRunning = true;
		const std::string sourceLogical = m_SourceLogical;
		const bool srgb = m_Settings.EffectiveSrgb();
		std::vector<uint8_t> payloadCopy = embedded ? m_Payload : std::vector<uint8_t> {};
		const bool stampValid = !stampError;
		m_AsyncSourceFuture = std::async(std::launch::async,
			[revision = m_PreviewRevision, sourceLogical, embedded, bytesFile, stamp, stampValid, srgb,
			 payloadCopy = std::move(payloadCopy)]() -> AsyncSourceDecodeResult
			{
				AsyncSourceDecodeResult res;
				res.Revision = revision;
				res.SourceLogical = sourceLogical;
				res.Embedded = embedded;
				res.Stamp = stamp;
				res.StampValid = stampValid;
				const TextureData data = embedded
					? LoadTextureDataFromMemory(payloadCopy, /*flipVertically*/ false)
					: LoadTextureData(bytesFile.string(), /*flipVertically*/ false);
				if (data.Valid && data.Width > 0 && data.Height > 0 && !data.Pixels.empty())
				{
					res.SourceWidth = data.Width;
					res.SourceHeight = data.Height;
					res.Pixels = ResampleToMaxEdge(data.Pixels, data.Width, data.Height,
						kPreviewSourceMaxEdge, srgb, res.KeptWidth, res.KeptHeight);
					res.Valid = true;
				}
				return res;
			});
	}


TextureSettingsPanel::PreviewRegistration::~PreviewRegistration(){
		if (!Id) return;
		auto& registry = Wui::WuiTextureRegistry::Get();
		if (registry.Generation() != Generation) return;
		auto texture = registry.Resolve(Id);
		registry.Update(Id, nullptr);
		if (texture) Renderer::QueueRelease([texture]() {});
	}


void TextureSettingsPanel::PublishPreviewSlot(PreviewSlot& target, const PreviewSlot& incoming){
		if (!incoming.Texture)
		{
			ReleasePreviewSlot(target);
			return;
		}
		Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
		const uint32_t generation = registry.Generation();
		PreviewSlot next = incoming;
		next.HostEpoch = m_HostTextureEpoch;
		const bool registered = target.Registration && target.Registration->Generation == generation;
		if (registered && target.Texture.get() == next.Texture.get())
		{
			next.Registration = target.Registration;
		}
		else if (registered && target.Registration.use_count() == 1)
		{
			// Reuse an ID only when no other window has queued a draw with it.
			next.Registration = target.Registration;
			registry.Update(next.Registration->Id, next.Texture);
			Renderer::QueueRelease([previous = target.Texture]() {});
		}
		else
		{
			next.Registration = std::make_shared<PreviewRegistration>();
			next.Registration->Generation = generation;
			next.Registration->Id = registry.Register(next.Texture);
		}
		target = std::move(next);
	}


void TextureSettingsPanel::ReleasePreviewSlot(PreviewSlot& slot){
		slot = PreviewSlot {};
	}


void TextureSettingsPanel::InvalidatePreviewTextures(){
		// A pending frame keeps its own registration even if this view is closed.
		m_Shown = {};
		ReleasePreviewSlot(m_Draft);
		ReleasePreviewSlot(m_ArtifactPreview);
		m_DraftDirty = true;
	}


void TextureSettingsPanel::EnsureDraftPreview(){
		if ((m_Draft.Valid && (m_Draft.Revision != m_PreviewRevision ||
			m_Draft.SourceLogical != m_SourceLogical || m_Draft.Channel != static_cast<int>(m_Channel) ||
			!m_Draft.Registration || m_Draft.Registration->Generation != Wui::WuiTextureRegistry::Get().Generation() ||
			m_Draft.HostEpoch != m_HostTextureEpoch)) || (!m_Draft.Valid && m_PreviewSourceValid))
			m_DraftDirty = true;
		if (!m_DraftDirty)
			return;
		m_DraftDirty = false;
		if (!m_PreviewSourceValid || m_PreviewSourcePixels.empty() || m_PreviewSourceWidth == 0
			|| m_PreviewSourceHeight == 0)
		{
			ReleasePreviewSlot(m_Draft);
			return;
		}
		uint32_t width = m_SourceWidth > 0 ? m_SourceWidth : m_PreviewSourceWidth;
		uint32_t height = m_SourceHeight > 0 ? m_SourceHeight : m_PreviewSourceHeight;
		bool capped = false;
		if (m_Settings.MaxSize > 0 && std::max(width, height) > m_Settings.MaxSize)
		{
			const double scale = static_cast<double>(m_Settings.MaxSize)
				/ static_cast<double>(std::max(width, height));
			width = std::max(1u, static_cast<uint32_t>(std::floor(width * scale)));
			height = std::max(1u, static_cast<uint32_t>(std::floor(height * scale)));
		}
		if (const uint32_t longest = std::max(width, height); longest > kDraftPreviewMaxEdge)
		{
			const double scale = static_cast<double>(kDraftPreviewMaxEdge) / static_cast<double>(longest);
			width = std::max(1u, static_cast<uint32_t>(std::floor(width * scale)));
			height = std::max(1u, static_cast<uint32_t>(std::floor(height * scale)));
			capped = true;
		}
		uint32_t actualWidth = m_PreviewSourceWidth;
		uint32_t actualHeight = m_PreviewSourceHeight;
		std::vector<uint8_t> pixels = ResampleToMaxEdge(m_PreviewSourcePixels, m_PreviewSourceWidth,
			m_PreviewSourceHeight, std::max(width, height), m_Settings.EffectiveSrgb(), actualWidth,
			actualHeight);
		if (m_Settings.FlipY)
			FlipRowsInPlace(pixels, actualWidth, actualHeight);
		if (m_Settings.PremultiplyAlpha)
			PremultiplyAlphaInPlace(pixels);
		ApplyChannelMask(pixels, static_cast<int>(m_Channel));
		UploadRgba8Draft(pixels, actualWidth, actualHeight, capped);
	}


void TextureSettingsPanel::UploadRgba8Draft(const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height, bool capped){
		Rhi::Device* device = Renderer::GetDevice().get();
		const uint64_t expected = static_cast<uint64_t>(width) * height * 4u;
		if (!device || width == 0 || height == 0 || pixels.size() < expected)
		{
			ReleasePreviewSlot(m_Draft);
			return;
		}
		Rhi::TextureDesc desc;
		desc.Type = Rhi::TextureType::Texture2D;
		desc.Format = Rhi::Format::R8G8B8A8_UNORM;
		desc.Extent = { width, height, 1 };
		desc.MipLevels = 1;
		desc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
		desc.DebugName = "TextureSettings.draft." + m_SourceLogical;
		Rhi::Handle<Rhi::Texture> texture = device->CreateTexture(desc);
		if (!texture)
		{
			ReleasePreviewSlot(m_Draft);
			return;
		}
		texture->SetData(pixels.data(), static_cast<uint64_t>(pixels.size()));
		PreviewSlot incoming;
		incoming.Texture = texture;
		incoming.SourceLogical = m_SourceLogical;
		incoming.Width = width;
		incoming.Height = height;
		incoming.FormatName = "rgba8";
		incoming.MipCount = 1;
		incoming.VerticalFlip = false;
		incoming.Capped = capped;
		incoming.FromArtifact = false;
		incoming.Channel = static_cast<int>(m_Channel);
		incoming.Revision = m_PreviewRevision;
		incoming.Valid = true;
		PublishPreviewSlot(m_Draft, incoming);
	}


bool TextureSettingsPanel::UploadArtifactPreview(const std::vector<uint8_t>& bytes, uint64_t revision){
		TextureArtifactHeader header;
		std::string error;
		if (!ParseTextureArtifact(bytes, header, error))
		{
			m_PreviewDetail = error;
			WLD_CORE_WARN("[tex-preview] artifact parse failed for '{0}': {1}", m_SourceLogical, error);
			return false;
		}
		Rhi::Device* device = Renderer::GetDevice().get();
		if (!device)
			return false;
		const Rhi::Format format = PreviewDisplayFormat(header.Format);
		if (format == Rhi::Format::Undefined)
		{
			m_PreviewDetail = Wui::TrFormat("panel.texture.preview.unsupported_format",
				"No preview available for {format}", { { "format", TextureBlockFormatName(header.Format) } });
			return false;
		}
		if (IsBlockCompressed(header.Format) && !device->GetCapabilities().TextureCompressionBC)
		{
			m_PreviewDetail = Wui::Tr("panel.texture.preview.unsupported_bc",
				"The device does not support BC texture compression");
			return false;
		}
		uint32_t mipLevels = std::max(1u, std::min(header.MipCount,
			TextureArtifactHeader::MipCountFor(header.Width, header.Height)));
		Rhi::TextureDesc desc;
		desc.Type = Rhi::TextureType::Texture2D;
		desc.Format = format;
		desc.Extent = { header.Width, header.Height, 1 };
		desc.MipLevels = mipLevels;
		desc.Usage = Rhi::TextureUsageSampled | Rhi::TextureUsageTransferDst;
		desc.DebugName = "TextureSettings.artifact." + m_SourceLogical;
		Rhi::Handle<Rhi::Texture> texture = device->CreateTexture(desc);
		if (!texture)
		{
			m_PreviewDetail = Wui::Tr("panel.texture.preview.create_failed", "Could not create the preview texture");
			return false;
		}
		for (uint32_t mip = 0; mip < mipLevels; ++mip)
		{
			const TextureArtifactMip& entry = header.Mips[mip];
			const uint64_t begin = static_cast<uint64_t>(kTextureArtifactHeaderSize) + entry.Offset;
			if (entry.Size == 0 || begin + entry.Size > bytes.size())
			{
				m_PreviewDetail = Wui::TrFormat("panel.texture.preview.invalid_mip",
					"Artifact mip level {level} is out of range", { { "level", std::to_string(mip) } });
				Renderer::QueueRelease([texture]() {});
				return false;
			}
			texture->SetData(bytes.data() + static_cast<size_t>(begin), entry.Size, /*layer*/ 0, mip);
		}
		PreviewSlot incoming;
		incoming.Texture = texture;
		incoming.SourceLogical = m_SourceLogical;
		incoming.Width = header.Width;
		incoming.Height = header.Height;
		incoming.FormatName = TextureBlockFormatName(header.Format);
		incoming.MipCount = mipLevels;
		incoming.VerticalFlip = m_Settings.FlipY;
		incoming.FromArtifact = true;
		incoming.Channel = static_cast<int>(PreviewChannel::Rgb);
		incoming.Revision = revision;
		incoming.Valid = true;
		PublishPreviewSlot(m_ArtifactPreview, incoming);
		WLD_CORE_INFO("[tex-preview] artifact preview '{0}': format={1} {2}x{3} mips={4} srgb={5} flipY={6}",
			m_SourceLogical, incoming.FormatName, header.Width, header.Height, mipLevels,
			header.Srgb ? 1 : 0, m_Settings.FlipY ? 1 : 0);
		return true;
	}


bool TextureSettingsPanel::UploadArtifactFromDisk(){
		const std::string artifactPath = ArtifactAbsolutePath();
		if (artifactPath.empty())
			return false;
		std::vector<uint8_t> bytes;
		std::string error;
		if (!ReadFileBytes(artifactPath, bytes, error))
			return false;
		return UploadArtifactPreview(bytes, m_PreviewRevision);
	}


void TextureSettingsPanel::DispatchPreviewBake(){
		std::vector<uint8_t> bytes;
		std::string absoluteSource;
		bool embedded = false;
		CurrentSourceBytes(bytes, absoluteSource, embedded);
		{
			std::lock_guard<std::mutex> lock(m_BakeMutex);
			if (m_BakeThreadStop)
				return;
			m_BakeSerial = m_PreviewRevision;
			m_BakeRequest.Serial = m_PreviewRevision;
			m_BakeRequest.AbsoluteSource = std::move(absoluteSource);
			m_BakeRequest.Bytes = std::move(bytes);
			m_BakeRequest.Settings = m_Settings;
			m_BakeRequestPending = true;
		}
		m_BakeInFlight = true;
		m_BakeCv.notify_one();
		WLD_CORE_INFO("[tex-preview] preview bake dispatch #{0} for '{1}'{2} ({3}x{4}?)", m_BakeSerial,
			m_SourceLogical, embedded ? " (embedded)" : "", m_SourceWidth, m_SourceHeight);
	}


void TextureSettingsPanel::PreviewBakeWorkerLoop(){
		for (;;)
		{
			PreviewBakeRequest request;
			{
				std::unique_lock<std::mutex> lock(m_BakeMutex);
				m_BakeCv.wait(lock, [this]
				{
					return m_BakeThreadStop || m_BakeRequestPending;
				});
				if (m_BakeThreadStop)
					return;
				request = m_BakeRequest;
				m_BakeRequestPending = false;
			}
			PreviewBakeResult result;
			result.Serial = request.Serial;
			const double started = WallClockSeconds();
			TextureArtifactHeader header;
			result.Success = !request.Bytes.empty()
				? TextureCompiler::BakeBytes(request.Bytes, request.Settings, result.Bytes, header,
					result.Error)
				: TextureCompiler::BakeFile(std::filesystem::path(request.AbsoluteSource),
					request.Settings, result.Bytes, header, result.Error);
			result.ElapsedMs = (WallClockSeconds() - started) * 1000.0;
			{
				std::lock_guard<std::mutex> lock(m_BakeMutex);
				if (m_BakeThreadStop)
					return;
				m_BakeResult = std::move(result);
				m_BakeResultReady = true;
			}
		}
	}


void TextureSettingsPanel::PumpPreviewBake(){
		const double now = WallClockSeconds();
		std::vector<uint8_t> sourceBytes;
		std::string absoluteSource;
		bool embedded = false;
		const bool hasSourceBytes = CurrentSourceBytes(sourceBytes, absoluteSource, embedded);
		Wui::WuiTextureRegistry& registry = Wui::WuiTextureRegistry::Get();
		if (m_PreviewGeneration != registry.Generation() || m_PreviewEpoch != m_HostTextureEpoch)
		{
			m_PreviewGeneration = registry.Generation();
			m_PreviewEpoch = m_HostTextureEpoch;
			InvalidatePreviewTextures();
			m_BakedRevision = 0;
			m_LoadDiskArtifactRequested = true;
		}
		if (m_LoadDiskArtifactRequested && !m_AsyncArtifactRunning && m_ArtifactStampsValid)
		{
			m_LoadDiskArtifactRequested = false;
			if (!m_Dirty && !m_DiskChanged && m_Artifact.State == Editor::TextureArtifactState::Fresh && UploadArtifactFromDisk())
			{
				m_BakedRevision = m_PreviewRevision;
				m_PreviewState = PreviewState::Baked;
				m_PreviewDetail.clear();
			}
		}
		{
			std::lock_guard<std::mutex> lock(m_BakeMutex);
			if (m_BakeResultReady)
			{
				PreviewBakeResult result = std::move(m_BakeResult);
				m_BakeResult = PreviewBakeResult {};
				m_BakeResultReady = false;
				m_BakeInFlight = false;
				if (result.Serial == m_PreviewRevision)
				{
					if (result.Success)
					{
						if (UploadArtifactPreview(result.Bytes, result.Serial))
						{
							m_BakedRevision = result.Serial;
							m_PreviewState = PreviewState::Baked;
							m_PreviewDetail.clear();
							WLD_CORE_INFO("[tex-preview] preview baked '{0}' in {1:.0f} ms (rev {2})",
								m_SourceLogical, result.ElapsedMs, result.Serial);
						}
						else
						{
							m_PreviewState = PreviewState::Failed;
							if (m_PreviewDetail.empty())
								m_PreviewDetail = Wui::Tr("panel.texture.preview.upload_failed", "Preview upload failed");
							WLD_CORE_WARN("[tex-preview] preview upload failed for '{0}': {1}",
								m_SourceLogical, m_PreviewDetail);
						}
					}
					else
					{
						m_PreviewState = PreviewState::Failed;
						m_PreviewDetail = result.Error;
						WLD_CORE_WARN("[tex-preview] preview bake failed for '{0}': {1}",
							m_SourceLogical, result.Error);
					}
				}
			}
		}
		if (m_AsyncSourceRunning || m_AsyncArtifactRunning)
		{
			m_PreviewState = PreviewState::Pending;
			return;
		}
		if (m_BakedRevision != m_PreviewRevision && m_BakeDueSeconds == 0.0 && !m_BakeInFlight)
			m_BakeDueSeconds = now + kPreviewBakeDebounceSeconds;
		if (m_BakeDueSeconds != 0.0 && now >= m_BakeDueSeconds && !m_BakeInFlight)
		{
			m_BakeDueSeconds = 0.0;
			if (!hasSourceBytes)
			{
				m_PreviewState = PreviewState::Idle;
				m_PreviewDetail = m_LegacyAsset
					? Wui::Tr("panel.texture.preview.no_bytes",
						"no embedded source bytes (old-style settings file: re-import the image)")
					: Wui::Tr("panel.texture.status.no_source", "Source image not found");
			}
			else
			{
				m_PreviewState = PreviewState::Encoding;
				m_PreviewDetail.clear();
				DispatchPreviewBake();
			}
		}
		else if (m_BakeInFlight)
			m_PreviewState = PreviewState::Encoding;
		else if (m_BakeDueSeconds != 0.0)
			m_PreviewState = PreviewState::Pending;
	}


void TextureSettingsPanel::SelectShownPreview(){
		const bool artifactCurrent = m_ArtifactPreview.Valid
			&& m_ArtifactPreview.Revision == m_PreviewRevision
			&& m_ArtifactPreview.SourceLogical == m_SourceLogical
			&& m_Channel == PreviewChannel::Rgb;
		m_Shown = artifactCurrent ? m_ArtifactPreview : m_Draft;
		m_Shown.Texture.reset(); // Draw commands need only the registration and metadata.
	}


std::string TextureSettingsPanel::PreviewSummary() const{
		if (!m_Shown.Valid)
			return Wui::Tr("panel.texture.preview.unavailable", "Preview unavailable");
		char buffer[64] = {};
		std::snprintf(buffer, sizeof(buffer), "%.3f", m_ZoomAbsolute);
		return Wui::TrFormat("panel.texture.preview.line",
			"Preview {kind} {format} {width}×{height} — {channel}, zoom {zoom}×",
			{ { "kind", m_Shown.FromArtifact
					? Wui::Tr("panel.texture.preview.kind.artifact", "artifact")
					: Wui::Tr("panel.texture.preview.kind.draft", "draft") },
				{ "format", UpperAscii(m_Shown.FormatName) },
				{ "width", std::to_string(m_Shown.Width) },
				{ "height", std::to_string(m_Shown.Height) },
				{ "channel", UpperAscii(PreviewChannelCode(m_Shown.Channel)) },
				{ "zoom", buffer } });
	}


std::string TextureSettingsPanel::PreviewStateText() const{
		switch (m_PreviewState)
		{
			case PreviewState::Pending:
				return Wui::Tr("panel.texture.preview.state.pending", "encoding… (debounced)");
			case PreviewState::Encoding:
				return Wui::Tr("panel.texture.preview.state.encoding", "encoding…");
			case PreviewState::Baked:
				return Wui::Tr("panel.texture.preview.state.baked", "baked");
			case PreviewState::Failed:
				return m_PreviewDetail.empty()
					? Wui::Tr("panel.texture.preview.state.failed_short", "bake failed")
					: Wui::TrFormat("panel.texture.preview.state.failed", "bake failed: {detail}",
						{ { "detail", m_PreviewDetail } });
			case PreviewState::Idle:
			default:
				return Wui::Tr("panel.texture.preview.state.idle", "up to date");
		}
	}


std::string TextureSettingsPanel::ArtifactSummary() const{
		if (m_Artifact.State == Editor::TextureArtifactState::NoSource)
			return Wui::Tr("panel.texture.status.no_source", "Source image not found");
		if (m_Artifact.State == Editor::TextureArtifactState::Invalid)
			return Wui::TrFormat("panel.texture.status.invalid", "Artifact unreadable: {detail}",
				{ { "detail", m_Artifact.Detail } });
		if (m_Artifact.State == Editor::TextureArtifactState::NoArtifact)
		{
			if (m_Ctx && m_Ctx->Persist<bool>(Wui::HashId("texture.theme.read_only"), false))
				return Wui::Tr("panel.texture.status.not_baked", "Not baked");
			return Wui::TrFormat("panel.texture.status.no_artifact",
				"No artifact yet ({name}) — press Apply or Reimport to bake it",
				{ { "name", std::filesystem::path(ArtifactAbsolutePath()).filename().generic_string() } });
		}
		const TextureArtifactHeader& header = m_Artifact.Header;
		const std::string text = Wui::TrFormat("panel.texture.status.artifact",
			"Artifact {format} {width}x{height}, {mips} mip(s)",
			{ { "format", UpperAscii(TextureBlockFormatName(header.Format)) },
				{ "width", std::to_string(header.Width) }, { "height", std::to_string(header.Height) },
				{ "mips", std::to_string(header.MipCount) } });
		if (m_Artifact.State == Editor::TextureArtifactState::Fresh)
			return text;
		return text + " — " + Wui::Tr("panel.texture.status.stale_hint",
			"needs re-bake (source or settings changed)");
	}


float TextureSettingsPanel::FieldRowHeight(const Wui::WuiTheme& theme) const{
		return theme.ControlHeight + theme.ControlHeight + theme.PadSmall;
	}


void TextureSettingsPanel::SyncWithDisk(const Wui::WuiContext& ctx){
		if (m_AssetLogical.empty())
			return;
		EnsureContentRoot();
		if (!m_Loaded)
		{
			ReloadFromDisk(true);
			return;
		}
		const bool visibleGap = m_RenderedOnce && ctx.Frame() > m_LastRenderFrame + 1;
		const double now = WallClockSeconds();
		if (!visibleGap && now < m_NextSyncCheck)
			return;
		m_NextSyncCheck = now + 0.5;
		const std::filesystem::path assetFile = AssetAbsolutePath();
		std::error_code stampError;
		const bool exists = std::filesystem::is_regular_file(assetFile, stampError);
		const std::filesystem::file_time_type stamp =
			exists ? std::filesystem::last_write_time(assetFile, stampError) : std::filesystem::file_time_type {};
		const bool changed = exists != m_AssetFileExists
			|| (exists && (!m_AssetStampValid || stampError || stamp != m_AssetStamp));
		if (changed)
		{
			if (m_Dirty)
				m_DiskChanged = true;
			else
				ReloadFromDisk(true);
		}
	}


void TextureSettingsPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
	m_PanelTitle = Wui::Tr("panel.texture_settings", "Texture Settings");
		m_Ctx = &ctx;
		EnsureContentRoot();
		const Wui::WuiTheme& theme = host.Theme();
		m_HostTextureEpoch = host.TextureEpoch();
		SyncWithDisk(ctx);

		if (m_AssetLogical.empty())
		{
			Wui::EmptyState(ctx, rect, std::string(),
				Wui::Tr("panel.texture.empty.title", "No texture asset open"),
				Wui::Tr("panel.texture.empty.hint",
					"Double-click a source image (imports it) or a .wtex asset in the Content Browser to "
					"edit its import settings here."),
				std::string(), 0, theme);
			m_LastRenderFrame = ctx.Frame();
			m_RenderedOnce = true;
			m_Ctx = nullptr;
			return;
		}

		PollAsyncTextureWork();
		RefreshPreviewSource();
		RefreshArtifactState();
		PumpPreviewBake();
		EnsureDraftPreview();
		SelectShownPreview();

		// Only cache the presentation state. Save/reset recheck the physical
		// destination at execution, including commands queued by other windows.
		struct ProtectionState { std::filesystem::path File; double NextCheck = 0; };
		auto& protection = ctx.Persist<ProtectionState>(Wui::HashId("texture.theme.protection"), {});
		auto& readOnly = ctx.Persist<bool>(Wui::HashId("texture.theme.read_only"), false);
		const auto file = Editor::ResolveTextureDiskPath(m_ContentRoot, m_AssetLogical);
		const double now = WallClockSeconds();
		if (file != protection.File || now >= protection.NextCheck || m_PendingResetConfirm || m_ResetConfirmOpen)
		{
			protection.File = file;
			protection.NextCheck = now + 0.5;
			readOnly = Editor::IsProtectedThemeAsset(file)
				|| Editor::IsProtectedThemeAsset(ArtifactPathForSource(file))
				|| Editor::IsProtectedThemeAsset(LegacyArtifactPathForSource(file));
		}
		if (readOnly && (m_PendingResetConfirm || m_ResetConfirmOpen))
		{
			m_PendingResetConfirm = false;
			m_ResetConfirmOpen = false;
			if (ctx.Modal() == Wui::HashId("texture.reset.modal"))
			{
				ctx.ClearModal();
				host.SetPanelModalOwner(std::string());
			}
			host.Notify(ThemeReadOnlyHint());
		}
		if (m_PendingResetConfirm)
		{
			m_PendingResetConfirm = false;
			if (m_Loaded && m_AssetFileExists)
			{
				m_ResetConfirmOpen = true;
				ctx.SetModal(Wui::HashId("texture.reset.modal"));
				host.SetPanelModalOwner(ctx.PanelId());
				ctx.RecordOp("texture", "reset-ask", m_AssetLogical, "confirm delete .wtex");
			}
		}

		float y = rect.Y + theme.Pad;
		DrawHeader(ctx, theme, host, rect, y);

		const float actionsHeight = TextureActionBarHeight(ctx, theme, rect.W);
		const Wui::WuiRect actionsRect { rect.X, rect.Y + rect.H - actionsHeight, rect.W, actionsHeight };
		const Wui::WuiRect bodyRect { rect.X, y, rect.W,
			std::max(0.0f, actionsRect.Y - y - theme.PadSmall) };

		if (bodyRect.W < 620.0f)
		{
			const float previewH = std::min(std::max(0.0f, bodyRect.H - FieldRowHeight(theme) - theme.PadSmall),
				std::max(152.0f, std::floor(bodyRect.H * 0.5f)));
			const Wui::WuiRect previewRect { bodyRect.X, bodyRect.Y, bodyRect.W, previewH };
			const Wui::WuiRect columnRect { bodyRect.X, bodyRect.Y + previewH + theme.PadSmall, bodyRect.W,
				std::max(0.0f, bodyRect.H - previewH - theme.PadSmall) };
			DrawPreviewArea(ctx, theme, host, previewRect);
			DrawPropertiesColumn(ctx, theme, host, columnRect);
		}
		else
		{
			const float columnW = std::clamp(bodyRect.W * 0.26f, 240.0f, 280.0f);
			const Wui::WuiRect previewRect { bodyRect.X, bodyRect.Y,
				std::max(0.0f, bodyRect.W - columnW - theme.Pad), bodyRect.H };
			const Wui::WuiRect columnRect { previewRect.X + previewRect.W + theme.Pad, bodyRect.Y, columnW,
				bodyRect.H };
			DrawPreviewArea(ctx, theme, host, previewRect);
			DrawPropertiesColumn(ctx, theme, host, columnRect);
		}

		DrawActions(ctx, theme, host, actionsRect);

		if (m_ResetConfirmOpen)
			DrawResetConfirmModal(ctx, theme, host);

		m_LastRenderFrame = ctx.Frame();
		m_RenderedOnce = true;
		m_Ctx = nullptr;
	}


void TextureSettingsPanel::DrawHeader(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host, const Wui::WuiRect& rect, float& y){
		(void)host;
		const float x = rect.X + theme.Pad;
		const float width = std::max(0.0f, rect.W - theme.Pad * 2.0f);

		std::string badgeText;
		std::string badgeValue;
		Wui::WuiColor badgeFill = theme.ActiveBg;
		switch (m_Artifact.State)
		{
			case Editor::TextureArtifactState::Fresh:
				badgeText = Wui::Tr("panel.texture.status.baked", "Baked");
				badgeValue = "fresh";
				badgeFill = theme.Success;
				break;
			case Editor::TextureArtifactState::Stale:
				badgeText = Wui::Tr("panel.texture.status.needs_bake", "Needs re-bake");
				badgeValue = "stale";
				badgeFill = theme.Warning;
				break;
			case Editor::TextureArtifactState::NoSource:
				badgeText = Wui::Tr("panel.texture.status.no_source_short", "No source");
				badgeValue = "no-source";
				badgeFill = theme.Danger;
				break;
			case Editor::TextureArtifactState::Invalid:
				badgeText = Wui::Tr("panel.texture.status.invalid_short", "Unreadable");
				badgeValue = "invalid";
				badgeFill = theme.Danger;
				break;
			case Editor::TextureArtifactState::NoArtifact:
			default:
				badgeText = Wui::Tr("panel.texture.status.not_baked", "Not baked");
				badgeValue = "none";
				break;
		}
		const float badgeSize = theme.FontSizeCaption;
		const float badgeW = ctx.MeasureTextWidth(badgeText, badgeSize) + theme.PadSmall * 2.0f;
		const float badgeH = badgeSize + 4.0f;
		const Wui::WuiRect badgeRect { rect.X + rect.W - theme.Pad - badgeW, y, badgeW, badgeH };
		Wui::Badge(ctx, badgeRect, badgeText, badgeFill,
			theme.TextBright, theme, badgeSize);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("texture.status.badge");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "badge";
			node.Label = badgeText;
			node.Value = badgeValue;
			node.Tooltip = ArtifactSummary();
			if (m_StatusIsError && !m_Status.empty()) node.Tooltip += "\n" + m_Status;
			Wui::Tooltip(ctx, badgeRect, node.Tooltip);
			node.Rect = badgeRect;
			node.Enabled = true;
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}

		const auto undo = Wui::Tr("menu.edit.undo", "Undo");
		const auto redo = Wui::Tr("menu.edit.redo", "Redo");
		const float buttonWidth = std::ceil(std::max(ctx.MeasureTextWidth(undo, theme.FontSizeTitle),
			ctx.MeasureTextWidth(redo, theme.FontSizeTitle))) + 2.0f * theme.Pad;
		const float buttonsWidth = 2 * (buttonWidth + theme.PadSmall);
		const bool wrap = width < badgeW + buttonsWidth + theme.ControlHeight * 4.0f;
		const float left = wrap ? x : badgeRect.X - buttonsWidth;
		const float top = wrap ? y + theme.ControlHeight + theme.PadSmall : y;
		const bool editable = m_Loaded && !ctx.Persist<bool>(Wui::HashId("texture.theme.read_only"), false);
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.undo"), { left, top, buttonWidth, theme.ControlHeight },
			undo, theme, editable && !m_Undo.empty(), false, undo)) MoveHistory(false);
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.redo"),
			{ left + buttonWidth + theme.PadSmall, top, buttonWidth, theme.ControlHeight },
			redo, theme, editable && !m_Redo.empty(), false, redo)) MoveHistory(true);
		const float titleWidth = std::max(0.0f, width - badgeW - theme.Pad - (wrap ? 0.0f : buttonsWidth));
		const Wui::WuiRect titleRect { x, y, titleWidth, theme.FontSizeTitle };
		Wui::LiteralLabel(ctx, titleRect, (m_Dirty ? "* " : "") + m_AssetLogical, theme.Text, theme.FontSizeTitle);
		y = top + theme.ControlHeight + theme.PadSmall;

		if (ctx.Persist<bool>(Wui::HashId("texture.theme.read_only"), false))
		{
			const auto hint = ThemeReadOnlyHint();
			const Wui::WuiRect row { x, y, width, theme.ControlHeight };
			Wui::LiteralLabel(ctx, row, EllipsizeToWidth(ctx, hint, width, theme.FontSizeSmall),
				theme.Warning, theme.FontSizeSmall);
			Wui::Tooltip(ctx, row, hint);
			y += row.H + theme.PadSmall;
		}
		if (!m_LoadError.empty())
		{
			Wui::LiteralLabel(ctx, { x, y, width, theme.FontSizeSmall + theme.PadSmall },
				m_LoadError, theme.Danger, theme.FontSizeSmall);
			y += theme.FontSizeSmall + theme.PadSmall;
		}
	}


void TextureSettingsPanel::DrawPreviewArea(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host, const Wui::WuiRect& rect){
		(void)host;
		if (rect.W <= 8.0f || rect.H <= 8.0f)
			return;
		const auto fitLabel = Wui::Tr("panel.texture.preview.fit", "Fit");
		const auto oneToOneLabel = Wui::Tr("panel.texture.preview.one_to_one", "1:1");
		const float rowHeight = theme.ControlHeight;
		const float gap = theme.PadSmall;
		const float buttonW = std::min((rect.W - gap) * 0.5f,
			std::ceil(std::max(ctx.MeasureTextWidth(fitLabel, theme.FontSizeTitle),
				ctx.MeasureTextWidth(oneToOneLabel, theme.FontSizeTitle))) + 2.0f * theme.Pad);
		const float channelMin = 5.0f * (std::ceil(ctx.MeasureTextWidth("RGB", theme.FontSizeSmall)) + 2.0f * theme.Pad);
		const float inlineSpace = rect.W - 2.0f * buttonW - 2.0f * gap;
		const bool stacked = inlineSpace < channelMin;
		const float toolbarH = stacked ? 2.0f * rowHeight + gap : rowHeight;
		if (rect.H < toolbarH)
			return;
		const float statusH = (theme.FontSizeSmall + 3.0f) * 3.0f + theme.PadSmall;
		const float imageH = std::max(0.0f, rect.H - toolbarH - statusH - theme.PadSmall * 2.0f);
		const Wui::WuiRect toolbarRect { rect.X, rect.Y, rect.W, toolbarH };
		const Wui::WuiRect imageRect { rect.X, rect.Y + toolbarH + theme.PadSmall, rect.W, imageH };
		const Wui::WuiRect statusRect { rect.X, imageRect.Y + imageRect.H + theme.PadSmall, rect.W, statusH };

		const float channelW = stacked ? rect.W : std::min(inlineSpace,
			std::max(channelMin, std::min(rect.W * 0.4f, 260.0f)));
		const Wui::WuiRect channelRect { toolbarRect.X, toolbarRect.Y, channelW, rowHeight };
		const std::vector<std::string> options { "RGB", "R", "G", "B", "A" };
		int selected = static_cast<int>(m_Channel);
		if (Wui::Segmented(ctx, Wui::HashId("texture.preview.channels"), channelRect, options, selected, theme)
			&& selected >= 0 && selected <= static_cast<int>(PreviewChannel::Alpha))
		{
			m_Channel = static_cast<PreviewChannel>(selected);
			m_DraftDirty = true;
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "preview-channel", m_AssetLogical,
					options[static_cast<size_t>(selected)]);
		}
		Wui::Tooltip(ctx, channelRect, Wui::Tr("panel.texture.preview.channels.tooltip",
			"Preview channels: RGB = composite (shows the baked artifact, compression visible); "
			"R/G/B/A = one channel as grayscale."));

		const PreviewZoomRange zoomRange = PreviewZoomFor(imageRect, m_Shown.Valid ? m_Shown.Width : 0,
			m_Shown.Valid ? m_Shown.Height : 0);
		if (m_Shown.Valid) m_ZoomFactor = std::clamp(m_ZoomFactor, zoomRange.MinFactor, zoomRange.MaxFactor);
		const float buttonY = toolbarRect.Y + toolbarH - rowHeight;
		const float oneToOneX = toolbarRect.X + toolbarRect.W - buttonW;
		const float fitX = oneToOneX - buttonW - theme.PadSmall;
		const Wui::WuiRect fitRect { fitX, buttonY, buttonW, rowHeight };
		const Wui::WuiRect oneToOneRect { oneToOneX, buttonY, buttonW, rowHeight };
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.preview.fit"), fitRect,
				fitLabel, theme, true, false,
				Wui::Tr("panel.texture.preview.fit.tooltip",
					"Fit the whole texture into the preview (double-clicking the image does the same).")))
		{
			m_ZoomFactor = 1.0f;
			m_CenterU = 0.5f;
			m_CenterV = 0.5f;
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "preview-zoom", m_AssetLogical, "fit");
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.preview.one_to_one"), oneToOneRect,
				oneToOneLabel, theme, true, false,
				Wui::Tr("panel.texture.preview.one_to_one.tooltip",
					"One texture pixel per screen pixel (clamped to this preview's zoom range).")))
		{
			m_ZoomFactor = std::clamp(zoomRange.Fit > 0.0f ? 1.0f / zoomRange.Fit : 1.0f,
				zoomRange.MinFactor, zoomRange.MaxFactor);
			m_CenterU = 0.5f;
			m_CenterV = 0.5f;
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "preview-zoom", m_AssetLogical, "1:1");
		}
		const float zoom = zoomRange.Fit * m_ZoomFactor;
		char zoomBuffer[32] = {};
		std::snprintf(zoomBuffer, sizeof(zoomBuffer), "%.2f×", zoom);
		const float zoomRight = fitRect.X - theme.Pad;
		const float zoomLeft = stacked ? toolbarRect.X : channelRect.X + channelRect.W + theme.Pad;
		const float zoomW = std::max(0.0f, std::min(std::max(56.0f, toolbarRect.W * 0.16f),
			zoomRight - zoomLeft));
		const Wui::WuiRect zoomRect { zoomRight - zoomW, buttonY, zoomW, rowHeight };
		if (zoomRect.W > 4.0f)
			Wui::Label(ctx, { zoomRect.X + theme.PadSmall,
					zoomRect.Y + (zoomRect.H - theme.FontSizeSmall) * 0.5f },
				EllipsizeToWidth(ctx, zoomBuffer, std::max(0.0f, zoomRect.W - theme.PadSmall),
					theme.FontSizeSmall),
				theme.TextMuted, theme.FontSizeSmall);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("texture.preview.zoom");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.texture.preview.zoom.label", "Preview zoom");
			char value[96] = {};
			std::snprintf(value, sizeof(value), "zoom=%.3f;fit=%d", zoom,
				std::abs(m_ZoomFactor - 1.0f) <= 1e-3f ? 1 : 0);
			node.Value = value;
			node.Tooltip = Wui::Tr("panel.texture.preview.image.tooltip",
				"Wheel = zoom at the cursor, drag = pan, double-click = fit.");
			node.Rect = zoomRect.W > 4.0f ? zoomRect : toolbarRect;
			node.Enabled = true;
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}

		if (imageRect.H > 0.0f)
			DrawPreviewImage(ctx, theme, imageRect);
		float statusY = statusRect.Y;
		if (statusRect.Y + statusRect.H <= rect.Y + rect.H)
			DrawPreviewStatus(ctx, theme, statusRect, statusY);
	}


void TextureSettingsPanel::DrawPreviewImage(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect){
		Wui::DrawPanelSurface(ctx, rect, theme);
		if (rect.W <= 8.0f || rect.H <= 8.0f)
			return;
		if (!m_Shown.Valid || m_Shown.Width == 0 || m_Shown.Height == 0 ||
			!m_Shown.Registration || !m_Shown.Registration->Id)
		{
			Wui::Label(ctx, { rect.X + theme.Pad, rect.Y + theme.Pad },
				Wui::Tr("panel.texture.preview.unavailable", "Preview unavailable"), theme.TextMuted,
				theme.FontSizeSmall);
			m_ZoomAbsolute = 0.0f;
			return;
		}

		const float textureW = static_cast<float>(m_Shown.Width);
		const float textureH = static_cast<float>(m_Shown.Height);
		const PreviewZoomRange zoomRange = PreviewZoomFor(rect, m_Shown.Width, m_Shown.Height);
		m_ZoomFactor = std::clamp(m_ZoomFactor, zoomRange.MinFactor, zoomRange.MaxFactor);
		float zoom = zoomRange.Fit * m_ZoomFactor;
		float visibleW = std::clamp(rect.W / (zoom * textureW), 0.0f, 1.0f);
		float visibleH = std::clamp(rect.H / (zoom * textureH), 0.0f, 1.0f);
		const auto clampCenter = [&]()
		{
			m_CenterU = visibleW >= 1.0f ? 0.5f
				: std::clamp(m_CenterU, visibleW * 0.5f, 1.0f - visibleW * 0.5f);
			m_CenterV = visibleH >= 1.0f ? 0.5f
				: std::clamp(m_CenterV, visibleH * 0.5f, 1.0f - visibleH * 0.5f);
		};
		clampCenter();

		const glm::vec2 mouse = ctx.Input().MousePos;
		const bool hovered = ctx.IsHovered(rect);
		if (hovered && ctx.Input().Wheel != 0.0f)
		{
			const float fx = std::clamp((mouse.x - rect.X) / std::max(1.0f, rect.W), 0.0f, 1.0f);
			const float fy = std::clamp((mouse.y - rect.Y) / std::max(1.0f, rect.H), 0.0f, 1.0f);
			const float anchorU = m_CenterU + (fx - 0.5f) * visibleW;
			const float anchorV = m_CenterV + (fy - 0.5f) * visibleH;
			m_ZoomFactor = std::clamp(m_ZoomFactor * std::pow(1.15f, ctx.Input().Wheel),
				zoomRange.MinFactor, zoomRange.MaxFactor);
			zoom = zoomRange.Fit * m_ZoomFactor;
			visibleW = std::clamp(rect.W / (zoom * textureW), 0.0f, 1.0f);
			visibleH = std::clamp(rect.H / (zoom * textureH), 0.0f, 1.0f);
			m_CenterU = anchorU - (fx - 0.5f) * visibleW;
			m_CenterV = anchorV - (fy - 0.5f) * visibleH;
			clampCenter();
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "preview-wheel", m_AssetLogical, "wheel");
		}
		const auto pan = ctx.RouteDragTarget(Wui::HashId("texture.preview.image"), rect, "image", true,
			PanelTargets::Id(m_AssetLogical));
		if (pan.DoubleClicked && pan.Activated)
		{
			m_ZoomFactor = 1.0f;
			m_CenterU = 0.5f;
			m_CenterV = 0.5f;
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "preview-zoom", m_AssetLogical, "fit (double-click)");
		}
		if (pan.Pressed && !pan.DoubleClicked)
		{
			m_PanActive = true;
			m_PanLast = pan.PressPosition;
		}
		if (m_PanActive && PanelTargets::Tracking(pan) && !pan.DoubleClicked)
		{
			const auto point = PanelTargets::Position(pan, ctx);
			const glm::vec2 delta = point - m_PanLast;
			m_PanLast = point;
			if (delta.x != 0.0f || delta.y != 0.0f)
			{
				m_CenterU -= delta.x / (zoom * textureW);
				m_CenterV -= delta.y / (zoom * textureH);
				clampCenter();
			}
		}
		if (!pan.Held) m_PanActive = false;
		m_ZoomAbsolute = zoom;

		const float u0 = m_CenterU - visibleW * 0.5f;
		const float v0 = m_CenterV - visibleH * 0.5f;
		const float textureV0 = m_Shown.VerticalFlip ? 1.0f - v0 : v0;
		const float textureV1 = m_Shown.VerticalFlip ? 1.0f - (v0 + visibleH) : (v0 + visibleH);
		const float drawW = visibleW * textureW * zoom;
		const float drawH = visibleH * textureH * zoom;
		const Wui::WuiRect target { rect.X + (rect.W - drawW) * 0.5f, rect.Y + (rect.H - drawH) * 0.5f,
			drawW, drawH };
		Wui::Image(ctx, target, m_Shown.Registration->Id, { u0, textureV0, visibleW, textureV1 - textureV0 }, theme);
		// Apply, Undo or a sibling view can replace the slot before this
		// window's backend resolves its image command. No panel pointer escapes.
		ctx.OnFramePresented([registration = std::move(m_Shown.Registration)](bool) {});
		if (hovered)
			ctx.SetCursor(Wui::WuiCursor::Hand);
		Wui::Tooltip(ctx, rect, Wui::Tr("panel.texture.preview.image.tooltip",
			"Wheel = zoom at the cursor, drag = pan, double-click = fit."));

		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("texture.preview.image");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "image";
			node.Label = PreviewSummary();
			char value[256] = {};
			std::snprintf(value, sizeof(value),
				"channel=%s;kind=%s;format=%s;size=%ux%u;zoom=%.3f;source=%s",
				PreviewChannelCode(m_Shown.Channel),
				m_Shown.FromArtifact ? "artifact" : "draft", m_Shown.FormatName.c_str(),
				m_Shown.Width, m_Shown.Height, m_ZoomAbsolute, m_Shown.SourceLogical.c_str());
			node.Value = value;
			node.Tooltip = Wui::Tr("panel.texture.preview.image.tooltip",
				"Wheel = zoom at the cursor, drag = pan, double-click = fit.");
			node.Rect = rect;
			node.Enabled = true;
			node.Interactive = true;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
	}


void TextureSettingsPanel::DrawPreviewStatus(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect, float& y){
		const float x = rect.X;
		const float width = std::max(0.0f, rect.W);
		Wui::LiteralLabel(ctx, { x, y, width, theme.FontSizeSmall + 3.0f },
			PreviewSummary(), theme.Text, theme.FontSizeSmall);
		y += theme.FontSizeSmall + 3.0f;
		const Wui::WuiColor stateColor = m_PreviewState == PreviewState::Failed ? theme.Danger
			: (m_PreviewState == PreviewState::Baked ? theme.Success : theme.Warning);
		const std::string stateText = PreviewStateText();
		Wui::LiteralLabel(ctx, { x, y, width, theme.FontSizeSmall + 3.0f },
			stateText, stateColor, theme.FontSizeSmall);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("texture.preview.state");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.texture.preview.state.label", "Preview bake state");
			node.Value = PreviewStateCode(static_cast<int>(m_PreviewState));
			node.Tooltip = stateText;
			node.Rect = { x, y, width, theme.FontSizeSmall };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		y += theme.FontSizeSmall + 3.0f;

		std::string hint;
		if (m_Shown.Capped)
			hint = Wui::TrFormat("panel.texture.preview.capped",
				"Draft preview capped to {width}×{height}; the artifact replaces it at full resolution",
				{ { "width", std::to_string(m_Shown.Width) },
					{ "height", std::to_string(m_Shown.Height) } });
		else if (m_Shown.Channel != static_cast<int>(PreviewChannel::Rgb))
			hint = Wui::Tr("panel.texture.preview.channel_hint",
				"Channel view is computed from the source image at the current size settings "
				"(compression is visible in the RGB view).");
		else if (m_PreviewState == PreviewState::Failed)
			hint = Wui::Tr("panel.texture.preview.keep_hint",
				"Keeping the last usable preview; edit a setting to retry.");
		if (!hint.empty())
			Wui::LiteralLabel(ctx, { x, y, width, theme.FontSizeCaption + 3.0f },
				hint, theme.TextDisabled, theme.FontSizeCaption);
	}


void TextureSettingsPanel::DrawPropertiesColumn(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, PanelHost& host, const Wui::WuiRect& rect){
		(void)host;
		if (rect.W <= 8.0f || rect.H <= 8.0f)
			return;
		const float rowH = FieldRowHeight(theme);
		const float statusLine = theme.FontSizeSmall + 3.0f;
		const bool showDirty = m_Dirty && !ctx.Persist<bool>(Wui::HashId("texture.theme.read_only"), false);
		const int statusLines = 1 + int(showDirty) + int(m_DiskChanged) + int(!m_Status.empty());
		const auto measureContent = [&](float width)
		{
			const SourceActions actions(ctx, theme, width);
			const int extraRows = int(actions.StackLabel) + int(actions.StackButtons);
			return theme.Pad * 2.0f + rowH + theme.FontSizeCaption + 2.0f * theme.PadSmall
				+ extraRows * (theme.ControlHeight + theme.PadSmall)
				+ (m_SourceError.empty() ? 0.0f : theme.FontSizeCaption + 3.0f)
				+ rowH * 11.0f + statusLine * statusLines;
		};
		Wui::WuiRect fields = rect;
		float contentHeight = measureContent(fields.W);
		if (contentHeight > rect.H)
		{
			fields.W = std::max(0.0f, rect.W - theme.Pad - theme.PadSmall);
			contentHeight = measureContent(fields.W);
			Wui::ScrollBar(ctx, Wui::HashId("texture.fields.scrollbar"),
				{ rect.X + rect.W - theme.Pad, rect.Y, theme.Pad, rect.H }, contentHeight, rect.H, m_Scroll, theme, false);
		}
		Wui::BeginScrollArea(ctx, rect, contentHeight, m_Scroll, theme,
			Wui::HashId("texture.fields.scroll"));
		float y = rect.Y + theme.Pad - m_Scroll;
		y = DrawSourceRow(ctx, theme, fields, y);
		y = DrawFields(ctx, theme, fields, y);
		DrawStatusLine(ctx, theme, fields, y);
		Wui::EndScrollArea(ctx);
	}


bool TextureSettingsPanel::CommitSourceInput(){
		auto& input = m_SourceInput;
		if (!input.Pending) return true;
		const auto trimmed = TrimAscii(input.Text);
		if (input.Baseline != m_SourceBuffer && trimmed != m_SourceBuffer)
		{
			input.Baseline = m_SourceBuffer;
			input.Error = Wui::Tr("panel.texture.source.concurrent",
				"Source changed elsewhere. Enter again to replace it, or Esc to keep it.") + "  " + m_SourceBuffer;
			return false;
		}
		if (!Editor::ValidateTextureSourceText(m_ContentRoot, trimmed, input.Error))
		{
			if (m_Ctx) m_Ctx->RecordOp("texture", "source-rejected", m_AssetLogical, input.Error);
			return false;
		}
		m_SourceError.clear();
		m_SourceBuffer = trimmed;
		input = {};
		if (m_Settings.Source != trimmed)
		{
			m_Settings.Source = trimmed;
			MarkSettingsDirty("source");
		}
		return true;
	}

float TextureSettingsPanel::DrawSourceRow(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect, float y){
		const bool readOnly = ctx.Persist<bool>(Wui::HashId("texture.theme.read_only"), false);
		const float x = rect.X;
		const float width = rect.W;
		const SourceActions actions(ctx, theme, width);
		const float buttonsWidth = actions.BrowseWidth + theme.PadSmall + actions.RevealWidth;
		const Wui::WuiRect labelRect { x, y, actions.StackLabel ? width : width - buttonsWidth - theme.PadSmall,
			theme.ControlHeight };
		Wui::Label(ctx, { labelRect.X, y + (theme.ControlHeight - theme.FontSizeBody) * 0.5f },
			EllipsizeToWidth(ctx, actions.Label, labelRect.W, theme.FontSizeBody),
			theme.TextMuted, theme.FontSizeBody);
		Wui::Tooltip(ctx, labelRect, readOnly ? ThemeReadOnlyHint() : Wui::Tr("panel.texture.source.tooltip",
			"Optional: content-root relative path of the image this single-file asset was imported "
			"from. The asset stores the source bytes itself, so an empty path (or a source image that "
			"moved away) still works; type a path and press Apply to re-embed that image."));
		if (actions.StackLabel)
			y += theme.ControlHeight + theme.PadSmall;
		const Wui::WuiRect browseRect { actions.StackLabel ? x : x + width - buttonsWidth, y,
			actions.BrowseWidth, theme.ControlHeight };
		if (actions.StackButtons)
			y += theme.ControlHeight + theme.PadSmall;
		const Wui::WuiRect revealRect { x + width - actions.RevealWidth, y, actions.RevealWidth, theme.ControlHeight };
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.field.source.browse"), browseRect,
				actions.Browse, theme, !readOnly && !m_AssetLogical.empty(), false,
				readOnly ? ThemeReadOnlyHint() : Wui::Tr("panel.texture.source.browse.tooltip",
					"Pick an external image (.png/.jpg/.tga/.bmp) to re-embed into this .wtex without copying raw images into Content.")))
		{
			const std::string picked = FileDialogs::OpenFile(
				"PNG / JPEG / TGA / BMP\0*.png;*.jpg;*.jpeg;*.tga;*.bmp\0*.*\0*.*\0");
			if (!picked.empty())
			{
				m_Settings.Source = picked;
				m_SourceBuffer = picked;
				m_SourceInput = {};
				m_SourceError.clear();
				MarkSettingsDirty("source");
			}
		}
		const bool canReveal = !m_SourceLogical.empty();
		if (Wui::ButtonEx(ctx, Wui::HashId("texture.field.source.reveal"), revealRect,
				actions.Reveal, theme, canReveal, false,
				canReveal
					? Wui::Tr("panel.texture.source.reveal.tooltip",
						"Reveal this texture in Windows Explorer (/select): a single-file asset points at "
						"its own .wtex, an old-style asset at its source image.")
					: Wui::Tr("panel.texture.source.reveal.tooltip.none",
						"Nothing to reveal yet: import a source image first.")))
		{
			RevealPathInExplorer(Editor::ResolveTextureDiskPath(m_ContentRoot, m_SourceLogical));
			if (m_Ctx)
				m_Ctx->RecordOp("texture", "reveal-source", m_AssetLogical, m_SourceLogical);
		}
		y += theme.ControlHeight + theme.PadSmall;

		Wui::TextFieldA11y a11y;
		a11y.Label = actions.Label;
		a11y.Placeholder = Wui::Tr("panel.texture.source.placeholder",
			"(embedded bytes — optional import source)");
		const auto sourceId = Wui::HashId(("texture.field.source/" + m_AssetLogical).c_str());
		const Wui::WuiRect sourceRect { x, y, width, theme.ControlHeight };
		if (readOnly)
			ReadOnlyTextureValue(ctx, sourceId, sourceRect, theme, a11y.Label,
				m_SourceBuffer.empty() ? a11y.Placeholder : m_SourceBuffer);
		auto& input = m_SourceInput;
		if (!input.Pending) input.Text = input.Baseline = m_SourceBuffer;
		const bool cancel = ctx.Focus() == sourceId && ctx.WasKeyTriggered(KeyCodes::Escape);
		const auto previous = input.Text;
		const auto& error = input.Pending ? input.Error : m_SourceError;
		const bool committed = !readOnly && Wui::TextFieldEx(ctx, sourceId, sourceRect, input.Text, theme, error, &a11y);
		if (cancel) input = {};
		else if (input.Text != previous)
		{
			input.Error.clear();
			input.Pending = input.Text != m_SourceBuffer;
		}
		y += theme.ControlHeight;
		if (!error.empty())
			y += theme.FontSizeCaption + 3.0f;
		y += theme.PadSmall;
		if (committed && !CommitSourceInput()) ctx.SetFocus(sourceId);

		auto& formLanguage = ctx.Persist<uint32_t>(Wui::HashId("texture.source.form.language"), 0);
		if (formLanguage != Wui::LocalizationGeneration())
		{
			formLanguage = Wui::LocalizationGeneration();
			m_AssetFormNote.clear();
		}
		std::string form;
		std::string formCode;
		if (m_Container)
		{
			formCode = "container";
			form = m_AssetFormNote.empty() ? Wui::TrFormat("panel.texture.form.container",
				"Single-file asset: {bytes} bytes embedded; the import source is optional.",
				{ { "bytes", std::to_string(m_Payload.size()) } }) : m_AssetFormNote;
			if (!m_ImportSourceLogical.empty())
				form += "  " + Wui::TrFormat("panel.texture.source.import_on_disk",
					"Import source on disk: {path}",
					{ { "path", m_ImportSourceLogical } });
		}
		else if (m_LegacyAsset)
		{
			formCode = m_SourceLogical.empty() ? "legacy-broken" : "legacy";
			form = readOnly ? ThemeReadOnlyHint() : !m_AssetFormNote.empty() ? m_AssetFormNote : m_SourceLogical.empty()
				? Wui::Tr("panel.texture.form.legacy_broken",
					"Old-style settings file: no embedded source bytes and no source image — re-import "
					"the image to get a single-file asset.")
				: Wui::Tr("panel.texture.form.legacy",
					"Old-style settings file (no embedded bytes). Press Apply to re-import it as a "
					"single-file asset.");
			if (!m_SourceLogical.empty())
				form += "  " + Wui::TrFormat("panel.texture.source.resolved", "Resolved: {path}",
					{ { "path", m_SourceLogical } });
		}
		else
		{
			formCode = m_SourceLogical.empty() ? "none" : "external";
			form = m_SourceLogical.empty()
				? Wui::Tr("panel.texture.source.resolved.none", "Resolved: (not found)")
				: Wui::TrFormat("panel.texture.source.resolved", "Resolved: {path}",
					{ { "path", m_SourceLogical } });
		}
		Wui::Label(ctx, { x, y }, EllipsizeToWidth(ctx, form, width, theme.FontSizeCaption),
			formCode == "none" ? theme.Danger
				: (formCode == "legacy" ? theme.Warning : theme.TextDisabled),
			theme.FontSizeCaption);
		Wui::Tooltip(ctx, { x, y, width, theme.FontSizeCaption }, form);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("texture.source.form");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "status";
			node.Label = Wui::Tr("panel.texture.source.form.label", "Asset form / byte source");
			node.Value = formCode;
			node.Tooltip = form;
			node.Rect = { x, y, width, theme.FontSizeCaption };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("texture.source.bytes");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = Wui::Tr("panel.texture.source.bytes.label", "Byte source");
			node.Value = m_SourceLogical;
			node.Tooltip = Wui::Tr("panel.texture.source.bytes.tooltip",
				"Logical path the preview and the bake read: a single-file asset reads itself, an "
				"old-style asset reads its source image. Show in Explorer targets the same path.");
			node.Rect = { x, y + theme.FontSizeCaption, width, 2.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		y += theme.FontSizeCaption + theme.PadSmall;
		return y;
	}


float TextureSettingsPanel::DrawFields(Wui::WuiContext& ctx, const Wui::WuiTheme& theme, const Wui::WuiRect& rect, float y){
		const bool readOnly = ctx.Persist<bool>(Wui::HashId("texture.theme.read_only"), false);
		const float rowH = FieldRowHeight(theme);
		const float x = rect.X;
		const float width = rect.W;
		const float controlH = theme.ControlHeight;
		auto drawLabel = [&](const std::string& text, const std::string& tooltip, float rowTop)
		{
			const Wui::WuiRect labelRect { x, rowTop, width, theme.ControlHeight };
			Wui::Label(ctx, { x, rowTop + (theme.ControlHeight - theme.FontSizeBody) * 0.5f },
				EllipsizeToWidth(ctx, text, width, theme.FontSizeBody), theme.TextMuted,
				theme.FontSizeBody);
			if (!tooltip.empty())
				Wui::Tooltip(ctx, labelRect, tooltip);
		};
		auto controlRect = [&](float rowTop)
		{
			return Wui::WuiRect { x, rowTop + theme.ControlHeight, width, controlH };
		};
		const auto combo = [&](const char* key, const std::string& label,
			const std::vector<std::string>& options, int& selected)
		{
			const auto id = Wui::HashId(key);
			if (!readOnly) return Wui::Combo(ctx, id, controlRect(y), label, options, selected, theme);
			ReadOnlyTextureValue(ctx, id, controlRect(y), theme, label,
				selected >= 0 && static_cast<size_t>(selected) < options.size() ? options[selected] : "—");
			return false;
		};
		const auto check = [&](const char* key, const std::string& label, bool& value)
		{
			const auto id = Wui::HashId(key);
			const auto row = controlRect(y);
			if (!readOnly) return Wui::Checkbox(ctx, id,
				{ row.X, row.Y, std::min(row.W, 120.0f), row.H }, std::string(), value, theme);
			ReadOnlyTextureValue(ctx, id, row, theme, label, value ? Wui::Tr("panel.texture.option.on", "On")
				: Wui::Tr("panel.texture.option.off", "Off"));
			return false;
		};

		// ---- usage ----
		{
			const std::vector<std::string> options {
				Wui::Tr("panel.texture.usage.color", "Color (albedo)"),
				Wui::Tr("panel.texture.usage.normal", "Normal (R/G, BC5)"),
				Wui::Tr("panel.texture.usage.data", "Data (linear)"),
				Wui::Tr("panel.texture.usage.hdr", "HDR"),
				Wui::Tr("panel.texture.usage.ui", "UI (uncompressed)"),
			};
			int selected = static_cast<int>(m_Settings.Usage);
			drawLabel(Wui::Tr("panel.texture.usage", "Usage"),
				Wui::Tr("panel.texture.usage.tooltip",
					"How the texture is sampled: it picks the default compression / sRGB / mip policy "
					"(color → BC7, normal → BC5 + rebuilt Z, data → BC4, UI → uncompressed, no mips)."),
				y);
			if (combo("texture.field.usage", Wui::Tr("panel.texture.usage", "Usage"), options, selected)
				&& selected >= 0 && selected <= static_cast<int>(TextureUsage::Ui))
			{
				m_Settings.Usage = static_cast<TextureUsage>(selected);
				MarkSettingsDirty("usage");
			}
			y += rowH;
		}

		// ---- compression ----
		{
			const std::vector<std::string> options {
				Wui::Tr("panel.texture.option.auto", "Auto (usage)"),
				Wui::Tr("panel.texture.compression.none", "None (RGBA8)"),
				Wui::Tr("panel.texture.compression.bc7", "BC7"),
				Wui::Tr("panel.texture.compression.bc5", "BC5"),
				Wui::Tr("panel.texture.compression.bc4", "BC4"),
				Wui::Tr("panel.texture.compression.bc1", "BC1"),
				Wui::Tr("panel.texture.compression.bc3", "BC3"),
			};
			int selected = static_cast<int>(m_Settings.Compression);
			drawLabel(Wui::Tr("panel.texture.compression", "Compression"),
				Wui::Tr("panel.texture.compression.tooltip",
					"Block format of the baked artifact. Auto follows usage. The preview re-bakes "
					"automatically a moment after a change; Apply / Reimport write it to disk."),
				y);
			if (combo("texture.field.compression", Wui::Tr("panel.texture.compression", "Compression"), options, selected)
				&& selected >= 0 && selected <= static_cast<int>(TextureCompression::BC3))
			{
				m_Settings.Compression = static_cast<TextureCompression>(selected);
				MarkSettingsDirty("compression");
			}
			y += rowH;
		}

		{
			const std::vector<std::string> options {
				Wui::Tr("panel.texture.option.auto", "Auto (usage)"),
				Wui::Tr("panel.texture.option.on", "On"),
				Wui::Tr("panel.texture.option.off", "Off"),
			};
			int selected = m_Settings.SrgbExplicit ? (m_Settings.Srgb ? 1 : 2) : 0;
			drawLabel(Wui::Tr("panel.texture.srgb", "sRGB"),
				Wui::Tr("panel.texture.srgb.tooltip",
					"Hardware sRGB decode on sampling. Auto = on for color / UI usage, off for data "
					"textures (normal / AO / roughness) — the most common source of wrong-looking colors."),
				y);
			if (combo("texture.field.srgb", Wui::Tr("panel.texture.srgb", "sRGB"), options, selected))
			{
				if (selected == 0)
					m_Settings.SrgbExplicit = false;
				else
				{
					m_Settings.SrgbExplicit = true;
					m_Settings.Srgb = selected == 1;
				}
				MarkSettingsDirty("srgb");
			}
			y += rowH;
		}

		{
			const std::vector<std::string> options {
				Wui::Tr("panel.texture.option.auto", "Auto (usage)"),
				Wui::Tr("panel.texture.option.on", "On"),
				Wui::Tr("panel.texture.option.off", "Off"),
			};
			int selected = m_Settings.MipmapsExplicit ? (m_Settings.Mipmaps ? 1 : 2) : 0;
			drawLabel(Wui::Tr("panel.texture.mipmaps", "Mipmaps"),
				Wui::Tr("panel.texture.mipmaps.tooltip",
					"Bake a mip chain (auto = on for every usage except UI). Mips fix the shimmering of "
					"distant surfaces; UI atlases stay single-level."),
				y);
			if (combo("texture.field.mipmaps", Wui::Tr("panel.texture.mipmaps", "Mipmaps"), options, selected))
			{
				if (selected == 0)
					m_Settings.MipmapsExplicit = false;
				else
				{
					m_Settings.MipmapsExplicit = true;
					m_Settings.Mipmaps = selected == 1;
				}
				MarkSettingsDirty("mipmaps");
			}
			y += rowH;
		}

		// ---- mip_filter ----
		{
			const std::vector<std::string> options {
				Wui::Tr("panel.texture.mip_filter.box", "Box"),
				Wui::Tr("panel.texture.mip_filter.gamma", "Gamma-correct"),
			};
			int selected = static_cast<int>(m_Settings.MipFilter);
			drawLabel(Wui::Tr("panel.texture.mip_filter", "Mip filter"),
				Wui::Tr("panel.texture.mip_filter.tooltip",
					"Downsampling filter for the mip chain: gamma-correct averages in linear space "
					"(sRGB textures keep their brightness), box averages the raw bytes."),
				y);
			if (combo("texture.field.mip_filter", Wui::Tr("panel.texture.mip_filter", "Mip filter"), options, selected)
				&& selected >= 0 && selected <= static_cast<int>(TextureMipFilter::GammaCorrect))
			{
				m_Settings.MipFilter = static_cast<TextureMipFilter>(selected);
				MarkSettingsDirty("mip_filter");
			}
			y += rowH;
		}

		// ---- max_size ----
		{
			int64_t value = static_cast<int64_t>(m_Settings.MaxSize);
			drawLabel(Wui::Tr("panel.texture.max_size", "Max size"),
				Wui::Tr("panel.texture.max_size.tooltip",
					"Longest edge of the baked image in pixels; 0 = unlimited. Larger sources are scaled "
					"down proportionally (values under 4 are invalid)."),
				y);
			Wui::WuiNumberStyle style;
			style.Unit = "px";
			style.Steppers = true;
			if (readOnly)
				ReadOnlyTextureValue(ctx, Wui::HashId("texture.field.max_size"), controlRect(y), theme,
					Wui::Tr("panel.texture.max_size", "Max size"), std::to_string(value) + " px");
			else if (Wui::NumberFieldInt(ctx, Wui::HashId("texture.field.max_size"), controlRect(y), value, 0,
					16384, theme, style)
				&& value >= 0)
			{
				m_Settings.MaxSize = static_cast<uint32_t>(value);
				MarkSettingsDirty("max_size");
			}
			y += rowH;
		}

		// ---- wrap ----
		{
			const std::vector<std::string> options {
				Wui::Tr("panel.texture.wrap.repeat", "Repeat"),
				Wui::Tr("panel.texture.wrap.clamp", "Clamp"),
				Wui::Tr("panel.texture.wrap.mirror", "Mirror"),
			};
			int selected = static_cast<int>(m_Settings.Wrap);
			drawLabel(Wui::Tr("panel.texture.wrap", "Wrap"),
				Wui::Tr("panel.texture.wrap.tooltip",
					"Sampler address mode, baked into the artifact header and applied by the runtime."),
				y);
			if (combo("texture.field.wrap", Wui::Tr("panel.texture.wrap", "Wrap"), options, selected)
				&& selected >= 0 && selected <= static_cast<int>(TextureWrap::Mirror))
			{
				m_Settings.Wrap = static_cast<TextureWrap>(selected);
				MarkSettingsDirty("wrap");
			}
			y += rowH;
		}

		// ---- filter ----
		{
			const std::vector<std::string> options {
				Wui::Tr("panel.texture.filter.point", "Point"),
				Wui::Tr("panel.texture.filter.bilinear", "Bilinear"),
				Wui::Tr("panel.texture.filter.trilinear", "Trilinear"),
			};
			int selected = static_cast<int>(m_Settings.Filter);
			drawLabel(Wui::Tr("panel.texture.filter", "Filter"),
				Wui::Tr("panel.texture.filter.tooltip",
					"Minification / magnification filter. Trilinear equals bilinear when mipmaps are off."),
				y);
			if (combo("texture.field.filter", Wui::Tr("panel.texture.filter", "Filter"), options, selected)
				&& selected >= 0 && selected <= static_cast<int>(TextureFilter::Trilinear))
			{
				m_Settings.Filter = static_cast<TextureFilter>(selected);
				MarkSettingsDirty("filter");
			}
			y += rowH;
		}

		// ---- anisotropy ----
		{
			int value = static_cast<int>(m_Settings.Anisotropy);
			drawLabel(Wui::Tr("panel.texture.anisotropy", "Anisotropy"),
				Wui::Tr("panel.texture.anisotropy.tooltip",
					"1..16; the runtime clamps it to the device limit. Higher values keep slanted "
					"surfaces sharp."),
				y);
			if (readOnly)
				ReadOnlyTextureValue(ctx, Wui::HashId("texture.field.anisotropy"), controlRect(y), theme,
					Wui::Tr("panel.texture.anisotropy", "Anisotropy"), std::to_string(value));
			else if (Wui::StepperInt(ctx, Wui::HashId("texture.field.anisotropy"), controlRect(y), value, 1, 16,
					theme, Wui::WuiNumberStyle {}))
			{
				m_Settings.Anisotropy = static_cast<uint32_t>(value);
				MarkSettingsDirty("anisotropy");
			}
			y += rowH;
		}

		// ---- premultiply_alpha ----
		{
			bool value = m_Settings.PremultiplyAlpha;
			drawLabel(Wui::Tr("panel.texture.premultiply_alpha", "Premultiply alpha"),
				Wui::Tr("panel.texture.premultiply_alpha.tooltip",
					"Store premultiplied alpha in the artifact (UI / decal style blending)."),
				y);
			if (check("texture.field.premultiply_alpha", Wui::Tr("panel.texture.premultiply_alpha", "Premultiply alpha"), value))
			{
				m_Settings.PremultiplyAlpha = value;
				MarkSettingsDirty("premultiply_alpha");
			}
			y += rowH;
		}

		// ---- flip_y ----
		{
			bool value = m_Settings.FlipY;
			drawLabel(Wui::Tr("panel.texture.flip_y", "Flip Y"),
				Wui::Tr("panel.texture.flip_y.tooltip",
					"Bake the image flipped vertically. Content textures default to no flip (UV origin "
					"top-left)."),
				y);
			if (check("texture.field.flip_y", Wui::Tr("panel.texture.flip_y", "Flip Y"), value))
			{
				m_Settings.FlipY = value;
				MarkSettingsDirty("flip_y");
			}
			y += rowH;
		}
		return y;
	}

}

namespace World
{
	void TextureSettingsPanel::BindDocumentView(EditorViewState& view)
	{
		// The decoded pixels, baked artifact, source and worker are document-owned.
		// Only the channel-masked upload must be unique for simultaneous views.
		view.Copy(m_Channel, m_ZoomFactor, m_ZoomAbsolute, m_CenterU, m_CenterV, m_Scroll);
		view.Fresh(m_SourceInput, m_PanActive, m_PanLast, m_Draft, m_Shown, m_LastRenderFrame, m_RenderedOnce,
			m_ResetConfirmOpen, m_PendingResetConfirm, m_Ctx);
		view.Init(m_DraftDirty, true);
		view.ReleasePreview = [this](bool) {
			m_Shown = {};
			ReleasePreviewSlot(m_Draft);
		};
	}
}
