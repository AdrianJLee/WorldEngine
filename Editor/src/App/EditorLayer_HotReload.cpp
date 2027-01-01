#include "EditorLayer_Internal.h"
#include "WUI/Common/ImportedSourceRemoval.h"
#include "WUI/Panels/PrefabPanel.h"
#include "World/WUI/Widgets/WuiModal.h"
#include "World/WUI/Widgets/WuiChrome.h"
#include "World/Utils/PlatformUtils.h"
#include "World/Asset/AssetCatalog.h"
#include "World/Renderer/HostPresentation.h"
#include "World/Script/Runtime/ScriptComponentRegistry.h"
#include "World/Script/Runtime/ScriptEngine.h"
#include "World/Script/Runtime/ScriptingSettings.h"
#include <map>
#include <array>
#include <fstream>
#include <sstream>

namespace World
{

using namespace EditorLayerDetail;


bool EditorLayer::ScriptsReloadInstance(entt::entity handle, std::string* message){
		(void)handle;
		if (message)
			*message = "scene script instance reload is deprecated in pure ECS";
		return false;
	}


bool EditorLayer::ScriptsOpenExternal(const std::string& logicalPath, std::string* message){
		auto report = [message](const std::string& text)
		{
			if (message)
				*message = text;
		};
		std::filesystem::path diskPath;
		std::string resolveError;
		if (!ResolveScriptDiskPath(logicalPath, diskPath, &resolveError))
		{
			report(resolveError.empty() ? ("cannot resolve script path: " + logicalPath) : resolveError);
			return false;
		}
		WLD_CORE_INFO("[scripts-panel] open external: {0} (logical '{1}')", diskPath.string(), logicalPath);
		const HINSTANCE result = ShellExecuteW(nullptr, L"open", diskPath.wstring().c_str(),
			nullptr, nullptr, SW_SHOWNORMAL);
		if (reinterpret_cast<INT_PTR>(result) <= 32)
		{
			report("ShellExecuteW failed (code "
				+ std::to_string(static_cast<long long>(reinterpret_cast<INT_PTR>(result)))
				+ ") for " + diskPath.string());
			return false;
		}
		report("opened " + diskPath.string());
		return true;
	}

namespace EditorLayerDetail
{
const std::filesystem::path& VisualStudioDevenvPath(){
			static bool resolved = false;
			static std::filesystem::path cached;
			if (resolved)
				return cached;
			resolved = true;

			const char* programFiles = std::getenv("ProgramFiles(x86)");
			if (programFiles == nullptr || programFiles[0] == '\0')
				programFiles = std::getenv("ProgramFiles");
			if (programFiles == nullptr || programFiles[0] == '\0')
			{
				WLD_CORE_WARN("[vsopen] neither ProgramFiles(x86) nor ProgramFiles is set; cannot locate vswhere");
				return cached;
			}
			const std::filesystem::path vswhere = std::filesystem::path(programFiles)
				/ "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
			std::error_code fileError;
			if (!std::filesystem::is_regular_file(vswhere, fileError))
			{
				WLD_CORE_WARN("[vsopen] vswhere.exe not found: {0}", vswhere.string());
				return cached;
			}

			SECURITY_ATTRIBUTES attributes {};
			attributes.nLength = sizeof(SECURITY_ATTRIBUTES);
			attributes.bInheritHandle = TRUE;
			HANDLE readPipe = nullptr;
			HANDLE writePipe = nullptr;
			if (!CreatePipe(&readPipe, &writePipe, &attributes, 0))
			{
				WLD_CORE_WARN("[vsopen] CreatePipe failed ({0}); cannot run vswhere", GetLastError());
				return cached;
			}
			SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

			STARTUPINFOW startup {};
			startup.cb = sizeof(STARTUPINFOW);
			startup.dwFlags = STARTF_USESTDHANDLES;
			startup.hStdOutput = writePipe;
			startup.hStdError = writePipe;
			PROCESS_INFORMATION process {};
			std::wstring commandLine = L"\"" + vswhere.wstring() + L"\" -latest -property productPath";
			std::vector<wchar_t> commandBuffer(commandLine.begin(), commandLine.end());
			commandBuffer.push_back(L'\0');
			const BOOL spawned = CreateProcessW(vswhere.wstring().c_str(), commandBuffer.data(),
				nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
			CloseHandle(writePipe);

			std::string output;
			if (spawned)
			{
				char buffer[512];
				DWORD read = 0;
				while (ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) && read > 0)
					output.append(buffer, read);
				WaitForSingleObject(process.hProcess, 20000);
				CloseHandle(process.hThread);
				CloseHandle(process.hProcess);
			}
			else
			{
				WLD_CORE_WARN("[vsopen] vswhere failed to start ({0})", GetLastError());
			}
			CloseHandle(readPipe);

			while (!output.empty() && (output.back() == '\n' || output.back() == '\r'
				|| output.back() == ' ' || output.back() == '\t'))
				output.pop_back();
			const std::size_t first = output.find_first_not_of(" \t\r\n");
			if (first == std::string::npos)
			{
				WLD_CORE_WARN("[vsopen] vswhere reported no productPath (is a Visual Studio C++ installation present?)");
				return cached;
			}
			output.erase(0, first);
			const std::filesystem::path devenv(output);
			if (std::filesystem::is_regular_file(devenv, fileError))
				cached = devenv;
			else
				WLD_CORE_WARN("[vsopen] vswhere reported a productPath that is not a file: {0}", output);
			return cached;
		}

}

bool EditorLayer::OpenInVisualStudio(const std::filesystem::path& absPath, std::string* message){
		auto report = [message](const std::string& text)
		{
			if (message)
				*message = text;
		};
		std::error_code fileError;
		if (absPath.empty() || !std::filesystem::is_regular_file(absPath, fileError))
		{
			WLD_CORE_WARN("[vsopen] file={0} devenv= mode=none (file not found)", absPath.string());
			report("file not found: " + absPath.string());
			return false;
		}

		{
			const std::vector<Editor::RunningVisualStudio> instances = Editor::EnumerateRunningVisualStudio();
			if (!instances.empty())
			{
				std::string roots;
				for (const Editor::RunningVisualStudio& instance : instances)
				{
					if (!roots.empty())
						roots += ", ";
					roots += std::filesystem::path(instance.Root).u8string();
				}
				WLD_CORE_INFO("[vsopen] running Visual Studio instances={0} roots=[{1}]",
					instances.size(), roots);
			}
			Editor::RunningVisualStudio matched;
			if (Editor::FindRunningVisualStudioFor(instances, absPath, &matched))
			{
				const std::string rootText = std::filesystem::path(matched.Root).u8string();
				const char* dryRunEnv = std::getenv("WLD_VS_DRYRUN");
				const bool dryRun = dryRunEnv != nullptr && dryRunEnv[0] != '\0'
					&& std::strcmp(dryRunEnv, "0") != 0;
				if (dryRun)
				{
					WLD_CORE_INFO("[vsopen] file={0} devenv= mode=dte-match instance-root={1}",
						absPath.generic_string(), rootText);
					report("dry-run: would open " + absPath.string()
						+ " in the running Visual Studio instance at " + rootText);
					return true;
				}
				std::string openError;
				if (Editor::OpenFileInRunningVisualStudio(matched, absPath, &openError))
				{
					WLD_CORE_INFO("[vsopen] file={0} devenv= mode=dte instance-root={1} pid={2}",
						absPath.generic_string(), rootText, matched.Pid);
					report("opened in the running Visual Studio instance: " + absPath.string());
					return true;
				}
				WLD_CORE_WARN("[vsopen] running instance open failed ({0}); falling back to launch",
					openError);
			}
		}

		const std::filesystem::path devenv = VisualStudioDevenvPath();
		std::filesystem::path target = absPath;
		std::string mode = "file";
		const std::filesystem::path projectRoot = World::Paths::ProjectDir();
		const bool hasManifest = !projectRoot.empty()
			&& std::filesystem::is_regular_file(projectRoot / "project.we.yaml", fileError);
		const std::string projectRelative = projectRoot.empty()
			? std::string() : absPath.lexically_relative(projectRoot).generic_string();
		const bool insideProject = hasManifest && !projectRelative.empty()
			&& projectRelative.compare(0, 2, "..") != 0;
		const std::filesystem::path projectCMake = projectRoot / "CMakeLists.txt";
		if (insideProject && std::filesystem::is_regular_file(projectCMake, fileError))
		{
			target = projectCMake;
			mode = "cmake";
		}
		else
		{
			const std::filesystem::path engineRoot = std::filesystem::path(WLD_REPO_ROOT) / "Engine";
			const std::string engineRelative = absPath.lexically_relative(engineRoot).generic_string();
			const std::filesystem::path solution =
				std::filesystem::path(WLD_REPO_ROOT) / WLD_OUTPUT_DIR / "World.slnx";
			if (!engineRelative.empty() && engineRelative.compare(0, 2, "..") != 0
				&& std::filesystem::is_regular_file(solution, fileError))
			{
				target = solution;
				mode = "solution";
			}
		}

		if (devenv.empty())
		{
			WLD_CORE_WARN("[vsopen] file={0} devenv= mode=none (Visual Studio not found via vswhere)",
				absPath.generic_string());
			report(Wui::Tr("notice.vsopen.no_devenv",
				"Visual Studio (devenv.exe) was not found via vswhere — install Visual Studio with the "
				"C++ workload, then try again."));
			return false;
		}
		WLD_CORE_INFO("[vsopen] file={0} devenv={1} mode={2}", absPath.generic_string(),
			devenv.generic_string(), mode);

		const char* dryRun = std::getenv("WLD_VS_DRYRUN");
		if (dryRun != nullptr && dryRun[0] != '\0' && std::strcmp(dryRun, "0") != 0)
		{
			WLD_CORE_INFO("[vsopen] dry-run: not launching Visual Studio");
			report("dry-run: would open " + target.string() + " in " + devenv.string());
			return true;
		}

		std::wstring commandLine = L"\"" + devenv.wstring() + L"\" \"" + target.wstring() + L"\"";
		std::vector<wchar_t> commandBuffer(commandLine.begin(), commandLine.end());
		commandBuffer.push_back(L'\0');
		STARTUPINFOW startup {};
		startup.cb = sizeof(STARTUPINFOW);
		PROCESS_INFORMATION process {};
		const std::wstring workingDirectory = target.parent_path().wstring();
		const BOOL spawned = CreateProcessW(devenv.wstring().c_str(), commandBuffer.data(),
			nullptr, nullptr, FALSE, 0, nullptr, workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
			&startup, &process);
		if (spawned)
		{
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
			report("opened in Visual Studio: " + target.string());
			return true;
		}

		const unsigned long lastError = GetLastError();
		WLD_CORE_WARN("[vsopen] CreateProcessW failed ({0}); falling back to ShellExecuteW", lastError);
		WLD_CORE_INFO("[vsopen] file={0} devenv={1} mode=shell", absPath.generic_string(),
			devenv.generic_string());
		const std::wstring parameters = L"\"" + target.wstring() + L"\"";
		const HINSTANCE shellResult = ShellExecuteW(nullptr, L"open", devenv.wstring().c_str(),
			parameters.c_str(), nullptr, SW_SHOWNORMAL);
		if (reinterpret_cast<INT_PTR>(shellResult) <= 32)
		{
			report("CreateProcessW failed (" + std::to_string(lastError) + ") and ShellExecuteW failed (code "
				+ std::to_string(static_cast<long long>(reinterpret_cast<INT_PTR>(shellResult)))
				+ ") for " + target.string());
			return false;
		}
		report("opened in Visual Studio (shell): " + target.string());
		return true;
	}


bool EditorLayer::ScriptsCreateFromTemplate(std::string& outLogicalPath, std::string* message){
		auto report = [message](const std::string& text)
		{
			if (message)
				*message = text;
		};
		const std::filesystem::path contentRoot = World::Paths::AssetRoot();
		if (contentRoot.empty())
		{
			report("no content root is mounted");
			return false;
		}
		const std::filesystem::path systemsDir = contentRoot / "scripts" / "systems";
		std::error_code dirError;
		if (!std::filesystem::is_directory(systemsDir, dirError))
			std::filesystem::create_directories(systemsDir, dirError);
		if (dirError)
		{
			report("could not create scripts/systems directory: " + dirError.message());
			return false;
		}

		const std::filesystem::path templatePath = contentRoot / "scripts" / "templates" / "WorldScript.lua";
		std::string customTemplate;
		std::error_code templateError;
		if (std::filesystem::is_regular_file(templatePath, templateError))
		{
			std::ifstream in(templatePath, std::ios::binary);
			if (in.is_open())
			{
				std::ostringstream ss;
				ss << in.rdbuf();
				const std::string candidate = ss.str();
				if (candidate.find(".Location.x =") == std::string::npos
					&& candidate.find(".Location.y =") == std::string::npos
					&& candidate.find(".Location.z =") == std::string::npos)
				{
					customTemplate = candidate;
				}
			}
		}

		for (int index = 1; index <= 10000; ++index)
		{
			const std::string baseName = "script_" + std::to_string(index);
			const std::string logicalPath = "scripts/systems/" + baseName + ".luau";
			const std::filesystem::path target = contentRoot / std::filesystem::path(logicalPath);
			std::error_code existsError;
			if (std::filesystem::exists(target, existsError))
				continue;

			std::string source = customTemplate;
			if (source.empty())
			{
				source += "--!strict\n";
				source += "-- Global ECS system script (scripts/systems/).\n";
				source += "-- Auto-loaded on Play / Simulate; supports zero-leak hot reload.\n";
				source += "-- Type stubs: assets/scripts/intermediate/WorldEngineAPI.luau\n\n";
				source += "local query = ecs:Query({ Comp.Transform, Comp.Velocity })\n\n";
				source += "ecs:AddSystem(\"" + baseName + "\", function(dt: number)\n";
				source += "    query:Each(function(entity: Entity, transform: any, velocity: any)\n";
				source += "        transform.Location = transform.Location + velocity.Linear * dt\n";
				source += "    end)\n";
				source += "end, Phase.Update)\n";
			}

			const std::filesystem::path tempPath = target.parent_path() / (target.filename().string() + ".tmp-write");
			std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
			{
				report("create failed for " + target.string());
				return false;
			}
			out << source;
			out.close();
			std::error_code renameError;
			std::filesystem::rename(tempPath, target, renameError);
			if (!renameError)
			{
				outLogicalPath = logicalPath;
				report("created " + logicalPath + " (auto-loaded under scripts/systems/)");
				WLD_CORE_INFO("[scripts-panel] created system script '{0}'", logicalPath);
				return true;
			}
			std::error_code cleanupError;
			std::filesystem::remove(tempPath, cleanupError);
			report("create failed for " + target.string() + ": " + renameError.message());
			return false;
		}
		report("could not find a free scripts/systems/script_<n>.luau name under " + contentRoot.string());
		return false;
	}


void EditorLayer::PollScriptHotReload(float deltaSeconds){
		if (m_SceneState != SceneState::Edit)
			return;
		const auto& scripting = ScriptingSettings::Get();
		if (!scripting.HotReloadEnabled)
			return;

		struct ComponentDirWatcherState
		{
			std::filesystem::path LastAssetRoot;
			bool HasBaseline = false;
			double AccumSeconds = 0.0;
			std::map<std::string, std::pair<std::int64_t, std::uintmax_t>> Files;
		};
		static ComponentDirWatcherState s_Watch;

		const double pollIntervalSeconds = static_cast<double>(scripting.HotReloadPollIntervalMs) / 1000.0;
		s_Watch.AccumSeconds += static_cast<double>(deltaSeconds);
		if (s_Watch.HasBaseline && s_Watch.AccumSeconds < pollIntervalSeconds)
			return;
		s_Watch.AccumSeconds = 0.0;

		const std::filesystem::path assetRoot = World::Paths::AssetRoot();
		if (assetRoot.empty())
			return;

		const bool rootChanged = s_Watch.HasBaseline && (assetRoot != s_Watch.LastAssetRoot);
		const std::filesystem::path componentsDir = assetRoot / "scripts" / "components";
		std::map<std::string, std::pair<std::int64_t, std::uintmax_t>> current;

		std::error_code dirError;
		if (std::filesystem::is_directory(componentsDir, dirError) && !dirError)
		{
			const std::filesystem::directory_options options =
				std::filesystem::directory_options::skip_permission_denied;
			for (std::filesystem::recursive_directory_iterator it(componentsDir, options, dirError), end;
				it != end; it.increment(dirError))
			{
				if (dirError)
				{
					dirError.clear();
					continue;
				}
				const std::filesystem::directory_entry& entry = *it;
				std::error_code entryError;
				if (entry.is_directory(entryError) && !entryError)
				{
					const std::string dirName = entry.path().filename().string();
					if (dirName == "intermediate" || (!dirName.empty() && dirName.front() == '.'))
						it.disable_recursion_pending();
					continue;
				}
				if (!entry.is_regular_file(entryError) || entryError)
					continue;
				std::string ext = entry.path().extension().string();
				std::transform(ext.begin(), ext.end(), ext.begin(),
					[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
				if (ext != ".luau" && ext != ".lua")
					continue;

				std::error_code statError;
				const auto writeTime = entry.last_write_time(statError);
				const std::int64_t ticks = statError ? 0 : static_cast<std::int64_t>(writeTime.time_since_epoch().count());
				statError.clear();
				const std::uintmax_t fileSize = entry.file_size(statError);
				const std::string rel = entry.path().lexically_relative(componentsDir).generic_string();
				current.emplace(rel, std::make_pair(ticks, statError ? 0 : fileSize));
			}
		}

		if (!s_Watch.HasBaseline)
		{
			s_Watch.HasBaseline = true;
			s_Watch.LastAssetRoot = assetRoot;
			s_Watch.Files = std::move(current);
			return;
		}

		if (!rootChanged && current == s_Watch.Files)
			return;

		s_Watch.LastAssetRoot = assetRoot;
		s_Watch.Files = std::move(current);

		std::vector<std::string> diagnostics;
		const std::size_t synced = ScriptComponentRegistry::SyncProjectComponents(
			Application::Get().GetContext(), &diagnostics);
		WLD_CORE_INFO("[script-components] hot-synced {0} declarative component(s) ({1} diagnostic(s))",
			synced, diagnostics.size());
		for (const std::string& diag : diagnostics)
			WLD_CORE_WARN("[script-components] {0}", diag);

		if (ScriptEngine::IsInitialized() && IsCppModuleLoaded())
		{
			if (!ScriptEngine::GenerateLuaStubs())
				WLD_CORE_ERROR("[script-components] Lua API stub regeneration failed after component sync.");
		}
	}


std::string EditorLayer::CurrentDocumentLogicalPath() const{
		if (!m_Document.HasPath())
			return {};
		const auto& document = m_Document.GetPath();
		const auto& root = World::Paths::AssetRoot();
		// The level panel and the file watcher ask for the same canonical path.
		// Keep symlink resolution, but do it at most once per watch interval.
		// A new document or project always takes effect immediately.
		const auto now = std::chrono::steady_clock::now();
		auto& cache = m_LogicalPathCache;
		if (now >= cache.NextCheck || cache.Document != document || cache.AssetRoot != root)
		{
			std::error_code ec;
			const auto relative = document.is_absolute() ? std::filesystem::relative(document, root, ec) : document;
			cache.Document = document;
			cache.AssetRoot = root;
			cache.Logical.clear();
			if (!ec && !relative.empty() && !relative.is_absolute() && *relative.begin() != "..")
				cache.Logical = relative.generic_string();
			cache.NextCheck = now + std::chrono::milliseconds(500);
		}
		return cache.Logical;
	}


void EditorLayer::RebaselineExternalSceneWatch(){
		m_LogicalPathCache.NextCheck = {};
		const std::string logical = CurrentDocumentLogicalPath();
		m_SceneWatch.Clear();
		m_WatchedSceneLogicalPath.clear();
		m_ExternalSceneChanged = false;
		if (logical.empty())
			return;
		m_SceneWatch.Watch(logical);
		m_WatchedSceneLogicalPath = logical;
	}


void EditorLayer::ReopenExternalScene(){
		if (!m_Document.HasPath() || m_SceneState != SceneState::Edit || IsLoadingScene()) return;
		m_ExternalSceneChanged = true;
		auto resume = std::move(m_Conflict.Resume);
		m_Conflict = {};
		m_Conflict.Resume = std::move(resume);
		m_Conflict.Open = true;
		m_Conflict.Path = m_Document.GetPath();
		m_Conflict.Version = m_Document.DiskVersion();
		m_Conflict.Revision = m_Document.Revision();
		try
		{
			auto disk = std::make_unique<EditorDocument>(m_Document.GetScene()->GetContext());
			if (!disk->LoadFromFile(m_Conflict.Path))
			{
				m_Conflict.Status = disk->GetLastError();
				return;
			}
			m_Conflict.Rows = m_Document.Compare(*disk);
			m_Conflict.Disk = std::move(disk);
		}
		catch (const std::exception& exception) { m_Conflict.Status = exception.what(); }
	}


bool EditorLayer::DrawExternalConflict(Wui::WuiContext& ctx, const Wui::WuiTheme& theme){
		using Decision = ExternalConflict::Decision;
		const auto id = Wui::HashId("scene.external.compare");
		auto& conflict = m_Conflict;
		if (!conflict.Open || conflict.Path != m_Document.GetPath() || m_SceneState != SceneState::Edit)
		{
			if (ctx.Modal() == id) ctx.ClearModal();
			if (conflict.Open) conflict = {};
			return false;
		}
		ctx.SetModal(id);
		const bool zh = Wui::GetLanguage().rfind("zh", 0) == 0;
		const bool compare = conflict.Confirm == Decision::Compare;
		const bool overwrite = conflict.Confirm == Decision::Overwrite;
		const auto viewport = ctx.ViewportSize();
		Wui::ModalFrameDesc desc;
		desc.Id = id;
		desc.Title = zh ? "比较本地与磁盘版本" : "Compare local and disk versions";
		desc.Size = { std::clamp(viewport.x - 32.0f, 304.0f, 768.0f),
			std::clamp(viewport.y - 32.0f, 240.0f, 512.0f) };
		Wui::WuiRect frame;
		bool escape = false;
		if (!Wui::BeginModalFrame(ctx, desc, &frame, &escape, theme)) return true;
		auto text = [&](const std::string& key, Wui::WuiRect rect, std::string value, const Wui::WuiColor& color)
		{
			auto& access = Wui::WuiAccessibility::Get();
			Wui::WuiAccessNode node;
			node.Id = Wui::HashId(key.c_str());
			node.Window = access.CurrentWindow();
			node.Panel = access.CurrentPanel();
			node.Kind = "text";
			node.Label = node.Value = value;
			node.Rect = rect;
			node.Interactive = false;
			access.Register(node);
			std::replace(value.begin(), value.end(), '\n', ' ');
			Wui::LiteralLabel(ctx, rect, value, color, theme.FontSizeBody);
		};
		const float x = frame.X + 16, width = frame.W - 32;
		const float half = (width - 16) * 0.5f;
		text("scene.external.path", { x, frame.Y + 40, width, 20 }, conflict.Path.generic_u8string(), theme.TextBright);
		const std::string local = (zh ? "本地修改 " : "Local revision ") + std::to_string(conflict.Revision)
			+ (zh ? " · 基于 " : " · base ") + m_Document.BaselineVersion();
		text("scene.external.local", { x, frame.Y + 64, half, 20 }, local, theme.Accent);
		text("scene.external.disk", { x + half + 8, frame.Y + 64, half, 20 },
			(zh ? "磁盘版本 " : "Disk version ") + conflict.Version, theme.Warning);
		const Wui::WuiRect list { x, frame.Y + 88, width, std::max(20.0f, frame.H - 176) };
		constexpr float rowHeight = 48;
		Wui::BeginScrollArea(ctx, list, std::max(list.H, rowHeight * static_cast<float>(conflict.Rows.size())),
			conflict.Scroll, theme);
		if (conflict.Rows.empty())
			text("scene.external.empty", { x, list.Y, width - 12, 20 }, conflict.Disk
				? (zh ? "已载入的实体和设置没有字段差异。" : "No field differences in loaded entities or settings.")
				: (zh ? "无法读取磁盘版本，仍可另存本地副本。" : "Disk version unavailable. You can still save a local copy."), theme.TextMuted);
		for (size_t i = 0; i < conflict.Rows.size(); ++i)
		{
			const float y = list.Y + static_cast<float>(i) * rowHeight - conflict.Scroll;
			if (y + rowHeight < list.Y) continue;
			if (y >= list.Y + list.H) break;
			const auto& row = conflict.Rows[i];
			const auto key = "scene.external.field." + std::to_string(i);
			text(key, { x, y, width - 12, 20 }, row.Field, theme.TextMuted);
			text(key + ".local", { x, y + 20, half, 20 }, row.Local, theme.TextBright);
			text(key + ".disk", { x + half + 8, y + 20, half - 8, 20 }, row.Disk, theme.Text);
		}
		Wui::EndScrollArea(ctx);
		std::string status = conflict.Status;
		if (!compare) status = overwrite
			? (zh ? "确认用本地内容覆盖磁盘版本？磁盘上的外部修改会丢失。" : "Replace the disk version? Its external edits will be lost.")
			: (zh ? "确认载入磁盘版本？未另存的本地修改、未完成输入与撤销记录将丢失。" : "Load disk version? Unsaved local edits, unfinished input and history will be lost.");
		else if (status.empty()) status = std::to_string(conflict.Rows.size())
			+ (zh ? " 处差异。另存副本可保留两份版本。" : " differences. Save a copy to keep both versions.");
		text("scene.external.status", { x, frame.Y + frame.H - 80, width, 24 }, status, compare ? theme.Text : theme.Warning);
		const Wui::ModalButtonDesc choices[] {
			{ zh ? "取消" : "Cancel", Wui::HashId("scene.external.cancel"), true },
			{ zh ? "另存本地副本" : "Save copy", Wui::HashId("scene.external.copy"), true },
			{ zh ? "载入磁盘版" : "Load disk", Wui::HashId("scene.external.load"), !!conflict.Disk },
			{ zh ? "覆盖磁盘版" : "Overwrite", Wui::HashId("scene.external.overwrite"),
				!!conflict.Disk || conflict.Version == "missing" }
		};
		const Wui::ModalButtonDesc confirm[] {
			{ zh ? "返回比较" : "Back", Wui::HashId("scene.external.back"), true },
			{ overwrite ? (zh ? "确认覆盖" : "Confirm overwrite") : (zh ? "确认载入" : "Confirm load"),
				Wui::HashId("scene.external.confirm"), true }
		};
		const int clicked = compare ? Wui::ModalButtons(ctx, frame, choices, 4, theme)
			: Wui::ModalButtons(ctx, frame, confirm, 2, theme);
		Wui::EndModalFrame(ctx);
		if (escape || clicked == 0)
		{
			if (!compare) conflict.Confirm = Decision::Compare;
			else { conflict = {}; ctx.ClearModal(); }
			return true;
		}
		if (clicked < 0) return true;
		if (compare && clicked == 1)
		{
			const auto suggestion = conflict.Path.parent_path() /
				std::filesystem::u8path(conflict.Path.stem().u8string() + "-local" + conflict.Path.extension().u8string());
			const auto selected = FileDialogs::SaveFile(IsEditingPrefab()
				? "Prefab (*.wprefab)\0*.wprefab\0" : "Level (*.wlevel)\0*.wlevel\0",
				suggestion.u8string(), IsEditingPrefab() ? "wprefab" : "wlevel");
			if (selected.empty()) return true;
			if (m_Document.SaveLocalCopy(std::filesystem::u8path(selected), conflict.Status))
				conflict.Status = (zh ? "已另存本地副本 " : "Saved local copy ") + selected;
			return true;
		}
		if (compare)
		{
			conflict.Confirm = clicked == 2 ? Decision::Load : Decision::Overwrite;
			return true;
		}
		if (conflict.Revision != m_Document.Revision() || conflict.Version != m_Document.DiskVersion()
			|| (conflict.Disk && conflict.Disk->DiskChanged()))
		{
			ReopenExternalScene();
			conflict.Status = zh ? "比较期间内容已变化，请重新核对。" : "Content changed during review. Compare the refreshed versions.";
			return true;
		}
		const auto fieldKey = EditorShell::SceneEditKey(m_Document.GetScene().get());
		auto* prefab = IsEditingPrefab() ? m_Shell.PrefabPanelById("prefab:" + m_PrefabEditLogical) : nullptr;
		conflict.Confirm = Decision::Compare;
		if (overwrite)
		{
			if (!m_Document.AcceptDiskVersion(conflict.Version))
			{
				conflict.Status = m_Document.GetLastError();
				return true;
			}
			if (IsEditingPrefab())
			{
				if (!prefab || !prefab->SaveToDisk(&conflict.Status)) return true;
			}
			else if (!m_Document.SaveTo(conflict.Path))
			{
				conflict.Status = m_Document.GetLastError();
				return true;
			}
		}
		else
		{
			if (!conflict.Disk) return true;
			if (IsEditingPrefab())
			{
				if (!prefab || !prefab->AdoptDiskVersion(*conflict.Disk))
				{
					conflict.Status = zh ? "预制体无法载入，原稿已保留。" : "Cannot load this prefab. Kept the original draft.";
					return true;
				}
			}
			else
			{
				CaptureSceneReopenSnapshot();
				m_CommandHistory.Clear();
				m_Document = std::move(*conflict.Disk);
				m_Document.GetScene()->SetScenePath(conflict.Path.string());
				m_SelectedEntity = {};
			}
			m_Shell.DiscardPendingFields(fieldKey);
			UpdateSceneContext(m_Document.GetScene());
			if (!IsEditingPrefab()) RestoreSceneReopenSnapshot();
		}
		RebaselineExternalSceneWatch();
		auto resume = std::move(conflict.Resume);
		conflict = {};
		ctx.ClearModal();
		if (resume) resume();
		return true;
	}


	//
bool EditorLayer::SceneAutoReloadEnabled() const{
		if (const char* switchValue = std::getenv("WLD_SCENE_AUTORELOAD"))
			return std::string(switchValue) != "0";
		return Editor::EditorPreferences::Get().Data().SceneAutoReload;
	}


void EditorLayer::MaybeAutoReloadExternalScene(){
		if (!m_ExternalSceneChanged || !m_Document.HasPath())
			return;
		const std::string logical = CurrentDocumentLogicalPath();
		if (!SceneAutoReloadEnabled())
			return;
		if (m_SceneState != SceneState::Edit)
		{
			WLD_CORE_INFO("[asset-hot-reload] scene auto reload skipped '{0}' (play/simulate in progress)",
				logical);
			return;
		}
		if (m_Document.IsDirty())
		{
			WLD_CORE_INFO("[asset-hot-reload] scene auto reload skipped '{0}' "
				"(unsaved edits; the reopen prompt is kept)", logical);
			return;
		}
		const std::filesystem::path target = m_Document.GetPath();
		CaptureSceneReopenSnapshot();
		WLD_CORE_INFO("[asset-hot-reload] scene auto reopening '{0}' (document clean, edit mode)", logical);
		RequestAction([this, target]() { DoOpenScene(target); });
	}


void EditorLayer::CaptureSceneReopenSnapshot(){
		m_PendingSceneReopen = SceneReopenSnapshot {};
		m_PendingSceneReopen.Pending = true;
		const Scene* scene = m_ActiveScene.get();
		if (scene && m_SelectedEntity.IsValid() && m_SelectedEntity.GetScene() == scene
			&& m_SelectedEntity.HasComponent<UUIDComponent>())
		{
			m_PendingSceneReopen.HasSelection = true;
			m_PendingSceneReopen.SelectionUUID = m_SelectedEntity.GetComponent<UUIDComponent>().ID;
		}
		m_PendingSceneReopen.Viewport3D = m_Viewport3D;
		m_PendingSceneReopen.CameraTarget = m_EditorCamera3D.GetTarget();
		m_PendingSceneReopen.CameraDistance = m_EditorCamera3D.GetDistance();
		m_PendingSceneReopen.CameraYaw = m_EditorCamera3D.GetYaw();
		m_PendingSceneReopen.CameraPitch = m_EditorCamera3D.GetPitch();
		m_PendingSceneReopen.Camera2DDistance = m_EditorCamera.GetDistance();
		const glm::vec3& target = m_PendingSceneReopen.CameraTarget;
		WLD_CORE_INFO("[asset-hot-reload] scene reopen snapshot: selection={0} viewport3d={1} "
			"target=({2:.2f},{3:.2f},{4:.2f}) distance={5:.2f} yaw={6:.1f} pitch={7:.1f}",
			m_PendingSceneReopen.HasSelection ? "uuid" : "none", m_PendingSceneReopen.Viewport3D ? 1 : 0,
			target.x, target.y, target.z, m_PendingSceneReopen.CameraDistance,
			m_PendingSceneReopen.CameraYaw, m_PendingSceneReopen.CameraPitch);
	}


void EditorLayer::RestoreSceneReopenSnapshot(){
		if (!m_PendingSceneReopen.Pending)
			return;
		const SceneReopenSnapshot snapshot = m_PendingSceneReopen;
		m_PendingSceneReopen = SceneReopenSnapshot {};
		const Scene* scene = m_ActiveScene.get();
		Entity restored;
		if (snapshot.HasSelection && scene)
		{
			const entt::registry& registry = scene->GetRegistry();
			for (const entt::entity handle : registry.view<UUIDComponent>())
			{
				if (static_cast<uint64_t>(registry.get<UUIDComponent>(handle).ID)
					== static_cast<uint64_t>(snapshot.SelectionUUID))
				{
					restored = Entity(m_ActiveScene.get(), handle);
					break;
				}
			}
		}
		m_SelectedEntity = restored;
		m_Viewport3D = snapshot.Viewport3D;
		m_EditorCamera3D.SetTarget(snapshot.CameraTarget);
		m_EditorCamera3D.SetDistance(snapshot.CameraDistance);
		m_EditorCamera3D.SetYawPitch(snapshot.CameraYaw, snapshot.CameraPitch);
		m_EditorCamera.SetDistance(snapshot.Camera2DDistance);
		const glm::vec3& target = snapshot.CameraTarget;
		WLD_CORE_INFO("[asset-hot-reload] scene reopened '{0}' (selection={1}, camera restored: "
			"viewport3d={2} target=({3:.2f},{4:.2f},{5:.2f}) distance={6:.2f} yaw={7:.1f} pitch={8:.1f})",
			CurrentDocumentLogicalPath(),
			snapshot.HasSelection ? (restored.IsValid() ? "kept" : "cleared") : "none",
			snapshot.Viewport3D ? 1 : 0, target.x, target.y, target.z, snapshot.CameraDistance,
			snapshot.CameraYaw, snapshot.CameraPitch);
	}


bool EditorLayer::InstantiateModelFile(const std::string& logicalPath, std::string* message){
		if (m_SceneState != SceneState::Edit || !m_ActiveScene)
		{
			if (message) *message = "Models can only be instantiated in edit mode (exit Play/Simulate first)";
			return false;
		}
		std::string error;
		const std::size_t created = Gameplay::InstantiateModel(logicalPath, *m_ActiveScene, entt::null, &error);
		if (created == 0)
		{
			if (message) *message = error.empty() ? ("The model has no instantiable nodes: " + logicalPath) : error;
			return false;
		}
		m_Document.MarkDirty();
		if (message)
			*message = "Instantiated " + std::to_string(created) + " entities: " + logicalPath;
		WLD_CORE_INFO("[model] instantiated '{0}': {1} entities", logicalPath, created);
		return true;
	}


bool EditorLayer::ImportModelFile(const std::string& sourcePath, std::string* message, std::string* outLogicalModel, const std::string& destinationLogicalDir){
		if (sourcePath.empty())
		{
			if (message) *message = "Import failed: empty path";
			return false;
		}
		const std::filesystem::path source = std::filesystem::absolute(sourcePath);
		World::Asset::GltfImportResult imported;
		std::string error;
		if (!World::Asset::ImportNewModel(source, World::Paths::AssetRoot(), destinationLogicalDir, imported, error))
		{
			const std::string failure = "Model import failed: " + (error.empty() ? std::string("Unknown error") : error);
			if (message) *message = failure;
			ShowError(failure);
			return false;
		}
		std::string logicalModel = imported.WModelPath;
		std::replace(logicalModel.begin(), logicalModel.end(), '\\', '/');
		if (std::filesystem::path(logicalModel).is_absolute())
		{
			std::error_code ec;
			const std::filesystem::path relative =
				std::filesystem::relative(logicalModel, World::Paths::AssetRoot(), ec);
			if (!ec && !relative.empty())
				logicalModel = relative.generic_string();
		}

		if (outLogicalModel)
			*outLogicalModel = logicalModel;
		std::string text = "Imported " + logicalModel + " (mesh " + std::to_string(imported.MeshCount)
			+ " / submesh " + std::to_string(imported.SubmeshCount)
			+ " / nodes " + std::to_string(imported.NodeCount)
			+ " / materials " + std::to_string(imported.MaterialPaths.size())
			+ "); opened model preview (click 'Place in Current Scene' in the preview to add it)";
		if (message) *message = text;
		AnimationSystem::ClearCache();
		if (m_ActiveScene)
		{
			WorldContext& context = m_ActiveScene->GetContext();
			World::RefreshAssetCatalog(context, logicalModel);
			for (const std::string& material : imported.MaterialPaths)
				World::RefreshAssetCatalog(context, material);
			for (const std::string& texture : imported.TexturePaths)
				World::RefreshAssetCatalog(context, texture);
		}
		WLD_CORE_INFO("[model] {0}", text);
		return true;
	}


bool EditorLayer::StartImportModelFileAsync(const std::string& sourcePath,
		const std::string& destinationLogicalDir,
		const std::filesystem::path& outputRoot,
		bool engineContent,
		std::string* message,
		bool removeSourceOnSuccess){
		if (sourcePath.empty())
		{
			if (message) *message = "Import failed: empty path";
			return false;
		}
		std::error_code absError;
		const std::filesystem::path source = std::filesystem::absolute(std::filesystem::path(sourcePath), absError);
		const std::filesystem::path resolvedRoot = !outputRoot.empty()
			? outputRoot
			: (engineContent && !World::Paths::EngineContentRoot().empty()
				? World::Paths::EngineContentRoot()
				: World::Paths::AssetRoot());
		if (resolvedRoot.empty())
		{
			if (message) *message = "Import failed: output content root is empty";
			return false;
		}
		const auto file = World::Asset::ModelImportFileName(source);
		const std::filesystem::path base = destinationLogicalDir.empty() ? "models" : destinationLogicalDir;
		std::string directory = base.generic_string(), dedupKey;
		for (unsigned suffix = 2; ; ++suffix)
		{
			const auto target = (resolvedRoot / directory / file).lexically_normal();
			dedupKey = target.generic_string();
			std::transform(dedupKey.begin(), dedupKey.end(), dedupKey.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (!std::filesystem::exists(target, absError) && !absError &&
				std::none_of(m_PendingModelImports.begin(), m_PendingModelImports.end(),
					[&](const auto& pending) { return pending.Key == dedupKey; })) break;
			if (absError || suffix > 10000)
			{
				if (message) *message = "Cannot reserve model output " + target.generic_string();
				return false;
			}
			directory = (base / (std::filesystem::path(file).stem().string() + "_" + std::to_string(suffix))).generic_string();
		}
		if (message) *message = "Importing " + source.filename().string() + "…";
		PendingModelImport task;
		task.Key = dedupKey;
		auto removal = removeSourceOnSuccess ? std::make_unique<Editor::ImportedSourceRemoval>(source) : nullptr;
		task.Future = std::async(std::launch::async,
			[source, resolvedRoot, directory, engineContent, removal = std::move(removal)]() -> AsyncModelImportResult
			{
				AsyncModelImportResult result;
				result.EngineContent = engineContent;
				result.RemoveSourceOnSuccess = static_cast<bool>(removal);
				result.SourceFile = source;
				result.OutputRoot = resolvedRoot;
				World::Asset::GltfImportResult imported;
				std::string error;
				std::vector<uint8_t> original;
				const bool captured = removal && removal->Capture(original);
				if (!World::Asset::ImportNewModel(source, resolvedRoot, directory, imported, error))
				{
					result.Success = false;
					result.Message = "Model import failed (" + source.generic_string() + "): " + (error.empty() ? std::string("Unknown error") : error);
					return result;
				}
				std::string logicalModel = imported.WModelPath;
				std::replace(logicalModel.begin(), logicalModel.end(), '\\', '/');
				if (std::filesystem::path(logicalModel).is_absolute())
				{
					std::error_code relError;
					const std::filesystem::path relative = std::filesystem::relative(logicalModel, resolvedRoot, relError);
					if (!relError && !relative.empty())
						logicalModel = relative.generic_string();
				}
				if (engineContent && !logicalModel.empty() && logicalModel.rfind("engine/", 0) != 0)
					logicalModel = "engine/" + logicalModel;
				result.LogicalModel = logicalModel;
				result.MaterialPaths.reserve(imported.MaterialPaths.size());
				for (std::string matPath : imported.MaterialPaths)
				{
					std::replace(matPath.begin(), matPath.end(), '\\', '/');
					if (engineContent && !matPath.empty() && matPath.rfind("engine/", 0) != 0)
						matPath = "engine/" + matPath;
					result.MaterialPaths.push_back(std::move(matPath));
				}
				result.TexturePaths.reserve(imported.TexturePaths.size());
				for (std::string texPath : imported.TexturePaths)
				{
					std::replace(texPath.begin(), texPath.end(), '\\', '/');
					if (engineContent && !texPath.empty() && texPath.rfind("engine/", 0) != 0)
						texPath = "engine/" + texPath;
					result.TexturePaths.push_back(std::move(texPath));
				}
				result.Message = "Imported " + source.generic_string() + " -> " + logicalModel + " (mesh " + std::to_string(imported.MeshCount)
					+ " / submesh " + std::to_string(imported.SubmeshCount)
					+ " / nodes " + std::to_string(imported.NodeCount)
					+ " / materials " + std::to_string(imported.MaterialPaths.size())
					+ "); opened model preview";
				if (removal && (!captured || !removal->RemoveIfUnchanged(original)))
					result.Message += " / source kept (changed, in use or could not remove)";
				result.Success = true;
				return result;
			});
		m_PendingModelImports.push_back(std::move(task));
		return true;
	}


void EditorLayer::PollAsyncModelImports(){
		using namespace std::chrono_literals;
		for (size_t index = 0; index < m_PendingModelImports.size(); )
		{
			PendingModelImport& task = m_PendingModelImports[index];
			if (task.Future.valid() && task.Future.wait_for(0ms) == std::future_status::ready)
			{
				AsyncModelImportResult result;
				try { result = task.Future.get(); }
				catch (const std::exception& ex) { result.Message = "Model import failed (" + task.Key + "): " + ex.what(); }
				m_PendingModelImports.erase(m_PendingModelImports.begin() + static_cast<std::ptrdiff_t>(index));
				if (result.Success)
				{
					AnimationSystem::ClearCache();
					if (m_ActiveScene)
					{
						WorldContext& context = m_ActiveScene->GetContext();
						World::RefreshAssetCatalog(context, result.LogicalModel);
						for (const std::string& material : result.MaterialPaths)
							World::RefreshAssetCatalog(context, material);
						for (const std::string& texture : result.TexturePaths)
							World::RefreshAssetCatalog(context, texture);
					}
					WLD_CORE_INFO("[model] {0}", result.Message);
				}
				else
				{
					WLD_CORE_WARN("[model] {0}", result.Message);
				}
				m_Shell.OnAsyncModelImportCompleted(result.Success, result.Message,
					result.OutputRoot, result.LogicalModel, result.EngineContent);
			}
			else
			{
				++index;
			}
		}
	}


void EditorLayer::WaitForPendingModelImports(){
		for (PendingModelImport& task : m_PendingModelImports)
			if (task.Future.valid())
				task.Future.wait();
		m_PendingModelImports.clear();
	}


void EditorLayer::ImportModelDialog(){
		std::string path = FileDialogs::OpenFile(
			"3D Models (*.gltf;*.glb;*.obj;*.fbx)\0*.gltf;*.glb;*.obj;*.fbx\0glTF Model (*.gltf;*.glb)\0*.gltf;*.glb\0Autodesk FBX (*.fbx)\0*.fbx\0Wavefront OBJ (*.obj)\0*.obj\0All Files (*.*)\0*.*\0");
		if (path.empty())
			return;
		m_Shell.RequestImportDestination(path);
	}


void EditorLayer::PollAssetHotReload(float deltaSeconds){
		if (!AssetHotReloadEnabled())
			return;

		m_HotReloadHost.Pump(true);

		AssetHotReloadReport report;
		MaterialLibrary::Get().PollAssetChangesAsync(static_cast<double>(deltaSeconds), report);
		for (const std::string& path : report.ReloadedMaterials)
			WLD_CORE_INFO("[asset-hot-reload] reloaded material '{0}'", path);
		for (const std::string& path : report.SkippedDirtyMaterials)
			WLD_CORE_INFO("[asset-hot-reload] skipped dirty material '{0}' (unsaved edits kept)", path);
		for (const AssetReloadFailure& failure : report.FailedMaterials)
			WLD_CORE_WARN("[asset-hot-reload] material reload failed '{0}': {1}", failure.Path, failure.Error);
		for (const std::string& path : report.InvalidatedTextures)
			WLD_CORE_INFO("[asset-hot-reload] texture invalidated '{0}'", path);
		for (const std::string& path : report.ChangedShaders)
			m_HotReloadHost.EnqueueShader(path);

		constexpr double kAssetHotReloadPollIntervalSeconds = 0.5;
		m_AssetHotReloadAccum += std::max(0.0, static_cast<double>(deltaSeconds));
		const std::string logical = CurrentDocumentLogicalPath();
		const bool sceneChangedPath = !logical.empty() && m_WatchedSceneLogicalPath != logical;
		if (!sceneChangedPath && m_AssetHotReloadAccum < kAssetHotReloadPollIntervalSeconds)
			return;
		const double pollDelta = m_AssetHotReloadAccum;
		m_AssetHotReloadAccum = 0.0;

		PollPrefabHotReload(static_cast<float>(pollDelta));

		if (logical.empty())
		{
			m_SceneWatch.Clear();
			m_WatchedSceneLogicalPath.clear();
			m_ExternalSceneChanged = false;
			return;
		}
		if (m_WatchedSceneLogicalPath != logical)
		{
			m_SceneWatch.Clear();
			m_SceneWatch.Watch(logical);
			m_WatchedSceneLogicalPath = logical;
			m_ExternalSceneChanged = false;
			return;
		}
		// The manifest watcher alone cannot see edits in levels/<id>/entities.
		// Use the loaded byte version even if another tool preserved file times.
		m_SceneWatch.Poll(pollDelta);
		if (!m_ExternalSceneChanged && m_Document.PollDiskChange())
		{
			WLD_CORE_INFO("[asset-hot-reload] scene changed '{0}' -> reopen prompt (document kept)", logical);
			m_ExternalSceneChanged = true;
			if (!IsEditingPrefab()) MaybeAutoReloadExternalScene();
		}
	}


	//
void EditorLayer::PollPrefabHotReload(float deltaSeconds){
		Scene* scene = m_ActiveScene.get();
		const bool editDocument = scene != nullptr && m_SceneState == SceneState::Edit
			&& scene == m_Document.GetScene().get();

		std::vector<std::string> wanted;
		if (editDocument)
		{
			for (const Gameplay::PrefabInstanceRecord& record : scene->PrefabInstances())
			{
				if (record.PrefabPath.empty())
					continue;
				if (std::find(wanted.begin(), wanted.end(), record.PrefabPath) == wanted.end())
					wanted.push_back(record.PrefabPath);
			}
		}
		for (const std::string& watched : m_PrefabWatch.WatchedPaths())
		{
			if (std::find(wanted.begin(), wanted.end(), watched) == wanted.end())
				m_PrefabWatch.Unwatch(watched);
		}
		for (const std::string& path : wanted)
		{
			if (!m_PrefabWatch.IsWatched(path))
			{
				m_PrefabWatch.Watch(path);
				WLD_CORE_INFO("[asset-hot-reload] prefab watch: {0} prefab(s)", m_PrefabWatch.Size());
			}
		}

		ApplyPendingPrefabChanges();

		for (const std::string& changed : m_PrefabWatch.Poll(static_cast<double>(deltaSeconds)))
		{
			if (std::find(m_PendingPrefabReloads.begin(), m_PendingPrefabReloads.end(), changed)
				== m_PendingPrefabReloads.end())
				m_PendingPrefabReloads.push_back(changed);
		}
		ApplyPendingPrefabChanges();
	}


void EditorLayer::ApplyPendingPrefabChanges(){
		if (m_PendingPrefabReloads.empty())
			return;
		Scene* scene = m_ActiveScene.get();
		if (scene == nullptr || m_SceneState != SceneState::Edit || scene != m_Document.GetScene().get())
			return;
		if (!scene->CanApplyModuleReload())
			return;

		std::vector<std::string> pending;
		pending.swap(m_PendingPrefabReloads);
		for (const std::string& path : pending)
		{
			std::vector<entt::entity> roots;
			for (const Gameplay::PrefabInstanceRecord& record : scene->PrefabInstances())
				if (record.PrefabPath == path)
					roots.push_back(record.Root);
			if (roots.empty())
				continue;

			uint32_t applied = 0;
			std::string skippedFields;
			for (const entt::entity root : roots)
			{
				Gameplay::PrefabInstanceRecord* record = scene->FindPrefabInstance(root);
				if (!record)
					continue;
				std::string error;
				if (!Gameplay::ApplyPrefabChanges(*record, *scene, &error))
				{
					WLD_CORE_WARN("[asset-hot-reload] prefab failed '{0}': {1}", path,
						error.empty() ? std::string("unknown error") : error);
					continue;
				}
				++applied;
				if (!error.empty() && skippedFields.empty())
					skippedFields = error;
			}
			if (applied > 0)
			{
				WLD_CORE_INFO("[asset-hot-reload] prefab applied '{0}' instances={1}", path, applied);
				if (!skippedFields.empty())
					WLD_CORE_WARN("[asset-hot-reload] prefab applied '{0}' with skipped field(s): {1}",
						path, skippedFields);
			}
		}
	}


void EditorLayer::SetSceneState(SceneState state){
		if (m_SceneState == state) return;

		// A scene copy or gameplay startup can take considerably longer
		// than a frame. Don't hold the previous view behind that work.
		HostPresentation::Drain();
		const bool wasPlaying = m_SceneState == SceneState::Play || m_SceneState == SceneState::Simulate;

		// End the previous mode before replacing any scene references.
		if (m_RuntimeScene)
		{
			if (m_SceneState == SceneState::Play || m_SceneState == SceneState::Simulate)
			{
				m_PlayHost.StopRuntime();
				m_PlayHost.Shutdown();
				m_UiHost.Shutdown();
			}
			if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
				app->SetPaused(false);
		}
		m_SceneState = SceneState::Edit;
		m_ScenePaused = false;
		m_PendingViewportFocus = false;
		if (wasPlaying)
		{
			m_EditorToolMode = m_ToolModeBeforePlay;
			WLD_CORE_INFO("[play] authoring tool restored (mode={0})", static_cast<int>(m_EditorToolMode));
		}
		FoliageData::SetMutationLocked(false);
		if (wasPlaying)
		{
			ReleasePlayCapture();
			m_GameViewport.clear();
			m_PlayInputViewport.clear();
			Input::SetWorkspaceResolver(nullptr, nullptr);
		}
		UpdateSceneContext(m_Document.GetScene());
		m_RuntimeScene.reset();
		if (state == SceneState::Edit || !m_Document.GetScene())
			return;

		try
		{
			m_RuntimeScene = CreateRef<Scene>(Application::Get().GetContext());
			Ref<Scene> editorScene = m_Document.GetScene();
			Scene::CopyScene(editorScene, m_RuntimeScene);
			m_SceneState = state;
			m_ToolModeBeforePlay = m_EditorToolMode;
			m_EditorToolMode = EditorToolMode::Select;
			WLD_CORE_INFO("[play] authoring tool suspended (was mode={0}); runtime uses Select",
				static_cast<int>(m_ToolModeBeforePlay));
			FoliageData::SetMutationLocked(true);
			Input::SetWorkspaceResolver(this, [](void* owner) -> Window*
			{
				auto& editor = *static_cast<EditorLayer*>(owner);
				auto* target = editor.FindViewportState(editor.m_PlayInputViewport);
				return target ? editor.m_Shell.WorkspaceNativeWindow(target->m_ViewportWindow) : nullptr;
			});
			Gameplay::GameAppDesc desc;
			desc.ProjectId = "worldengine-editor-play";
			desc.FixedStepHz = 60;
			desc.ContentRoot = World::Paths::AssetRoot();
			Asset::ProjectManifest manifest;
			std::filesystem::path manifestPath;
			std::string manifestError;
			if (Asset::ProjectManifest::Locate(World::Paths::ProjectDir(), &manifestPath) &&
				!Asset::ProjectManifest::Load(manifestPath, &manifest, &manifestError))
				WLD_CORE_WARN("[play] cannot read project UI entry: {}", manifestError);
			m_PlayHost.Init(desc);
			m_PlayHost.SetRenderer(m_SceneRenderer);
			m_UiHost.InitializeForLevels(desc.ContentRoot);
			TransferPlayInput(m_BoundViewport);
			m_UiHost.SetWorldPositionResolver(m_PlayHost.GetWorldPositionResolver());
			m_PlayHost.SetUiHost(m_UiHost, manifest.UiEntry);
			m_PlayHost.SetScene(m_RuntimeScene, /*startRuntime=*/true);
			if (Gameplay::GameApp* app = Gameplay::GameApp::TryGet())
				app->SetPaused(false);
			UpdateSceneContext(m_RuntimeScene);
		}
		catch (const std::exception& error)
		{
			WLD_CORE_ERROR("Unable to start scene: {0}", error.what());
			if (m_RuntimeScene)
				m_RuntimeScene->OnRuntimeStop();
			UpdateSceneContext(m_Document.GetScene());
			m_RuntimeScene.reset();
			ReleasePlayCapture();
			m_GameViewport.clear();
			m_PlayInputViewport.clear();
			Input::SetWorkspaceResolver(nullptr, nullptr);
			FoliageData::SetMutationLocked(false);
			m_EditorToolMode = m_ToolModeBeforePlay;
			m_SceneState = SceneState::Edit;
		}
		catch (...)
		{
			WLD_CORE_ERROR("Unable to start scene: unknown error.");
			if (m_RuntimeScene)
				m_RuntimeScene->OnRuntimeStop();
			UpdateSceneContext(m_Document.GetScene());
			m_RuntimeScene.reset();
			ReleasePlayCapture();
			m_GameViewport.clear();
			m_PlayInputViewport.clear();
			Input::SetWorkspaceResolver(nullptr, nullptr);
			FoliageData::SetMutationLocked(false);
			m_EditorToolMode = m_ToolModeBeforePlay;
			m_SceneState = SceneState::Edit;
		}
	}

void EditorLayer::UpdateSceneContext(Ref<Scene> scene){
		m_ActiveScene = std::move(scene);
		ResetViewportScene();
		const auto* view = FindViewportState(m_GameViewport.empty() ? m_BoundViewport : m_GameViewport);
		if (view) ResizeSceneForViewport(*view);
	}


void EditorLayer::RequestAction(std::function<void()> action){
		// A hot reload or another command must not overwrite an active confirmation.
		if (m_ShowUnsavedModal || m_Conflict.Open) return;
		if (IsEditingPrefab())
		{
			const auto prefabKey = EditorShell::SceneEditKey(m_Document.GetScene().get());
			// Preserve the original intent while an unfinished numeric/text field is reviewed.
			if (prefabKey && ConfirmPendingFields(prefabKey, false, [this, action] { RequestAction(action); }))
				return;
			ClosePrefab();
			if (IsEditingPrefab())
			{
				ShowError(Wui::GetLanguage().rfind("zh", 0) == 0
					? "请先停止播放或模拟，完成预制体编辑后重试。"
					: "Stop Play or Simulate, finish editing the prefab, and retry.");
				return;
			}
		}
		const uint64_t key = EditorShell::SceneEditKey(m_Document.GetScene().get());
		auto leave = [this, key, action] {
			if (key && ConfirmPendingFields(key, false, action)) return;
			action();
		};
		if (m_Document.IsDirty())
		{
			m_PendingAction = std::move(leave);
			m_ShowUnsavedModal = true;
			return;
		}
		leave();
	}


void EditorLayer::ShowError(const std::string& message){
		m_ErrorText = message;
		m_ShowErrorModal = true;
		WLD_CORE_ERROR("{0}", message);
	}


void EditorLayer::StartCooking(const std::string& target){
		if (m_CookingThread.joinable())
		{
			if (!m_CookingFinished.load(std::memory_order_acquire))
				return;
			m_CookingThread.join();
		}
		m_CookPreview = Editor::PreviewCook(std::filesystem::u8path(target), OpenDocumentLogicalPath(), m_Document.IsDirty());
	}

void EditorLayer::ConfirmCooking(){
		const auto& preview = m_CookPreview;
		if (!preview.Open || !preview.Error.empty() || (preview.Fallback && !preview.AcceptModule)
			|| (preview.Dirty && !preview.AcceptSaved) || m_CookingThread.joinable()) return;
		auto options = preview.Options;
		options.StartSceneOverride = preview.Selection == 1 ? preview.Current : preview.Startup;
		options.SceneVersion = preview.Selection == 1 ? preview.CurrentVersion : preview.StartupVersion;
		if (options.StartSceneOverride.empty()) return;
		m_CookPreview.Open = false;
		m_ShowCookingProgress = true;
		m_CookingSucceeded = false;
		m_CookingError.clear();
		m_CookingFinished.store(false, std::memory_order_relaxed);
		try
		{
			m_CookingThread = std::thread([options, this]()
			{
				const Editor::CookResult cooked = Editor::CookProject(options);
				m_CookingError = cooked.Error;
				m_CookingSucceeded = cooked.Ok;
				m_CookingFinished.store(true, std::memory_order_release);
			});
		}
		catch (const std::exception& error)
		{
			m_CookingError = error.what();
			m_CookingFinished.store(true, std::memory_order_release);
			WLD_CORE_ERROR("Unable to start cooking: {0}", m_CookingError);
		}
	}

}
