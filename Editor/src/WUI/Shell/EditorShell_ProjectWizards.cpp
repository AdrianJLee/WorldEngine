#include "EditorShell_Internal.h"

namespace World
{

using namespace EditorShellDetail;


void EditorShell::DrawCookConfirmation(Wui::WuiContext& ctx)
{
	auto& preview = m_Editor.PendingCook();
	if (!preview.Open) return;
	const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
	Wui::ModalFrameDesc desc;
	desc.Id = Wui::HashId("cook.review");
	desc.Title = zh ? "确认烘焙与打包" : "Review cooking and packaging";
	desc.Size = { 640, 424 };
	ctx.SetModal(desc.Id);
	Wui::WuiRect frame;
	bool escape = false;
	if (!Wui::BeginModalFrame(ctx, desc, &frame, &escape, m_Theme)) { preview.Open = false; ctx.ClearModal(); return; }
	const float x = frame.X + 16, width = frame.W - 32;
	float y = frame.Y + 48;
	const auto row = [&](const char* key, const std::string& title, const std::string& value, bool warning)
	{
		const Wui::WuiRect bounds { x, y, width, 24 };
		const auto line = title + "   " + value;
		Wui::LiteralLabel(ctx, bounds, Wui::EllipsizeMiddleToWidth(ctx, line, width, 13), warning ? m_Theme.Warning : m_Theme.Text, 13);
		Wui::Tooltip(ctx, bounds, line);
		RegisterShellAccessNode(Wui::HashId(key), "text", title, value, bounds, false, true, line);
		y += 28;
	};
	const auto unavailable = zh ? "无可用的已保存关卡" : "No saved level available";
	row("cook.startup", zh ? "清单启动关卡" : "Project startup", preview.Startup.empty() ? unavailable : preview.Startup.generic_u8string(), preview.Startup.empty());
	row("cook.current", zh ? "当前关卡" : "Current level", preview.Current.empty() ? unavailable : preview.Current.generic_u8string(), preview.Current.empty());
	if (preview.Startup != preview.Current && !preview.Startup.empty() && !preview.Current.empty())
	{
		const std::vector<std::string> choices { zh ? "使用项目启动关卡" : "Project startup", zh ? "使用当前已存关卡" : "Current saved level" };
		Wui::Segmented(ctx, Wui::HashId("cook.selection"), { x, y, width, 24 }, choices, preview.Selection, m_Theme);
		y += 32;
	}
	const auto selected = preview.Selection ? preview.Current : preview.Startup;
	row("cook.selected", zh ? "实际启动关卡（磁盘版）" : "Packaged level (disk)", selected.empty() ? unavailable : selected.generic_u8string(), selected.empty());
	row("cook.version", zh ? "打包输入版本" : "Package input revision",
		preview.Selection ? preview.CurrentVersion : preview.StartupVersion, false);
	row("cook.module", preview.Fallback ? (zh ? "引擎模块" : "Engine module") : (zh ? "项目模块" : "Project module"),
		preview.Options.ApprovedModule.u8string(), preview.Fallback);
	row("cook.output", zh ? "输出目录" : "Destination", preview.Options.PublishDir.u8string(), false);
	if (preview.Fallback)
	{
		Wui::Checkbox(ctx, Wui::HashId("cook.accept_module"), { x, y, width, 24 },
			zh ? "项目模块缺失，明确使用引擎 Game.dll" : "Project module missing. Use the engine Game.dll", preview.AcceptModule, m_Theme);
		y += 32;
	}
	if (preview.Dirty)
	{
		Wui::Checkbox(ctx, Wui::HashId("cook.accept_saved"), { x, y, width, 24 },
			zh ? "当前编辑尚未保存，打包时仅使用磁盘版本" : "Exclude unsaved edits and package the disk version", preview.AcceptSaved, m_Theme);
		y += 32;
	}
	if (!preview.Error.empty()) row("cook.error", zh ? "无法打包" : "Cannot package", preview.Error, true);
	const bool ready = !selected.empty() && preview.Error.empty() && (!preview.Fallback || preview.AcceptModule)
		&& (!preview.Dirty || preview.AcceptSaved);
	const auto action = Wui::ModalFooter(ctx, frame, zh ? "开始打包" : "Package", zh ? "取消" : "Cancel",
		Wui::HashId("cook.confirm"), Wui::HashId("cook.cancel"), ready, m_Theme);
	if (escape || action == Wui::ModalResult::Cancel) preview.Open = false;
	else if (ready && action == Wui::ModalResult::Confirm) m_Editor.ConfirmCooking();
	if (!preview.Open) ctx.ClearModal();
	Wui::EndModalFrame(ctx);
}

// ----------------------------------------------------------------------------
	//

std::string EditorShell::NewProjectTrimmedName() const{
		return TrimProjectNameText(m_NewProjectName);
	}


std::string EditorShell::NewProjectNameError() const{
		return Editor::ProjectScaffolder::ValidateProjectName(m_NewProjectName);
	}


std::string EditorShell::NewProjectLocationError() const{
		return Editor::ProjectScaffolder::ValidateLocation(
			std::filesystem::u8path(m_NewProjectLocation), m_NewProjectName);
	}


std::filesystem::path EditorShell::NewProjectTargetRoot() const{
		if (m_NewProjectLocation.empty())
			return {};
		const std::string name = NewProjectTrimmedName();
		if (name.empty())
			return {};
		return (std::filesystem::u8path(m_NewProjectLocation) / std::filesystem::u8path(name)).lexically_normal();
	}


void EditorShell::RefreshNewProjectTemplates(bool force){
		const double now = std::chrono::duration<double>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		if (!force && m_NewProjectTemplatesScannedAt > 0.0 && now - m_NewProjectTemplatesScannedAt < 2.0)
			return;
		m_NewProjectTemplatesScannedAt = now;
		m_NewProjectTemplates = Editor::ProjectScaffolder::ListTemplates();
		const auto has = [this](const std::string& id)
		{
			return std::any_of(m_NewProjectTemplates.begin(), m_NewProjectTemplates.end(),
				[&id](const Editor::ProjectScaffolder::TemplateInfo& info) { return info.Id == id; });
		};
		if (!has(m_NewProjectTemplateId))
		{
			m_NewProjectTemplateId.clear();
			if (has("empty"))
				m_NewProjectTemplateId = "empty";
			else if (!m_NewProjectTemplates.empty())
				m_NewProjectTemplateId = m_NewProjectTemplates.front().Id;
			m_NewProjectFailure.clear();
			m_NewProjectFailureFor.clear();
		}
	}


const Editor::ProjectScaffolder::TemplateInfo* EditorShell::SelectedNewProjectTemplate() const{
		for (const Editor::ProjectScaffolder::TemplateInfo& info : m_NewProjectTemplates)
			if (info.Id == m_NewProjectTemplateId)
				return &info;
		return nullptr;
	}


void EditorShell::OpenNewProjectModal(Wui::WuiContext& ctx, const std::string& preselectTemplateId){
		if (m_NewProjectOpen)
		{
			if (!preselectTemplateId.empty())
				m_NewProjectTemplateId = preselectTemplateId;
			return;
		}
		ctx.ErasePersist(Wui::HashId("project.new.name"));
		ctx.ErasePersist(Wui::HashId("project.new.location"));
		m_NewProjectOpen = true;
		m_NewProjectOpenedFrame = static_cast<uint32_t>(ctx.Frame());
		m_NewProjectCreated = false;
		m_NewProjectCreatedStarterScene = true;
		m_NewProjectCreatedTemplateName.clear();
		m_NewProjectCreatedStartScene.clear();
		m_NewProjectEntryPoints.clear();
		m_NewProjectRoot.clear();
		m_NewProjectCreatedName.clear();
		m_NewProjectFailure.clear();
		m_NewProjectFailureFor.clear();
		m_NewProjectBrowsePending = false;
		m_NewProjectCreatePending = false;
		if (!preselectTemplateId.empty())
			m_NewProjectTemplateId = preselectTemplateId;
		RefreshNewProjectTemplates(true);
		if (m_NewProjectName.empty())
			m_NewProjectName = "MyProject";
		if (m_NewProjectLocation.empty())
			m_NewProjectLocation = Editor::ProjectScaffolder::DefaultProjectLocation().u8string();
		ctx.SetModal(Wui::HashId("modal.newproject"));
		ctx.SetFocus(Wui::HashId("project.new.name"));
		ctx.RecordOp("project", "new-ask", NewProjectTrimmedName(), m_NewProjectLocation);
	}


void EditorShell::AiPrefillNewProject(const std::string& name, const std::string& location)
{
	if (!name.empty())
		m_NewProjectName = name;
	if (!location.empty())
		m_NewProjectLocation = location;
}


bool EditorShell::AiCreateQueuedProject(std::string* message)
{
	if (!m_NewProjectOpen)
	{
		if (message) *message = "no new-project wizard is open";
		return false;
	}
	m_NewProjectCreatePending = true;
	if (message) *message = "queued: creating the project at the next frame boundary";
	return true;
}

bool EditorShell::AiOpenNewProjectWizard(const std::string& preselectTemplateId, std::string* message)
{
	if (m_NewProjectOpen)
	{
		if (!preselectTemplateId.empty())
			m_NewProjectTemplateId = preselectTemplateId;
		if (message) *message = "new-project wizard is already open";
		return true;
	}
	if (!m_NewProjectOpenPending)
	{
		m_NewProjectOpenPending = true;
		m_NewProjectOpenPreselect = preselectTemplateId;
	}
	if (message)
		*message = "queued: the New Project wizard opens at the next frame boundary"
			+ (preselectTemplateId.empty() ? std::string() : (" (template '" + preselectTemplateId + "')"));
	return true;
}

void EditorShell::RunNewProjectBrowse(Wui::WuiContext& ctx){
		const std::string folder = FileDialogs::SelectFolder("Select Project Location");
		if (folder.empty())
			return;
		m_NewProjectLocation = folder;
		m_NewProjectFailure.clear();
		m_NewProjectFailureFor.clear();
		ctx.RecordOp("project", "browse", NewProjectTrimmedName(), folder);
	}


void EditorShell::RunNewProjectCreate(Wui::WuiContext& ctx){
		RefreshNewProjectTemplates(false);
		const Editor::ProjectScaffolder::TemplateInfo* selected = SelectedNewProjectTemplate();
		const bool templateOwnsStartScene = selected != nullptr && !selected->DefaultScene.empty();
		const std::string nameError = NewProjectNameError();
		const std::string locationError = NewProjectLocationError();
		const std::string templateError = Editor::ProjectScaffolder::ValidateTemplate(m_NewProjectTemplateId);
		const std::string blocked = !nameError.empty() ? nameError
			: (!locationError.empty() ? locationError : templateError);
		if (!blocked.empty())
		{
			m_NewProjectFailure = blocked;
			m_NewProjectFailureFor = NewProjectTargetRoot().u8string();
			return;
		}

		const std::string name = NewProjectTrimmedName();
		const Editor::ProjectScaffolder::Result result = Editor::ProjectScaffolder::Create(
			std::filesystem::u8path(m_NewProjectLocation), name, Application::Get().GetContext(),
			templateOwnsStartScene ? false : m_NewProjectStarterScene, m_NewProjectTemplateId);
		if (!result.Ok)
		{
			m_NewProjectFailure = result.Error;
			m_NewProjectFailureFor = NewProjectTargetRoot().u8string();
			WLD_CORE_WARN("[new-project] create failed: {0}", result.Error);
			return;
		}

		m_NewProjectCreated = true;
		m_NewProjectCreatedStarterScene = !templateOwnsStartScene && m_NewProjectStarterScene;
		m_NewProjectCreatedTemplateName = selected != nullptr ? selected->Name : m_NewProjectTemplateId;
		m_NewProjectCreatedStartScene = templateOwnsStartScene ? selected->DefaultScene : std::string();
		m_NewProjectEntryPoints = result.EntryPoints;
		m_NewProjectWarnings = result.Warnings;
		m_NewProjectGeneratedFiles = result.Files;
		m_NewProjectDetails = !result.Warnings.empty();
		m_NewProjectDetailsScroll = 0;
		m_NewProjectRoot = result.ProjectRoot;
		m_NewProjectCreatedName = name;
		m_NewProjectFailure.clear();
		m_NewProjectFailureFor.clear();
		ctx.RecordOp("project", "new", name,
			result.ProjectRoot.u8string() + " [template " + m_NewProjectTemplateId + "]");
		PushNotice(Wui::TrFormat("notice.newproject.created",
			"Created project {path} (template: {template})",
			{ { "path", result.ProjectRoot.u8string() }, { "template", m_NewProjectCreatedTemplateName } }));
		WLD_CORE_INFO("[new-project] created '{0}' ({1} files)", result.ProjectRoot.u8string(),
			result.Files.size());
	}


void EditorShell::DrawNewProjectModal(Wui::WuiContext& ctx){
		const Wui::WuiId modalId = Wui::HashId("modal.newproject");
		if (m_NewProjectOpen)
			ctx.SetModal(modalId);
		else if (ctx.Modal() == modalId)
			ctx.ClearModal();
		if (!m_NewProjectOpen)
			return;

		RefreshNewProjectTemplates(false);
		const Editor::ProjectScaffolder::TemplateInfo* preSelectedTemplate = SelectedNewProjectTemplate();
		// Discovery checks the tools periodically. Create validates again before
		// launching, so drawing a selected example never resolves Python per frame.
		const bool networkExample = preSelectedTemplate && preSelectedTemplate->NetworkExample;
		const std::string preTemplateError = networkExample ? preSelectedTemplate->Error
			: Editor::ProjectScaffolder::ValidateTemplate(m_NewProjectTemplateId);
		if (!m_NewProjectFailure.empty() && m_NewProjectFailureFor != NewProjectTargetRoot().u8string())
		{ m_NewProjectFailure.clear(); m_NewProjectFailureFor.clear(); }
		const std::string preGeneralError = !preTemplateError.empty() ? preTemplateError : m_NewProjectFailure;
		const std::string footerNote = networkExample
			? Wui::Tr("network.templates.hint",
				"The wizard generates a standalone NetworkCoop project without building it. Open the project and choose Run > Network Play to test locally.")
			: Wui::Tr("modal.newproject.hint",
				"Content comes from the selected template (templates/project-<id>/**, copied file by file); the manifest is written by the engine writer; engine C++ stays in Engine/**, project C++ goes to src/**.");
		constexpr float kModalW = 620.0f, kContentW = kModalW - 32.0f, kFieldW = kModalW - 146.0f - 16.0f;
		float neededH = 420.0f;
		if (!m_NewProjectCreated)
		{
			float sx = 0.0f; int tplRows = 1;
			for (size_t ti = 0; ti < m_NewProjectTemplates.size(); ++ti)
			{ if (sx > 0.0f && sx + 168.0f > kFieldW + 0.5f) { sx = 0.0f; ++tplRows; } sx += 176.0f; }
			const float descH = (preSelectedTemplate && !preSelectedTemplate->Description.empty())
				? Wui::MeasureWrappedTextHeight(preSelectedTemplate->Description, kContentW, 12.0f, 3.0f) : 0.0f;
			const float samplesH = (preSelectedTemplate && preSelectedTemplate->HasSamples)
				? Wui::MeasureWrappedTextHeight(Wui::Tr("modal.newproject.template.samples",
					"Brings in the sample scenes, materials and scripts (sample content ships with the template)."), kContentW, 12.0f, 3.0f) : 0.0f;
			const std::string& preFooterNote = !preGeneralError.empty() ? preGeneralError : footerNote;
			const float noteH = Wui::MeasureWrappedTextHeight(preFooterNote, kContentW, 12.0f, 3.0f);
			neededH = 46.0f + 46.0f + 46.0f + 24.0f + static_cast<float>(tplRows) * 30.0f
				+ (descH > 0.0f ? descH + 6.0f : 12.0f) + (samplesH > 0.0f ? samplesH + 6.0f : 0.0f)
				+ 30.0f + noteH + 16.0f + Wui::ModalFooterHeight + Wui::ModalFooterPadding;
		}
		Wui::WuiRect frame; bool escapePressed = false; Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId; frameDesc.Title = Wui::Tr("modal.newproject.title", "New Project");
		frameDesc.Size = { kModalW, std::max(420.0f, neededH) };
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, m_Theme))
		{
			m_NewProjectOpen = false;
			return;
		}

		const float labelX = frame.X + 16.0f;
		const float fieldX = frame.X + 130.0f;
		const float fieldW = frame.W - 146.0f - 16.0f;

