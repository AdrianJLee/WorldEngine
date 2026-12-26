#pragma once
#ifdef WLD_PLATFORM_WINDOWS
extern World::Application* World::CreateApplication(World::WorldContext& context);

#include "World/Core/RuntimeContract.h"
#include "World/Core/Thread/FrameScheduling.h"

#include <cstdio>
#include <windows.h>

int main(int argc, char** argv)
{
#if defined(_WIN32)
	::SetConsoleOutputCP(CP_UTF8);
	::SetConsoleCP(CP_UTF8);
#endif
	World::Log::Init();

	if (!WE_RUNTIME_LAYOUT_MATCHES())
	{
		std::fprintf(stderr,
			"[WorldEngine] WorldRuntime.dll .\n"
			"[WorldEngine] ,\n"
			"[WorldEngine] Editor/Runtime —— .\n");
		WLD_CORE_CRITICAL("[runtime-contract] host/runtime layout mismatch; rebuild the whole engine");
		return 3;
	}

	World::WorldContext context;

	auto app = World::CreateApplication(context);
	if (!app)
		return 1;
	World::FrameScheduling::RunHost(*app);
	delete app;
}
#endif
