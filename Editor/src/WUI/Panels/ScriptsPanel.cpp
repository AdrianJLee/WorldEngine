#include "wldpch.h"
#include "WUI/Common/GameplayDraft.h"
#include "WUI/Panels/ScriptsPanel.h"

#include "World/Core/Application.h"
#include "World/Modules/GameModuleReload.h"
#include "World/Scene/Components.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Utils/Paths.h"
#include "World/WUI/WuiAccessibility.h"
#include "World/WUI/WuiLocalization.h"
#include "World/WUI/WuiWidgets.h"
#include "World/WUI/Widgets/WuiChrome.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <functional>
#include <string>

namespace World
{
	namespace
	{
		constexpr float kProjectRowHeight = 24.0f;
		constexpr float kDiskHeaderHeight = 24.0f;
		constexpr float kSectionGap = 8.0f;
		constexpr float kStatusReserve = 26.0f;

		double NowSeconds()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		void RegisterReadonlyNode(Wui::WuiId id, const char* kind, const std::string& label,
			const std::string& value, const Wui::WuiRect& rect)
		{
			Wui::WuiAccessNode node;
			node.Id = id;
			node.Window = Wui::WuiAccessibility::Get().CurrentWindow();
			node.Panel = Wui::WuiAccessibility::Get().CurrentPanel();
			node.Kind = kind;
			node.Label = label;
			node.Value = value;
			node.Rect = rect;
			node.Interactive = false;
			Wui::WuiAccessibility::Get().Register(node);
		}

		std::string SanitizeScriptIdentifier(const std::string& raw, const std::string& fallback)
		{
			std::string out;
			for (const char ch : raw)
			{
				const unsigned char c = static_cast<unsigned char>(ch);
				if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
					|| (c >= '0' && c <= '9') || c == '_')
				{
					out.push_back(ch);
				}
			}
			if (out.empty())
				return fallback;
			const unsigned char first = static_cast<unsigned char>(out.front());
			if (first >= '0' && first <= '9')
				out.insert(out.begin(), '_');
			return out;
		}

		bool WriteTextFileAtomic(const std::filesystem::path& target, const std::string& content, std::string* error)
		{
			std::error_code dirError;
			const std::filesystem::path parent = target.parent_path();
			if (!parent.empty() && !std::filesystem::is_directory(parent, dirError))
				std::filesystem::create_directories(parent, dirError);
			if (dirError)
			{
				if (error)
					*error = Wui::Tr("panel.scripts.error.directory", "failed to create directory: ") + dirError.message();
				return false;
			}
			const std::filesystem::path tempPath = parent / (target.filename().string() + ".tmp-write");
			std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
			{
				if (error)
					*error = Wui::Tr("panel.scripts.error.write", "failed to write file: ") + target.string();
				return false;
			}
			out << content;
			out.close();
			std::error_code renameError;
			if (out) std::filesystem::rename(tempPath, target, renameError);
			else renameError = std::make_error_code(std::errc::io_error);
			if (renameError)
			{
				std::error_code cleanupError;
				std::filesystem::remove(tempPath, cleanupError);
				if (error)
					*error = Wui::Tr("panel.scripts.error.finalize", "failed to finalize file: ") + renameError.message();
				return false;
			}
			return true;
		}

		std::string BuildComponentScriptSource(const std::string& compName)
		{
			std::string source;
			source += "--!strict\n";
			source += "---@component " + compName + " Category(\"Scripting\") Doc(\"Declarative script data component (<= 64B POD).\")\n";
			source += "---@field Enabled boolean true Enable or disable this behavior\n";
			source += "---@field Speed number 5.0 @range(0, 50) @step(0.5) @unit(m/s) Movement or response speed\n";
			source += "---@field Target Entity Target entity reference (pick in Inspector)\n";
			source += "---@field Offset vec3 vec3(0, 1, 0) @unit(m) Local world-space offset\n\n";
			source += "local M = {}\n";
			source += "return M\n";
			return source;
		}

		std::string BuildLevelScriptSource(const std::string& levelName)
		{
			std::string source;
			source += "--!strict\n";
			source += "-- Level-scoped orchestration script (scripts/levels/).\n";
			source += "-- Auto-loaded when this level enters Play and disposed when leaving the level.\n\n";
			source += "local state = ecs:HotState(\"" + levelName + "\", {\n";
			source += "    stage = 1,\n";
			source += "    switchesActivated = 0,\n";
			source += "})\n\n";
			source += "ecs:AddStartupSystem(\"" + levelName + "_Start\", function()\n";
			source += "    print(\"[LevelScript] Started:\", \"" + levelName + "\", \"stage=\", state.stage)\n";
			source += "    task.spawn(function()\n";
			source += "        task.wait(0.5)\n";
			source += "        print(\"[LevelScript] Ready\")\n";
			source += "    end)\n";
			source += "end)\n\n";
			source += "-- events.on(\"TriggerEntered\", function(payload: any)\n";
			source += "--     task.spawn(function()\n";
			source += "--         state.switchesActivated += 1\n";
			source += "--         task.wait(0.25)\n";
			source += "--     end)\n";
			source += "-- end)\n";
			return source;
		}

