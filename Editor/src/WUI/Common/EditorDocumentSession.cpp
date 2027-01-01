#include "WUI/Common/EditorDocumentSession.h"
#include "Document/EditorDocument.h"
#include "WUI/Common/AssetOpenService.h"
#include "WUI/Common/AssetSearchIndex.h"
#include "WUI/Common/EditorViewState.h"
#include "WUI/Panels/MaterialEditorPanel.h"
#include "WUI/Panels/ScriptEditorPanel.h"
#include "WUI/Panels/TextureSettingsPanel.h"
#include "WUI/Panels/UiDesignerPanel.h"
#include "WUI/Panels/ModelPreviewPanel.h"
#include "WUI/Panels/AnimGraphPanel.h"
#include "WUI/Panels/AssetInfoPanel.h"
#include "WUI/Panels/BehaviorTreeEditorPanel.h"
#include "WUI/Panels/ClothAssetEditorPanel.h"
#include "WUI/Panels/CurveEditorPanel.h"
#include "WUI/Panels/InputMapPanel.h"
#include "WUI/Panels/ParticleEditorPanel.h"
#include "WUI/Panels/PCGEditorPanel.h"
#include "WUI/Panels/PhysicsMaterialEditorPanel.h"
#include "WUI/Panels/PrefabPanel.h"
#include "WUI/Panels/RuleTileEditorPanel.h"
#include "WUI/Panels/SequencerPanel.h"
#include "WUI/Panels/SoundEventEditorPanel.h"
#include "WUI/Panels/SpriteAnimationEditorPanel.h"
#include "WUI/Panels/SpriteAtlasEditorPanel.h"
#include "WUI/Panels/TilemapEditorPanel.h"
#include "WUI/Panels/UiThemeEditorPanel.h"
#include "World/Gameplay/Prefab/Prefab.h"
#include "World/Renderer/MaterialLibrary.h"
#include "World/Renderer/Renderer.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cstring>

namespace World
{
	namespace MaterialEditorPanelDetail
	{
		bool IsMaterialLibraryShaderPath(const std::string& logicalPath);
	}

	// Commands are dispatched serially by the shell. A secondary view delegates
	// to one canonical editor, including when the original tab is no longer shown.
	class EditorDocumentSession final : public EditorPanel
	{
	public:
		EditorDocumentSession(EditorPanel& original, std::string id)
			: m_Original(original), m_View(std::move(id))
		{
			Visit(original, &m_View, nullptr);
			if (m_View.ReleasePreview)
				Renderer::RegisterDeviceReleaseHook(this, [this] { Release(false); });
		}

		~EditorDocumentSession() override
		{
			if (!m_View.ReleasePreview) return;
			Renderer::UnregisterDeviceReleaseHook(this);
			Release(true);
		}

		const char* Id() const override { return m_View.Id.c_str(); }
		const char* Title() const override { return m_Original.Title(); }
		bool HasPanelMenuBar() const override { return m_Original.HasPanelMenuBar(); }
		void OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override
		{
			EditorViewState::Scope scope(m_View);
			m_Original.OnRender(ctx, rect, host);
		}
		void DrawPanelMenuBar(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host) override
		{
			EditorViewState::Scope scope(m_View);
			m_Original.DrawPanelMenuBar(ctx, rect, host);
		}
		bool CanDocumentHistory(bool redo) const override
		{
			EditorViewState::Scope scope(m_View);
			return m_Original.CanDocumentHistory(redo);
		}
		bool HandleDocumentHistory(bool redo) override
		{
			EditorViewState::Scope scope(m_View);
			return m_Original.HandleDocumentHistory(redo);
		}
		bool OnShortcut(uint32_t code, bool ctrl, bool shift, bool alt) override
		{
			EditorViewState::Scope scope(m_View);
			return m_Original.OnShortcut(code, ctrl, shift, alt);
		}

		static EditorPanel& Original(EditorPanel& panel)
		{
			if (auto* view = dynamic_cast<EditorDocumentSession*>(&panel)) return view->m_Original;
			return panel;
		}