// ----------------------------------------------------------------------------
		if (m_NewProjectCreated)
		{
			float cursorY = frame.Y + 48.0f;
			Wui::Label(ctx, { labelX, cursorY }, Wui::TrFormat("modal.newproject.created",
				"Created the project (template: {template}):",
				{ { "template", m_NewProjectCreatedTemplateName } }), m_Theme.TextMuted, 12.0f);
			cursorY += 20.0f;
			const float createdContentW = frame.W - (labelX - frame.X) - 16.0f;
			Wui::Label(ctx, { labelX, cursorY }, Wui::EllipsizeMiddleToWidth(ctx, m_NewProjectRoot.u8string(), createdContentW, 13.0f), m_Theme.Text, 13.0f);
			Wui::Tooltip(ctx, { labelX, cursorY, createdContentW, 18.0f }, m_NewProjectRoot.u8string());
			cursorY += 24.0f;
			{
				Wui::WuiAccessNode templateNode;
				templateNode.Id = Wui::HashId("project.new.created.template");
				templateNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				templateNode.Panel = "shell";
				templateNode.Kind = "text";
				templateNode.Label = Wui::Tr("modal.newproject.template", "Template");
				templateNode.Value = m_NewProjectCreatedTemplateName;
				templateNode.Rect = { labelX, frame.Y + 46.0f, frame.W - (labelX - frame.X) - 16.0f, 18.0f };
				templateNode.Enabled = true;
				templateNode.Interactive = false;
				templateNode.Visible = true;
				Wui::WuiAccessibility::Get().Register(templateNode);

				Wui::WuiAccessNode sceneNode;
				sceneNode.Id = Wui::HashId("project.new.created.scene");
				sceneNode.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				sceneNode.Panel = "shell";
				sceneNode.Kind = "text";
				sceneNode.Label = Wui::Tr("modal.newproject.created.scene_label", "Start scene");
				sceneNode.Value = m_NewProjectCreatedStartScene.empty()
					? std::string("scenes/Main.wlevel") : m_NewProjectCreatedStartScene;
				sceneNode.Rect = { labelX, frame.Y + 66.0f, frame.W - (labelX - frame.X) - 16.0f, 18.0f };
				sceneNode.Enabled = true;
				sceneNode.Interactive = false;
				sceneNode.Visible = true;
				Wui::WuiAccessibility::Get().Register(sceneNode);
			}
			if (!m_NewProjectCreatedStartScene.empty())
			{ cursorY += Wui::LabelWrapped(ctx, { labelX, cursorY }, Wui::TrFormat("modal.newproject.created.template_scene", "Start scene: {scene} (ships with the template).", { { "scene", m_NewProjectCreatedStartScene } }), createdContentW, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f) + 6.0f; }
			else if (m_NewProjectCreatedStarterScene)
			{ cursorY += Wui::LabelWrapped(ctx, { labelX, cursorY }, Wui::Tr("modal.newproject.created.starter", "assets/scenes/Main.wlevel has a minimal level (camera + directional light) — Launch Project shows a picture right away."), createdContentW, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f) + 6.0f; }
			else
			{ cursorY += Wui::LabelWrapped(ctx, { labelX, cursorY }, Wui::Tr("modal.newproject.created.empty_scene", "The scene is empty — launching the project shows a blank picture. Tick the starter-scene option next time, or add content in the editor."), createdContentW, m_Theme.Danger, 12.0f, m_Theme, 3.0f) + 6.0f; }
			cursorY += Wui::LabelWrapped(ctx, { labelX, cursorY },
				m_LauncherMode ? Wui::Tr("modal.newproject.created.hint.launcher", "In launcher mode: Open Project (the default action) restarts the editor into the new project; Launch Project runs it in a separate Runtime process.")
				: Wui::Tr("modal.newproject.created.hint", "Launch Project runs it in a separate Runtime process; Open Project restarts the editor into it; or keep working here."),
				createdContentW, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f) + 6.0f;
			const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
			const auto summary = std::string(m_NewProjectDetails ? "− " : "+ ") + std::to_string(m_NewProjectGeneratedFiles.size())
				+ (zh ? " 个文件  /  " : " files  /  ") + std::to_string(m_NewProjectWarnings.size()) + (zh ? " 条警告" : " warnings");
			const float copyW = m_NewProjectWarnings.empty() ? 0.0f : 152.0f;
			if (Wui::ButtonEx(ctx, Wui::HashId("project.new.summary"), { labelX, cursorY, createdContentW - copyW, 24 },
				summary, m_Theme, true, false, zh ? "展开或收起已生成的项目文件和警告" : "Show or hide generated files and warnings"))
				m_NewProjectDetails = !m_NewProjectDetails;
			if (!m_NewProjectWarnings.empty() && Wui::ButtonEx(ctx, Wui::HashId("project.new.copy_warnings"),
				{ labelX + createdContentW - copyW + 8, cursorY, copyW - 8, 24 }, zh ? "复制警告" : "Copy warnings",
				m_Theme, !!ctx.SetClipboard, false, zh ? "复制全部生成警告" : "Copy all generation warnings"))
			{
				std::string warnings;
				for (const auto& warning : m_NewProjectWarnings) warnings += warning + "\n";
				ctx.SetClipboard(warnings);
			}
			cursorY += 32;
			if (m_NewProjectDetails)
			{
				const float maxY = frame.Y + frame.H - Wui::ModalFooterPadding - Wui::ModalFooterHeight - 8;
				const Wui::WuiRect clip { labelX, cursorY, createdContentW - 16, std::max(20.0f, maxY - cursorY) };
				const float contentHeight = 20.0f * static_cast<float>(m_NewProjectGeneratedFiles.size() + m_NewProjectWarnings.size());
				Wui::BeginScrollArea(ctx, clip, contentHeight, m_NewProjectDetailsScroll, m_Theme, Wui::HashId("project.new.files"));
				float y = cursorY - m_NewProjectDetailsScroll;
				size_t ordinal = 0;
				const auto drawLine = [&](const std::string& line, bool warning)
				{
					const Wui::WuiRect row { labelX, y, clip.W, 20 };
					y += row.H;
					++ordinal;
					if (!ctx.ClipAllows(row)) return;
					Wui::LiteralLabel(ctx, row, Wui::EllipsizeMiddleToWidth(ctx, line, row.W, 12), warning ? m_Theme.Warning : m_Theme.TextMuted, 12);
					Wui::Tooltip(ctx, row, line);
					RegisterShellAccessNode(Wui::HashId(("project.new.file." + std::to_string(ordinal)).c_str()), "text",
						warning ? (zh ? "警告" : "Warning") : (zh ? "生成文件" : "Generated file"), line, row, false, true, line);
				};
				for (const auto& warning : m_NewProjectWarnings) drawLine(warning, true);
				for (const auto& file : m_NewProjectGeneratedFiles) drawLine(file, false);
				Wui::EndScrollArea(ctx);
				if (contentHeight > clip.H) Wui::ScrollBar(ctx, Wui::HashId("project.new.files.bar"),
					{ clip.X + clip.W + 4, clip.Y, 12, clip.H }, contentHeight, clip.H, m_NewProjectDetailsScroll, m_Theme);
			}
			else
			{
				std::string entries;
				for (const auto& entry : m_NewProjectEntryPoints) entries += (entries.empty() ? "" : "   /   ") + entry;
				Wui::LabelWrapped(ctx, { labelX, cursorY }, entries, createdContentW, m_Theme.TextMuted, 12, m_Theme, 4);
			}

			enum class CreateAction { None, Explorer, OpenProject, LaunchProject, Close };
			CreateAction actionOrder[4];
			Wui::ModalButtonDesc buttons[4];
			if (m_LauncherMode)
			{
				actionOrder[0] = CreateAction::OpenProject;
				buttons[0] = { Wui::Tr("modal.newproject.open_project", "Open Project"),
					Wui::HashId("project.new.open"), true };
				actionOrder[1] = CreateAction::LaunchProject;
				buttons[1] = { Wui::Tr("modal.newproject.launch", "Launch Project"),
					Wui::HashId("project.new.launch"), true };
				actionOrder[2] = CreateAction::Explorer;
				buttons[2] = { Wui::Tr("modal.newproject.open_explorer", "Open in Explorer"),
					Wui::HashId("project.new.explorer"), true };
				actionOrder[3] = CreateAction::Close;
				buttons[3] = { Wui::Tr("modal.newproject.close", "Close"),
					Wui::HashId("project.new.close"), true };
			}
			else
			{
				actionOrder[0] = CreateAction::Explorer;
				buttons[0] = { Wui::Tr("modal.newproject.open_explorer", "Open in Explorer"),
					Wui::HashId("project.new.explorer"), true };
				actionOrder[1] = CreateAction::OpenProject;
				buttons[1] = { Wui::Tr("modal.newproject.open_project", "Open Project"),
					Wui::HashId("project.new.open"), true };
				actionOrder[2] = CreateAction::LaunchProject;
				buttons[2] = { Wui::Tr("modal.newproject.launch", "Launch Project"),
					Wui::HashId("project.new.launch"), true };
				actionOrder[3] = CreateAction::Close;
				buttons[3] = { Wui::Tr("modal.newproject.close", "Close"),
					Wui::HashId("project.new.close"), true };
			}
			const int clicked = Wui::ModalButtons(ctx, frame, buttons, 4, m_Theme);
			const CreateAction action = clicked >= 0 && clicked < 4 ? actionOrder[clicked] : CreateAction::None;
			if (action == CreateAction::Explorer)
			{
				const HINSTANCE shellResult = ShellExecuteW(nullptr, L"open",
					m_NewProjectRoot.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
				if (reinterpret_cast<INT_PTR>(shellResult) <= 32)
				{
					PushNotice(Wui::TrFormat("notice.newproject.explorer_failed",
						"Could not open the project folder: {path}",
						{ { "path", m_NewProjectRoot.u8string() } }));
					WLD_CORE_WARN("[new-project] ShellExecuteW failed ({0}) for '{1}'",
						static_cast<long long>(reinterpret_cast<INT_PTR>(shellResult)),
						m_NewProjectRoot.u8string());
				}
				else
				{
					ctx.RecordOp("project", "open-explorer", m_NewProjectCreatedName,
						m_NewProjectRoot.u8string());
				}
			}
			else if (action == CreateAction::OpenProject)
			{
				ctx.RecordOp("project", "open", m_NewProjectCreatedName, m_NewProjectRoot.u8string());
				m_Editor.RelaunchWithProject(m_NewProjectRoot);
				m_NewProjectOpen = false;
				ctx.ClearModal();
			}
			else if (action == CreateAction::LaunchProject)
			{
				m_Editor.LaunchProjectRuntime(m_NewProjectRoot);
			}
			else if (action == CreateAction::Close || escapePressed)
			{
				m_NewProjectOpen = false;
				ctx.ClearModal();
			}
			Wui::EndModalFrame(ctx);
			return;
		}

		const Wui::WuiId nameId = Wui::HashId("project.new.name");
		const Wui::WuiId locationId = Wui::HashId("project.new.location");
		const Wui::WuiId browseId = Wui::HashId("project.new.browse");
		const Wui::WuiId okId = Wui::HashId("project.new.ok");
		const Wui::WuiId cancelId = Wui::HashId("project.new.cancel");
		const bool justOpened = ctx.Frame() == m_NewProjectOpenedFrame;
		const Editor::ProjectScaffolder::TemplateInfo* selectedTemplate = preSelectedTemplate;
		const bool templateOwnsStartScene = selectedTemplate != nullptr && !selectedTemplate->DefaultScene.empty();

		if (!m_NewProjectFailure.empty() && m_NewProjectFailureFor != NewProjectTargetRoot().u8string())
		{
			m_NewProjectFailure.clear();
			m_NewProjectFailureFor.clear();
		}
		const std::string nameError = NewProjectNameError();
		const std::string locationError = NewProjectLocationError();
		const std::string& templateError = preTemplateError;

// ----------------------------------------------------------------------------
		float cursorY = frame.Y + 46.0f;
		const std::string nameLabel = Wui::Tr("modal.newproject.name", "Name");
		Wui::Label(ctx, { labelX, cursorY + 5.0f }, nameLabel, m_Theme.TextMuted, 13.0f);
		const Wui::WuiRect nameRect { fieldX, cursorY, fieldW, 24.0f };
		Wui::TextFieldA11y nameA11y;
		nameA11y.Label = nameLabel;
		nameA11y.Placeholder = Wui::Tr("modal.newproject.name.placeholder", "Project name (folder name)");
		const bool nameFocused = ctx.Focus() == nameId;
		const bool nameSubmitted = Wui::TextFieldEx(ctx, nameId, nameRect, m_NewProjectName, m_Theme,
			nameError, &nameA11y);
		cursorY += 46.0f;

// ----------------------------------------------------------------------------
		const float browseW = 84.0f;
		const float locationW = fieldW - browseW - 8.0f;
		const std::string locationLabel = Wui::Tr("modal.newproject.location", "Location");
		Wui::Label(ctx, { labelX, cursorY + 5.0f }, locationLabel, m_Theme.TextMuted, 13.0f);
		const Wui::WuiRect locationRect { fieldX, cursorY, locationW, 24.0f };
		Wui::TextFieldA11y locationA11y;
		locationA11y.Label = locationLabel;
		locationA11y.Placeholder = Wui::Tr("modal.newproject.location.placeholder",
			"Folder that will contain the project");
		const bool locationFocused = ctx.Focus() == locationId;
		const bool locationSubmitted = Wui::TextFieldEx(ctx, locationId, locationRect, m_NewProjectLocation,
			m_Theme, locationError, &locationA11y);
		const Wui::WuiRect browseRect { fieldX + locationW + 8.0f, cursorY, browseW, 24.0f };
		const bool browseClicked = Wui::Button(ctx, browseId, browseRect,
			Wui::Tr("modal.newproject.browse", "Browse…"), m_Theme);
		if (browseClicked)
			m_NewProjectBrowsePending = true;
		cursorY += 46.0f;

// ----------------------------------------------------------------------------
		const std::filesystem::path target = NewProjectTargetRoot();
		const std::string targetText = target.empty() ? std::string("—") : target.u8string();
		const std::string targetLabel = Wui::Tr("modal.newproject.target", "Will create");
		Wui::Label(ctx, { labelX, cursorY + 3.0f }, targetLabel, m_Theme.TextMuted, 12.0f);
		const std::string shownTarget = target.empty() ? targetText : Wui::EllipsizeMiddleToWidth(ctx, targetText, fieldW, 13.0f);
		Wui::Label(ctx, { fieldX, cursorY + 1.0f }, shownTarget, target.empty() ? m_Theme.TextMuted : m_Theme.Text, 13.0f);
		if (!target.empty()) Wui::Tooltip(ctx, { fieldX, cursorY - 3.0f, fieldW, 20.0f }, targetText);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("project.new.target");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = "shell";
			node.Kind = "text";
			node.Label = targetLabel;
			node.Value = targetText;
			node.Tooltip = target.u8string();
			node.Rect = { fieldX, cursorY - 3.0f, fieldW, 20.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		cursorY += 24.0f;

// ----------------------------------------------------------------------------
		{
			const std::string templateLabel = Wui::Tr("modal.newproject.template", "Template");
			Wui::Label(ctx, { labelX, cursorY + 5.0f }, templateLabel, m_Theme.TextMuted, 13.0f);
			{
				Wui::WuiAccessNode node;
				node.Id = Wui::HashId("project.new.template");
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = "shell";
				node.Kind = "group";
				node.Label = templateLabel;
				node.Value = m_NewProjectTemplateId;
				node.Tooltip = selectedTemplate != nullptr ? selectedTemplate->Description : std::string();
				node.Rect = { fieldX, cursorY - 3.0f, fieldW, 26.0f };
				node.Enabled = true;
				node.Interactive = false;
				node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node);
			}
			float segmentX = fieldX;
			constexpr float segmentW = 168.0f;
			constexpr float segmentGap = 8.0f;
			for (const Editor::ProjectScaffolder::TemplateInfo& info : m_NewProjectTemplates)
			{
				if (segmentX > fieldX && segmentX + segmentW > fieldX + fieldW + 0.5f)
				{
					segmentX = fieldX;
					cursorY += 30.0f;
				}
				const std::string segmentLabel = (info.Valid || info.NetworkExample) ? info.Name
					: Wui::TrFormat("modal.newproject.template.unavailable", "{name} (unavailable)",
						{ { "name", info.Name } });
				const Wui::WuiId segmentId = Wui::HashId(("project.new.template." + info.Id).c_str());
				if (Wui::ButtonEx(ctx, segmentId, { segmentX, cursorY, segmentW, 24.0f }, segmentLabel,
					m_Theme, !info.NetworkExample || info.Valid, info.Id == m_NewProjectTemplateId,
					info.Valid ? info.Description : info.Error))
				{
					m_NewProjectTemplateId = info.Id;
					m_NewProjectFailure.clear();
					m_NewProjectFailureFor.clear();
				}
				segmentX += segmentW + segmentGap;
			}
			cursorY += 30.0f;
			const float contentW = frame.W - (labelX - frame.X) - 16.0f;
			if (selectedTemplate != nullptr && !selectedTemplate->Description.empty())
			{
				const float descH = Wui::LabelWrapped(ctx, { labelX, cursorY }, selectedTemplate->Description, contentW, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f);
				Wui::WuiAccessNode node; node.Id = Wui::HashId("project.new.template.description");
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow(); node.Panel = "shell"; node.Kind = "text";
				node.Label = templateLabel; node.Value = selectedTemplate->Description; node.Tooltip = selectedTemplate->Id;
				node.Rect = { labelX, cursorY - 2.0f, contentW, std::max(18.0f, descH) }; node.Enabled = true; node.Interactive = false; node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node); cursorY += descH + 6.0f;
			}
			else { cursorY += 12.0f; }
			if (selectedTemplate != nullptr && selectedTemplate->HasSamples)
			{
				const std::string hint = Wui::Tr("modal.newproject.template.samples",
					"Brings in the sample scenes, materials and scripts (sample content ships with the template).");
				const float hintH = Wui::LabelWrapped(ctx, { labelX, cursorY }, hint, contentW, m_Theme.Warning, 12.0f, m_Theme, 3.0f);
				Wui::WuiAccessNode node; node.Id = Wui::HashId("project.new.template.hint");
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow(); node.Panel = "shell"; node.Kind = "text";
				node.Label = templateLabel; node.Value = hint; node.Tooltip = selectedTemplate->Id;
				node.Rect = { labelX, cursorY - 2.0f, contentW, std::max(18.0f, hintH) }; node.Enabled = true; node.Interactive = false; node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node); cursorY += hintH + 6.0f;
			}
		}

