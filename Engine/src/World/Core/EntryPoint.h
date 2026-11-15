#pragma once
#ifdef WLD_PLATFORM_WINDOWS
extern World::Application* World::CreateApplication(World::WorldContext& context);

#include "World/Core/RuntimeContract.h"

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
			"[WorldEngine] 宿主程序与 WorldRuntime.dll 不是同一次构建出来的(Engine/Scene 布局不一致)。\n"
			"[WorldEngine] 请重新构建整个引擎(例如 cmake --build build/x64-Debug --config Debug),\n"
			"[WorldEngine] 不要只重建 Editor/Runtime —— 增量构建漏掉的头文件改动会让两侧成员偏移错位。\n");
		WLD_CORE_CRITICAL("[runtime-contract] host/runtime layout mismatch; rebuild the whole engine");
		return 3;
	}

	World::WorldContext context;

	auto app = World::CreateApplication(context);
	app->Run();
	delete app;
}
#endif
