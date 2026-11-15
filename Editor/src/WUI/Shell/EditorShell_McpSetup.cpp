#include "EditorShell_Internal.h"
#include "App/EditorStartup.h"
#include "WUI/Shell/McpClientSetup.h"

#include <cstdlib>
#include <ctime>
#include <fstream>

namespace World
{
	namespace
	{
		std::string QuoteArgument(const std::string& value)
		{
			return "\"" + value + "\"";
		}

		std::string TimestampText()
		{
			const std::time_t now = std::time(nullptr);
			std::tm local {};
#if defined(_WIN32)
			localtime_s(&local, &now);
#else
			localtime_r(&now, &local);
#endif
			char buffer[32] {};
			std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local);
			return buffer;
		}
	}

	void EditorShell::BeginMcpSetup(const std::string& targetClient, const std::string& action,
		bool onlyInstalled, const std::string& displayName)
	{
		if (m_McpSetupJob.Active)
		{
			PushNotice(Wui::Tr("notice.tools.mcp_busy", "MCP setup is already running."));
			return;
		}

		const std::filesystem::path script = Editor::FindMcpSetupScript();
		if (script.empty())
		{
			PushNotice(Wui::Tr("notice.tools.mcp_script_missing",
				"Cannot locate Launcher/WeMcp/setup-mcp.ps1."));
			return;
		}

		std::error_code ec;
		const std::filesystem::path logDirectory = Editor::McpLogDirectory();
		std::filesystem::create_directories(logDirectory, ec);
		const std::filesystem::path logPath = logDirectory / "mcp-setup.log";

		std::string commandLine =
			"powershell.exe -NoProfile -ExecutionPolicy Bypass -File " + QuoteArgument(script.u8string()) +
			" -ProjectDir " + QuoteArgument(World::Paths::ProjectDir().u8string()) +
			" -TargetClient " + targetClient +
			" -Action " + action +
			" -Port 8089 -Role producer";
		if (onlyInstalled)
			commandLine += " -OnlyInstalled";

		{
			std::ofstream header(logPath, std::ios::app | std::ios::binary);
			if (header)
				header << "\n[" << TimestampText() << "] action=" << action
					<< " target=" << targetClient << " script=" << script.u8string() << "\n";
		}

		SECURITY_ATTRIBUTES attributes {};
		attributes.nLength = sizeof(attributes);
		attributes.bInheritHandle = TRUE;

		const std::string logPathUtf8 = logPath.u8string();
		HANDLE logHandle = CreateFileA(logPathUtf8.c_str(), FILE_APPEND_DATA,
			FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (logHandle == INVALID_HANDLE_VALUE)
		{
			PushNotice(Wui::TrFormat("notice.tools.mcp_log_failed",
				"Cannot open the MCP setup log at {path}.", { { "path", logPathUtf8 } }));
			return;
		}

		HANDLE nullHandle = CreateFileA("NUL", GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes, OPEN_EXISTING, 0, nullptr);

		STARTUPINFOA startup {};
		startup.cb = sizeof(startup);
		startup.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
		startup.wShowWindow = SW_HIDE;
		startup.hStdInput = nullHandle != INVALID_HANDLE_VALUE ? nullHandle : GetStdHandle(STD_INPUT_HANDLE);
		startup.hStdOutput = logHandle;
		startup.hStdError = logHandle;

		std::vector<char> mutableCommand(commandLine.begin(), commandLine.end());
		mutableCommand.push_back('\0');

		PROCESS_INFORMATION process {};
		const BOOL launched = CreateProcessA(nullptr, mutableCommand.data(), nullptr, nullptr, TRUE,
			CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);

		CloseHandle(logHandle);
		if (nullHandle != INVALID_HANDLE_VALUE)
			CloseHandle(nullHandle);

		if (!launched)
		{
			const DWORD error = GetLastError();
			PushNotice(Wui::TrFormat("notice.tools.mcp_launch_failed",
				"Cannot start the MCP setup script (error {code}).", { { "code", std::to_string(error) } }));
			return;
		}

		CloseHandle(process.hThread);
		m_McpSetupJob.Process = reinterpret_cast<std::uintptr_t>(process.hProcess);
		m_McpSetupJob.DisplayName = displayName;
		m_McpSetupJob.StartedAt = EditorShellDetail::ShellNowSeconds();
		m_McpSetupJob.Active = true;

		PushNotice(Wui::TrFormat("notice.tools.mcp_running",
			"Applying MCP configuration ({target})…", { { "target", displayName } }));
	}

	void EditorShell::PollMcpSetup()
	{
		if (!m_McpSetupJob.Active || m_McpSetupJob.Process == 0)
			return;

		HANDLE process = reinterpret_cast<HANDLE>(m_McpSetupJob.Process);
		const DWORD wait = WaitForSingleObject(process, 0);

		if (wait == WAIT_TIMEOUT)
		{
			const double elapsed = EditorShellDetail::ShellNowSeconds() - m_McpSetupJob.StartedAt;
			if (elapsed > 120.0)
			{
				TerminateProcess(process, 1);
				CloseHandle(process);
				m_McpSetupJob.Active = false;
				m_McpSetupJob.Process = 0;
				PushNotice(Wui::TrFormat("notice.tools.mcp_timeout",
					"MCP setup timed out ({target}). See .we/ai/mcp-setup.log.", { { "target", m_McpSetupJob.DisplayName } }));
			}
			return;
		}

		DWORD exitCode = 1;
		GetExitCodeProcess(process, &exitCode);
		CloseHandle(process);
		m_McpSetupJob.Active = false;
		m_McpSetupJob.Process = 0;

		if (exitCode == 0)
		{
			PushNotice(Wui::TrFormat("notice.tools.mcp_done",
				"MCP setup finished ({target}). Restart the AI client to reconnect.",
				{ { "target", m_McpSetupJob.DisplayName } }));
		}
		else
		{
			PushNotice(Wui::TrFormat("notice.tools.mcp_failed_code",
				"MCP setup failed ({target}, exit code {code}). See .we/ai/mcp-setup.log.",
				{ { "target", m_McpSetupJob.DisplayName }, { "code", std::to_string(exitCode) } }));
		}
	}

	void EditorShell::OpenMcpLogFolder()
	{
		std::error_code ec;
		const std::filesystem::path directory = Editor::McpLogDirectory();
		std::filesystem::create_directories(directory, ec);
		const std::wstring wide = directory.wstring();
		ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}
}