// ----------------------------------------------------------------------------
		{
			const Wui::WuiId starterId = Wui::HashId("project.new.starter_scene");
			const Wui::WuiRect starterRect { labelX, cursorY, frame.W - (labelX - frame.X) - 16.0f, 22.0f };
			const std::string starterLabel = Wui::Tr("modal.newproject.starter",
				"Include a minimal runnable scene (camera + directional light)");
			if (templateOwnsStartScene)
			{
				const std::string lockedReason = Wui::TrFormat("modal.newproject.starter.locked",
					"The template ships its own start scene ({scene}); no minimal scene is generated.",
					{ { "scene", selectedTemplate->DefaultScene } });
				const Wui::WuiRect box { starterRect.X, starterRect.Y + (starterRect.H - 16.0f) * 0.5f, 16.0f, 16.0f };
				ctx.Commands().push_back({ Wui::WuiDrawKind::Rect, box, m_Theme.PanelBg, 3.0f });
				ctx.Commands().push_back({ Wui::WuiDrawKind::RectOutline, box, m_Theme.Border, 3.0f, 1.0f });
				ctx.Commands().push_back({ Wui::WuiDrawKind::Text,
					{ starterRect.X + 24.0f, starterRect.Y + (starterRect.H - 15.0f) * 0.5f, 0, 0 },
					m_Theme.TextDisabled, 0, 1.0f, starterLabel, 15.0f, false });
				Wui::WuiAccessNode node;
				node.Id = starterId;
				node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
				node.Panel = "shell";
				node.Kind = "checkbox";
				node.Label = starterLabel;
				node.Value = lockedReason;
				node.Tooltip = lockedReason;
				node.Rect = starterRect;
				node.Enabled = false;
				node.Interactive = true;
				node.Visible = true;
				Wui::WuiAccessibility::Get().Register(node);
				Wui::Tooltip(ctx, starterRect, lockedReason);
			}
			else
			{
				Wui::Checkbox(ctx, starterId, starterRect, starterLabel, m_NewProjectStarterScene, m_Theme);
				Wui::Tooltip(ctx, starterRect,
					Wui::Tr("modal.newproject.starter.tooltip",
						"Writes the level assets/scenes/Main.wlevel (entry) + assets/levels/Main/ with a Camera3D at [0, 1, 5] and a directional "
						"light, so Launch Project renders a picture. No sample assets, materials or "
						"scripts are copied."));
			}
		}
		cursorY += 30.0f;

