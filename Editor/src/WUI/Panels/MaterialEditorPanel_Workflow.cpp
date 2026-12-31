#include "MaterialEditorPanel_Internal.h"
#include "WUI/Common/PanelTargets.h"
#include "WUI/Common/AssetReferenceField.h"
#include "World/Asset/MaterialDependencies.h"

namespace World
{

using namespace MaterialEditorPanelDetail;


	//
void MaterialEditorPanel::PollReferencesScan(){
		using namespace std::chrono_literals;
		if (!m_RefsFuture.valid() || m_RefsFuture.wait_for(0ms) != std::future_status::ready) return;
		m_RefsRunning = false;
		try
		{
			auto result = m_RefsFuture.get();
			if (!m_ReferenceJob || result.Path != DraftAssetKey(m_Path)) return;
			m_Refs = std::move(result.Refs);
			m_RefsError = std::move(result.Error);
			m_RefsScannedPath = m_Path;
		}
		catch (const std::exception& error)
		{
			m_RefsError = Wui::Tr("panel.material.refs.error.scan", "Reference scan failed: ") + error.what();
			m_RefsScannedPath.clear();
		}
		m_ValidationRevision = 0;
}

void MaterialEditorPanel::RefreshReferences(double now, bool force){
		PollReferencesScan();
		m_RefsTime = now;
		if (m_RefsPath != m_Path)
		{
			m_ReferenceJob.reset();
			m_RefsPath = m_Path;
			m_Refs.clear();
			m_RefsError.clear();
			m_RefsScannedPath.clear();
		}
		if (m_Path.empty() || m_RefsRunning || (!force && !m_RefsOpen && m_RefsScannedPath == m_Path)) return;
		const auto root = ContentRootPath();
		const auto target = DraftAssetKey(m_Path);
		const auto scanError = Wui::Tr("panel.material.refs.error.scan", "Reference scan failed: ");
		m_ReferenceJob = std::make_shared<int>(0);
		std::weak_ptr<int> job = m_ReferenceJob;
		m_RefsError.clear();
		try
		{
			m_RefsFuture = std::async(std::launch::async, [root, target, job, scanError]() {
				AsyncRefScanResult out;
				out.Path = target;
				namespace fs = std::filesystem;
				const auto matches = [&](const std::string& value) {
					return !value.empty() && ToLowerAscii((root / fs::u8path(MaterialLibrary::NormalizePath(value)))
						.lexically_normal().generic_u8string()) == target;
				};
				std::error_code ec;
				for (fs::recursive_directory_iterator it(root, ec), end; it != end && !ec; it.increment(ec))
				{
					if (job.expired()) return out;
					const auto& file = it->path();
					const auto ext = LowerExtension(file.u8string());
					const char* type = ext == ".wlevel" ? "level" : ext == ".entity" ? "entity"
						: ext == ".wprefab" ? "prefab" : ext == ".wmodel" ? "model"
						: ext == ".wmat" ? "material" : nullptr;
					if (!type || !it->is_regular_file(ec)) continue;
					std::string reason;
					bool hit = false;
					const auto logical = file.lexically_relative(root).generic_u8string();
					if (matches(logical)) continue;
					std::vector<std::string> dependencies;
					if (ReadMaterialDependencies(file, dependencies, reason))
					{
						hit = std::any_of(dependencies.begin(), dependencies.end(), [&](const std::string& dependency) {
							return LowerExtension(dependency) == ".wmat" && matches(dependency);
						});
						reason.clear();
					}
					else if (reason.empty()) reason = "Invalid asset document";
					if (!reason.empty() && out.Error.empty()) out.Error = scanError + logical + " · " + reason;
					if (hit) out.Refs.push_back({ logical, type });
				}
				if (ec) out.Error = scanError + ec.message();
				std::sort(out.Refs.begin(), out.Refs.end(),
					[](const RefEntry& a, const RefEntry& b) { return a.Path < b.Path; });
				return out;
			});
			m_RefsRunning = true;
		}
		catch (const std::exception& error)
		{
			m_RefsError = scanError + error.what();
		}
}


float MaterialEditorPanel::DrawReferences(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host){
		if (rect.H <= 0.0f || rect.W <= 0.0f)
			return 0.0f;
		const Wui::WuiTheme& theme = host.Theme();
		char counted[192] = {};
		std::snprintf(counted, sizeof(counted),
			Wui::Tr("panel.material.refs.count", "Referenced by %zu asset(s)").c_str(), m_Refs.size());
		std::string label;
		std::string tooltip;
		const bool pending = m_RefsRunning || (m_RefsScannedPath != m_Path && m_RefsError.empty());
		if (pending)
		{
			label = Wui::Tr("panel.material.refs.scanning", "Scanning references…");
			tooltip = Wui::Tr("panel.material.refs.scanning_tip", "Checking project assets. Results are incomplete.");
		}
		else if (!m_RefsError.empty())
		{
			label = Wui::Tr("panel.material.refs.error.label", "Reference scan failed");
			tooltip = m_RefsError;
		}
		else if (m_Refs.empty())
		{
			label = Wui::Tr("panel.material.refs.none", "No references");
			tooltip = Wui::Tr("panel.material.refs.no_users",
				"No level, entity, prefab, model or child material references this asset.");
		}
		else
		{
			label = counted;
			tooltip = Wui::Tr("panel.material.refs.users",
				"Show referencing project assets. Select one to locate it in the Content Browser.");
		}
		const std::string display = std::string(m_RefsOpen ? "v  " : ">  ") + label;
		const Wui::WuiRect rowRect { rect.X, rect.Y, rect.W, kRefsRowHeight };
		const bool hovered = ctx.IsHovered(rowRect);
		Wui::PanelBackground(ctx, { rect.X, rect.Y, rect.W, 1.0f }, theme.BorderStrong, 0.0f);
		if (hovered)
			Wui::PanelBackground(ctx,
				{ rect.X + 2.0f, rect.Y + 2.0f, std::max(20.0f, rect.W - 4.0f), kRefsRowHeight - 2.0f },
				theme.HoverBg, theme.Radius);
		Wui::Label(ctx, { rect.X + 6.0f, rect.Y + (kRefsRowHeight - 12.0f) * 0.5f },
			EllipsizeToWidth(ctx, display, std::max(20.0f, rect.W - 12.0f), 12.0f),
			m_RefsError.empty() ? theme.Text : theme.Danger, 12.0f);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.refs");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "button";
			node.Label = label;
			node.Value = pending ? "pending" : !m_RefsError.empty() ? "error" : std::to_string(m_Refs.size());
			node.Tooltip = tooltip;
			node.Rect = rowRect;
			node.Enabled = true;
			node.Interactive = true;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		Wui::DrawFocusRing(ctx, rowRect, Wui::HashId("material.refs"), theme);
		ctx.RegisterFocusable(Wui::HashId("material.refs"), rowRect);
		if (hovered)
		{
			ctx.SetCursor(Wui::WuiCursor::Hand);
			ctx.SetTooltip(tooltip);
		}
		if (ctx.RouteActionTarget(Wui::HashId("material.refs"), rowRect, "button", true, PanelTargets::Id(m_Path)).Activated)
		{
			m_RefsOpen = !m_RefsOpen;
			if (m_RefsOpen) RefreshReferences(m_RefsTime, true);
			ctx.RecordOp("material", m_RefsOpen ? "refs-open" : "refs-close", m_Path,
				std::to_string(m_Refs.size()));
		}
		if (!m_RefsOpen || rect.H <= kRefsRowHeight)
			return rect.H;
		const Wui::WuiRect list { rect.X, rect.Y + kRefsRowHeight, rect.W, rect.H - kRefsRowHeight };
		const float contentHeight = static_cast<float>(m_Refs.size()) * kRefsItemHeight;
		auto& scroll = ctx.Persist<float>(Wui::HashId("material.refs.offset"), 0.0f);
		Wui::BeginScrollArea(ctx, list, contentHeight, scroll, theme, Wui::HashId("material.refs.scroll"));
		const float rail = contentHeight > list.H ? theme.Pad : 0.0f;
		for (size_t index = static_cast<size_t>(scroll / kRefsItemHeight); index < m_Refs.size(); ++index)
		{
			const RefEntry& entry = m_Refs[index];
			const Wui::WuiRect itemRect { rect.X + 6.0f,
				list.Y + static_cast<float>(index) * kRefsItemHeight - scroll,
				std::max(0.0f, list.W - 12.0f - rail), kRefsItemHeight - 1.0f };
			if (itemRect.Y >= list.Y + list.H) break;
			const bool itemHovered = ctx.IsHovered(itemRect);
			if (itemHovered)
				Wui::PanelBackground(ctx, itemRect, theme.HoverBg, 2.0f);
			const std::string typeLabel = entry.Type == "material" ? Wui::Tr("panel.material.refs.type.material", "Material")
				: entry.Type == "entity" ? Wui::Tr("panel.material.refs.type.entity", "Entity")
				: entry.Type == "prefab" ? Wui::Tr("panel.material.refs.type.prefab", "Prefab")
				: entry.Type == "model" ? Wui::Tr("panel.material.refs.type.model", "Model")
				: Wui::Tr("panel.material.refs.type.level", "Level");
			const float typeWidth = std::min(64.0f, ctx.MeasureTextWidth(typeLabel, 11.0f) + 8.0f);
			Wui::Label(ctx, { itemRect.X + 4.0f, itemRect.Y + 3.0f },
				EllipsizeToWidth(ctx, entry.Path, itemRect.W - typeWidth - 12.0f, 12.0f), theme.Text, 12.0f);
			Wui::Label(ctx, { itemRect.X + itemRect.W - typeWidth, itemRect.Y + 4.0f }, typeLabel,
				theme.TextMuted, 11.0f);
			const std::string itemId = "material.refs.item." + entry.Path;
			const std::string itemTooltip = entry.Path + "\n" + Wui::Tr("panel.material.refs.item.tooltip",
				"Select this asset in the Content Browser (and navigate to its folder).");
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId(itemId.c_str());
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "button";
			node.Label = entry.Path;
			node.Value = typeLabel;
			node.Tooltip = itemTooltip;
			node.Rect = itemRect;
			node.Enabled = true;
			node.Interactive = true;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			ctx.RegisterFocusable(node.Id, itemRect);
			if (itemHovered)
			{
				ctx.SetCursor(Wui::WuiCursor::Hand);
				ctx.SetTooltip(itemTooltip);
			}
			if (ctx.RouteActionTarget(node.Id, itemRect, "button", true, PanelTargets::Id(m_Path)).Activated)
			{
				if (host.SelectContentAsset(entry.Path, "material-ref"))
				{
					m_Status = Wui::Tr("panel.material.status.ref_located", "Selected in the Content Browser: ")
						+ entry.Path;
					m_StatusIsError = false;
				}
				else
				{
					m_Status = Wui::Tr("panel.material.status.ref_locate_failed",
						"Could not select that asset in the Content Browser: ") + entry.Path;
					m_StatusIsError = true;
				}
			}
		}
		Wui::EndScrollArea(ctx);
		if (rail > 0.0f)
			Wui::ScrollBar(ctx, Wui::HashId("material.refs.bar"), { list.X + list.W - rail, list.Y, rail, list.H },
				contentHeight, list.H, scroll, theme, false);
		return rect.H;
	}


void MaterialEditorPanel::AssignToSelection(PanelHost& host){
		if (!m_Material || !host.GetSelectedEntity().IsValid() || host.IsReadOnlyMode())
		{
			m_Status = Wui::Tr("panel.material.assign.target", "Select an object with one mesh renderer.");
			m_StatusIsError = true;
			return;
		}
		auto& library = MaterialLibrary::Get();
		std::string disk, detail;
		if (m_Path.empty() || !MaterialIO::ReadFileText(m_Path, disk) || disk != m_MaterialDiskText)
		{
			m_Status = Wui::Tr("panel.material.external_change", "The file changed on disk. Save a copy or reload.");
			m_StatusIsError = true;
			return;
		}
		if (!library.Reload(m_Path, &detail))
		{
			m_Status = Wui::Tr("panel.material.status.reload_failed", "Reload failed: ") + m_Path + " " + detail;
			m_StatusIsError = true;
			return;
		}
		Entity target;
		std::string previous;
		std::string message;
		const auto before = host.SceneDocumentRevision();
		if (!host.AssignMaterialToSelection(m_Path, &target, &previous, &message))
		{
			m_Status = Wui::Tr("panel.material.status.assign_failed", "Assign failed: ")
				+ (message.empty() ? Wui::Tr("panel.material.status.no_selection", "no selection") : message);
			m_StatusIsError = true;
			return;
		}
		const auto after = host.SceneDocumentRevision();
		if (before != after)
		{
			m_AssignUndoValid = target.IsValid();
			m_AssignUndoEntity = target;
			m_AssignSceneRevision = after;
		}
		m_Status = message;
		m_StatusIsError = false;
}

bool MaterialEditorPanel::CanUndoAssignment(PanelHost& host) const{
		return !host.IsReadOnlyMode() && m_AssignUndoValid && m_AssignUndoEntity.IsValid()
			&& m_AssignUndoEntity.GetScene() == host.GetActiveScene().get()
			&& m_AssignSceneRevision == host.SceneDocumentRevision()
			&& host.GetCommandHistory().CanUndo() && host.GetCommandHistory().GetUndoName() == "Assign material";
}

void MaterialEditorPanel::UndoAssign(PanelHost& host){
		if (!CanUndoAssignment(host) || !host.GetCommandHistory().Undo())
		{
			m_Status = Wui::Tr("panel.material.status.undo_none", "Undo Assign: nothing to undo in this window");
			m_StatusIsError = true;
			return;
		}
		host.MarkDocumentDirty();
		m_Status = Wui::Tr("panel.material.assignment_undone", "Material assignment undone.");
		m_StatusIsError = false;
		m_AssignUndoValid = false;
		m_AssignUndoEntity = Entity {};
}


std::string MaterialEditorPanel::SaveAsTarget() const{
		const std::string name = MaterialBaseName(m_SaveAsName);
		std::string folder;
		if (m_SaveAsFolderIndex >= 0 && m_SaveAsFolderIndex < static_cast<int>(m_SaveAsFolders.size()))
			folder = m_SaveAsFolders[static_cast<size_t>(m_SaveAsFolderIndex)];
		std::string target = folder.empty() ? std::string() : (folder + "/");
		target += name.empty() ? std::string("(name)") : name;
		target += ".wmat";
		return target;
	}


std::string MaterialEditorPanel::SaveAsNameError() const{
		const std::string name = MaterialBaseName(m_SaveAsName);
		if (name.empty())
			return Wui::Tr("panel.material.saveas.name.empty", "Name cannot be empty");
		if (name == "." || name == "..")
			return Wui::Tr("panel.material.saveas.name.dot", "Name cannot be '.' or '..'");
		for (const char character : name)
			if (character == '\\' || character == '/' || character == ':' || character == '*'
				|| character == '?' || character == '"' || character == '<' || character == '>'
				|| character == '|')
				return Wui::Tr("panel.material.saveas.name.illegal",
					"Name cannot contain \\ / : * ? \" < > |");
		if (name.back() == '.' || name.back() == ' ')
			return Wui::Tr("panel.material.saveas.name.trailing", "Name cannot end with a dot or a space");
		if (!m_Path.empty()
			&& DraftAssetKey(SaveAsTarget()) == DraftAssetKey(m_Path))
			return Wui::Tr("panel.material.saveas.name.source",
				"That is the source file - write the variant under another name (the source is never overwritten)");
		return {};
	}


void MaterialEditorPanel::OpenSaveAsModal(Wui::WuiContext& ctx, PanelHost& host){
		if (!m_Material)
			return;
		m_SaveAsOpen = true;
		m_SaveAsScroll = 0.0f;
		m_SaveAsSource = DraftAssetKey(m_Path);
		m_SaveAsSerial = m_EditSerial;
		m_SaveAsOpenedFrame = static_cast<uint32_t>(ctx.Frame());
		m_SaveAsFailure.clear();
		m_SaveAsFailureFor.clear();
		const auto source = std::filesystem::u8path(m_Path);
		std::string stem = source.stem().u8string();
		if (stem.empty())
			stem = "material";
		m_SaveAsName = stem + (m_SaveAsCopy ? "_copy" : "_variant");
		std::string folder = source.parent_path().generic_u8string();
		if (folder.empty() || ToLowerAscii(folder).rfind("engine/", 0) == 0)
			folder = "materials";
		m_SaveAsFolders = Editor::AssetCatalog::Dirs();
		auto found = std::find(m_SaveAsFolders.begin(), m_SaveAsFolders.end(), folder);
		if (found == m_SaveAsFolders.end())
		{
			m_SaveAsFolders.push_back(folder);
			std::sort(m_SaveAsFolders.begin(), m_SaveAsFolders.end());
			found = std::find(m_SaveAsFolders.begin(), m_SaveAsFolders.end(), folder);
		}
		m_SaveAsFolderIndex = found == m_SaveAsFolders.end()
			? 0 : static_cast<int>(found - m_SaveAsFolders.begin());
		ctx.SetModal(Wui::HashId("material.saveas.modal"));
		ctx.SetFocus(Wui::HashId("material.saveas.name"));
		ctx.RecordOp("material", "saveas-ask", m_Path, m_SaveAsName);
	}


void MaterialEditorPanel::CloseSaveAsModal(Wui::WuiContext& ctx, PanelHost& host){
		(void)host;
		m_SaveAsOpen = false;
		m_SaveAsFailure.clear();
		m_SaveAsFailureFor.clear();
		m_SaveAsFolders.clear();
		if (ctx.Modal() == Wui::HashId("material.saveas.modal"))
			ctx.ClearModal();
		ctx.ClosePopup(Wui::HashId("material.saveas.folder"));
	}


void MaterialEditorPanel::DrawSaveAsModal(Wui::WuiContext& ctx, PanelHost& host){
		if (!m_SaveAsOpen || !m_Material) return;
		const auto modalId = Wui::HashId("material.saveas.modal");
		const auto& theme = host.Theme();
		const auto viewport = ctx.ViewportSize();
		const float gap = theme.PadSmall;
		const float margin = Wui::ModalFooterPadding;
		const float lineH = theme.ControlHeight;
		Wui::ModalFrameDesc desc;
		desc.Id = modalId;
		desc.Title = m_SaveAsCopy ? Wui::Tr("panel.material.copy", "Save a copy")
			: Wui::Tr("panel.material.variant", "Create variant");
		desc.Size = { std::clamp(viewport.x - 2.0f * gap, 1.0f, 560.0f),
			std::clamp(viewport.y - 2.0f * gap, 1.0f, 296.0f) };
		Wui::WuiRect frame;
		bool escape = false;
		if (!Wui::BeginModalFrame(ctx, desc, &frame, &escape, theme))
		{
			CloseSaveAsModal(ctx, host);
			return;
		}
		const auto nameId = Wui::HashId("material.saveas.name");
		const auto folderId = Wui::HashId("material.saveas.folder");
		const bool comboOpen = ctx.IsPopupOpen(folderId);
		const float footerY = frame.Y + frame.H - margin - Wui::ModalFooterHeight;
		const float bodyY = frame.Y + desc.TitleHeight + theme.Pad;
		const Wui::WuiRect area { frame.X + margin, bodyY, std::max(0.0f, frame.W - 2.0f * margin),
			std::max(0.0f, footerY - bodyY - theme.Pad) };
		const float contentH = (lineH + theme.Pad) * 5.0f;
		const float rail = contentH > area.H ? theme.Pad : 0.0f;
		Wui::BeginScrollArea(ctx, area, contentH, m_SaveAsScroll, theme, Wui::HashId("material.saveas.scroll"));
		const float labelW = std::min(104.0f, area.W * 0.32f);
		const float fieldW = std::max(0.0f, area.W - labelW - rail - gap);
		const float fieldX = area.X + labelW + gap;
		float y = area.Y - m_SaveAsScroll;
		const auto line = [&](const std::string& label) {
			Wui::LiteralLabel(ctx, { area.X, y, labelW, lineH }, label, theme.TextMuted, theme.FontSizeCaption);
			const Wui::WuiRect box { fieldX, y, fieldW, lineH };
			y += lineH + theme.Pad;
			return box;
		};
		Wui::TextFieldA11y nameInfo;
		nameInfo.Label = Wui::Tr("panel.material.saveas.name", "Name");
		nameInfo.Placeholder = desc.Title;
		const auto nameRect = line(nameInfo.Label);
		NoteFocusOwningRect(nameRect);
		const bool nameFocused = ctx.Focus() == nameId;
		if (nameFocused) ctx.SetTextInputActive(true);
		Wui::TextField(ctx, nameId, nameRect, m_SaveAsName, theme, nullptr, &nameInfo);
		const auto folderLabel = Wui::Tr("panel.material.saveas.folder", "Folder");
		const auto folderRect = line(folderLabel);
		Wui::SearchableCombo(ctx, folderId, folderRect, folderLabel, m_SaveAsFolders, m_SaveAsFolderIndex, theme);
		const auto target = SaveAsTarget();
		const auto pathLabel = Wui::Tr("panel.material.saveas.preview.label", "Will create");
		const auto pathBox = line(pathLabel);
		Wui::LiteralLabel(ctx, pathBox, Wui::EllipsizeMiddleToWidth(ctx, target, pathBox.W, theme.FontSizeCaption),
			theme.Text, theme.FontSizeCaption);
		Wui::Tooltip(ctx, pathBox, target);
		RegisterReadOnlyNode(Wui::HashId("material.saveas.preview"), pathLabel, target, pathBox, target);
		const std::string parent = m_SaveAsCopy ? std::string() : m_Path;
		const std::string note = m_SaveAsCopy
			? Wui::Tr("panel.material.saveas.no_parent", "Independent copy. No parent link.")
			: Wui::Tr("panel.material.variant_tip", "Inherit from the saved asset and write only the differences.");
		const auto parentLabel = Wui::Tr("panel.material.parent", "Inherits");
		const auto parentBox = line(parentLabel);
		Wui::LiteralLabel(ctx, parentBox, m_SaveAsCopy ? note : parent, theme.TextMuted, theme.FontSizeCaption);
		Wui::Tooltip(ctx, parentBox, note + "\n" + parent);
		RegisterReadOnlyNode(Wui::HashId("material.saveas.parent"), parentLabel, parent, parentBox, note);
		if (m_SaveAsFailureFor != target) m_SaveAsFailure.clear();
		std::string problem = SaveAsNameError();
		std::error_code ec;
		if (host.IsReadOnlyMode()) problem = Wui::Tr("panel.material.readonly", "Stop Play or Simulate before saving.");
		else if (m_SaveAsSerial != m_EditSerial || m_SaveAsSource != DraftAssetKey(m_Path))
			problem = Wui::Tr("panel.material.saveas.stale", "The source changed. Reopen this dialog.");
		else if (problem.empty() && (HasRegisteredAsset(target)
			|| std::filesystem::exists(ContentRootPath() / std::filesystem::u8path(target), ec) || ec))
			problem = Wui::Tr("panel.material.saveas.conflict", "This name is already in use. Choose another name.");
		const std::string warning = problem.empty() ? m_SaveAsFailure : problem;
		const Wui::WuiRect warningBox { area.X, y, area.W - rail, lineH };
		Wui::LiteralLabel(ctx, warningBox, warning, theme.Danger, theme.FontSizeCaption);
		Wui::Tooltip(ctx, warningBox, warning);
		RegisterReadOnlyNode(Wui::HashId("material.saveas.warning"), Wui::Tr("panel.material.saveas.warning.label", "Warning"),
			warning, warningBox, warning);
		Wui::EndScrollArea(ctx);
		if (rail > 0.0f) Wui::ScrollBar(ctx, Wui::HashId("material.saveas.bar"),
			{ area.X + area.W - rail, area.Y, rail, area.H }, contentH, area.H, m_SaveAsScroll, theme, false);
		const auto result = Wui::ModalFooter(ctx, frame, desc.Title, Wui::Tr("panel.material.saveas.cancel", "Cancel"),
			Wui::HashId("material.saveas.ok"), Wui::HashId("material.saveas.cancel"), problem.empty(), theme);
		bool close = result == Wui::ModalResult::Cancel;
		const bool submitted = !comboOpen && nameFocused && ctx.IsKeyPressed(KeyCodes::Enter);
		if ((submitted || result == Wui::ModalResult::Confirm) && problem.empty() && ctx.Frame() != m_SaveAsOpenedFrame)
		{
			std::string error;
			const auto base = MaterialBaseName(m_SaveAsName);
			auto& library = MaterialLibrary::Get();
			Ref<Material> candidate;
			if (host.HasAssetDraft(target) || HasRegisteredAsset(target))
				error = Wui::Tr("panel.material.saveas.conflict", "This name is already in use. Choose another name.");
			else if (m_SaveAsCopy)
				candidate = library.CreateCopy(*m_Material, base);
			else
			{
				std::string sourceBytes;
				if (!MaterialIO::ReadFileText(m_Path, sourceBytes) || sourceBytes != m_MaterialDiskText)
					error = Wui::Tr("panel.material.external_change", "The file changed on disk. Save a copy or reload.");
				else
					candidate = library.CreateVariant(*m_Material, m_SavedAsset, base, &error);
			}
			if (!candidate || !library.SaveChecked(candidate, target, nullptr, &error))
			{
				m_SaveAsFailure = error.empty() ? Wui::Tr("panel.material.saveas.failed", "Save As failed") : error;
				m_SaveAsFailureFor = target;
				host.Notify(m_SaveAsFailure);
				m_SaveAsScroll = std::max(0.0f, contentH - area.H);
			}
			else
			{
				ctx.RecordOp("material", m_SaveAsCopy ? "copy" : "saveas", target, m_Path);
				m_Status = Wui::Tr("panel.material.status.saved_as", "Saved as ") + target;
				m_StatusIsError = false;
				NotePendingFieldInput();
				m_RefsScannedPath.clear();
				host.RefreshAssetCatalog(target);
				host.SelectContentAsset(target, "material-saveas");
				host.OpenMaterialEditor(target);
				close = true;
			}
		}
		if (escape)
		{
			if (comboOpen) ctx.ClosePopup(folderId);
			else close = true;
		}
		Wui::EndModalFrame(ctx);
		if (close) CloseSaveAsModal(ctx, host);
}


