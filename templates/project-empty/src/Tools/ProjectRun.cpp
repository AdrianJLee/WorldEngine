//
//
//
//
//
//

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <shellapi.h>

#include <cwchar>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#if defined(GAME_BUILD_DLL)

namespace
{
	[[maybe_unused]] const int kProjectRunIsNotPartOfGameModule = 0;
}

#else

#if !defined(WLD_BUILD_TYPE) || !defined(WLD_OUTPUT_DIR)
#endif

namespace
{
	constexpr wchar_t kRunnerName[] = L"ProjectRun.exe";

	struct HostTarget
	{
		const wchar_t* Folder;
		const wchar_t* ExeName;
		const wchar_t* CMakeName;
		const wchar_t* Description;
	};

	constexpr HostTarget kEditorHost{ L"Editor", L"Editor.exe", L"Editor", L"Editor" };
	constexpr HostTarget kRuntimeHost{ L"Runtime", L"Runtime.exe", L"Runtime", L"Runtime" };

	constexpr int kExitOk = 0;
	constexpr int kExitBadArguments = 1;
	constexpr int kExitEngineRootMissing = 2;
	constexpr int kExitTargetMissing = 3;
	constexpr int kExitLaunchFailed = 4;

	void ShowMessage(const std::wstring& text, UINT icon)
	{
		MessageBoxW(nullptr, text.c_str(), L"WorldEngine Project Runner", MB_OK | MB_SETFOREGROUND | icon);
	}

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

	std::wstring NormalizePath(std::wstring path)
	{
		for (wchar_t& character : path)
		{
			if (character == L'/')
				character = L'\\';
		}
		while (!path.empty() && path.back() == L'\\')
			path.pop_back();
		return path;
	}

	std::wstring JoinPath(const std::wstring& base, const std::wstring& leaf)
	{
		return base.empty() ? leaf : base + L"\\" + leaf;
	}

	std::wstring CanonicalPath(const std::wstring& path)
	{
		const DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
		if (needed == 0)
			return path;
		std::wstring buffer(static_cast<size_t>(needed), L'\0');
		const DWORD written = GetFullPathNameW(path.c_str(), needed, buffer.data(), nullptr);
		if (written == 0 || written >= needed)
			return path;
		buffer.resize(written);
		return NormalizePath(std::move(buffer));
	}

	std::wstring ModuleDirectory()
	{
		std::wstring buffer(MAX_PATH, L'\0');
		for (;;)
		{
			const DWORD written = GetModuleFileNameW(nullptr, buffer.data(),
				static_cast<DWORD>(buffer.size()));
			if (written == 0)
				return {};
			if (written < buffer.size())
			{
				buffer.resize(written);
				break;
			}
			buffer.resize(buffer.size() * 2);
		}
		const size_t separator = buffer.find_last_of(L"\\/");
		if (separator == std::wstring::npos)
			return {};
		return buffer.substr(0, separator);
	}

	bool IsDirectory(const std::wstring& path)
	{
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	}

	bool IsRegularFile(const std::wstring& path)
	{
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
	}

	bool EqualsIgnoreCase(const std::wstring& text, const wchar_t* other)
	{
		return CompareStringOrdinal(text.c_str(), -1, other, -1, TRUE) == CSTR_EQUAL;
	}

	bool StartsWithIgnoreCase(const std::wstring& text, const wchar_t* prefix)
	{
		const size_t prefixLength = std::wcslen(prefix);
		if (text.size() < prefixLength)
			return false;
		return CompareStringOrdinal(text.c_str(), static_cast<int>(prefixLength), prefix,
			static_cast<int>(prefixLength), TRUE) == CSTR_EQUAL;
	}