// ----------------------------------------------------------------------------
		const float noteW = frame.W - (labelX - frame.X) - 16.0f;
		const std::string generalError = !templateError.empty() ? templateError : m_NewProjectFailure;
		if (!generalError.empty())
		{
			const float errH = Wui::LabelWrapped(ctx, { labelX, cursorY + 2.0f }, generalError, noteW, m_Theme.Danger, 12.0f, m_Theme, 3.0f);
			Wui::WuiAccessNode errorNode; errorNode.Id = Wui::HashId("project.new.error");
			errorNode.Window = Wui::WuiAccessibility::Get().CurrentWindow(); errorNode.Panel = "shell"; errorNode.Kind = "text";
			errorNode.Label = Wui::Tr("modal.newproject.error.label", "Cannot create"); errorNode.Value = generalError; errorNode.Tooltip = generalError;
			errorNode.Rect = { labelX, cursorY, noteW, std::max(18.0f, errH) }; errorNode.Enabled = true; errorNode.Interactive = false; errorNode.Visible = true;
			Wui::WuiAccessibility::Get().Register(errorNode);
		}
		else
		{
			Wui::LabelWrapped(ctx, { labelX, cursorY + 2.0f }, footerNote,
				noteW, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f);
		}

// ----------------------------------------------------------------------------
		const bool canCreate = nameError.empty() && locationError.empty() && templateError.empty();
		const Wui::ModalResult footerResult = Wui::ModalFooter(ctx, frame,
			Wui::Tr("modal.newproject.ok", "Create"),
			Wui::Tr("modal.newproject.cancel", "Cancel"),
			okId, cancelId, canCreate, m_Theme);

		bool closeRequested = false;
		if ((footerResult == Wui::ModalResult::Confirm
				|| ((nameSubmitted && nameFocused) || (locationSubmitted && locationFocused)))
			&& !justOpened && canCreate)
		{
			m_NewProjectCreatePending = true;
		}
		else if (footerResult == Wui::ModalResult::Cancel || escapePressed)
		{
			ctx.RecordOp("project", "new-cancel", NewProjectTrimmedName(), m_NewProjectLocation);
			closeRequested = true;
		}

		if (closeRequested)
		{
			m_NewProjectOpen = false;
			m_NewProjectFailure.clear();
			m_NewProjectFailureFor.clear();
			ctx.ClearModal();
		}
		Wui::EndModalFrame(ctx);
	}


// ----------------------------------------------------------------------------
	//
	//
	//

std::string EditorShell::NewPluginTrimmedName() const{
		return TrimProjectNameText(m_NewPluginName);
	}


std::string EditorShell::NewPluginTrimmedId() const{
		return TrimProjectNameText(m_NewPluginId);
	}


std::filesystem::path EditorShell::NewPluginPluginsRoot() const{
		if (m_NewPluginTarget == Editor::PluginScaffolder::PluginTarget::Project)
		{
			const std::filesystem::path projectRoot = World::Paths::ProjectDir();
			if (projectRoot.empty())
				return {};
			return projectRoot / "plugins";
		}
		return std::filesystem::path(WLD_REPO_ROOT) / "plugins";
	}


std::filesystem::path EditorShell::NewPluginTargetRoot() const{
		const std::filesystem::path root = NewPluginPluginsRoot();
		const std::string name = NewPluginTrimmedName();
		if (root.empty() || name.empty())
			return {};
		return (root / std::filesystem::u8path(name)).lexically_normal();
	}


std::string EditorShell::NewPluginNameError() const{
		return Editor::PluginScaffolder::ValidatePluginName(m_NewPluginName);
	}


std::string EditorShell::NewPluginIdError() const{
		return Editor::PluginScaffolder::ValidatePluginId(m_NewPluginId);
	}


std::string EditorShell::NewPluginTemplateError() const{
		return Editor::PluginScaffolder::ValidateTemplate(m_NewPluginTemplateId, m_NewPluginTarget);
	}


std::string EditorShell::NewPluginTargetError() const{
		if (m_NewPluginTarget == Editor::PluginScaffolder::PluginTarget::Project
			&& (m_LauncherMode || World::Paths::ProjectDir().empty()))
		{
			return Wui::Tr("modal.newplugin.error.no_project",
				"Open a project first — project plugins live in <project>/plugins.");
		}
		const std::filesystem::path root = NewPluginPluginsRoot();
		if (root.empty())
			return Wui::Tr("modal.newplugin.error.root_missing",
				"Cannot resolve the plugins directory for this target");
		if (!NewPluginNameError().empty() || !NewPluginIdError().empty())
			return {};
		return Editor::PluginScaffolder::ValidateTarget(root, m_NewPluginName, m_NewPluginId);
	}


void EditorShell::EnsureNewPluginTemplateSelection(){
		const auto allowed = [this](const Editor::PluginScaffolder::PluginTemplateInfo& info)
		{
			return m_NewPluginTarget == Editor::PluginScaffolder::PluginTarget::Engine
				? info.EngineOk : info.ProjectOk;
		};
		const auto contains = [this](const std::string& id)
		{
			for (const Editor::PluginScaffolder::PluginTemplateInfo& info : m_NewPluginTemplates)
				if (info.Id == id)
					return true;
			return false;
		};
		if (contains(m_NewPluginTemplateId))
			return;
		m_NewPluginTemplateId.clear();
		for (const Editor::PluginScaffolder::PluginTemplateInfo& info : m_NewPluginTemplates)
		{
			if (info.Id == "empty" && allowed(info))
			{
				m_NewPluginTemplateId = info.Id;
				break;
			}
		}
		if (m_NewPluginTemplateId.empty())
		{
			for (const Editor::PluginScaffolder::PluginTemplateInfo& info : m_NewPluginTemplates)
			{
				if (allowed(info))
				{
					m_NewPluginTemplateId = info.Id;
					break;
				}
			}
		}
		if (m_NewPluginTemplateId.empty() && !m_NewPluginTemplates.empty())
			m_NewPluginTemplateId = m_NewPluginTemplates.front().Id;
		if (m_NewPluginTemplateId.empty())
			m_NewPluginTemplateId = "empty";
		m_NewPluginFailure.clear();
		m_NewPluginFailureFor.clear();
	}


void EditorShell::RefreshNewPluginTemplates(bool force){
		const double now = ShellNowSeconds();
		if (!force && m_NewPluginTemplatesScannedAt > 0.0
			&& now - m_NewPluginTemplatesScannedAt < 2.0)
			return;
		m_NewPluginTemplatesScannedAt = now;
		m_NewPluginTemplates = Editor::PluginScaffolder::ListTemplates();
		EnsureNewPluginTemplateSelection();
	}


const Editor::PluginScaffolder::PluginTemplateInfo* EditorShell::SelectedNewPluginTemplate() const{
		for (const Editor::PluginScaffolder::PluginTemplateInfo& info : m_NewPluginTemplates)
			if (info.Id == m_NewPluginTemplateId)
				return &info;
		return nullptr;
	}


void EditorShell::RunNewPluginCreate(Wui::WuiContext& ctx){
		RefreshNewPluginTemplates(false);
		const Editor::PluginScaffolder::PluginTemplateInfo* selected = SelectedNewPluginTemplate();
		const std::string nameError = NewPluginNameError();
		const std::string idError = NewPluginIdError();
		const std::string templateError = NewPluginTemplateError();
		const std::string targetError = NewPluginTargetError();
		if (selected == nullptr || !nameError.empty() || !idError.empty()
			|| !templateError.empty() || !targetError.empty())
		{
			const std::string blocked = !templateError.empty() ? templateError
				: (!targetError.empty() ? targetError
					: (!nameError.empty() ? nameError : idError));
			m_NewPluginFailure = blocked.empty()
				? Wui::Tr("modal.newplugin.error.no_template",
					"No plugin template is available under <checkout>/templates/plugin-*/.")
				: blocked;
			m_NewPluginFailureFor = NewPluginTargetRoot().u8string();
			return;
		}

		Editor::PluginScaffolder::PluginScaffoldRequest request;
		request.Target = m_NewPluginTarget;
		request.TemplateId = m_NewPluginTemplateId;
		request.Name = NewPluginTrimmedName();
		request.PluginId = NewPluginTrimmedId();

		const Editor::PluginScaffolder::PluginScaffoldResult result =
			Editor::PluginScaffolder::Scaffold(NewPluginPluginsRoot(), request);
		if (!result.Ok)
		{
			m_NewPluginFailure = result.Error;
			m_NewPluginFailureFor = NewPluginTargetRoot().u8string();
			WLD_CORE_WARN("[new-plugin] scaffold failed: {0}", result.Error);
			return;
		}

		m_NewPluginCreated = true;
		m_NewPluginRoot = result.PluginRoot;
		m_NewPluginFiles = result.Files;
		m_NewPluginCreatedId = request.PluginId;
		m_NewPluginCreatedTarget = Editor::PluginScaffolder::TargetName(request.Target);
		m_NewPluginFailure.clear();
		m_NewPluginFailureFor.clear();
		ctx.RecordOp("plugin", "new", request.PluginId,
			result.PluginRoot.u8string() + " [template " + m_NewPluginTemplateId + " target "
				+ m_NewPluginCreatedTarget + " files " + std::to_string(result.Files.size()) + "]");
		PushNotice(Wui::TrFormat("notice.newplugin.created", "Created the plugin at {path}",
			{ { "path", result.PluginRoot.u8string() } }));
		WLD_CORE_INFO("[new-plugin] created '{0}' (template '{1}', target {2}) at '{3}': {4} files",
			request.PluginId, m_NewPluginTemplateId, m_NewPluginCreatedTarget,
			result.PluginRoot.u8string(), result.Files.size());
	}


