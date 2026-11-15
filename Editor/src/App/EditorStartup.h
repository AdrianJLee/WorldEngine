#pragma once

#include <string>

namespace World::Editor
{
	void SetStartupScenePath(const std::string& path);
	const std::string& StartupScenePath();
	void SetAiControlPort(int port);
	int AiControlPort();
}