		std::string BuildAiActionScriptSource(const std::string& nodeName)
		{
			std::string source;
			source += "--!strict\n";
			source += "-- Behavior Tree script node (" + nodeName + ") under scripts/ai/actions/.\n";
			source += "-- Return \"Running\", \"Success\", or \"Failure\" from OnTick.\n\n";
			source += "local Node = {}\n\n";
			source += "function Node.OnEnter(entity: Entity, bt: any, blackboard: any)\n";
			source += "    blackboard.action_elapsed = 0.0\n";
			source += "end\n\n";
			source += "function Node.OnTick(entity: Entity, bt: any, blackboard: any, dt: number): string\n";
			source += "    local elapsed = (blackboard.action_elapsed or 0.0) + dt\n";
			source += "    blackboard.action_elapsed = elapsed\n\n";
			source += "    local transform = entity:GetComponent(Comp.Transform)\n";
			source += "    local velocity = entity:GetComponent(Comp.Velocity)\n";
			source += "    if transform and velocity then\n";
			source += "        transform.Location = transform.Location + velocity.Linear * dt\n";
			source += "    end\n\n";
			source += "    if elapsed >= 1.0 then\n";
			source += "        return \"Success\"\n";
			source += "    end\n";
			source += "    return \"Running\"\n";
			source += "end\n\n";
			source += "function Node.OnExit(entity: Entity, bt: any, blackboard: any, reason: string)\n";
			source += "end\n\n";
			source += "return Node\n";
			return source;
		}

		std::string BuildLibraryScriptSource()
		{
			std::string source;
			source += "--!strict\n";
			source += "-- Shared Luau library (scripts/lib/): imported via ecs:RequireLib(\"<Name>\").\n\n";
			source += "local M = {}\n\n";
			source += "function M.AdvancePosition(position: vector, velocity: vector, dt: number): vector\n";
			source += "    return position + velocity * dt\n";
			source += "end\n\n";
			source += "return M\n";
			return source;
		}

