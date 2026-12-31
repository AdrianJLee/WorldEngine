#include "MaterialEditorPanel_Internal.h"
#include "WUI/Shell/EditorShell.h"
#include "WUI/Common/AssetReferenceField.h"

namespace World
{
	namespace
	{
		std::string LocalStamp(const MaterialSlotOverride& record)
		{
			std::string stamp = record.MaterialPath + "\n" + std::to_string(record.MaterialId.Value);
			const auto append = [&](const std::string& text) { stamp += "/" + std::to_string(text.size()) + "/" + text; };
			for (size_t i = 0; i < kMaterialFieldCount; ++i)
			{
				const auto field = static_cast<MaterialField>(i);
				if (!record.Patch.Overridden.Has(field)) continue;
				append(MaterialIO::FieldKey(field));
				append(MaterialIO::FormatFieldValue(record.Patch.Values, field));
			}
			for (const auto& p : record.Patch.Params)
			{
				append(p.Name);
				append(p.Value);
				const auto binding = record.Patch.ParamBindings.find(p.Name);
				if (binding != record.Patch.ParamBindings.end())
				{
					append(binding->second.ShaderPath);
					append(ParamTypeName(binding->second.Type));
				}
			}
			return stamp;
		}
	}

	void MaterialEditorPanel::BindLocalMaterial(PanelHost& host, const Editor::SlotTarget& target)
	{
		m_LocalHost = &host;
		m_LocalTarget = target;
		m_PanelId = "material-local:" + target.Key();
		auto e = target.Object;
		const std::string name = e.HasComponent<TagComponent>()
			? StringPool::Get().NameOf(e.GetComponent<TagComponent>().Tag) : std::to_string(target.ObjectId);
		m_TitleStem = name + " / " + target.Label() + " · " + Wui::Tr("material.local", "Local");
		m_PanelTitle.clear();
		SyncLocalLayer(host);
	}

	bool MaterialEditorPanel::SyncLocalLayer(PanelHost& host)
	{
		if (!m_LocalTarget.Valid(host)) return false;
		auto parent = m_LocalTarget.Parent(m_LocalBase);
		if (!parent) return false;
		auto record = m_LocalTarget.Record();
		const auto stamp = LocalStamp(record);
		const uint32_t revision = parent ? parent->GetRevision() : 0;
		if (m_Material && m_LocalBase == parent && revision == m_LocalParentRevision && stamp == m_LocalSnapshot)
			return true;
		auto layer = CreateSlotLayer(record, parent, &m_LoadError);
		if (!layer) return false;
		// Local patch edits can replace the editable layer without changing the
		// reference. Keep both independent cameras and lights in that case.
		if (m_LocalBase && (m_LocalBase != parent || revision != m_LocalParentRevision))
			InvalidatePreviewComparison();
		m_LocalBase = parent;
		m_LocalSnapshot = stamp;
		m_LocalParentRevision = revision;
		m_Material = std::move(layer);
		m_Path = parent ? parent->GetPath() : std::string();
		m_ValidationRevision = 0;
		m_PreviewDirty = true;
		++m_EditSerial;
		return true;
	}

	bool MaterialEditorPanel::LocalHistory(bool redo, bool apply) const
	{
		if (!m_LocalHost || m_LocalHost->IsReadOnlyMode() || m_ExtractOpen || !m_LocalTarget.Valid(*m_LocalHost)) return false;
		auto& history = m_LocalHost->GetCommandHistory();
		if (!apply) return redo ? history.CanRedo() : history.CanUndo();
		if (!(redo ? history.Redo() : history.Undo())) return false;
		m_LocalHost->MarkDocumentDirty();
		return true;
	}