		static bool Restore(EditorPanel& owner, const std::string& path)
		{
			if (auto* p = dynamic_cast<UiDesignerPanel*>(&owner)) return p->OpenDocumentPath(path);
			if (auto* p = dynamic_cast<AnimGraphPanel*>(&owner)) return p->LoadGraph(path, false);
			if (auto* p = dynamic_cast<BehaviorTreeEditorPanel*>(&owner)) return p->LoadAsset(path);
			if (auto* p = dynamic_cast<PCGEditorPanel*>(&owner))
			{
				p->LoadGraphAsset(path);
				return !p->m_GraphLoadFailed && p->m_GraphAssetPath == path;
			}
			if (auto* p = dynamic_cast<TextureSettingsPanel*>(&owner))
			{
				p->RequestOpenAsset(path);
				if (!p->m_Loaded) p->ReloadFromDisk(false);
				return p->m_Loaded && p->m_LoadError.empty() && p->AssetLogicalPath() == path;
			}
			if (auto* p = dynamic_cast<InputMapPanel*>(&owner)) p->EnsureLoaded();
			else if (auto* p = dynamic_cast<CurveEditorPanel*>(&owner)) p->LoadAsset(path);
			else if (auto* p = dynamic_cast<ParticleEditorPanel*>(&owner)) p->LoadAsset(path);
			else if (auto* p = dynamic_cast<PhysicsMaterialEditorPanel*>(&owner)) p->LoadAsset(path);
			else if (auto* p = dynamic_cast<SequencerPanel*>(&owner)) p->LoadAsset(path);
			else if (auto* p = dynamic_cast<SoundEventEditorPanel*>(&owner)) p->LoadEvent(path);
			else return false;
			return EditorDocumentAssetPath(owner) == path;
		}

		static bool RelocateMaterial(MaterialEditorPanel& panel, const std::string& from, const std::string& to)
		{
			if (panel.IsLocalMaterial()) return false;
			if (panel.IsShaderDocument())
			{
				// A queued result carries the old include roots and permutation key.
				// Keep the live buffer (including undo, cursor and saved revision).
				++panel.m_ShaderCompileSerial;
				panel.m_ShaderPath = to;
				panel.m_ShaderIsLibrary = MaterialEditorPanelDetail::IsMaterialLibraryShaderPath(to);
				if (panel.m_Material)
				{
					panel.m_Material->SetSurfaceKeyOverride({});
					panel.m_Material->SetShaderPath(panel.m_ShaderIsLibrary ? std::string{} : to);
				}
				panel.m_ShaderInstalledKey.clear();
				panel.m_ShaderInstalledVersion = 0;
				panel.m_ShaderLastArtifactSource.clear();
				panel.m_ShaderRequestedRevision = ~0ull;
				panel.m_ShaderForceCompile = !panel.m_ShaderIsLibrary;
				panel.m_ShaderDiskStampValid = false;
				panel.m_ShaderDiagnostics.clear();
				panel.m_ShaderCompileStatus.clear();
				panel.m_ShaderCompileFailed = false;
			}
			else
			{
				if (!panel.m_Material || !panel.m_SavedAsset ||
					panel.m_Material->GetPath() != from || panel.m_SavedAsset->GetPath() != from) return false;
				const auto previousKey = MaterialEditorPanel::DraftAssetKey(from);
				if (previousKey != MaterialEditorPanel::DraftAssetKey(to) && panel.HasRegisteredAsset(to)) return false;
				auto draft = MaterialLibrary::CloneAfterMove(*panel.m_Material, to);
				auto saved = MaterialLibrary::CloneAfterMove(*panel.m_SavedAsset, to);
				if (!draft || !saved) return false;
				// Unregister while the old weak registration still names our draft.
				const bool previewParent = panel.m_PreviewParentDraft;
				panel.UnregisterAssetDraft();
				panel.m_Path = to;
				panel.m_Material = std::move(draft);
				panel.m_SavedAsset = std::move(saved);
				panel.RegisterAssetDraft();
				panel.m_PreviewParentDraft = previewParent;
				if (panel.m_SaveAsSource == previousKey) panel.m_SaveAsSource = panel.m_RegisteredAsset;
				panel.m_ValidationPath.clear();
				panel.m_ValidationRevision = 0;
				panel.m_ReferenceJob.reset();
			}
			panel.m_PanelId = "material:" + to;
			panel.m_TitleStem = std::filesystem::u8path(to).stem().u8string();
			panel.m_PanelTitle.clear();
			panel.m_PreviewDirty = true;
			return true;
		}

