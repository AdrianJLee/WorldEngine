#include "World/Core/Log.h"
#include "World/Core/RuntimeContract.h"
#include "World/Core/WorldContext.h"
#include "World/Gameplay/Runtime/ServerBootstrap.h"
#include "World/Scene/Scene.h"

#include <windows.h>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	BOOL WINAPI OnConsoleEvent(DWORD event)
	{
		if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
			return FALSE;
		World::Gameplay::RequestServerStop();
		return TRUE;
	}
}

int wmain(int argc, wchar_t** argv)
{
	World::Log::Init();
	if (!WE_RUNTIME_LAYOUT_MATCHES())
	{
		WLD_CORE_CRITICAL("[server] WorldRuntime.dll layout or module ABI mismatch");
		return 3;
	}
	try
	{
		std::vector<std::string> arguments;
		std::vector<char*> utf8;
		arguments.reserve(argc);
		for (int i = 0; i < argc; ++i)
			arguments.push_back(std::filesystem::path(argv[i]).u8string());
		for (auto& argument : arguments)
			utf8.push_back(argument.data());
		utf8.push_back(nullptr);

		wchar_t path[32768];
		const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
		if (!length || length >= ARRAYSIZE(path))
			throw std::runtime_error("cannot locate WorldServer executable");
		const auto directory = std::filesystem::path(path).parent_path().u8string();
		SetConsoleCtrlHandler(OnConsoleEvent, TRUE);
		return World::Gameplay::RunDedicatedServer(argc, utf8.data(), directory.c_str());
	}
	catch (const std::exception& error)
	{
		WLD_CORE_ERROR("[server] {0}", error.what());
		return 1;
	}
}
