// WorldEngine Project Launcher - WeEdit.exe / WePlay.exe
//
// Purpose: Small standalone executables copied into project directories.
// Running them launches the project in the local engine:
//   WeEdit.exe => <EngineRoot>/<WLD_OUTPUT_DIR>Editor/<WLD_BUILD_TYPE>/Editor.exe  --project <dir>
//   WePlay.exe => <EngineRoot>/<WLD_OUTPUT_DIR>Runtime/<WLD_BUILD_TYPE>/Runtime.exe --project <dir>
//
// Constraints:
//  * Zero engine dependencies: does not link World/Game, depends only on system DLLs.
//  * Project root = directory containing exe; overridden by explicit --project <dir>.
//  * Working directory = project root.
//  * GUI subsystem: no console window; errors shown via MessageBoxW.
//
// Shared by both targets, mode determined by compile definition:
//   WLD_LAUNCH_MODE_EDIT / WLD_LAUNCH_MODE_PLAY.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <shellapi.h>

#include <cwchar>
#include <string>
#include <vector>

#if !defined(WLD_LAUNCH_MODE_EDIT) && !defined(WLD_LAUNCH_MODE_PLAY)
#error "LauncherMain.cpp: Must define either WLD_LAUNCH_MODE_EDIT or WLD_LAUNCH_MODE_PLAY"
#endif
#if defined(WLD_LAUNCH_MODE_EDIT) && defined(WLD_LAUNCH_MODE_PLAY)
#error "LauncherMain.cpp: WLD_LAUNCH_MODE_EDIT and WLD_LAUNCH_MODE_PLAY are mutually exclusive"
#endif
#if !defined(WLD_REPO_ROOT) || !defined(WLD_OUTPUT_DIR) || !defined(WLD_BUILD_TYPE)
#error "LauncherMain.cpp: Missing WLD_REPO_ROOT / WLD_OUTPUT_DIR / WLD_BUILD_TYPE"
#endif

namespace
{
#if defined(WLD_LAUNCH_MODE_EDIT)
	constexpr wchar_t kLauncherName[] = L"WeEdit.exe";
	constexpr wchar_t kTargetFolder[] = L"Editor";
	constexpr wchar_t kTargetExeName[] = L"Editor.exe";
	constexpr wchar_t kTargetCMakeName[] = L"Editor";
	constexpr wchar_t kTargetDescription[] = L"Editor";
#else
	constexpr wchar_t kLauncherName[] = L"WePlay.exe";
	constexpr wchar_t kTargetFolder[] = L"Runtime";
	constexpr wchar_t kTargetExeName[] = L"Runtime.exe";
	constexpr wchar_t kTargetCMakeName[] = L"Runtime";
	constexpr wchar_t kTargetDescription[] = L"Runtime";
#endif

	// Exit codes:
	// 0 = Launched successfully; 1 = Invalid arguments; 2 = Missing project.we.yaml;
	// 3 = Missing engine root or target executable; 4 = Launch failed.
	constexpr int kExitOk = 0;
	constexpr int kExitBadArguments = 1;
	constexpr int kExitNoManifest = 2;
	constexpr int kExitMissingTarget = 3;
	constexpr int kExitLaunchFailed = 4;

	void ShowMessage(const std::wstring& text, UINT icon)
	{
		MessageBoxW(nullptr, text.c_str(), L"WorldEngine Launcher", MB_OK | MB_SETFOREGROUND | icon);
	}