	std::wstring EnvironmentVariable(const wchar_t* name)
	{
		for (DWORD capacity = MAX_PATH; capacity <= 32768; capacity *= 2)
		{
			std::wstring buffer(capacity, L'\0');
			const DWORD length = GetEnvironmentVariableW(name, buffer.data(), capacity);
			if (length == 0)
				return {};
			if (length < capacity)
			{
				buffer.resize(length);
				return buffer;
			}
		}
		return {};
	}

	struct ParsedCommandLine
	{
		std::wstring project;
		std::wstring engine;
		bool play = false;
		std::vector<std::wstring> passthrough;
		bool projectFlagMissingValue = false;
		bool engineFlagMissingValue = false;
	};

	ParsedCommandLine ParseCommandLine()
	{
		ParsedCommandLine parsed;
		int argumentCount = 0;
		LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
		if (!arguments)
			return parsed;

		for (int index = 1; index < argumentCount; ++index)
		{
			const std::wstring argument = arguments[index];
			if (EqualsIgnoreCase(argument, L"--play"))
			{
				parsed.play = true;
				continue;
			}
			const bool isProjectFlag = EqualsIgnoreCase(argument, L"--project");
			const bool isEngineFlag = EqualsIgnoreCase(argument, L"--engine");
			if (isProjectFlag || isEngineFlag)
			{
				if (index + 1 >= argumentCount || arguments[index + 1][0] == L'\0')
				{
					if (isProjectFlag)
						parsed.projectFlagMissingValue = true;
					else
						parsed.engineFlagMissingValue = true;
				}
				else if (isProjectFlag)
					parsed.project = arguments[++index];
				else
					parsed.engine = arguments[++index];
				continue;
			}

			const bool isPrefixedProject = StartsWithIgnoreCase(argument, L"--project=");
			const bool isPrefixedEngine = StartsWithIgnoreCase(argument, L"--engine=");
			if (isPrefixedProject || isPrefixedEngine)
			{
				const std::wstring value = argument.substr(std::wcslen(isPrefixedProject ? L"--project=" : L"--engine="));
				if (value.empty())
				{
					if (isPrefixedProject)
						parsed.projectFlagMissingValue = true;
					else
						parsed.engineFlagMissingValue = true;
				}
				else if (isPrefixedProject)
					parsed.project = value;
				else
					parsed.engine = value;
				continue;
			}

			parsed.passthrough.push_back(argument);
		}

		LocalFree(arguments);
		return parsed;
	}

	std::wstring QuoteArgument(const std::wstring& argument)
	{
		if (!argument.empty() && argument.find_first_of(L" \t\"") == std::wstring::npos)
			return argument;

		std::wstring quoted = L"\"";
		size_t backslashes = 0;
		for (const wchar_t character : argument)
		{
			if (character == L'\\')
			{
				++backslashes;
				continue;
			}
			if (character == L'"')
			{
				quoted.append(backslashes * 2 + 1, L'\\');
				quoted.push_back(L'"');
				backslashes = 0;
				continue;
			}
			quoted.append(backslashes, L'\\');
			backslashes = 0;
			quoted.push_back(character);
		}
		quoted.append(backslashes * 2, L'\\');
		quoted.push_back(L'"');
		return quoted;
	}

	bool LooksLikeEngineRoot(const std::wstring& path)
	{
		return IsRegularFile(JoinPath(path, L"CMakeLists.txt"))
			&& IsRegularFile(JoinPath(JoinPath(path, L"Engine"), L"CMakeLists.txt"))
			&& IsRegularFile(JoinPath(JoinPath(path, L"Game"), L"CMakeLists.txt"));
	}

	std::wstring ReadEngineRootFile(const std::wstring& projectRoot)
	{
		std::ifstream stream(JoinPath(JoinPath(projectRoot, L".we"), L"engine-root.txt"), std::ios::binary);
		if (!stream)
			return {};
		std::string bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		if (bytes.size() >= 3
			&& static_cast<unsigned char>(bytes[0]) == 0xEF
			&& static_cast<unsigned char>(bytes[1]) == 0xBB
			&& static_cast<unsigned char>(bytes[2]) == 0xBF)
			bytes.erase(0, 3);
		if (const size_t newline = bytes.find_first_of("\r\n"); newline != std::string::npos)
			bytes.resize(newline);
		return CanonicalPath(NormalizePath(WideFromUtf8(bytes.c_str())));
	}
}