void EditorShell::OpenNewPluginModal(Wui::WuiContext& ctx){
		m_NewPluginOpen = true;
		m_NewPluginOpenedFrame = static_cast<uint32_t>(ctx.Frame());
		m_NewPluginCreated = false;
		m_NewPluginRoot.clear();
		m_NewPluginFiles.clear();
		m_NewPluginCreatedId.clear();
		m_NewPluginCreatedTarget.clear();
		m_NewPluginFailure.clear();
		m_NewPluginFailureFor.clear();
		m_NewPluginCreatePending = false;

		const bool projectAvailable = !m_LauncherMode && !World::Paths::ProjectDir().empty();
		m_NewPluginTarget = projectAvailable
			? Editor::PluginScaffolder::PluginTarget::Project
			: Editor::PluginScaffolder::PluginTarget::Engine;
		RefreshNewPluginTemplates(true);
		if (m_NewPluginName.empty())
			m_NewPluginName = "MyPlugin";
		if (m_NewPluginId.empty() || !m_NewPluginIdTouched)
			m_NewPluginId = DefaultPluginIdForName(NewPluginTrimmedName());
		ctx.SetModal(Wui::HashId("modal.newplugin"));
		ctx.RecordOp("plugin", "new-ask", NewPluginTrimmedName(),
			Editor::PluginScaffolder::TargetName(m_NewPluginTarget));
	}


void EditorShell::DrawNewPluginModal(Wui::WuiContext& ctx){
		const Wui::WuiId modalId = Wui::HashId("modal.newplugin");
		if (m_NewPluginOpen)
			ctx.SetModal(modalId);
		else if (ctx.Modal() == modalId)
			ctx.ClearModal();
		if (!m_NewPluginOpen)
			return;

		RefreshNewPluginTemplates(false);
		const Editor::PluginScaffolder::PluginTemplateInfo* prePluginTpl = SelectedNewPluginTemplate();
		constexpr float kPluginModalW = 680.0f, kPluginContentW = kPluginModalW - 32.0f, kPluginFieldW = kPluginModalW - 146.0f - 16.0f;
		float pluginNeededH = 470.0f;
		if (!m_NewPluginCreated)
		{
			float sx = 0.0f; int tplRows = 1;
			for (size_t ti = 0; ti < m_NewPluginTemplates.size(); ++ti){ if (sx > 0.0f && sx + 168.0f > kPluginFieldW + 0.5f) { sx = 0.0f; ++tplRows; } sx += 176.0f; }
			const float descH = (prePluginTpl && !prePluginTpl->Description.empty()) ? Wui::MeasureWrappedTextHeight(prePluginTpl->Description, kPluginContentW, 12.0f, 3.0f) : 0.0f;
			const float reqH = (prePluginTpl && prePluginTpl->Valid && prePluginTpl->Requires != "none") ? Wui::MeasureWrappedTextHeight(Wui::TrFormat("modal.newplugin.template.requires", "Needs the {surface} registration surface (the generated skeleton compiles today).", { { "surface", PluginRequiresSurface(prePluginTpl->Requires) } }), kPluginContentW, 12.0f, 3.0f) : 0.0f;
			const float hintH = Wui::MeasureWrappedTextHeight(Wui::Tr("modal.newplugin.hint", "The generated plugin.we.yaml is validated by the plugin loader before anything lands; an existing directory is never overwritten. The plugin DLL is produced by the engine or project build, not by this wizard."), kPluginContentW, 12.0f, 3.0f);
			pluginNeededH = 46.0f + 34.0f + static_cast<float>(tplRows) * 30.0f + (descH > 0.0f ? descH + 6.0f : 12.0f) + (reqH > 0.0f ? reqH + 6.0f : 0.0f) + 46.0f + 46.0f + 24.0f + hintH + 16.0f + Wui::ModalFooterHeight + Wui::ModalFooterPadding;
		}
		Wui::WuiRect frame; bool escapePressed = false; Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId; frameDesc.Title = Wui::Tr("modal.newplugin.title", "New Plugin");
		frameDesc.Size = { kPluginModalW, std::max(470.0f, pluginNeededH) };
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, m_Theme))
		{
			m_NewPluginOpen = false;
			return;
		}

		const float labelX = frame.X + 16.0f;
		const float fieldX = frame.X + 130.0f;
		const float fieldW = frame.W - 146.0f - 16.0f;