		static bool Relocate(EditorPanel& owner, const std::string& from, const std::string& to)
		{
			if (auto* p = dynamic_cast<MaterialEditorPanel*>(&owner)) return RelocateMaterial(*p, from, to);
			if (auto* p = dynamic_cast<ClothAssetEditorPanel*>(&owner)) return p->RelocateDocument(to);
			if (auto* p = dynamic_cast<UiThemeEditorPanel*>(&owner)) return p->RelocateDocument(to);

			// Keep each baseline and all undo entries attached to the very same
			// map node. Never replace another file's inactive draft at the target.
			const auto occupied = [&](const auto& documents) {
				return std::any_of(documents.begin(), documents.end(), [&](const auto& entry) {
					return entry.first != from && _stricmp(entry.first.c_str(), to.c_str()) == 0;
				});
			};
			const auto rekey = [&](auto& panel) {
				auto& documents = panel.m_Documents;
				auto found = documents.find(from);
				if (found == documents.end() || !found->second.Exists || occupied(documents)) return false;
				auto node = documents.extract(found);
				node.key() = to;
				documents.insert(std::move(node));
				panel.m_LoadedPath = to;
				return true;
			};
			if (auto* p = dynamic_cast<CurveEditorPanel*>(&owner))
			{
				if (p->m_Key != from || !rekey(*p)) return false;
				p->m_Key = to;
				p->UpdateTitle();
				return true;
			}
			if (auto* p = dynamic_cast<ParticleEditorPanel*>(&owner))
			{
				if (p->m_Key != from || !rekey(*p)) return false;
				p->m_Key = to;
				if (p->m_SaveKey == from) p->m_SaveKey = to;
				return true;
			}
			if (auto* p = dynamic_cast<SequencerPanel*>(&owner))
			{
				if (p->m_Key != from || !rekey(*p)) return false;
				p->m_Key = to;
				return true;
			}
			if (auto* p = dynamic_cast<PhysicsMaterialEditorPanel*>(&owner))
			{
				if (!rekey(*p)) return false;
				std::replace(p->m_AvailableAssets.begin(), p->m_AvailableAssets.end(), from, to);
				return true;
			}
			if (auto* p = dynamic_cast<SoundEventEditorPanel*>(&owner))
			{
				if (!rekey(*p)) return false;
				std::replace(p->m_AvailableSoundFiles.begin(), p->m_AvailableSoundFiles.end(), from, to);
				return true;
			}
			if (auto* p = dynamic_cast<TextureSettingsPanel*>(&owner))
			{
				if (!p->m_AssetFileExists || occupied(p->m_Inactive)) return false;
				p->m_AssetLogical = to;
				p->m_ArtifactStampsValid = false;
				return true;
			}
			if (auto* p = dynamic_cast<AnimGraphPanel*>(&owner))
			{
				if (occupied(p->m_Inactive)) return false;
				p->m_LoadedPath = to;
				if (p->m_OpenPathBuffer == from) p->m_OpenPathBuffer = to;
				return true;
			}
			if (auto* p = dynamic_cast<BehaviorTreeEditorPanel*>(&owner))
			{
				if (!p->m_Base.Exists || occupied(p->m_Parked)) return false;
				p->m_LogicalPath = to;
				p->m_AssetName = std::filesystem::u8path(to).stem().u8string();
				if (p->m_Mode == BehaviorTreeEditorPanel::EditorMode::EQSQuery)
				{
					if (p->m_EQSPreview.BoundAssetPath == from) p->m_EQSPreview.BoundAssetPath = to;
					if (g_EQSPreviewState.BoundAssetPath == from) g_EQSPreviewState.BoundAssetPath = to;
				}
				return true;
			}
			if (auto* p = dynamic_cast<PCGEditorPanel*>(&owner))
			{
				if (p->m_GraphBaseline.empty() || p->m_GraphLoadFailed) return false;
				p->m_GraphAssetPath = to;
				// Let the panel observe an accompanying scene binding change
				// without replacing the open graph on its next frame.
				p->m_ExplicitGraphOpen = true;
				return true;
			}
			if (auto* p = dynamic_cast<AssetInfoPanel*>(&owner))
			{
				p->m_Logical = to;
				p->m_Id = "asset_info:" + to;
				p->m_Title = std::filesystem::u8path(to).filename().generic_u8string();
				return true;
			}

			const auto rename = [&](auto& panel, const char* prefix) {
				panel.m_LogicalPath = to;
				panel.m_PanelId = prefix + to;
				panel.m_PanelTitle.clear();
				return true;
			};
			if (auto* p = dynamic_cast<ModelPreviewPanel*>(&owner))
			{
				// Finish a ready initial load under its original generation. An
				// in-flight read would be discarded once the path changed.
				p->PollAsyncModelLoad();
				if (p->m_AsyncLoadRunning || p->m_AsyncSaveRunning) return false;
				return rename(*p, "model:");
			}
			if (auto* p = dynamic_cast<PrefabPanel*>(&owner))
			{
				if (auto* document = p->m_FullDocument)
				{
					const auto target = Gameplay::ResolvePrefabPath(to);
					if (target.empty() || document->GetScene() != p->m_Staging ||
						document->GetPath() != Gameplay::ResolvePrefabPath(from)) return false;
					document->AttachPrefab(p->m_Staging, target, document->BaselineVersion(), document->IsDirty());
				}
				return rename(*p, "prefab:");
			}
			const auto sprite = [&](auto& panel, const char* prefix) {
				std::error_code ec;
				auto file = std::filesystem::canonical(Editor::AssetSearch::DiskPath(to), ec);
				if (ec || panel.m_OriginalFile.empty()) return false;
				panel.m_OriginalFile = std::move(file);
				return rename(panel, prefix);
			};
			if (auto* p = dynamic_cast<SpriteAtlasEditorPanel*>(&owner)) return sprite(*p, "atlas:");
			if (auto* p = dynamic_cast<SpriteAnimationEditorPanel*>(&owner)) return sprite(*p, "anim:");
			if (auto* p = dynamic_cast<RuleTileEditorPanel*>(&owner)) return sprite(*p, "ruletile:");
			if (auto* p = dynamic_cast<TilemapEditorPanel*>(&owner)) return sprite(*p, "tilemap:");
			return false;
		}