int WINAPI wWinMain(HINSTANCE /*instance*/, HINSTANCE /*previousInstance*/,
	LPWSTR /*commandLine*/, int /*showCommand*/)
{
	const ParsedCommandLine parsed = ParseCommandLine();
	if (parsed.projectFlagMissingValue)
	{
		ShowMessage(std::wstring(L"--project requires a project directory, for example:\n\n  ") + kRunnerName +
			L" --project \"D:\\MyGame\"", MB_ICONERROR);
		return kExitBadArguments;
	}
	if (parsed.engineFlagMissingValue)
	{
		ShowMessage(std::wstring(L"--engine requires an engine checkout directory, for example:\n\n  ") + kRunnerName +
			L" --engine \"E:\\WorldEngine\"", MB_ICONERROR);
		return kExitBadArguments;
	}

	std::wstring projectRoot = NormalizePath(parsed.project);
	if (projectRoot.empty())
		projectRoot = NormalizePath(ModuleDirectory());
	if (projectRoot.empty() || !IsDirectory(projectRoot))
	{
		ShowMessage(std::wstring(L"Project directory does not exist or cannot be determined:\n  ") +
			(projectRoot.empty() ? std::wstring(L"(directory containing the exe)") : projectRoot) +
			L"\n\nPlace " + kRunnerName + L" in the project root, or specify --project <dir>.",
			MB_ICONERROR);
		return kExitBadArguments;
	}

	std::wstring engineRoot;
	std::wstring engineRootSource;
	const std::wstring explicitEngine = NormalizePath(parsed.engine);
	const std::wstring environmentRoot = NormalizePath(EnvironmentVariable(L"WE_ROOT"));
	const std::wstring recordedRoot = ReadEngineRootFile(projectRoot);
	if (!explicitEngine.empty())
	{
		if (!LooksLikeEngineRoot(explicitEngine))
		{
			ShowMessage(L"--engine does not point to a WorldEngine checkout:\n  " + explicitEngine +
				L"\n\nThe directory must contain CMakeLists.txt, Engine\\CMakeLists.txt, and Game\\CMakeLists.txt.",
				MB_ICONERROR);
			return kExitEngineRootMissing;
		}
		engineRoot = explicitEngine;
		engineRootSource = L"--engine";
	}
	else if (!environmentRoot.empty())
	{
		if (!LooksLikeEngineRoot(environmentRoot))
		{
			ShowMessage(L"Environment variable WE_ROOT does not point to a WorldEngine checkout:\n  " + environmentRoot +
				L"\n\nThe directory must contain CMakeLists.txt, Engine\\CMakeLists.txt, and Game\\CMakeLists.txt.",
				MB_ICONERROR);
			return kExitEngineRootMissing;
		}
		engineRoot = environmentRoot;
		engineRootSource = L"environment variable WE_ROOT";
	}
	else if (!recordedRoot.empty())
	{
		if (LooksLikeEngineRoot(recordedRoot))
		{
			engineRoot = recordedRoot;
			engineRootSource = L".we\\engine-root.txt";
		}
	}
	if (engineRoot.empty())
	{
		const std::wstring relativeRoot = CanonicalPath(JoinPath(JoinPath(projectRoot, L".."), L".."));
		if (LooksLikeEngineRoot(relativeRoot))
		{
			engineRoot = relativeRoot;
			engineRootSource = L"relative layout ..\\..";
		}
	}
	if (engineRoot.empty())
	{
		std::wstring message = L"WorldEngine engine root not found (";
		message += kRunnerName;
		message += L").\n\nLookup order:\n";
		message += L"  1) --engine <dir>\n  2) environment variable WE_ROOT\n";
		message += L"  3) <project root>\\.we\\engine-root.txt\n  4) relative layout ..\\..\n\n";
		message += L"Project root:\n  " + projectRoot + L"\n\n";
		message += L"Write the engine checkout path into .we\\engine-root.txt, or pass --engine.";
		ShowMessage(message, MB_ICONERROR);
		return kExitEngineRootMissing;
	}

	const HostTarget& host = parsed.play ? kRuntimeHost : kEditorHost;
	const std::wstring outputDirectory = NormalizePath(WideFromUtf8(WLD_OUTPUT_DIR));
	const std::wstring buildType = NormalizePath(WideFromUtf8(WLD_BUILD_TYPE));
	const std::wstring targetDirectory =
		JoinPath(JoinPath(JoinPath(engineRoot, outputDirectory), host.Folder), buildType);
	const std::wstring targetExe = JoinPath(targetDirectory, host.ExeName);
	const std::wstring runtimeDll = JoinPath(targetDirectory, L"WorldRuntime.dll");

	if (!IsRegularFile(targetExe) || !IsRegularFile(runtimeDll))
	{
		std::wstring missing;
		if (!IsRegularFile(targetExe))
			missing += L"  " + targetExe + L"\n";
		if (!IsRegularFile(runtimeDll))
			missing += L"  " + runtimeDll + L"\n";
		ShowMessage(L"Missing " + std::wstring(host.Description) + L" executable:\n" + missing +
			L"\nBuild it in the engine repository (working directory = engine root):\n  cmake --build " + outputDirectory +
			L" --config " + buildType + L" --target " + host.CMakeName +
			L"\n\nEngine root: " + engineRoot + L" (source: " + engineRootSource +
			L")\nLaunch mode: " + (parsed.play ? L"--play (runtime)" : L"default (editor)"), MB_ICONERROR);
		return kExitTargetMissing;
	}

	std::wstring arguments = L"--project \"" + projectRoot + L"\"";
	for (const std::wstring& extra : parsed.passthrough)
		arguments += L" " + QuoteArgument(extra);
	const std::wstring commandLine = L"\"" + targetExe + L"\" " + arguments;

	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	std::wstring writableCommandLine = commandLine;
	const BOOL spawned = CreateProcessW(targetExe.c_str(), writableCommandLine.data(),
		nullptr, nullptr, FALSE, 0, nullptr, projectRoot.c_str(), &startup, &process);
	if (spawned)
	{
		CloseHandle(process.hThread);
		const DWORD waited = WaitForSingleObject(process.hProcess, INFINITE);
		DWORD childExitCode = 0;
		const BOOL read = GetExitCodeProcess(process.hProcess, &childExitCode);
		CloseHandle(process.hProcess);
		if (waited != WAIT_OBJECT_0 || !read)
			return kExitLaunchFailed;
		return static_cast<int>(childExitCode);
	}

	const DWORD createProcessError = GetLastError();
	const HINSTANCE shellResult = ShellExecuteW(nullptr, L"open", targetExe.c_str(),
		arguments.c_str(), projectRoot.c_str(), SW_SHOWNORMAL);
	if (reinterpret_cast<INT_PTR>(shellResult) <= 32)
	{
		ShowMessage(L"Failed to launch " + std::wstring(host.Description) + L":\n  " + targetExe +
			L"\n\nCreateProcess error: " + std::to_wstring(static_cast<unsigned long>(createProcessError)) +
			L"\nShellExecute error: " + std::to_wstring(reinterpret_cast<INT_PTR>(shellResult)) +
			L"\n\nProject: " + projectRoot, MB_ICONERROR);
		return kExitLaunchFailed;
	}
	return kExitOk;
}

#endif   // GAME_BUILD_DLL