// ----------------------------------------------------------------------------
		if (m_NewPluginCreated)
		{
			const Editor::PluginScaffolder::PluginTemplateInfo* templateInfo = SelectedNewPluginTemplate();
			const std::string templateName = templateInfo != nullptr ? templateInfo->Name
				: m_NewPluginTemplateId;
			float cursorY = frame.Y + 48.0f;
			Wui::Label(ctx, { labelX, cursorY }, Wui::TrFormat("modal.newplugin.created",
				"Created the plugin (template: {template}, target: {target}):",
				{ { "template", templateName }, { "target", m_NewPluginCreatedTarget } }),
				m_Theme.TextMuted, 12.0f);
			cursorY += 20.0f;
			Wui::Label(ctx, { labelX, cursorY }, m_NewPluginRoot.u8string(), m_Theme.Text, 13.0f);
			cursorY += 24.0f;
			{
				std::string files;
				const size_t shown = std::min<size_t>(m_NewPluginFiles.size(), 8);
				for (size_t index = 0; index < shown; ++index)
				{
					if (index > 0)
						files += ", ";
					files += m_NewPluginFiles[index];
				}
				if (m_NewPluginFiles.size() > shown)
					files += ", …";
				RegisterShellAccessNode(Wui::HashId("plugin.new.done"), "text",
					Wui::Tr("modal.newplugin.created.label", "Created plugin"),
					"path=" + m_NewPluginRoot.u8string() + " id=" + m_NewPluginCreatedId
						+ " target=" + m_NewPluginCreatedTarget + " files="
						+ std::to_string(m_NewPluginFiles.size()),
					{ labelX, frame.Y + 46.0f, frame.W - (labelX - frame.X) - 16.0f, 40.0f },
					false, true, files);
			}
			if (!m_NewPluginFiles.empty())
			{
				std::string files;
				const size_t shown = std::min<size_t>(m_NewPluginFiles.size(), 8);
				for (size_t index = 0; index < shown; ++index)
				{
					if (index > 0)
						files += ", ";
					files += m_NewPluginFiles[index];
				}
				if (m_NewPluginFiles.size() > shown)
					files += ", …";
				const float pluginCreatedW = frame.W - (labelX - frame.X) - 16.0f;
				cursorY += Wui::LabelWrapped(ctx, { labelX, cursorY }, Wui::Tr("modal.newplugin.created.files", "Files: ") + files, pluginCreatedW, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f) + 6.0f;
			}
			const float pluginCreatedW2 = frame.W - (labelX - frame.X) - 16.0f;
			cursorY += Wui::LabelWrapped(ctx, { labelX, cursorY }, Wui::Tr("modal.newplugin.created.hint",
				"Engine plugins: re-run the engine CMake configure and build ALL_BUILD, then restart the editor. Project plugins: build the project (build.cmd) — its plugin DLL lands in <project>/build/x64-<config>/bin/<config>/plugins/<config>/."),
				pluginCreatedW2, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f) + 6.0f;
			const bool canLocate = m_NewPluginCreatedTarget == std::string("project") && !World::Paths::ProjectDir().empty();
			if (!canLocate)
			{
				const std::string reason = Wui::Tr("modal.newplugin.locate.reason", "Locate is for project plugins: engine plugins live in <engine>/plugins, and the content browser only shows <project>/plugins.");
				const float rH = Wui::LabelWrapped(ctx, { labelX, cursorY }, reason, pluginCreatedW2, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f);
				RegisterShellAccessNode(Wui::HashId("plugin.new.locate.reason"), "text", Wui::Tr("modal.newplugin.locate", "Locate in Content Browser"), reason,{ labelX, cursorY - 2.0f, pluginCreatedW2, std::max(18.0f, rH) }, false, true, reason);
			}

			const Wui::ModalButtonDesc buttons[3] = {
				{ Wui::Tr("modal.newplugin.locate", "Locate in Content Browser"),
					Wui::HashId("plugin.new.locate"), canLocate },
				{ Wui::Tr("modal.newplugin.open", "Open Plugin Folder"),
					Wui::HashId("plugin.new.open"), true },
				{ Wui::Tr("modal.newplugin.close", "Close"),
					Wui::HashId("plugin.new.close"), true },
			};
			const int clicked = Wui::ModalButtons(ctx, frame, buttons, 3, m_Theme);
			if (clicked == 0 && canLocate)
			{
				std::string message;
				if (RevealPathInContentBrowserPanel(ContentBrowserPanel::RootScope::ProjectPlugins,
						m_NewPluginRoot, &message))
					ctx.RecordOp("plugin", "new-locate", m_NewPluginCreatedId,
						m_NewPluginRoot.generic_string());
				else
					PushNotice(message);
			}
			else if (clicked == 1)
			{
				const HINSTANCE shellResult = ShellExecuteW(nullptr, L"open",
					m_NewPluginRoot.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
				if (reinterpret_cast<INT_PTR>(shellResult) <= 32)
				{
					PushNotice(Wui::TrFormat("notice.newplugin.explorer_failed",
						"Could not open the plugin folder: {path}",
						{ { "path", m_NewPluginRoot.u8string() } }));
					WLD_CORE_WARN("[new-plugin] ShellExecuteW failed ({0}) for '{1}'",
						static_cast<long long>(reinterpret_cast<INT_PTR>(shellResult)),
						m_NewPluginRoot.u8string());
				}
				else
				{
					ctx.RecordOp("plugin", "new-open-explorer", m_NewPluginCreatedId,
						m_NewPluginRoot.u8string());
				}
			}
			else if (clicked == 2 || escapePressed)
			{
				m_NewPluginOpen = false;
				ctx.ClearModal();
			}
			Wui::EndModalFrame(ctx);
			return;
		}

		const Wui::WuiId nameId = Wui::HashId("plugin.new.name");
		const Wui::WuiId idId = Wui::HashId("plugin.new.id");
		const Wui::WuiId okId = Wui::HashId("plugin.new.create");
		const Wui::WuiId cancelId = Wui::HashId("plugin.new.cancel");
		const bool justOpened = ctx.Frame() == m_NewPluginOpenedFrame;
		RefreshNewPluginTemplates(false);
		const bool projectAvailable = !m_LauncherMode && !World::Paths::ProjectDir().empty();

		if (!m_NewPluginFailure.empty()
			&& m_NewPluginFailureFor != NewPluginTargetRoot().u8string())
		{
			m_NewPluginFailure.clear();
			m_NewPluginFailureFor.clear();
		}
		const std::string nameError = NewPluginNameError();
		const std::string idError = NewPluginIdError();
		const std::string templateError = NewPluginTemplateError();
		const std::string targetError = NewPluginTargetError();

		float cursorY = frame.Y + 46.0f;

// ----------------------------------------------------------------------------
		{
			const std::string targetLabel = Wui::Tr("modal.newplugin.target", "Target");
			Wui::Label(ctx, { labelX, cursorY + 5.0f }, targetLabel, m_Theme.TextMuted, 13.0f);
			RegisterShellAccessNode(Wui::HashId("plugin.new.target"), "group", targetLabel,
				Editor::PluginScaffolder::TargetName(m_NewPluginTarget),
				{ fieldX, cursorY - 3.0f, fieldW, 26.0f }, false, true, std::string());
			const float segmentW = 168.0f;
			const float segmentGap = 8.0f;
			const bool engineActive =
				m_NewPluginTarget == Editor::PluginScaffolder::PluginTarget::Engine;
			const std::filesystem::path engineRoot =
				std::filesystem::path(WLD_REPO_ROOT) / "plugins";
			if (Wui::ButtonEx(ctx, Wui::HashId("plugin.new.scope.engine"),
					{ fieldX, cursorY, segmentW, 24.0f },
					Wui::Tr("modal.newplugin.scope.engine", "Engine Plugin"), m_Theme, true,
					engineActive, engineRoot.u8string()))
			{
				if (!engineActive)
				{
					m_NewPluginTarget = Editor::PluginScaffolder::PluginTarget::Engine;
					m_NewPluginFailure.clear();
					m_NewPluginFailureFor.clear();
					EnsureNewPluginTemplateSelection();
					if (!m_NewPluginIdTouched)
						m_NewPluginId = DefaultPluginIdForName(NewPluginTrimmedName());
				}
			}
			const std::filesystem::path projectPluginsRoot =
				World::Paths::ProjectDir().empty() ? std::filesystem::path()
					: World::Paths::ProjectDir() / "plugins";
			const std::string projectReason = projectAvailable ? projectPluginsRoot.u8string()
				: Wui::Tr("modal.newplugin.scope.project.locked",
					"Open or create a project first — project plugins live in <project>/plugins.");
			const bool projectActive =
				m_NewPluginTarget == Editor::PluginScaffolder::PluginTarget::Project;
			if (Wui::ButtonEx(ctx, Wui::HashId("plugin.new.scope.project"),
					{ fieldX + segmentW + segmentGap, cursorY, segmentW, 24.0f },
					Wui::Tr("modal.newplugin.scope.project", "Project Plugin"), m_Theme,
					projectAvailable, projectActive, projectReason)
				&& projectAvailable && !projectActive)
			{
				m_NewPluginTarget = Editor::PluginScaffolder::PluginTarget::Project;
				m_NewPluginFailure.clear();
				m_NewPluginFailureFor.clear();
				EnsureNewPluginTemplateSelection();
				if (!m_NewPluginIdTouched)
					m_NewPluginId = DefaultPluginIdForName(NewPluginTrimmedName());
			}
			cursorY += 34.0f;
		}

		const Editor::PluginScaffolder::PluginTemplateInfo* selectedTemplate = SelectedNewPluginTemplate();

// ----------------------------------------------------------------------------
		{
			const std::string templateLabel = Wui::Tr("modal.newplugin.template", "Template");
			Wui::Label(ctx, { labelX, cursorY + 5.0f }, templateLabel, m_Theme.TextMuted, 13.0f);
			RegisterShellAccessNode(Wui::HashId("plugin.new.template"), "group", templateLabel,
				m_NewPluginTemplateId,
				{ fieldX, cursorY - 3.0f, fieldW, 26.0f }, false, true,
				selectedTemplate != nullptr ? selectedTemplate->Description : std::string());
			float segmentX = fieldX;
			const float segmentW = 168.0f;
			const float segmentGap = 8.0f;
			float rowY = cursorY;
			for (const Editor::PluginScaffolder::PluginTemplateInfo& info : m_NewPluginTemplates)
			{
				if (segmentX > fieldX && segmentX + segmentW > fieldX + fieldW + 0.5f)
				{
					segmentX = fieldX;
					rowY += 30.0f;
				}
				const std::string surface = PluginRequiresSurface(info.Requires);
				std::string tooltip = info.Valid ? info.Description : info.Error;
				if (info.Valid && !surface.empty() && info.Requires != "none")
				{
					tooltip += "\n" + Wui::TrFormat("modal.newplugin.template.requires",
						"Needs the {surface} registration surface (the generated skeleton compiles today).",
						{ { "surface", surface } });
				}
				const std::string segmentLabel = info.Valid ? info.Name
					: Wui::TrFormat("modal.newplugin.template.unavailable", "{name} (unavailable)",
						{ { "name", info.Name } });
				if (Wui::ButtonEx(ctx,
						Wui::HashId(("plugin.new.template." + info.Id).c_str()),
						{ segmentX, rowY, segmentW, 24.0f }, segmentLabel, m_Theme, true,
						info.Id == m_NewPluginTemplateId, tooltip))
				{
					m_NewPluginTemplateId = info.Id;
					m_NewPluginFailure.clear();
					m_NewPluginFailureFor.clear();
				}
				segmentX += segmentW + segmentGap;
			}
			cursorY = rowY + 30.0f;
			const float pluginContentW = frame.W - (labelX - frame.X) - 16.0f;
			if (selectedTemplate != nullptr && !selectedTemplate->Description.empty())
			{
				const float descH = Wui::LabelWrapped(ctx, { labelX, cursorY }, selectedTemplate->Description, pluginContentW, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f);
				RegisterShellAccessNode(Wui::HashId("plugin.new.template.description"), "text", templateLabel, selectedTemplate->Description, { labelX, cursorY - 2.0f, pluginContentW, std::max(18.0f, descH) }, false, true, selectedTemplate->Id);
				cursorY += descH + 6.0f;
			}
			else { cursorY += 12.0f; }
			if (selectedTemplate != nullptr && selectedTemplate->Valid && selectedTemplate->Requires != "none")
			{
				const std::string requiresText = Wui::TrFormat("modal.newplugin.template.requires", "Needs the {surface} registration surface (the generated skeleton compiles today).", { { "surface", PluginRequiresSurface(selectedTemplate->Requires) } });
				const float reqH = Wui::LabelWrapped(ctx, { labelX, cursorY }, requiresText, pluginContentW, m_Theme.Warning, 12.0f, m_Theme, 3.0f);
				RegisterShellAccessNode(Wui::HashId("plugin.new.template.requires"), "text", templateLabel, requiresText, { labelX, cursorY - 2.0f, pluginContentW, std::max(18.0f, reqH) }, false, true, selectedTemplate->Requires);
				cursorY += reqH + 6.0f;
			}
		}

// ----------------------------------------------------------------------------
		{
			const std::string nameLabel = Wui::Tr("modal.newplugin.name", "Name");
			Wui::Label(ctx, { labelX, cursorY + 5.0f }, nameLabel, m_Theme.TextMuted, 13.0f);
			const Wui::WuiRect nameRect { fieldX, cursorY, fieldW, 24.0f };
			Wui::TextFieldA11y nameA11y;
			nameA11y.Label = nameLabel;
			nameA11y.Placeholder = Wui::Tr("modal.newplugin.name.placeholder",
				"Plugin name (folder name; letters, digits, '-' and '_')");
			const bool nameFocused = ctx.Focus() == nameId;
			const std::string nameBefore = m_NewPluginName;
			const bool nameSubmitted = Wui::TextFieldEx(ctx, nameId, nameRect, m_NewPluginName,
				m_Theme, nameError, &nameA11y);
			if (m_NewPluginName != nameBefore && !m_NewPluginIdTouched)
				m_NewPluginId = DefaultPluginIdForName(NewPluginTrimmedName());
			cursorY += 46.0f;
			if (!nameError.empty())
				Wui::Label(ctx, { fieldX, cursorY - 20.0f }, nameError, m_Theme.Danger, 12.0f);

// ----------------------------------------------------------------------------
			const std::string idLabel = Wui::Tr("modal.newplugin.id", "Plugin ID");
			Wui::Label(ctx, { labelX, cursorY + 5.0f }, idLabel, m_Theme.TextMuted, 13.0f);
			const Wui::WuiRect idRect { fieldX, cursorY, fieldW, 24.0f };
			Wui::TextFieldA11y idA11y;
			idA11y.Label = idLabel;
			idA11y.Placeholder = Wui::Tr("modal.newplugin.id.placeholder",
				"Reverse-domain ID (e.g. com.studio.my-plugin)");
			const bool idFocused = ctx.Focus() == idId;
			const std::string idBefore = m_NewPluginId;
			const bool idSubmitted = Wui::TextFieldEx(ctx, idId, idRect, m_NewPluginId,
				m_Theme, idError, &idA11y);
			if (m_NewPluginId != idBefore)
				m_NewPluginIdTouched = true;
			cursorY += 46.0f;
			if (!idError.empty())
				Wui::Label(ctx, { fieldX, cursorY - 20.0f }, idError, m_Theme.Danger, 12.0f);

// ----------------------------------------------------------------------------
			const std::filesystem::path target = NewPluginTargetRoot();
			const std::string targetText = target.empty() ? std::string("—") : target.u8string();
			const std::string locationLabel = Wui::Tr("modal.newplugin.location", "Will create");
			Wui::Label(ctx, { labelX, cursorY + 3.0f }, locationLabel, m_Theme.TextMuted, 12.0f);
			const std::string shownTarget = target.empty() ? targetText : Wui::EllipsizeMiddleToWidth(ctx, targetText, fieldW, 13.0f);
			Wui::Label(ctx, { fieldX, cursorY + 1.0f }, shownTarget, target.empty() ? m_Theme.TextMuted : m_Theme.Text, 13.0f);
			if (!target.empty()) Wui::Tooltip(ctx, { fieldX, cursorY - 3.0f, fieldW, 20.0f }, targetText);
			RegisterShellAccessNode(Wui::HashId("plugin.new.location"), "text", locationLabel,
				targetText, { fieldX, cursorY - 3.0f, fieldW, 20.0f }, false, true,
				target.u8string());
			cursorY += 24.0f;

// ----------------------------------------------------------------------------
			const std::string generalError = !templateError.empty() ? templateError
				: (!targetError.empty() ? targetError : m_NewPluginFailure);
			const float pluginNoteW = frame.W - (labelX - frame.X) - 16.0f;
			if (!generalError.empty())
			{
				const float errH = Wui::LabelWrapped(ctx, { labelX, cursorY + 2.0f }, generalError, pluginNoteW, m_Theme.Danger, 12.0f, m_Theme, 3.0f);
				RegisterShellAccessNode(Wui::HashId("plugin.new.error"), "text", Wui::Tr("modal.newplugin.error.label", "Cannot create"), generalError, { labelX, cursorY, pluginNoteW, std::max(18.0f, errH) }, false, true, generalError);
			}
			else
			{
				Wui::LabelWrapped(ctx, { labelX, cursorY + 2.0f }, Wui::Tr("modal.newplugin.hint", "The generated plugin.we.yaml is validated by the plugin loader before anything lands; an existing directory is never overwritten. The plugin DLL is produced by the engine or project build, not by this wizard."), pluginNoteW, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f);
			}

// ----------------------------------------------------------------------------
			const bool canCreate = selectedTemplate != nullptr && nameError.empty()
				&& idError.empty() && templateError.empty() && targetError.empty();
			const Wui::ModalResult footerResult = Wui::ModalFooter(ctx, frame,
				Wui::Tr("modal.newplugin.ok", "Create"),
				Wui::Tr("modal.newplugin.cancel", "Cancel"),
				okId, cancelId, canCreate, m_Theme);

			bool closeRequested = false;
			if ((footerResult == Wui::ModalResult::Confirm
					|| ((nameSubmitted && nameFocused) || (idSubmitted && idFocused)))
				&& !justOpened && canCreate)
			{
				m_NewPluginCreatePending = true;
			}
			else if (footerResult == Wui::ModalResult::Cancel || escapePressed)
			{
				ctx.RecordOp("plugin", "new-cancel", NewPluginTrimmedName(),
					Editor::PluginScaffolder::TargetName(m_NewPluginTarget));
				closeRequested = true;
			}
			if (closeRequested)
			{
				m_NewPluginOpen = false;
				m_NewPluginFailure.clear();
				m_NewPluginFailureFor.clear();
				ctx.ClearModal();
			}
		}
		Wui::EndModalFrame(ctx);
	}


// ----------------------------------------------------------------------------
	//

void EditorShell::RefreshRecentProjectsIfStale(bool force){
		const double now = ShellNowSeconds();
		if (!force && m_RecentProjectsLoadedAt > 0.0 && now - m_RecentProjectsLoadedAt < 1.0)
			return;
		m_RecentProjectsLoadedAt = now;
		m_RecentProjects = Editor::ProjectLauncher::LoadRecent();
	}


const std::vector<Editor::RecentProjectEntry>& EditorShell::RecentProjects(){
		RefreshRecentProjectsIfStale();
		return m_RecentProjects;
	}


void EditorShell::RequestOpenProjectBrowse(Wui::WuiContext& ctx){
		if (m_OpenProjectBrowsePending)
			return;
		m_OpenProjectBrowsePending = true;
		ctx.RecordOp("project", "open-ask", "", "");
	}