	void MaterialEditorPanel::DrawLocalMaterial(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		using namespace Wui;
		const auto& theme = host.Theme();
		const auto save = std::exchange(m_PendingMaterialSave, false);
		const bool valid = SyncLocalLayer(host);
		if (!valid || SyncLocalBinding(host))
		{
			if (valid) ClearPendingFieldInput();
			CloseDocumentMenus(ctx, m_PanelId);
			RetireMaterialControls(ctx, true);
			m_LocalGesture = 0;
			if (m_ExtractOpen)
			{
				if (ctx.Modal() == HashId("material.extract.modal")) ctx.ClearModal();
				host.Notify(Tr("material.extract.changed", "The source changed. Reopen extraction."));
			}
			m_ExtractOpen = false;
			m_ExtractSource.reset();
			m_ExtractParent.reset();
		}
		if (!valid)
		{
			EndScenePreview();
			const auto msg = Tr("material.local.invalid", "Object or slot unavailable. Reopen from Properties.");
			Label(ctx, {rect.X+8,rect.Y+8}, EllipsizeMiddleToWidth(ctx,msg,rect.W-16,theme.FontSizeSmall),theme.Warning,theme.FontSizeSmall);
			Tooltip(ctx, rect, msg);
			return;
		}
		ctx.SetEditBinding(EditorShell::SceneEditKey(m_LocalTarget.Object.GetScene()), m_LocalTarget.ObjectId,
			HashId(m_LocalTarget.Key().c_str()));
		const bool block = m_ExtractOpen;
		if (block) BeginModalInputBlock(ctx);
		const bool writable = !host.IsReadOnlyMode();
		const bool prefab = std::filesystem::u8path(host.GetOpenDocumentPath()).extension() == ".wprefab";
		const auto saveLabel = prefab ? Tr("material.local.save_prefab", "Save prefab") : Tr("material.local.save_level", "Save level");
		const auto label = m_TitleStem + "  ·  " + (m_LocalBase ? m_LocalBase->GetDesc().Name : Tr("material.local.default", "Default"));
		const float pad = theme.Pad, gap = theme.PadSmall, h = theme.ControlHeight;
		const float x = rect.X + gap;
		const float width = std::max(0.f, rect.W - 2.f * gap);
		float y = rect.Y + gap;
		const auto more = Tr("panel.material.more", "More");
		const auto [saveBox, arrow, back, forward, extra, info] = MeasureDocumentCommands(rect, theme);
		const auto saveOptions = Tr("panel.material.save.options", "Save options");
		const auto extractLabel = !m_Path.empty() ? Tr("material.local.extract","Extract variant") : Tr("material.local.copy","Save as material");
		const auto extract = [&] {
			m_ExtractError.clear();
			m_ExtractSource = m_Material->CloneForEditing();
			m_ExtractParent = m_Path.empty() ? nullptr : m_LocalBase;
			m_ExtractParentRevision = m_LocalBase->GetRevision();
			m_ExtractRevision = host.SceneDocumentRevision();
			m_ExtractSnapshot = m_LocalSnapshot;
			m_ExtractParentBytes.clear();
			if (m_ExtractParent) MaterialIO::ReadFileText(m_Path, m_ExtractParentBytes);
			m_SaveAsFolders = {"materials"};
			m_SaveAsFolderIndex = 0;
			m_SaveAsName = m_Path.empty() ? "LocalMaterial" : std::filesystem::u8path(m_Path).stem().u8string() + "_Variant";
			m_ExtractOpen = true;
			ctx.SetModal(HashId("material.extract.modal"));
		};
		if ((ToolbarCommand(ctx,HashId("material.local.save"),saveBox,"save",saveLabel,
			saveLabel + " (Ctrl+S)\n" + host.GetOpenDocumentPath(), theme,writable) || save) && writable && !block)
			host.SaveOpenScene();
		DocumentMenu(ctx, theme, m_PanelId, "material.save.menu", arrow, saveOptions, saveOptions, {
			{ "material.local.extract", extractLabel, extractLabel + "\n" + label, writable, false, extract,
				m_Path.empty() ? "copy" : "variant" }
		});
		ToolbarSeparator(ctx, {arrow.X + arrow.W, y, back.X - arrow.X - arrow.W, h}, theme);
		if (ToolbarCommand(ctx,HashId("material.local.undo"),back,"undo",Tr("menu.edit.undo","Undo"),
			Tr("menu.edit.undo","Undo") + " (Ctrl+Z)",theme,LocalHistory(false,false))) LocalHistory(false,true);
		if (ToolbarCommand(ctx,HashId("material.local.redo"),forward,"redo",Tr("menu.edit.redo","Redo"),
			Tr("menu.edit.redo","Redo") + " (Ctrl+Y)",theme,LocalHistory(true,false))) LocalHistory(true,true);
		if (info.W > pad)
		{
			LiteralLabel(ctx, info, saveLabel + " · " + std::filesystem::u8path(host.GetOpenDocumentPath()).stem().u8string(),
				theme.TextMuted, theme.FontSizeSmall);
			Tooltip(ctx, info, saveLabel + "\n" + host.GetOpenDocumentPath());
		}
		DocumentMenu(ctx, theme, m_PanelId, "material.actions", extra, more,
			more, {
				{ "material.local.shared", Tr("material.local.shared","Open shared"), m_Path,
					m_LocalBase && !m_Path.empty(), false, [&]{ host.OpenMaterialEditor(m_Path); }, "open" },
				{ "material.navigation", Tr("panel.material.navigation","Groups"),
					Tr("panel.material.navigation_tip","Show or hide parameter group navigation."),
					true, m_AssetNavigationOpen, [&]{
						m_AssetNavigationOpen = !m_AssetNavigationOpen;
						m_MaterialInspectorPage = m_MaterialNarrowPage = 0;
						m_PreviewInlineSettings = false;
					}, "groups" }
			});
		y += h + gap;
		const WuiRect context {x + gap, y, std::max(0.f, width - 2.f * gap), h};
		LiteralLabel(ctx, context, label, theme.TextMuted, theme.FontSizeSmall);
		Tooltip(ctx, context, label + "\n" + host.GetOpenDocumentPath());
		y += h + gap;
		const auto gesture = Editor::SlotGesture(ctx, m_LocalGesture);
		const auto revision = m_Material->GetRevision();
		DrawMaterialBody(ctx,{rect.X,y,rect.W,std::max(0.f,rect.Y+rect.H-y)},host);
		if (m_Material->GetRevision() != revision && writable)
		{
			const auto current = m_LocalTarget.Record();
			const auto edited = m_Material->ToDocument();
			if (edited.Overridden != current.Patch.Overridden || edited.Params != current.Patch.Params
				|| MaterialIO::MergeDocument(edited,nullptr) != MaterialIO::MergeDocument(current.Patch,nullptr))
			{
				if (LocalStamp(current) != m_LocalSnapshot || !Editor::WriteLayer(host,m_LocalTarget,*m_Material,gesture))
				{
					m_LocalSnapshot.clear();
					host.Notify(Tr("material.local.failed","Material slot changed. Check the binding."));
				}
				else
				{
					m_LocalSnapshot = LocalStamp(m_LocalTarget.Record());
					m_Material->MarkDirty(false);
					++m_EditSerial;
				}
			}
		}
		if (block) EndModalInputBlock(ctx);
		if (m_ExtractOpen) DrawExtraction(ctx, host);
	}