	// MultiByteToWideChar UTF-8 to UTF-16 conversion.
	std::wstring WideFromUtf8(const char* text)
	{
		if (!text || !*text)
			return {};
		const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
		if (length <= 0)
			return {};
		std::wstring wide(static_cast<size_t>(length), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), length);
		wide.pop_back();
		return wide;
	}

	// Normalize Windows path: replace forward slashes with backslashes and strip trailing slash.
	std::wstring NormalizePath(std::wstring path)
	{
		for (wchar_t& ch : path)
		{
			if (ch == L'/')
				ch = L'\\';
		}
		while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/'))
		{
			if (path.size() == 3 && path[1] == L':')
				break;
			path.pop_back();
		}
		return path;
	}

	// Locate executable's parent directory.
	std::wstring GetExecutableDirectory()
	{
		std::wstring buffer(MAX_PATH, L'\0');
		for (;;)
		{
			const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
			if (length == 0)
				return {};
			if (length < buffer.size())
			{
				buffer.resize(length);
				break;
			}
			buffer.resize(buffer.size() * 2);
		}
		const size_t slashPos = buffer.find_last_of(L"\\/");
		if (slashPos == std::wstring::npos)
			return {};
		return NormalizePath(buffer.substr(0, slashPos));
	}

	bool FileExists(const std::wstring& path)
	{
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	bool DirectoryExists(const std::wstring& path)
	{
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	struct ParsedArguments
	{
		std::wstring project;
		std::vector<std::wstring> passthrough;
		bool projectFlagMissingValue = false;
	};

	ParsedArguments ParseCommandLine(int argc, wchar_t* argv[])
	{
		ParsedArguments parsed;
		for (int i = 1; i < argc; ++i)
		{
			const std::wstring arg = argv[i];
			if (arg == L"--project")
			{
				if (i + 1 < argc && argv[i + 1][0] != L'-')
				{
					parsed.project = argv[++i];
				}
				else
				{
					parsed.projectFlagMissingValue = true;
				}
				continue;
			}
			constexpr wchar_t kProjectPrefix[] = L"--project=";
			constexpr size_t kPrefixLength = sizeof(kProjectPrefix) / sizeof(wchar_t) - 1;
			if (arg.rfind(kProjectPrefix, 0) == 0)
			{
				const std::wstring value = arg.substr(kPrefixLength);
				if (!value.empty())
				{
					parsed.project = value;
				}
				else
				{
					parsed.projectFlagMissingValue = true;
				}
				continue;
			}
			parsed.passthrough.push_back(arg);
		}
		return parsed;
	}

	std::wstring QuoteArgument(const std::wstring& argument)
	{
		if (argument.empty())
			return L"\"\"";
		if (argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)
			return argument;

		std::wstring quoted;
		quoted.push_back(L'\"');
		size_t backslashes = 0;
		for (const wchar_t ch : argument)
		{
			if (ch == L'\\')
			{
				++backslashes;
			}
			else if (ch == L'\"\"')
			{
				quoted.append(backslashes * 2 + 1, L'\\');
				quoted.push_back(L'\"');
				backslashes = 0;
			}
			else
			{
				quoted.append(backslashes, L'\\');
				backslashes = 0;
				quoted.push_back(ch);
			}
		}
		quoted.append(backslashes * 2, L'\\');
		quoted.push_back(L'\"');
		return quoted;
	}

	std::vector<wchar_t> BuildEnvironmentBlock(const std::wstring& projectRoot)
	{
		std::vector<wchar_t> block;
		wchar_t* current = GetEnvironmentStringsW();
		if (current)
		{
			for (const wchar_t* p = current; *p; p += wcslen(p) + 1)
			{
				if (_wcsnicmp(p, L"WLD_PROJECT_DIR=", 16) == 0 ||
					_wcsnicmp(p, L"WLD_START_SCENE=", 16) == 0)
				{
					continue;
				}
				const size_t len = wcslen(p);
				block.insert(block.end(), p, p + len + 1);
			}
			FreeEnvironmentStringsW(current);
		}
		const std::wstring projectVar = L"WLD_PROJECT_DIR=" + projectRoot;
		block.insert(block.end(), projectVar.c_str(), projectVar.c_str() + projectVar.size() + 1);
		block.push_back(L'\0');
		return block;
	}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	int argc = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (!argv)
	{
		ShowMessage(L"Failed to parse command line arguments.", MB_ICONERROR);
		return kExitBadArguments;
	}
	const ParsedArguments parsed = ParseCommandLine(argc, argv);
	LocalFree(argv);

	if (parsed.projectFlagMissingValue)
	{
		ShowMessage(std::wstring(L"--project requires a directory path, for example:\n\n  ") + kLauncherName +
			L" --project D:\\MyGame", MB_ICONERROR);
		return kExitBadArguments;
	}

	std::wstring projectRoot = parsed.project.empty() ? GetExecutableDirectory() : NormalizePath(parsed.project);
	if (projectRoot.empty())
	{
		ShowMessage(std::wstring(L"Cannot determine project directory: ") + kLauncherName +
			L" should be run from a project root directory, or specified explicitly via --project <dir>.", MB_ICONERROR);
		return kExitBadArguments;
	}

	if (!DirectoryExists(projectRoot))
	{
		ShowMessage(L"Project directory does not exist:\n  " + projectRoot, MB_ICONERROR);
		return kExitBadArguments;
	}

	const std::wstring manifestPath = projectRoot + L"\\project.we.yaml";
	if (!FileExists(manifestPath))
	{
		ShowMessage(L"No project.we.yaml found in directory:\n  " + projectRoot +
			L"\n\nPlace " + kLauncherName + L" in project root or specify with --project <dir>.", MB_ICONWARNING);
		return kExitNoManifest;
	}

	const std::wstring repoRoot = NormalizePath(WideFromUtf8(WLD_REPO_ROOT));
	const std::wstring outputDir = WideFromUtf8(WLD_OUTPUT_DIR);
	const std::wstring buildType = WideFromUtf8(WLD_BUILD_TYPE);
	const std::wstring targetExe = repoRoot + L"\\" + outputDir + kTargetFolder + L"\\" + buildType + L"\\" + kTargetExeName;

	if (!DirectoryExists(repoRoot))
	{
		ShowMessage(L"WorldEngine repository root not found:\n  " + repoRoot +
			L"\n\nPlease rebuild launcher if the repository was moved.", MB_ICONERROR);
		return kExitMissingTarget;
	}

	if (!FileExists(targetExe))
	{
		const std::wstring missing = targetExe;
		const std::wstring buildCommand = L"cmake --build " + outputDir.substr(0, outputDir.find_first_of(L"\\/")) +
			L" --config " + buildType + L" --target " + kTargetCMakeName;
		ShowMessage(L"Missing " + std::wstring(kTargetDescription) + L" executable:\n" + missing +
			L"\nPlease build it in the engine repository first:\n  " + buildCommand +
			L"\n\n(Engine root: " + repoRoot + L")", MB_ICONERROR);
		return kExitMissingTarget;
	}

	std::wstring commandLine = QuoteArgument(targetExe);
	commandLine += L" --project ";
	commandLine += QuoteArgument(projectRoot);
	for (const auto& arg : parsed.passthrough)
	{
		commandLine += L" ";
		commandLine += QuoteArgument(arg);
	}

	STARTUPINFOW startupInfo{};
	startupInfo.cb = sizeof(startupInfo);
	PROCESS_INFORMATION processInfo{};
	std::vector<wchar_t> environment = BuildEnvironmentBlock(projectRoot);

	std::wstring writableCommandLine = commandLine;
	const BOOL created = CreateProcessW(
		targetExe.c_str(),
		writableCommandLine.data(),
		nullptr,
		nullptr,
		FALSE,
		CREATE_UNICODE_ENVIRONMENT,
		environment.data(),
		projectRoot.c_str(),
		&startupInfo,
		&processInfo);

	if (created)
	{
		CloseHandle(processInfo.hThread);
		CloseHandle(processInfo.hProcess);
		return kExitOk;
	}

	const DWORD createProcessError = GetLastError();
	const HINSTANCE shellResult = ShellExecuteW(
		nullptr,
		L"open",
		targetExe.c_str(),
		commandLine.substr(QuoteArgument(targetExe).size()).c_str(),
		projectRoot.c_str(),
		SW_SHOWNORMAL);

	if (reinterpret_cast<INT_PTR>(shellResult) > 32)
	{
		return kExitOk;
	}

	ShowMessage(L"Failed to launch " + std::wstring(kTargetDescription) + L":\n  " + targetExe +
		L"\n\nCreateProcess error: " + std::to_wstring(createProcessError) +
		L"\nShellExecute error: " + std::to_wstring(reinterpret_cast<INT_PTR>(shellResult)) +
		L"\n\nProject: " + projectRoot, MB_ICONERROR);
	return kExitLaunchFailed;
}