void EditorShell::RunOpenProjectBrowse(Wui::WuiContext& ctx){
		const std::string folder = FileDialogs::SelectFolder("Open Project");
		if (folder.empty())
			return;
		const std::filesystem::path root = std::filesystem::u8path(folder);
		std::string reason;
		if (!Editor::ProjectLauncher::IsValidProjectRoot(root, &reason))
		{
			ctx.RecordOp("project", "open-failed", folder, reason);
			WLD_CORE_WARN("[project] open failed: '{0}': {1}", folder, reason);
			PushNotice(Wui::TrFormat("notice.project.open_failed", "{reason}: {path}",
				{ { "reason", reason }, { "path", folder } }));
			return;
		}
		ctx.RecordOp("project", "open", Editor::ProjectLauncher::DisplayName(root), root.u8string());
		m_Editor.RelaunchWithProject(root);
	}


void EditorShell::LaunchCurrentProjectRuntime(){
		m_Editor.LaunchProjectRuntime(World::Paths::ProjectDir());
	}


void EditorShell::DrawProjectLauncherModal(Wui::WuiContext& ctx){
		const Wui::WuiId modalId = Wui::HashId("modal.project_launcher");
		const bool blockedByOtherModal = m_NewProjectOpen || m_NewPluginOpen || m_NewCppScriptOpen
			|| m_NewLuaSystemOpen
			|| m_ImportModalOpen ||
			m_PrefabPendingAction != PrefabPendingAction::None || m_Editor.ShowUnsavedModal() ||
			m_Editor.ShowErrorModal() || m_Editor.ShowCookingProgress() || m_AssetPickerModal.IsOpen();
		const bool visible = m_Editor.ShowProjectLauncher() && !blockedByOtherModal;
		const bool justBecameVisible = visible && !m_LauncherModalVisible;
		m_LauncherModalVisible = visible;
		if (visible)
			ctx.SetModal(modalId);
		else if (ctx.Modal() == modalId)
			ctx.ClearModal();
		if (!visible)
		{
			m_LauncherDeleteOpen = false;
			m_LauncherDeletePath.clear();
			m_LauncherDeleteName.clear();
			m_LauncherDeleteError.clear();
			return;
		}

		const LauncherDeleteVariant deleteVariant = ClassifyLauncherDeleteTarget(m_LauncherDeletePath);
		Wui::WuiRect frame;
		bool escapePressed = false;
		Wui::ModalFrameDesc frameDesc;
		frameDesc.Id = modalId;
		frameDesc.Title = !m_LauncherDeleteOpen
			? Wui::Tr("modal.launcher.title", "Choose a Project")
			: deleteVariant == LauncherDeleteVariant::Delete
				? Wui::Tr("modal.project_delete.title", "Permanently delete this project?")
				: deleteVariant == LauncherDeleteVariant::Missing
					? Wui::Tr("modal.project_delete.missing.title", "This folder no longer exists")
					: Wui::Tr("modal.project_delete.reject.title", "Cannot delete this folder");
		frameDesc.Size = { 660.0f, 430.0f };
		if (!Wui::BeginModalFrame(ctx, frameDesc, &frame, &escapePressed, m_Theme))
			return;
		if (m_LauncherDeleteOpen)
		{
			DrawLauncherDeleteFlow(ctx, frame, escapePressed);
			Wui::EndModalFrame(ctx);
			return;
		}
		// Only a press that starts on the startup title owns the native move.
		// In-project file dialogs, child modals and the resize border retain their input.
		const Wui::WuiRect titleBar { frame.X, frame.Y, frame.W, std::max(20.0f, frameDesc.TitleHeight) };
		if (m_LauncherMode && ctx.RouteDragTarget(Wui::HashId("launcher.title.drag"), titleBar, "titlebar").Pressed
			&& ctx.Input().MouseDown[0]
			&& Application::HasInstance())
		{
			ctx.ConsumePointerClick();
			Application::Get().GetWindow().BeginSystemDrag();
		}

		const float pad = 16.0f;
		const float rowHeight = 24.0f;
		const float rowWidth = frame.W - pad * 2.0f;
		float cursorY = frame.Y + 46.0f;
		Wui::Label(ctx, { frame.X + pad, cursorY }, Wui::Tr("modal.launcher.recent", "Recent projects"),
			m_Theme.Text, 13.0f);

		const float clearWidth = 64.0f;
		const float searchWidth = 220.0f;
		const Wui::WuiRect searchRect { frame.X + frame.W - pad - clearWidth - 8.0f - searchWidth,
			cursorY - 3.0f, searchWidth, 24.0f };
		const Wui::WuiRect clearRect { frame.X + frame.W - pad - clearWidth, cursorY - 3.0f, clearWidth, 24.0f };
		Wui::TextFieldA11y searchA11y;
		searchA11y.Label = Wui::Tr("modal.launcher.search.a11y", "Search recent projects");
		searchA11y.Placeholder = Wui::Tr("modal.launcher.search.hint", "Search projects…");
		Wui::TextField(ctx, Wui::HashId("project.launcher.search"), searchRect, m_LauncherSearch,
			m_Theme, nullptr, &searchA11y);
		if (m_LauncherSearch.empty())
		{
			Wui::Label(ctx, { searchRect.X + 8.0f, searchRect.Y + 5.0f },
				Wui::Tr("modal.launcher.search.hint", "Search projects…"), m_Theme.TextDisabled, 12.0f);
		}
		if (Wui::ButtonEx(ctx, Wui::HashId("project.launcher.search.clear"), clearRect,
			Wui::Tr("modal.launcher.search.clear", "Clear"), m_Theme, !m_LauncherSearch.empty(), false,
			m_LauncherSearch.empty()
				? Wui::Tr("modal.launcher.search.clear_disabled",
					"Nothing to clear — the search box is empty")
				: std::string()))
		{
			m_LauncherSearch.clear();
			m_LauncherScrollY = 0.0f;
		}
		cursorY += 30.0f;

		RefreshRecentProjectsIfStale();
		std::string openPendingPath;
		std::string openPendingName;
		std::string removePendingPath;
		std::string deletePendingPath;
		std::string deletePendingName;
		const std::string loweredNeedle = AsciiLowerCopy(m_LauncherSearch);
		std::vector<size_t> visibleRows;
		const size_t recentCount = std::min<size_t>(m_RecentProjects.size(), 30);
		for (size_t i = 0; i < recentCount; ++i)
		{
			const Editor::RecentProjectEntry& entry = m_RecentProjects[i];
			if (!ContainsCaseInsensitive(entry.Name, loweredNeedle) &&
				!ContainsCaseInsensitive(entry.Path, loweredNeedle))
				continue;
			visibleRows.push_back(i);
		}
		const std::string launcherHint = Wui::Tr("modal.launcher.hint",
			"Picking a project restarts the editor into it. New Project lets you choose a template (blank, or the example with scenes, materials and scripts); New Plugin creates an engine plugin package from one of the built-in plugin templates.");
		const float launcherHintH = Wui::MeasureWrappedTextHeight(launcherHint, rowWidth, 12.0f, 3.0f);
		const float launcherHintY = frame.Y + frame.H - Wui::ModalFooterPadding - Wui::ModalFooterHeight - 8.0f - launcherHintH;
		if (m_RecentProjects.empty())
		{
			Wui::LabelWrapped(ctx, { frame.X + pad, cursorY + 4.0f }, Wui::Tr("modal.launcher.empty", "No recent projects yet — create a new one, or open a folder that contains project.we.yaml."), rowWidth, m_Theme.TextMuted, 13.0f, m_Theme, 3.0f);
		}
		else if (visibleRows.empty())
		{
			const std::string noMatch = Wui::Tr("modal.launcher.no_match", "No matching projects — try Open Project… to pick a folder.");
			const float nmH = Wui::LabelWrapped(ctx, { frame.X + pad, cursorY + 4.0f }, noMatch, rowWidth, m_Theme.TextMuted, 13.0f, m_Theme, 3.0f);
			Wui::WuiAccessNode node; node.Id = Wui::HashId("modal.launcher.no_match");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow(); node.Panel = "shell"; node.Kind = "text";
			node.Label = noMatch; node.Value = noMatch; node.Rect = { frame.X + pad, cursorY + 4.0f, rowWidth, std::max(20.0f, nmH) };
			node.Enabled = true; node.Interactive = false; node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		else
		{
			const Wui::WuiRect listClip { frame.X + pad, cursorY, rowWidth, std::max(40.0f, launcherHintY - 8.0f - cursorY) };
			const float contentHeight = static_cast<float>(visibleRows.size()) * (rowHeight + 2.0f);
			Wui::BeginScrollArea(ctx, listClip, contentHeight, m_LauncherScrollY, m_Theme,
				Wui::HashId("project.launcher.recent.scroll"));
			float rowY = listClip.Y - m_LauncherScrollY;
			for (const size_t i : visibleRows)
			{
				const Editor::RecentProjectEntry& entry = m_RecentProjects[i];
				const std::string path = entry.Path;
				const Wui::WuiRect row { listClip.X, rowY, listClip.W, rowHeight };
				rowY += rowHeight + 2.0f;
				if (!ctx.ClipAllows(row))
					continue;
				const float deleteWidth = 96.0f;
				const Wui::WuiRect deleteRect { row.X + row.W - deleteWidth, row.Y, deleteWidth, rowHeight };
				const Wui::WuiRect removeRect { deleteRect.X - 144.0f, row.Y, 136.0f, rowHeight };
				if (Wui::ButtonEx(ctx, Wui::HashId(("project.launcher.recent.remove." + std::to_string(i)).c_str()),
					removeRect, Wui::Tr("modal.project_delete.remove_from_list", "Remove from list"), m_Theme, true, false,
					Wui::Tr("modal.project_delete.remove_from_list.tooltip", "Remove from recent projects without touching any files")))
					removePendingPath = path;
				const std::string name = entry.Name.empty() ? path : entry.Name;
				if (entry.Valid)
				{
					const std::string label = Wui::EllipsizeMiddleToWidth(ctx, name + "    " + entry.Path,
						removeRect.X - row.X - 16.0f, 15.0f);
					const std::string tooltip = entry.LastOpened.empty()
						? entry.Path : entry.Path + "\n" + entry.LastOpened;
					if (Wui::ButtonEx(ctx,
						Wui::HashId(("project.launcher.recent." + std::to_string(i)).c_str()),
						{ row.X, row.Y, removeRect.X - row.X - 6.0f, rowHeight }, label, m_Theme,
						true, false, tooltip))
					{
						openPendingPath = path;
						openPendingName = name;
					}
				}
				else
				{
					const std::string text = name + "  —  " + entry.Path + "  ("
						+ Wui::Tr("modal.launcher.invalid", "unavailable") + ")";
					Wui::Label(ctx, { row.X + 2.0f, row.Y + 6.0f },
						Wui::EllipsizeMiddleToWidth(ctx, text, removeRect.X - row.X - 10.0f, 12.0f),
						m_Theme.Danger, 12.0f);
				}
				if (Wui::ButtonEx(ctx,
					Wui::HashId(("project.launcher.recent.delete." + std::to_string(i)).c_str()),
					deleteRect, Wui::Tr("modal.launcher.delete", "Delete…"), DangerButtonTheme(m_Theme),
					true, false,
					Wui::Tr("modal.launcher.delete_hint",
						"Permanently delete this project folder (it will NOT go to the Recycle Bin)")))
				{
					deletePendingPath = path;
					deletePendingName = name;
				}
			}
			Wui::EndScrollArea(ctx);
		}

		if (!removePendingPath.empty())
		{
			std::string error;
			if (Editor::ProjectLauncher::RemoveRecent(std::filesystem::u8path(removePendingPath), &error))
			{
				ctx.RecordOp("project", "recent-remove", "", removePendingPath);
				RefreshRecentProjectsIfStale(true);
				PushNotice(Wui::TrFormat("notice.project.recent_removed", "Removed {name} from recent projects. Files were kept.",
					{ { "name", removePendingPath } }));
			}
			else PushNotice(error);
		}
		if (!openPendingPath.empty())
		{
			ctx.RecordOp("project", "open", openPendingName, openPendingPath);
			if (!m_LauncherMode)
			{
				m_Editor.DismissProjectLauncher();
				ctx.ClearModal();
			}
			m_Editor.RelaunchWithProject(std::filesystem::u8path(openPendingPath));
			Wui::EndModalFrame(ctx);
			return;
		}
		if (!deletePendingPath.empty())
		{
			m_LauncherDeleteOpen = true;
			m_LauncherDeletePath = deletePendingPath;
			m_LauncherDeleteName = deletePendingName;
			m_LauncherDeleteError.clear();
			ctx.RecordOp("project", "delete-ask", deletePendingName, deletePendingPath);
		}

		Wui::LabelWrapped(ctx, { frame.X + pad, launcherHintY }, launcherHint, rowWidth, m_Theme.TextMuted, 12.0f, m_Theme, 3.0f);

		const Wui::ModalButtonDesc buttons[4] = {
			{ Wui::Tr("modal.launcher.new", "New Project…"), Wui::HashId("project.launcher.new"), true },
			{ Wui::Tr("modal.launcher.new_plugin", "New Plugin…"),
				Wui::HashId("project.launcher.new_plugin"), true },
			{ Wui::Tr("modal.launcher.open", "Open Project…"), Wui::HashId("project.launcher.open"), true },
			{ m_LauncherMode ? Wui::Tr("modal.launcher.quit", "Quit")
				: Wui::Tr("modal.launcher.close", "Close"),
				Wui::HashId("project.launcher.close"), true },
		};
		const int clickedRaw = Wui::ModalButtons(ctx, frame, buttons, 4, m_Theme);
		const int clicked = justBecameVisible ? -1 : clickedRaw;
		const bool launcherEscape = justBecameVisible ? false : escapePressed;
		Wui::EndModalFrame(ctx);
		if (clicked == 0)
		{
			OpenNewProjectModal(ctx);
		}
		else if (clicked == 1)
		{
			OpenNewPluginModal(ctx);
		}
		else if (clicked == 2)
		{
			RequestOpenProjectBrowse(ctx);
		}
		else if (clicked == 3 || launcherEscape)
		{
			if (m_LauncherMode)
			{
				m_Editor.RequestLauncherExit();
			}
			else
			{
				m_Editor.DismissProjectLauncher();
				ctx.ClearModal();
				PushNotice(Wui::Tr("notice.project.launcher_closed",
					"Launcher closed — staying in the current project. Use File ▶ Open Project… to switch later."));
			}
		}
	}


void EditorShell::DrawLauncherDeleteFlow(Wui::WuiContext& ctx, const Wui::WuiRect& frame, bool escapePressed){
		const float pad = 16.0f;
		const float contentWidth = frame.W - pad * 2.0f;
		const std::string path = m_LauncherDeletePath;
		const LauncherDeleteVariant variant = ClassifyLauncherDeleteTarget(path);
		const auto resetFlow = [this]
		{
			m_LauncherDeleteOpen = false;
			m_LauncherDeletePath.clear();
			m_LauncherDeleteName.clear();
			m_LauncherDeleteError.clear();
		};

		float cursorY = frame.Y + 54.0f;
// ----------------------------------------------------------------------------
		const std::string pathLabel = Wui::Tr("modal.project_delete.path", "Folder to delete");
		Wui::Label(ctx, { frame.X + pad, cursorY }, pathLabel, m_Theme.TextMuted, 12.0f);
		cursorY += 18.0f;
		const std::string shownPath = ctx.MeasureTextWidth(path, 13.0f) <= contentWidth
			? path : Wui::EllipsizeMiddleToWidth(ctx, path, contentWidth, 13.0f);
		Wui::Label(ctx, { frame.X + pad, cursorY }, shownPath, m_Theme.Text, 13.0f);
		{
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId("modal.project_delete.path");
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = "shell";
			node.Kind = "text";
			node.Label = pathLabel;
			node.Value = path;
			node.Tooltip = path;
			node.Rect = { frame.X + pad, cursorY - 2.0f, contentWidth, 20.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
		}
		cursorY += 30.0f;

// ----------------------------------------------------------------------------
		{
			Wui::WuiId bodyNodeId = Wui::HashId("modal.project_delete.reject");
			std::string bodyLabel = Wui::Tr("modal.project_delete.reject.title", "Cannot delete this folder");
			std::string bodyText = Wui::Tr("modal.project_delete.error.no_manifest",
				"Not a WorldEngine project: project.we.yaml is missing");
			std::string bodyHint;
			Wui::WuiColor bodyColor = m_Theme.Danger;
			if (variant == LauncherDeleteVariant::Delete)
			{
				bodyNodeId = Wui::HashId("modal.project_delete.warning");
				bodyLabel = Wui::Tr("modal.project_delete.warning.label", "Warning");
				bodyText = Wui::Tr("modal.project_delete.warning",
					"Everything inside this folder is deleted permanently — no Recycle Bin, no recovery.");
			}
			else if (variant == LauncherDeleteVariant::Missing)
			{
				bodyNodeId = Wui::HashId("modal.project_delete.missing");
				bodyLabel = Wui::Tr("modal.project_delete.missing.title", "This folder no longer exists");
				bodyText = Wui::Tr("modal.project_delete.missing",
					"This folder no longer exists — it cannot be deleted. You can remove this entry "
					"from the recent list.");
				bodyColor = m_Theme.Text;
			}
			else if (variant == LauncherDeleteVariant::Reject)
			{
				bodyHint = Wui::Tr("modal.project_delete.reject.remove_hint",
					"It cannot be opened or deleted. You can still remove this entry from the "
					"recent list — nothing on disk is touched.");
			}
			Wui::Label(ctx, { frame.X + pad, cursorY }, bodyText, bodyColor, 12.5f);
			Wui::WuiAccessNode node;
			node.Id = bodyNodeId;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = "shell";
			node.Kind = "text";
			node.Label = bodyLabel;
			node.Value = bodyHint.empty() ? bodyText : bodyText + " " + bodyHint;
			node.Rect = { frame.X + pad, cursorY - 2.0f, contentWidth, 20.0f };
			node.Enabled = true;
			node.Interactive = false;
			node.Visible = true;
			Wui::WuiAccessibility::Get().Register(node);
			cursorY += 20.0f;
			if (!bodyHint.empty())
			{
				Wui::Label(ctx, { frame.X + pad, cursorY }, bodyHint, m_Theme.TextMuted, 12.0f);
				cursorY += 20.0f;
			}
		}
		cursorY += 14.0f;

		if (!m_LauncherDeleteError.empty())
		{
			Wui::Label(ctx, { frame.X + pad, cursorY }, m_LauncherDeleteError, m_Theme.Danger, 12.0f);
			cursorY += 20.0f;
		}

		const float buttonHeight = Wui::ModalFooterHeight;
		const float buttonY = frame.Y + frame.H - Wui::ModalFooterPadding - buttonHeight;
		const std::string cancelLabel = Wui::Tr("modal.project_delete.cancel", "Cancel");
		const std::string cancelTooltip = Wui::Tr("modal.project_delete.cancel.tooltip",
			"Cancel and go back to the project list (Esc)");
		const float cancelWidth = std::min(160.0f,
			std::max(90.0f, ctx.MeasureTextWidth(cancelLabel, 15.0f) + 30.0f));

		std::string primaryLabel;
		if (variant == LauncherDeleteVariant::Delete)
			primaryLabel = Wui::Tr("modal.project_delete.confirm", "Delete permanently");
		else
			primaryLabel = Wui::Tr("modal.project_delete.remove_from_list", "Remove from list");
		const float primaryWidth = primaryLabel.empty() ? 0.0f : std::min(200.0f,
			std::max(110.0f, ctx.MeasureTextWidth(primaryLabel, 15.0f) + 30.0f));
		const float rowX = frame.X + frame.W - pad
			- (primaryWidth > 0.0f ? primaryWidth + 8.0f : 0.0f) - cancelWidth;
		const Wui::WuiRect cancelRect { rowX + (primaryWidth > 0.0f ? primaryWidth + 8.0f : 0.0f),
			buttonY, cancelWidth, buttonHeight };

		bool primaryClicked = false;
		if (variant == LauncherDeleteVariant::Delete)
		{
			primaryClicked = Wui::ButtonEx(ctx, Wui::HashId("project.project_delete.confirm"),
				{ rowX, buttonY, primaryWidth, buttonHeight }, primaryLabel, DangerButtonTheme(m_Theme),
				true, true, std::string());
		}
		else
		{
			primaryClicked = Wui::ButtonEx(ctx, Wui::HashId("project.project_delete.confirm"),
				{ rowX, buttonY, primaryWidth, buttonHeight }, primaryLabel, m_Theme, true, false,
				Wui::Tr("modal.project_delete.remove_from_list.tooltip",
					"Remove this entry from the recent list only — nothing on disk is touched"));
		}
		const bool cancelClicked = Wui::ButtonEx(ctx, Wui::HashId("project.project_delete.cancel"),
			cancelRect, cancelLabel, m_Theme, true, false, cancelTooltip);

		if (variant == LauncherDeleteVariant::Delete && primaryClicked)
		{
			const std::string reason = Editor::ProjectLauncher::DeleteProjectPermanently(
				std::filesystem::u8path(path));
			if (reason.empty())
			{
				ctx.RecordOp("project", "delete", m_LauncherDeleteName, path);
				RefreshRecentProjectsIfStale(/*force=*/true);
				PushNotice(Wui::TrFormat("notice.project_delete.done", "Permanently deleted: {path}",
					{ { "path", path } }));
				resetFlow();
			}
			else
			{
				ctx.RecordOp("project", "delete-failed", m_LauncherDeleteName, reason);
				WLD_CORE_WARN("[project] permanent delete refused or failed: '{0}': {1}", path, reason);
				m_LauncherDeleteError = reason;
				PushNotice(Wui::TrFormat("notice.project_delete.failed", "Permanent delete failed: {reason}",
					{ { "reason", reason } }));
			}
		}
		else if (variant != LauncherDeleteVariant::Delete && primaryClicked)
		{
			std::string error;
			if (Editor::ProjectLauncher::RemoveRecent(std::filesystem::u8path(path), &error))
			{
				ctx.RecordOp("project", "recent-remove", m_LauncherDeleteName, path);
				RefreshRecentProjectsIfStale(/*force=*/true);
				PushNotice(Wui::TrFormat("notice.project.recent_removed",
					"Removed from the recent list: {name} (the project files on disk were not touched)",
					{ { "name", m_LauncherDeleteName } }));
				resetFlow();
			}
			else
			{
				ctx.RecordOp("project", "recent-remove-failed", m_LauncherDeleteName, error);
				PushNotice(Wui::TrFormat("notice.project.recent_remove_failed",
					"Could not update the recent projects list: {reason}", { { "reason", error } }));
				m_LauncherDeleteError = error;
			}
		}
		else if (cancelClicked || escapePressed)
		{
			ctx.RecordOp("project", "delete-cancel", m_LauncherDeleteName, path);
			resetFlow();
		}
	}


void EditorShell::EnsureModelPanelFromId(const std::string& panelId){
		if (m_PanelRegistry.find(panelId) != m_PanelRegistry.end())
			return;
		if (panelId.compare(0, std::strlen(kModelPanelPrefix), kModelPanelPrefix) != 0)
			return;
		const std::string path = panelId.substr(std::strlen(kModelPanelPrefix));
		if (path.empty())
			return;
		auto panel = std::make_unique<ModelPreviewPanel>(path);
		m_PanelRegistry.emplace(panelId, std::move(panel));
		if (std::find(m_Panels.begin(), m_Panels.end(), panelId) == m_Panels.end())
			m_Panels.push_back(panelId);
	}

}