	void MaterialEditorPanel::DrawExtraction(Wui::WuiContext& ctx, PanelHost& host)
	{
		using namespace Wui;
		const auto& theme = host.Theme();
		ModalFrameDesc desc;
		desc.Id = HashId("material.extract.modal");
		desc.Title = m_ExtractParent ? Tr("material.local.extract","Extract variant") : Tr("material.local.copy","Save as material");
		desc.Size = { std::min(464.f,ctx.ViewportSize().x-8),std::min(212.f,ctx.ViewportSize().y-8) };
		WuiRect frame;
		bool escape = false;
		if (!BeginModalFrame(ctx,desc,&frame,&escape,theme)) { m_ExtractOpen = false; return; }
		const float w = frame.W-24, x = frame.X+12;
		const bool compact = frame.H < 184;
		const WuiRect input {x,frame.Y+40,w,24};
		TextField(ctx,HashId("material.extract.name"),input,m_SaveAsName,theme);
		const auto target = SaveAsTarget();
		auto reason = SaveAsNameError();
		const auto sourceMatches = [&] {
			return !host.IsReadOnlyMode() && m_ExtractRevision == host.SceneDocumentRevision() && m_LocalTarget.Valid(host)
				&& m_ExtractSnapshot == m_LocalSnapshot && m_LocalBase && m_LocalBase->GetRevision() == m_ExtractParentRevision
				&& m_ExtractParent == (m_Path.empty() ? nullptr : m_LocalBase) && m_LocalTarget.Parent(m_LocalBase) == m_LocalBase;
		};
		if (!sourceMatches())
			reason = Tr("material.extract.changed","The source changed. Reopen extraction.");
		if (reason.empty() && host.HasAssetDraft(target))
			reason = Tr("material.extract.busy","A draft is open for that name.");
		const auto& params = m_ExtractSource->ParamOverrides();
		if (reason.empty() && (m_LocalTarget.Record().Patch.Params.size() != params.size()
			|| std::any_of(params.begin(), params.end(), [&](const auto& p)
				{ return m_ExtractSource->ParamOwner(p.Name) != m_ExtractSource.get(); })))
			reason = Tr("material.extract.orphan","Resolve incompatible shader parameters first.");
		const auto line = [&](float offset, const std::string& text, bool danger)
		{
			const WuiRect box{x,frame.Y+offset,w,20};
			Label(ctx,{x,box.Y},EllipsizeMiddleToWidth(ctx,text,w,theme.FontSizeSmall),danger ? theme.Danger : theme.TextMuted,theme.FontSizeSmall);
			Tooltip(ctx,box,text);
		};
		if (!compact)
		{
			line(72,target,false);
			line(96,Tr("material.extract.destination","Rebind") + " · " + m_TitleStem,false);
		}
		const auto detail = !reason.empty() ? reason : m_ExtractError;
		line(compact ? 68 : 120,detail.empty() ? (compact ? target : m_Path) : detail,!detail.empty());
		const auto result = ModalFooter(ctx,frame,Tr("material.extract.ok","Create"),Tr("panel.material.template.cancel","Cancel"),
			HashId("material.extract.ok"),HashId("material.extract.cancel"),reason.empty(),theme);
		bool close = escape || result == ModalResult::Cancel;
		if (!close && result == ModalResult::Confirm && reason.empty())
		{
			auto& library = MaterialLibrary::Get();
			std::string source;
			m_ExtractError.clear();
			if (m_ExtractParent && (!MaterialIO::ReadFileText(m_Path,source) || source != m_ExtractParentBytes))
				m_ExtractError = Tr("material.extract.changed","The source changed. Reopen extraction.");
			auto child = !m_ExtractError.empty() ? Ref<Material>{} : m_ExtractParent
				? library.CreateVariant(*m_ExtractSource,m_ExtractParent,MaterialBaseName(m_SaveAsName),&m_ExtractError)
				: library.CreateCopy(*m_ExtractSource,MaterialBaseName(m_SaveAsName));
			if (child)
			{
				for (size_t i=1; i<kMaterialFieldCount; ++i)
					if (m_ExtractSource->HasOverride(MaterialField(i))) child->OverrideField(MaterialField(i));
				for (const auto& p : m_ExtractSource->ParamOverrides()) child->SetParamOverride(p.Name,p.Value);
				if (library.SaveChecked(child,target,nullptr,&m_ExtractError))
				{
					auto verified = library.LoadIndependent(target,&m_ExtractError);
					auto next = m_LocalTarget.Record();
					next.MaterialPath = target;
					next.MaterialId = child->Identity();
					next.Patch = {};
					next.ParamTypes.clear();
					if (verified && verified->Identity() == child->Identity() && sourceMatches()
						&& LocalStamp(m_LocalTarget.Record()) == m_ExtractSnapshot
						&& Editor::SetSlot(host,m_LocalTarget,next))
					{
						close = true;
						m_LocalSnapshot.clear();
						host.RefreshAssetCatalog(target);
						host.Notify(Tr("material.extract.done","Created and assigned") + " · " + target);
					}
					else
					{
						// Never delete a published asset that may already have other users.
						m_ExtractError = Tr("material.extract.unbound","Created but not assigned. Original overrides kept.") + " " + target;
						host.RefreshAssetCatalog(target);
					}
				}
			}
		}
		EndModalFrame(ctx);
		if (close)
		{
			ctx.ClearModal();
			m_ExtractOpen = false;
			m_ExtractParent.reset();
			m_ExtractSource.reset();
		}
	}
}