		static std::optional<bool> RestoreParked(EditorPanel& from, EditorPanel& to, const std::string& path)
		{
			if (&from == &to || path.empty() || EditorDocumentAssetPath(from) == path)
				return std::nullopt;
			// These editors keep inactive entries in the same map as their
			// active document. Moving a node preserves the text buffer, undo
			// stack, preview state and save baseline, including non-copyable data.
			const auto lookup = [&](auto& source) {
				auto found = source.find(path);
				if (found != source.end()) return found;
				return std::find_if(source.begin(), source.end(), [&](const auto& entry) {
					return _stricmp(entry.first.c_str(), path.c_str()) == 0;
				});
			};
			const auto transfer = [&](auto& source, auto& target) -> std::optional<bool> {
				auto found = lookup(source);
				if (found == source.end()) return std::nullopt;
				const auto key = found->first;
				if (target.count(key)) return false;
				target.insert(source.extract(found));
				try
				{
					if (Restore(to, key)) return true;
				}
				catch (...)
				{
					source.insert(target.extract(key));
					throw;
				}
				source.insert(target.extract(key));
				return false;
			};
			if (auto* p = dynamic_cast<CurveEditorPanel*>(&from))
				if (auto* q = dynamic_cast<CurveEditorPanel*>(&to)) return transfer(p->m_Documents, q->m_Documents);
			if (auto* p = dynamic_cast<ParticleEditorPanel*>(&from))
				if (auto* q = dynamic_cast<ParticleEditorPanel*>(&to)) return transfer(p->m_Documents, q->m_Documents);
			if (auto* p = dynamic_cast<PhysicsMaterialEditorPanel*>(&from))
				if (auto* q = dynamic_cast<PhysicsMaterialEditorPanel*>(&to)) return transfer(p->m_Documents, q->m_Documents);
			if (auto* p = dynamic_cast<SoundEventEditorPanel*>(&from))
				if (auto* q = dynamic_cast<SoundEventEditorPanel*>(&to)) return transfer(p->m_Documents, q->m_Documents);
			if (auto* p = dynamic_cast<BehaviorTreeEditorPanel*>(&from))
				if (auto* q = dynamic_cast<BehaviorTreeEditorPanel*>(&to)) return transfer(p->m_Parked, q->m_Parked);
			if (auto* p = dynamic_cast<AnimGraphPanel*>(&from))
				if (auto* q = dynamic_cast<AnimGraphPanel*>(&to)) return transfer(p->m_Inactive, q->m_Inactive);
			if (auto* p = dynamic_cast<TextureSettingsPanel*>(&from))
				if (auto* q = dynamic_cast<TextureSettingsPanel*>(&to))
				{
					const auto parked = lookup(p->m_Inactive);
					if (parked == p->m_Inactive.end()) return std::nullopt;
					if (parked->second.m_Loaded && parked->second.m_LoadError.empty())
						return transfer(p->m_Inactive, q->m_Inactive);
					// Opening a texture consumes its inactive entry before validating
					// the payload. Keep the source intact until that work succeeds.
					if (!q->m_Inactive.emplace(parked->first, parked->second).second || !Restore(to, parked->first))
						return false;
					p->m_Inactive.erase(parked);
					return true;
				}
			return std::nullopt;
		}