	//
bool MaterialEditorPanel::PayloadToLogical(const std::string& payload, std::string* logical){
		if (payload.rfind("file:", 0) != 0)
			return false;
		std::string path = payload.substr(5);
		std::replace(path.begin(), path.end(), '\\', '/');
		if (path.empty())
			return false;
		if (logical)
			*logical = path;
		return true;
	}


bool MaterialEditorPanel::DrawTextureReference(Wui::WuiContext& ctx, PanelHost& host, Wui::WuiId id,
	const Wui::WuiRect& rect, const std::string& label, const std::string& tooltip,
	const std::string& current, std::string& assigned)
{
	Editor::AssetFieldOptions options;
	options.Extensions = ".wtex|.png|.jpg|.jpeg|.tga|.bmp";
	options.Enabled = !host.IsReadOnlyMode() && !HasPanelModal();
	options.Owner = m_PanelId + "/" + (m_ShaderMode ? m_ShaderPath : m_Path) + "/"
		+ std::to_string(m_ShaderMode ? m_ShaderBuffer.Revision() : m_Material->GetRevision());
	options.Tooltip = tooltip;
	std::string picked = current;
	std::string note;
	bool prepared = false;
	// The common field calls this synchronously on explicit selection, before updating recents.
	// Neither search nor preview may create a sibling .wtex.
	options.ValidateCommit = [&](const std::string& logical)
	{
		if (!options.Enabled) return false;
		prepared = Editor::NormalizeTextureChoice(logical, assigned, note);
		if (!prepared)
		{
			(m_ShaderMode ? m_ShaderStatus : m_Status) = note;
			(m_ShaderMode ? m_ShaderStatusIsError : m_StatusIsError) = true;
		}
		return prepared;
	};
	const bool changed = Editor::AssetReferenceField(ctx, id, rect, label, picked, options, host);
	if (!options.Enabled) return false;
	if (prepared && !note.empty())
	{
		host.RefreshAssetCatalog(assigned);
		Editor::InvalidateTextureRefCatalog();
		if (assigned == current && m_Material)
			m_Material->InvalidateTextures();
	}
	if (!changed) return false;
	if (!prepared)
	{
		// A clear does not require a file validation callback.
		if (!picked.empty()) return false;
		assigned.clear();
	}
	if (assigned == current) return false;
	m_TextureChoiceNote = std::move(note);
	m_ValidationRevision = 0;
	return true;
}


void MaterialEditorPanel::RegisterHeaderDrop(const Wui::WuiContext& ctx, PanelHost& host, const Wui::WuiRect& rect){
		float originX = 0.0f, originY = 0.0f;
		if (!host.PanelWindowScreenOrigin(ctx, &originX, &originY))
			return;
		const float scale = Wui::UiScale() > 0.0f ? Wui::UiScale() : 1.0f;
		Editor::AssetDropBridge::Target target;
		target.Owner = m_PanelId;
		target.Sink = "header";
		target.PayloadPrefix = "file:";
		target.X = originX + rect.X * scale;
		target.Y = originY + rect.Y * scale;
		target.W = rect.W * scale;
		target.H = rect.H * scale;
		if (!ctx.HasOpenPopup())
			Editor::AssetDropBridge::Get().Register(ctx.WindowKey(), std::move(target));
	}


bool MaterialEditorPanel::TakeHeaderDrop(Wui::WuiContext& ctx, PanelHost& host){
		Editor::AssetDropBridge::Drop drop;
		if (!Editor::AssetDropBridge::Get().TakeDrop(m_PanelId, "header", std::string(), &drop))
			return false;
		std::string logical;
		if (!PayloadToLogical(drop.Payload, &logical))
			return false;
		if (LowerExtension(logical) != ".wmat")
		{
			m_Status = Wui::Tr("panel.material.status.drop_header_type",
				"The title opens .wmat files: drop the texture on a texture slot row instead");
			m_StatusIsError = true;
			return true;
		}
		RequestOpenMaterial(ctx, logical, host);
		return true;
	}


void MaterialEditorPanel::RequestOpenMaterial(Wui::WuiContext& ctx, const std::string& path, PanelHost& host){
		(void)host;
		const std::string normalized = MaterialLibrary::NormalizePath(path);
		if (!m_Path.empty() && normalized == MaterialLibrary::NormalizePath(m_Path))
		{
			m_Status = Wui::Tr("panel.material.status.already_open",
				"Already open in this window: ") + normalized;
			m_StatusIsError = false;
			return;
		}
		ctx.RecordOp("material", "open-drop", normalized, m_Path);
		host.OpenMaterialEditor(normalized);
	}


void MaterialEditorPanel::OpenParentMaterial(Wui::WuiContext& ctx, PanelHost& host){
		if (!m_Material)
			return;
		const std::string parent = m_Material->ParentPath();
		if (parent.empty())
		{
			m_Status = Wui::Tr("panel.material.parent.none",
				"Open Parent Material: this material has no parent file (it inherits the engine default)");
			m_StatusIsError = true;
			return;
		}
		RequestOpenMaterial(ctx, parent, host);
	}


void MaterialEditorPanel::DrawReloadModal(Wui::WuiContext& ctx, PanelHost& host){
		if (!m_ReloadOpen) return;
		const auto& theme = host.Theme();
		Wui::ModalFrameDesc desc;
		desc.Id = Wui::HashId("material.reload.modal");
		desc.Title = Wui::Tr("panel.material.reload.confirm", "Discard edits and reload?");
		desc.Size = { std::clamp(ctx.ViewportSize().x - 2.0f * theme.PadSmall, 1.0f, 480.0f),
			std::clamp(ctx.ViewportSize().y - 2.0f * theme.PadSmall, 1.0f, 156.0f) };
		Wui::WuiRect frame;
		bool escape = false;
		if (!Wui::BeginModalFrame(ctx, desc, &frame, &escape, theme))
		{
			m_ReloadOpen = false;
			return;
		}
		const bool valid = m_SaveAsSource == DraftAssetKey(m_Path) && m_SaveAsSerial == m_EditSerial;
		const auto warning = valid
			? Wui::Tr("panel.material.reload.warning", "Unsaved changes and unfinished input will be discarded.")
			: Wui::Tr("panel.material.saveas.stale", "The source changed. Reopen this dialog.");
		const float pad = Wui::ModalFooterPadding;
		const Wui::WuiRect line { frame.X + pad, frame.Y + desc.TitleHeight + theme.Pad,
			std::max(0.0f, frame.W - 2.0f * pad), theme.ControlHeight };
		Wui::LiteralLabel(ctx, line, warning, theme.Warning, theme.FontSizeCaption);
		Wui::Tooltip(ctx, line, warning + "\n" + m_Path);
		if (frame.H >= 144.0f)
			Wui::LiteralLabel(ctx, { line.X, line.Y + line.H, line.W, line.H },
				Wui::EllipsizeMiddleToWidth(ctx, m_Path, line.W, theme.FontSizeCaption), theme.TextMuted, theme.FontSizeCaption);
		const auto action = Wui::ModalFooter(ctx, frame, Wui::Tr("panel.material.reload", "Reload"),
			Wui::Tr("panel.material.saveas.cancel", "Cancel"), Wui::HashId("material.reload.ok"),
			Wui::HashId("material.reload.cancel"), valid, theme);
		Wui::EndModalFrame(ctx);
		if (escape || action != Wui::ModalResult::None)
		{
			m_ReloadOpen = false;
			ctx.ClearModal();
			if (!escape && valid && action == Wui::ModalResult::Confirm) ReloadMaterialDraft();
		}
}

void MaterialEditorPanel::OpenTemplateModal(Wui::WuiContext& ctx){
		if (!m_Material)
			return;
		m_TemplateModalOpen = true;
		m_TemplateScroll = 0.0f;
		m_SaveAsSource = DraftAssetKey(m_Path);
		m_SaveAsSerial = m_EditSerial;
		m_SaveAsOpen = false;
		m_TemplateOpenedFrame = static_cast<uint32_t>(ctx.Frame());
		ctx.SetModal(Wui::HashId("material.template.modal"));
		ctx.RecordOp("material", "template-ask", m_Path, std::string());
	}


void MaterialEditorPanel::CloseTemplateModal(Wui::WuiContext& ctx){
		m_TemplateModalOpen = false;
		if (ctx.Modal() == Wui::HashId("material.template.modal"))
			ctx.ClearModal();
		ctx.ClosePopup(Wui::HashId("material.template.select"));
	}


void MaterialEditorPanel::DrawTemplateModal(Wui::WuiContext& ctx, PanelHost& host){
		if (!m_TemplateModalOpen || !m_Material)
			return;
		const Wui::WuiId modalId = Wui::HashId("material.template.modal");
		const Wui::WuiTheme& theme = host.Theme();
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId;
		frameDesc.Title = Wui::Tr("panel.material.template.modal.title", "Apply Material Template");
		frameDesc.Size = { std::clamp(ctx.ViewportSize().x - 2.0f * theme.PadSmall, 1.0f, 560.0f),
			std::clamp(ctx.ViewportSize().y - 2.0f * theme.PadSmall, 1.0f, 248.0f) };
		Wui::WuiRect frame;
		bool escapePressed = false;
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, theme))
		{
			CloseTemplateModal(ctx);
			return;
		}

		const auto& templates = MaterialLibrary::BuiltinTemplates();
		const float labelX = frame.X + Wui::ModalFooterPadding;
		const float top = frame.Y + frameDesc.TitleHeight + theme.Pad;
		const float bottom = frame.Y + frame.H - Wui::ModalFooterPadding - Wui::ModalFooterHeight - theme.Pad;
		const Wui::WuiRect area { labelX, top, std::max(0.0f, frame.W - 2 * Wui::ModalFooterPadding), std::max(0.0f, bottom - top) };
		const float contentH = 112.0f;
		const float rail = area.H < contentH ? theme.Pad : 0.0f;
		Wui::BeginScrollArea(ctx, area, contentH, m_TemplateScroll, theme, Wui::HashId("material.template.scroll"));
		const float fieldX = labelX + std::min(108.0f, area.W * 0.38f);
		const float fieldW = std::max(0.0f, area.X + area.W - fieldX - rail);
		const Wui::WuiId comboId = Wui::HashId("material.template.select");
		const Wui::WuiId preserveId = Wui::HashId("material.template.preserve");
		const bool comboPopupWasOpen = ctx.IsPopupOpen(comboId);
		const bool justOpened = ctx.Frame() == m_TemplateOpenedFrame;

		float cursorY = top - m_TemplateScroll;
		const std::string tplLabel = Wui::Tr("panel.material.template.modal.label", "Template");
		Wui::Label(ctx, { labelX, cursorY + 5.0f }, tplLabel, theme.TextMuted, 13.0f);
		std::vector<std::string> options;
		options.reserve(templates.size());
		for (const MaterialTemplateDesc& entry : templates)
			options.push_back(Wui::Tr(entry.LabelKey, entry.LabelEn));
		const Wui::WuiRect comboRect { fieldX, cursorY, fieldW, 24.0f };
		Wui::Combo(ctx, comboId, comboRect, tplLabel, options, m_TemplateIndex, theme);
		const int idx = templates.empty()
			? 0 : std::clamp(m_TemplateIndex, 0, static_cast<int>(templates.size()) - 1);
		const std::string doc = templates.empty()
			? std::string()
			: Wui::Tr(templates[static_cast<size_t>(idx)].DocKey, templates[static_cast<size_t>(idx)].DocEn);

		cursorY += 32.0f;
		const float docW = area.W - rail;
		std::string line1 = doc;
		std::string line2;
		if (!doc.empty() && ctx.MeasureTextWidth(doc, 12.0f) > docW)
		{
			size_t spaceCut = std::string::npos;
			size_t boundaryCut = std::string::npos;
			for (size_t i = 1; i <= doc.size(); ++i)
			{
				if (i < doc.size() && (static_cast<unsigned char>(doc[i]) & 0xC0) == 0x80)
					continue;
				if (ctx.MeasureTextWidth(doc.substr(0, i), 12.0f) > docW)
					break;
				boundaryCut = i;
				if (i < doc.size() && doc[i] == ' ')
					spaceCut = i;
			}
			const size_t cut = (spaceCut != std::string::npos) ? spaceCut : boundaryCut;
			if (cut != std::string::npos && cut < doc.size())
			{
				line1 = doc.substr(0, cut);
				const size_t restStart = (spaceCut != std::string::npos) ? (cut + 1) : cut;
				line2 = EllipsizeToWidth(ctx, doc.substr(restStart), docW, 12.0f);
			}
			else
			{
				line1 = EllipsizeToWidth(ctx, doc, docW, 12.0f);
			}
		}
		Wui::Label(ctx, { labelX, cursorY }, line1, theme.TextMuted, 12.0f);
		if (!line2.empty())
			Wui::Label(ctx, { labelX, cursorY + 15.0f }, line2, theme.TextMuted, 12.0f);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("material.template.doc");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = "text";
			node.Label = tplLabel;
			node.Value = doc;
			node.Tooltip = doc;
			node.Rect = { labelX, cursorY, docW, line2.empty() ? 16.0f : 31.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}

		cursorY += 40.0f;
		const std::string preserveLabel = Wui::Tr("panel.material.template.preserve",
			"Preserve existing textures and base color");
		const Wui::WuiRect preserveRect { labelX, cursorY, frame.W - 32.0f, 22.0f };
		Wui::Checkbox(ctx, preserveId, preserveRect, preserveLabel, m_TemplatePreserveAppearance, theme);
		Wui::Tooltip(ctx, preserveRect, Wui::Tr("panel.material.template.preserve.tooltip",
			"Keep assigned texture maps and base color RGB; uncheck to reset to template defaults."));

		Wui::EndScrollArea(ctx);
		if (rail > 0.0f) Wui::ScrollBar(ctx, Wui::HashId("material.template.bar"),
			{ area.X + area.W - rail, area.Y, rail, area.H }, contentH, area.H, m_TemplateScroll, theme, false);
		const bool canApply = !templates.empty() && !host.IsReadOnlyMode() && m_SaveAsSource == DraftAssetKey(m_Path)
			&& m_SaveAsSerial == m_EditSerial;
		const Wui::ModalResult result = Wui::ModalFooter(ctx, frame,
			Wui::Tr("panel.material.template.apply", "Apply Template"),
			Wui::Tr("panel.material.template.cancel", "Cancel"),
			Wui::HashId("material.template.ok"), Wui::HashId("material.template.cancel"),
			canApply, theme);

		bool closeRequested = false;
		if (result == Wui::ModalResult::Confirm && !justOpened && canApply)
		{
			const MaterialTemplateDesc& chosen = templates[static_cast<size_t>(idx)];
			if (MaterialLibrary::ApplyTemplate(*m_Material, chosen.Id, m_TemplatePreserveAppearance))
			{
				m_ValidationRevision = 0;
				m_SyncNameBuffer = true;
				m_Status = Wui::Tr("panel.material.status.template_applied", "Applied template: ")
					+ Wui::Tr(chosen.LabelKey, chosen.LabelEn);
				m_StatusIsError = false;
				ctx.RecordOp("material", "template-apply", chosen.Id, m_Path);
			}
			closeRequested = true;
		}
		else if (result == Wui::ModalResult::Cancel)
			closeRequested = true;
		else if (escapePressed)
		{
			if (comboPopupWasOpen)
				ctx.ClosePopup(comboId);
			else
				closeRequested = true;
		}
		Wui::EndModalFrame(ctx);
		if (closeRequested)
			CloseTemplateModal(ctx);
	}

}