		bool CreateUniqueScript(const std::filesystem::path& assetRoot, const std::string& subDir,
			const std::string& stemPrefix, const std::function<std::string(const std::string&)>& buildSource,
			std::string& outLogicalPath, std::string* outError)
		{
			if (assetRoot.empty())
			{
				if (outError)
					*outError = Wui::Tr("panel.scripts.error.root", "no content root mounted");
				return false;
			}
			for (int index = 0; index <= 1000; ++index)
			{
				const std::string name = index == 0 ? stemPrefix : (stemPrefix + "_" + std::to_string(index));
				const std::string logical = subDir + "/" + name + ".luau";
				const std::filesystem::path target = assetRoot / std::filesystem::path(logical);
				std::error_code ec;
				if (std::filesystem::exists(target, ec))
					continue;
				if (!WriteTextFileAtomic(target, buildSource(name), outError))
					return false;
				outLogicalPath = logical;
				return true;
			}
			if (outError)
				*outError = Wui::Tr("panel.scripts.error.unique", "unable to allocate unique script name under ") + subDir;
			return false;
		}
	}

	void ScriptsPanel::SetStatus(std::string text, bool error)
	{
		m_Status = std::move(text);
		m_StatusIsError = error;
	}

	void ScriptsPanel::FocusProjectSources()
	{
		m_FocusProjectSourcesRequested = true;
		m_ProjectSourcesCollapsed = false;
		m_NextProjectScanSeconds = 0.0;
	}

	void ScriptsPanel::RefreshDiskScripts(bool force)
	{
		const double now = NowSeconds();
		if (!force && now < m_NextScanSeconds)
			return;
		m_NextScanSeconds = now + 0.5;

		m_DiskScripts.clear();
		std::error_code error;
		const std::filesystem::path root = World::Paths::AssetRoot() / "scripts";
		if (!std::filesystem::is_directory(root, error))
			return;

		const std::filesystem::directory_options options = std::filesystem::directory_options::skip_permission_denied;
		for (std::filesystem::recursive_directory_iterator iterator(root, options, error), end;
			iterator != end; iterator.increment(error))
		{
			if (error)
			{
				error.clear();
				continue;
			}
			const std::filesystem::directory_entry& entry = *iterator;
			std::error_code entryError;
			if (!entry.is_regular_file(entryError) || entryError)
				continue;
			const std::filesystem::path relative = entry.path().lexically_relative(root);
			if (relative.empty())
				continue;
			bool generated = false;
			for (const std::filesystem::path& part : relative)
			{
				if (part == "intermediate")
				{
					generated = true;
					break;
				}
			}
			if (generated)
				continue;
			std::string extension = entry.path().extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			if (extension != ".lua" && extension != ".luau")
				continue;

			DiskScript script;
			script.LogicalPath = "scripts/" + relative.generic_string();
			script.DiskPath = entry.path();
			m_DiskScripts.push_back(std::move(script));
		}
		std::sort(m_DiskScripts.begin(), m_DiskScripts.end(),
			[](const DiskScript& left, const DiskScript& right) { return left.LogicalPath < right.LogicalPath; });
	}

	void ScriptsPanel::RefreshProjectSources(bool force)
	{
		const double now = NowSeconds();
		if (!force && now < m_NextProjectScanSeconds)
			return;
		m_NextProjectScanSeconds = now + 0.5;

		m_ProjectSources.clear();
		std::error_code error;
		const std::filesystem::path projectRoot = World::Paths::ProjectDir();
		m_HasProject = !projectRoot.empty()
			&& std::filesystem::is_regular_file(projectRoot / "project.we.yaml", error);
		if (!m_HasProject)
			return;
		const std::filesystem::path sourceRoot = projectRoot / "src";
		if (!std::filesystem::is_directory(sourceRoot, error))
			return;

		const std::filesystem::directory_options options =
			std::filesystem::directory_options::skip_permission_denied;
		for (std::filesystem::recursive_directory_iterator iterator(sourceRoot, options, error), end;
			iterator != end; iterator.increment(error))
		{
			if (error)
			{
				error.clear();
				continue;
			}
			const std::filesystem::directory_entry& entry = *iterator;
			std::error_code entryError;
			if (entry.is_directory(entryError) && !entryError)
			{
				const std::string name = entry.path().filename().string();
				if (name == "build" || (!name.empty() && name.front() == '.'))
					iterator.disable_recursion_pending();
				continue;
			}
			if (!entry.is_regular_file(entryError) || entryError)
				continue;
			std::string extension = entry.path().extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			if (extension != ".h" && extension != ".cpp")
				continue;
			const std::filesystem::path relative = entry.path().lexically_relative(projectRoot);
			if (relative.empty())
				continue;

			ProjectSource source;
			source.RelativePath = relative.generic_string();
			source.DiskPath = entry.path();
			m_ProjectSources.push_back(std::move(source));
		}
		std::sort(m_ProjectSources.begin(), m_ProjectSources.end(),
			[](const ProjectSource& left, const ProjectSource& right)
			{ return left.RelativePath < right.RelativePath; });
	}

	void ScriptsPanel::OnRender(Wui::WuiContext& ctx, const Wui::WuiRect& rect, PanelHost& host)
	{
		m_PanelTitle = Wui::Tr("panel.scripts", "Scripts");
		const Wui::WuiTheme& theme = host.Theme();
		if (m_FocusProjectSourcesRequested)
		{
			m_FocusProjectSourcesRequested = false;
			m_ProjectSourcesCollapsed = false;
			RefreshProjectSources(true);
			const std::filesystem::path projectRoot = World::Paths::ProjectDir();
			const std::string sourceRoot = projectRoot.empty()
				? std::string("<project>/src") : (projectRoot / "src").generic_u8string();
			if (host.FocusContentBrowserProjectSources())
			{
				SetStatus(Wui::TrFormat("panel.scripts.project_sources.focus_status",
					"content browser switched to Project C++ ({count}) under {path}",
					{ { "count", std::to_string(m_ProjectSources.size()) }, { "path", sourceRoot } }), false);
			}
			else
			{
				m_ProjectSourcesHighlightUntil = NowSeconds() + 2.5;
				SetStatus(Wui::TrFormat("panel.scripts.project_sources.focus_status",
					"project sources ({count}) under {path}",
					{ { "count", std::to_string(m_ProjectSources.size()) }, { "path", sourceRoot } }), true);
			}
		}
		RefreshDiskScripts(false);
		RefreshProjectSources(false);

		Wui::PanelBackground(ctx, rect, theme.PanelBg);

		const float left = rect.X + theme.Pad;
		const float width = std::max(0.0f, rect.W - theme.Pad * 2.0f);
		const float rightLimit = left + width;
		const Wui::WuiRect viewport { rect.X, rect.Y, rect.W, std::max(0.0f, rect.H - kStatusReserve) };
		float& contentHeight = ctx.Persist<float>(Wui::HashId("scripts.content.height"), 0.0f);
		float& scroll = ctx.Persist<float>(Wui::HashId("scripts.scroll.offset"), 0.0f);
		Wui::BeginScrollArea(ctx, viewport, contentHeight, scroll, theme, Wui::HashId("scripts.scroll"));
		const float origin = viewport.Y - scroll;
		float y = origin + theme.Pad;
		float btnX = left;
		const auto buttonWidth = [&](const std::string& label)
		{
			return ctx.MeasureTextWidth(label, theme.FontSizeTitle) + theme.Pad * 2.0f;
		};
		const auto placeToolbarButton = [&](const char* idText, const std::string& label,
			bool enabled, const std::string& tooltip) -> bool
		{
			const float clampedW = std::min(width, buttonWidth(label));
			if (btnX > left && btnX + clampedW > rightLimit)
			{
				btnX = left;
				y += theme.ControlHeight + theme.PadSmall;
			}
			const Wui::WuiRect btnRect { btnX, y, clampedW, theme.ControlHeight };
			btnX += clampedW + theme.PadSmall;
			return Wui::ButtonEx(ctx, Wui::HashId(idText), btnRect, label, theme, enabled, false, tooltip);
		};

		if (placeToolbarButton("scripts.new",
			Wui::Tr("panel.scripts.new", "New System"),
			m_HasProject,
			Wui::Tr("panel.scripts.new.tooltip",
				"Create a global ECS system script under scripts/systems/ (auto-loaded on Play).")))
		{
			std::string created;
			std::string message;
			if (host.ScriptsCreateFromTemplate(created, &message))
			{
				m_SelectedDisk = created;
				SetStatus(message.empty() ? (Wui::Tr("panel.scripts.created", "created ") + created) : message, false);
				RefreshDiskScripts(true);
				host.OpenScriptEditor(created);
			}
			else
			{
				SetStatus(message.empty() ? Wui::Tr("panel.scripts.error.create", "create failed") : message, true);
			}
		}

		if (placeToolbarButton("scripts.new_component",
			Wui::Tr("panel.scripts.new_component", "New Component"),
			m_HasProject,
			Wui::Tr("panel.scripts.new_component.tooltip",
				"Create a declarative script component under scripts/components/ and sync immediately into Add Component & Inspector.")))
		{
			std::string created;
			std::string error;
			if (CreateUniqueScript(World::Paths::AssetRoot(), "scripts/components", "ScriptComp",
				BuildComponentScriptSource, created, &error))
			{
				std::vector<std::string> diagnostics;
				WorldContext& context = Application::Get().GetContext();
				ScriptComponentRegistry::SyncProjectComponents(context, &diagnostics);
				const auto& declarations = ScriptComponentRegistry::ActiveDeclarations();
				const bool registered = std::any_of(declarations.begin(), declarations.end(),
					[&](const auto& decl) { return decl.LogicalPath == created; });
				const bool canGenerate = ScriptEngine::IsInitialized() && !Modules::GameModuleReload::IsUnloaded(context);
				const bool generated = canGenerate && ScriptEngine::GenerateLuaStubs();
				m_SelectedDisk = created;
				std::string status = GameplayDraft::Text("File created. ", "文件已创建。 ") + created +
					(registered ? GameplayDraft::Text(" · Registered", " · 已注册") : GameplayDraft::Text(" · Registration failed", " · 注册失败")) +
					(!canGenerate ? GameplayDraft::Text(" · Module unavailable, stubs skipped", " · 模块未加载，已跳过存根生成") :
						generated ? GameplayDraft::Text(" · Stubs generated", " · 存根已生成") : GameplayDraft::Text(" · Stub generation failed", " · 存根生成失败"));
				if (!registered && !diagnostics.empty()) status += " · " + diagnostics.front();
				SetStatus(status, !registered || (canGenerate && !generated));
				host.Notify(status);
				RefreshDiskScripts(true);
				host.OpenScriptEditor(created);
			}
			else
			{
				SetStatus(error.empty() ? Wui::Tr("panel.scripts.error.component", "create component failed") : error, true);
			}
		}

		if (placeToolbarButton("scripts.new_ai_action",
			Wui::Tr("panel.scripts.new_ai_action", "New AI Node"),
			m_HasProject,
			Wui::Tr("panel.scripts.new_ai_action.tooltip",
				"Create a Behavior Tree ScriptAction / ScriptCondition node under scripts/ai/actions/.")))
		{
			std::string created;
			std::string error;
			if (CreateUniqueScript(World::Paths::AssetRoot(), "scripts/ai/actions", "AiAction",
				BuildAiActionScriptSource, created, &error))
			{
				m_SelectedDisk = created;
				SetStatus(Wui::TrFormat("panel.scripts.created_ai_action",
					"Created AI action script: {path}", { { "path", created } }), false);
				RefreshDiskScripts(true);
				host.OpenScriptEditor(created);
			}
			else
			{
				SetStatus(error.empty() ? Wui::Tr("panel.scripts.error.ai", "create AI node failed") : error, true);
			}
		}

		if (placeToolbarButton("scripts.new_library",
			Wui::Tr("panel.scripts.new_library", "New Library"),
			m_HasProject,
			Wui::Tr("panel.scripts.new_library.tooltip",
				"Create a shared Luau library module under scripts/lib/ (imported via ecs:RequireLib).")))
		{
			std::string created;
			std::string error;
			if (CreateUniqueScript(World::Paths::AssetRoot(), "scripts/lib", "ScriptLib",
				[](const std::string&) { return BuildLibraryScriptSource(); }, created, &error))
			{
				m_SelectedDisk = created;
				SetStatus(Wui::TrFormat("panel.scripts.created_library",
					"Created shared library: {path}", { { "path", created } }), false);
				RefreshDiskScripts(true);
				host.OpenScriptEditor(created);
			}
			else
			{
				SetStatus(error.empty() ? Wui::Tr("panel.scripts.error.library", "create library failed") : error, true);
			}
		}
		y += 30.0f;

		const auto drawStatusLine = [&]()
		{
			contentHeight = y - origin + theme.Pad;
			Wui::EndScrollArea(ctx);
			const Wui::WuiRect statusRect { left, rect.Y + rect.H - 24.0f, width, 20.0f };
			const std::string status = m_Status.empty() ? Wui::Tr("panel.scripts.idle", "Idle") : m_Status;
			RegisterReadonlyNode(Wui::HashId("scripts.status"), "status", "scripts status", status, statusRect);
			Wui::LiteralLabel(ctx, statusRect, status, m_StatusIsError ? theme.Danger : theme.TextMuted, theme.FontSizeSmall);
		};

		if (!m_HasProject)
		{
			const Wui::WuiRect emptyRect { rect.X + 8.0f, y, std::max(0.0f, rect.W - 16.0f),
				std::max(72.0f, origin + viewport.H - y - theme.Pad) };
			(void)Wui::EmptyState(ctx, emptyRect, std::string(),
				Wui::Tr("panel.scripts.project_sources.no_project.title", "No project open"),
				Wui::Tr("panel.scripts.project_sources.no_project",
					"No project is open — open or create one in the launcher; its C++ sources show up here."),
				std::string(), 0, theme);
			y += emptyRect.H;
			drawStatusLine();
			return;
		}

		// ---- Current Level Script Status & Quick Bind Bar ----
		Ref<Scene> activeScene = host.GetActiveScene();
		const bool hasScene = activeScene != nullptr;
		const bool canEditLevel = hasScene && !host.IsReadOnlyMode();
		const auto stopFirst = GameplayDraft::Text("Stop Play or Simulate to change level bindings.", "请先停止播放或模拟，再修改关卡绑定。");
		const std::string boundLevelScript = hasScene ? activeScene->GetWorldSettings().LevelScript : std::string();
		{
			const Wui::WuiRect levelHeaderRect { rect.X + 8.0f, y, rect.W - 16.0f, 20.0f };
			Wui::SectionHeader(ctx, levelHeaderRect,
				Wui::Tr("panel.scripts.level_script.header", "Current Level Script"), theme.Accent, theme);
			y += 24.0f;

			const bool bound = hasScene && !boundLevelScript.empty();
			const std::string unbind = Wui::Tr("panel.scripts.level_script.unbind", "Unbind");
			const std::string open = Wui::Tr("panel.scripts.level_script.open", "Open");
			const std::string createBind = Wui::Tr("panel.scripts.level_script.create_bind", "New & Bind");
			const float gaps = bound ? 8.0f : 0.0f;
			const float desired = buttonWidth(createBind) + (bound ? buttonWidth(open) + buttonWidth(unbind) : 0.0f);
			const float scale = std::clamp((width - 8.0f - gaps) / desired, 0.0f, 1.0f);
			const bool stacked = width < desired + gaps + 144.0f;
			const Wui::WuiRect barRect { left, y, width, stacked ? 52.0f : 28.0f };
			Wui::PanelBackground(ctx, barRect, theme.PanelHeader, theme.Radius);
			float rightEdge = rightLimit - 4.0f;
			const float actionY = y + barRect.H - 24.0f;
			const float unbindW = buttonWidth(unbind) * scale;
			const float openW = buttonWidth(open) * scale;
			const float createBindW = buttonWidth(createBind) * scale;

			if (hasScene && !boundLevelScript.empty())
			{
				const Wui::WuiRect unbindRect { rightEdge - unbindW, actionY, unbindW, 20.0f };
				rightEdge -= (unbindW + 4.0f);
				if (Wui::ButtonEx(ctx, Wui::HashId("scripts.level_script.unbind"), unbindRect,
					unbind, theme, canEditLevel, false,
					!canEditLevel ? stopFirst : Wui::Tr("panel.scripts.level_script.unbind.tooltip",
						"Clear the current level's Level Script binding (does not delete the file).")))
				{
					activeScene->GetWorldSettings().LevelScript.clear();
					host.MarkDocumentDirty();
					SetStatus(Wui::Tr("panel.scripts.level_script.unbound_status",
						"Unbound Level Script from current scene (save scene to persist)."), false);
				}

				const Wui::WuiRect openRect { rightEdge - openW, actionY, openW, 20.0f };
				rightEdge -= (openW + 4.0f);
				if (Wui::ButtonEx(ctx, Wui::HashId("scripts.level_script.open"), openRect,
					open, theme, true, false,
					Wui::Tr("panel.scripts.level_script.open.tooltip",
						"Open the bound Level Script in the built-in script editor.")))
				{
					host.OpenScriptEditor(boundLevelScript);
					SetStatus(Wui::TrFormat("panel.scripts.level_script.opened",
						"Opened level script: {path}", { { "path", boundLevelScript } }), false);
				}
			}

			const Wui::WuiRect createBindRect {
				std::max(barRect.X + 4.0f, rightEdge - createBindW), actionY, createBindW, 20.0f };
			rightEdge = createBindRect.X - 8.0f;
			const bool canCreateBind = m_HasProject && canEditLevel;
			if (Wui::ButtonEx(ctx, Wui::HashId("scripts.level_script.create_bind"), createBindRect,
				createBind, theme,
				canCreateBind, boundLevelScript.empty(),
				host.IsReadOnlyMode() ? stopFirst : canCreateBind
					? Wui::Tr("panel.scripts.level_script.create_bind.tooltip",
						"Create a new level script under scripts/levels/ and bind it to the current scene's World Settings.")
					: Wui::Tr("panel.scripts.level_script.no_scene",
						"Open a .wlevel scene first to create and bind a Level Script.")))
			{
				std::string stem = "LevelScript";
				const std::string& scenePath = activeScene->GetScenePath();
				if (!scenePath.empty())
				{
					const std::filesystem::path sp(scenePath);
					stem = SanitizeScriptIdentifier(sp.stem().string(), "LevelScript");
				}
				std::string created;
				std::string error;
				if (CreateUniqueScript(World::Paths::AssetRoot(), "scripts/levels", stem,
					BuildLevelScriptSource, created, &error))
				{
					activeScene->GetWorldSettings().LevelScript = created;
					host.MarkDocumentDirty();
					m_SelectedDisk = created;
					RefreshDiskScripts(true);
					host.OpenScriptEditor(created);
					const auto message = GameplayDraft::Text("File created. Save the level to persist binding. ",
						"文件已创建，关卡绑定待保存。 ") + (boundLevelScript.empty() ? std::string() : boundLevelScript + " → ") + created;
					SetStatus(message, false);
					host.Notify(message);
				}
				else
				{
					SetStatus(error.empty() ? Wui::Tr("panel.scripts.error.level", "failed to create level script") : error, true);
				}
			}

			const float textAvailW = stacked ? barRect.W - 16.0f : std::max(0.0f, rightEdge - (barRect.X + 8.0f));
			const Wui::WuiRect valueRect { barRect.X + 8.0f, barRect.Y + 4.0f, textAvailW, 20.0f };
			const std::string displayLevelScript = !hasScene
				? Wui::Tr("panel.scripts.level_script.no_scene_short", "(No active scene)")
				: (boundLevelScript.empty()
					? Wui::Tr("panel.scripts.level_script.unbound", "(Unbound)")
					: boundLevelScript);
			RegisterReadonlyNode(Wui::HashId("scripts.level_script.value"), "text",
				Wui::Tr("panel.scripts.level_script.header", "Current Level Script"),
				boundLevelScript, valueRect);
			Wui::LiteralLabel(ctx, valueRect, displayLevelScript,
				boundLevelScript.empty() ? theme.TextMuted : theme.Accent, theme.FontSizeSmall);
			y += barRect.H + theme.PadSmall;
		}

		if (m_ProjectSources.empty() && m_DiskScripts.empty())
		{
			const Wui::WuiRect emptyRect { rect.X + 8.0f, y, std::max(0.0f, rect.W - 16.0f),
				std::max(72.0f, origin + viewport.H - y - theme.Pad) };
			(void)Wui::EmptyState(ctx, emptyRect, std::string(),
				Wui::Tr("panel.scripts.empty.title", "No scripts yet"),
				Wui::Tr("panel.scripts.empty.hint",
					"Use the toolbar above or File > New Lua ... to create System, Component, Level, AI Action, or Library scripts."),
				std::string(), 0, theme);
			y += emptyRect.H;
			drawStatusLine();
			return;
		}

		y += kSectionGap;
		const std::string projectHeader = Wui::TrFormat("panel.scripts.project_sources.header",
			"C++ Sources ({count})", { { "count", std::to_string(m_ProjectSources.size()) } });
		const Wui::WuiRect projectHeaderRect { rect.X + 8.0f, y, rect.W - 16.0f, 20.0f };
		bool projectOpen = !m_ProjectSourcesCollapsed;
		if (Wui::CollapsibleHeader(ctx, Wui::HashId("panel.scripts.project_sources.header"),
			projectHeaderRect, projectHeader, projectOpen, theme, std::string(), std::string(),
			Wui::Tr("panel.scripts.project_sources.fold_tooltip",
				"Collapse/expand this project's C++ sources; Open in VS always uses the external Visual Studio.")))
		{
			m_ProjectSourcesCollapsed = !projectOpen;
		}
		if (NowSeconds() < m_ProjectSourcesHighlightUntil)
			Wui::HighlightOutline(ctx, projectHeaderRect, theme.Accent, 3.0f, 2.0f);
		y += kDiskHeaderHeight;

		if (!m_ProjectSourcesCollapsed)
		{
			const std::filesystem::path projectRoot = World::Paths::ProjectDir();
			const std::string sourceRoot = projectRoot.empty()
				? std::string("<project>/src") : (projectRoot / "src").generic_u8string();
			const Wui::WuiRect entryRect { rect.X + 8.0f, y, rect.W - 16.0f, kProjectRowHeight + 4.0f };
			const std::string entryLabel = Wui::Tr("panel.scripts.project_sources.open_in_browser",
				"Open Project C++ in Content Browser");
			if (Wui::Button(ctx, Wui::HashId("scripts.project_sources.open_in_browser"), entryRect,
					entryLabel, theme))
			{
				if (!host.FocusContentBrowserProjectSources())
					SetStatus(Wui::Tr("panel.scripts.project_sources.open_in_browser.unavailable",
						"Open or create a project first — project C++ lives in <project>/src."), true);
				else
					SetStatus(Wui::Tr("panel.scripts.project_sources.open_in_browser.done",
						"Content Browser switched to Project C++: ") + sourceRoot, false);
			}
			y += kProjectRowHeight + 6.0f;
			if (m_ProjectSources.empty())
			{
				Wui::LiteralLabel(ctx, { left + 4.0f, y, width - 8.0f, kProjectRowHeight },
					Wui::Tr("panel.scripts.project_sources.empty",
						"No C++ sources yet — use File > New C++ ... or drop files into <project>/src/."),
					theme.TextMuted, theme.FontSizeSmall);
				y += kProjectRowHeight;
			}
			Wui::LiteralLabel(ctx, { left + 4.0f, y, width - 8.0f, 20.0f }, sourceRoot, theme.TextMuted, theme.FontSizeCaption);
			y += 20.0f;
		}

		y += kSectionGap;
		const std::string diskHeader = Wui::TrFormat("panel.scripts.disk_header",
			"Disk Scripts ({count})", { { "count", std::to_string(m_DiskScripts.size()) } });
		Wui::SectionHeader(ctx, { rect.X + 8.0f, y, rect.W - 16.0f, 20.0f }, diskHeader, theme.Accent, theme);
		y += kDiskHeaderHeight;

		const std::string openLabel = Wui::Tr("panel.scripts.open_in_engine", "Open in Editor");
		const std::string externalLabel = Wui::Tr("panel.scripts.external", "External");
		const std::string bindLabel = Wui::Tr("panel.scripts.level_script.bind", "Bind");
		const float totalButtonWidth = buttonWidth(bindLabel) + buttonWidth(openLabel) + buttonWidth(externalLabel);
		const bool stackRows = width < totalButtonWidth + 144.0f;
		const float diskRowHeight = stackRows ? 52.0f : 32.0f;
		const float listTop = y;
		for (std::size_t index = 0; index < m_DiskScripts.size(); ++index)
		{
			const float rowY = listTop + static_cast<float>(index) * diskRowHeight;
			if (rowY > viewport.Y + viewport.H) break;
			if (rowY + diskRowHeight < viewport.Y) continue;
			const DiskScript& script = m_DiskScripts[index];
			const Wui::WuiRect rowRect { left, rowY, width, diskRowHeight - 4.0f };
			const bool isLevelScriptFile = script.LogicalPath.rfind("scripts/levels/", 0) == 0;
			const bool isBoundLevel = !boundLevelScript.empty() && script.LogicalPath == boundLevelScript;
			const bool selected = script.LogicalPath == m_SelectedDisk || isBoundLevel;
			Wui::PanelBackground(ctx, rowRect, selected ? theme.ButtonHover : theme.PanelHeader);
			RegisterReadonlyNode(Wui::HashId(("scripts.disk." + std::to_string(index)).c_str()),
				"list-item", script.LogicalPath, script.DiskPath.string(), rowRect);

			const bool canBind = isLevelScriptFile && hasScene && !isBoundLevel;
			const float actionY = rowRect.Y + rowRect.H - 24.0f;
			const float desired = totalButtonWidth - (canBind ? 0.0f : buttonWidth(bindLabel));
			const float scale = std::clamp((width - (canBind ? 16.0f : 12.0f)) / desired, 0.0f, 1.0f);
			float labelRightLimit = rightLimit - 4.0f;
			const auto placeAction = [&](const std::string& label)
			{
				const float w = buttonWidth(label) * scale;
				const Wui::WuiRect bounds { labelRightLimit - w, actionY, w, 20.0f };
				labelRightLimit = bounds.X - 4.0f;
				return bounds;
			};
			const auto externalRect = placeAction(externalLabel);
			const auto openRect = placeAction(openLabel);
			if (canBind)
			{
				const auto bindRect = placeAction(bindLabel);
				if (Wui::ButtonEx(ctx, Wui::HashId(("scripts.bind_level." + std::to_string(index)).c_str()),
					bindRect, bindLabel, theme, canEditLevel, false,
					!canEditLevel ? stopFirst : !boundLevelScript.empty() ?
						GameplayDraft::Text("Replace binding: ", "替换绑定：") + boundLevelScript : Wui::Tr("panel.scripts.level_script.bind.tooltip",
						"Bind this script as the current scene's Level Script.")))
				{
					activeScene->GetWorldSettings().LevelScript = script.LogicalPath;
					host.MarkDocumentDirty();
					m_SelectedDisk = script.LogicalPath;
					SetStatus(GameplayDraft::Text("Save level to persist binding. ", "关卡绑定待保存。 ") +
						(boundLevelScript.empty() ? std::string() : boundLevelScript + " → ") + script.LogicalPath, false);
				}
			}

			std::string rowLabel = script.LogicalPath;
			if (isBoundLevel)
				rowLabel += " " + Wui::Tr("panel.scripts.level_script.active_tag", "[Level]");
			const float labelW = stackRows ? width - 16.0f : labelRightLimit - left - 8.0f;
			Wui::LiteralLabel(ctx, { left + 8.0f, rowY + 4.0f, labelW, 20.0f },
				rowLabel, selected ? theme.Accent : theme.Text, theme.FontSizeSmall);

			if (Wui::Button(ctx, Wui::HashId(("scripts.open." + std::to_string(index)).c_str()),
				openRect, openLabel, theme))
			{
				m_SelectedDisk = script.LogicalPath;
				host.OpenScriptEditor(script.LogicalPath);
				SetStatus(Wui::Tr("panel.scripts.opened", "open in editor: ") + script.LogicalPath, false);
			}
			if (Wui::Button(ctx, Wui::HashId(("scripts.external." + std::to_string(index)).c_str()),
				externalRect, externalLabel, theme))
			{
				std::string message;
				const bool ok = host.ScriptsOpenExternal(script.LogicalPath, &message);
				if (!ok)
				{
					host.SelectContentAsset(script.LogicalPath, "locate");
					host.Notify(message + " · " + script.LogicalPath);
				}
				SetStatus(Wui::Tr("panel.scripts.external_status", "External: ") + (message.empty()
					? (ok ? Wui::Tr("panel.scripts.ok", "OK") : Wui::Tr("panel.scripts.failed", "Failed")) : message), !ok);
			}
		}
		y = listTop + static_cast<float>(m_DiskScripts.size()) * diskRowHeight;

		drawStatusLine();
	}
}