		static size_t ViewFields(EditorPanel& panel, bool discard)
		{
			if (auto* view = dynamic_cast<EditorDocumentSession*>(&panel))
			{
				EditorViewState::Scope scope(view->m_View);
				return ViewFields(view->m_Original, discard);
			}
			if (auto* material = dynamic_cast<MaterialEditorPanel*>(&panel))
			{
				if (discard) material->ClearPendingFieldInput();
				return material->m_FieldNamePending ? 1u : 0u;
			}
			if (auto* designer = dynamic_cast<UiDesignerPanel*>(&panel))
			{
				if (discard) designer->DiscardPropertyFields();
				return designer->PendingPropertyFields();
			}
			if (auto* texture = dynamic_cast<TextureSettingsPanel*>(&panel))
			{
				if (discard) texture->m_SourceInput = {};
				return texture->m_SourceInput.Pending ? 1u : 0u;
			}
			if (auto* model = dynamic_cast<ModelPreviewPanel*>(&panel))
			{
				if (discard) model->m_NodeNames.erase(model->m_ViewId);
				const auto edits = model->m_NodeNames.find(model->m_ViewId);
				return edits == model->m_NodeNames.end() ? 0u : edits->second.size();
			}
			return 0;
		}

		// One type list drives menu availability, view binding and asset routing.
		static bool Visit(EditorPanel& panel, EditorViewState* state, std::string* path)
		{
			if (auto* p = dynamic_cast<MaterialEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->IsLocalMaterial() ? p->Id() : (p->IsShaderDocument() ? p->GetShaderPath() : p->GetMaterialPath());
				return true;
			}
			if (auto* p = dynamic_cast<ScriptEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->LogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<TextureSettingsPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path && p->m_Loaded) *path = p->AssetLogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<UiDesignerPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->DocumentAssetPath();
				return true;
			}
			if (auto* p = dynamic_cast<ModelPreviewPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->LogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<AnimGraphPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->GetLoadedPath();
				return true;
			}
			if (auto* p = dynamic_cast<AssetInfoPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->m_Logical;
				return true;
			}
			if (auto* p = dynamic_cast<BehaviorTreeEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				// The pristine template has a suggested save name, not an
				// opened file. A real file can already exist with that name.
				if (path && (p->m_Base.Exists || p->m_Dirty)) *path = p->GetLogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<ClothAssetEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->DocumentAssetPath();
				return true;
			}
			if (auto* p = dynamic_cast<CurveEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->GetLoadedPath();
				return true;
			}
			if (auto* p = dynamic_cast<InputMapPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->m_LogicalPath;
				return true;
			}
			if (auto* p = dynamic_cast<ParticleEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->GetLoadedPath();
				return true;
			}
			if (auto* p = dynamic_cast<PCGEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->m_GraphAssetPath;
				return true;
			}
			if (auto* p = dynamic_cast<PhysicsMaterialEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->GetLoadedPath();
				return true;
			}
			if (auto* p = dynamic_cast<PrefabPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->LogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<RuleTileEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->LogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<SequencerPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->GetLoadedPath();
				return true;
			}
			if (auto* p = dynamic_cast<SoundEventEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->GetLoadedPath();
				return true;
			}
			if (auto* p = dynamic_cast<SpriteAnimationEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->LogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<SpriteAtlasEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->LogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<TilemapEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->LogicalPath();
				return true;
			}
			if (auto* p = dynamic_cast<UiThemeEditorPanel*>(&panel))
			{
				if (state) p->BindDocumentView(*state);
				if (path) *path = p->DocumentAssetPath();
				return true;
			}
			return false;
		}

	private:
		void Release(bool defer)
		{
			EditorViewState::Scope scope(m_View);
			m_View.ReleasePreview(defer);
		}

		EditorPanel& m_Original;
		mutable EditorViewState m_View;
	};

	bool ResolveEditorDocumentTarget(const std::string& input, Editor::AssetOpenTarget& target, std::string& error)
	{
		if (Editor::AssetOpenService::Resolve(input, target, error)) return true;
		// A deleted file or an unverified write may still have a live UI
		// draft. Review that exact session, without opening arbitrary paths.
		if (input.empty() || input.find('\0') != std::string::npos || Paths::AssetRoot().empty()) return false;
		try
		{
			namespace fs = std::filesystem;
			auto path = fs::u8path(input);
			if (!UiDocumentSession::IsLayout(path)) return false;
			if (!path.is_absolute()) path = Editor::AssetSearch::DiskPath(Editor::AssetSearch::LogicalPath(input));
			const auto draft = UiDocumentSession::Find(path);
			if (!draft || (!draft->Dirty() && !draft->HasConflicts())) return false;
			std::error_code ec;
			const auto relative = fs::relative(draft->File(), Paths::AssetRoot(), ec);
			if (ec || relative.empty() || relative.has_root_path() || *relative.begin() == "..") return false;
			const auto logical = relative.generic_u8string();
			if (UiDocumentSession::Find(Editor::AssetSearch::DiskPath(logical)) != draft) return false;
			target.File = draft->File();
			target.Logical = logical;
			target.Type = DescribeAssetType(target.File, false);
			error.clear();
			return true;
		}
		catch (const std::exception&) { return false; }
	}

	bool SupportsEditorDocumentView(EditorPanel& panel)
	{
		return EditorDocumentSession::Visit(EditorDocumentSession::Original(panel), nullptr, nullptr);
	}

	std::unique_ptr<EditorPanel> CreateEditorDocumentView(EditorPanel& original, const std::string& viewId)
	{
		auto& owner = EditorDocumentSession::Original(original);
		if (viewId.empty() || viewId == owner.Id() || viewId == original.Id() || !SupportsEditorDocumentView(owner))
			return {};
		return std::make_unique<EditorDocumentSession>(owner, viewId);
	}

	std::string EditorDocumentAssetPath(EditorPanel& panel)
	{
		std::string path;
		EditorDocumentSession::Visit(EditorDocumentSession::Original(panel), nullptr, &path);
		return path;
	}

	bool RestoreEditorDocumentAsset(EditorPanel& canonical, const std::string& path)
	{
		if (path.empty() || path.find('\0') != std::string::npos ||
			&EditorDocumentSession::Original(canonical) != &canonical) return false;
		const auto logical = std::filesystem::u8path(path).lexically_normal();
		if (logical.empty() || logical.has_root_path() || *logical.begin() == "..") return false;
		const auto key = logical.generic_u8string();
		if (EditorDocumentAssetPath(canonical) == key) return true;
		return EditorDocumentSession::Restore(canonical, key);
	}

	bool RelocateEditorDocumentAsset(EditorPanel& canonical, const std::string& from, const std::string& to)
	{
		// Snapshot the old key because the caller may have passed the panel's
		// own path by reference. Only a project file of the same type can move.
		const auto oldKey = EditorDocumentAssetPath(canonical);
		if (oldKey.empty() || oldKey != from || from == to || to.empty() || _strnicmp(from.c_str(), "engine/", 7) == 0 ||
			&EditorDocumentSession::Original(canonical) != &canonical) return false;
		auto nextKey = to;
		if (!Editor::AssetSearch::Normalize(nextKey, false) || nextKey != to ||
			_stricmp(std::filesystem::u8path(from).extension().u8string().c_str(),
				std::filesystem::u8path(to).extension().u8string().c_str()) != 0) return false;
		return EditorDocumentSession::Relocate(canonical, oldKey, nextKey);
	}

	std::optional<bool> RestoreParkedEditorDocument(EditorPanel& from, EditorPanel& to, const std::string& path)
	{
		return EditorDocumentSession::RestoreParked(from, to, path);
	}

	size_t PendingEditorViewFields(EditorPanel& panel)
	{
		return EditorDocumentSession::ViewFields(panel, false);
	}

	void DiscardEditorViewFields(EditorPanel& panel)
	{
		EditorDocumentSession::ViewFields(panel, true);
	}
}
