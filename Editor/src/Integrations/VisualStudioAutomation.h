#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace World::Editor
{
	struct RunningVisualStudio
	{
		std::wstring Root;
		std::wstring Solution;
		unsigned long Pid = 0;
		unsigned Version = 0;
	};

	std::vector<RunningVisualStudio> EnumerateRunningVisualStudio(unsigned timeoutMs = 3000);

	bool FindRunningVisualStudioFor(const std::vector<RunningVisualStudio>& instances,
		const std::filesystem::path& absFile, RunningVisualStudio* out);

	bool OpenFileInRunningVisualStudio(const RunningVisualStudio& instance,
		const std::filesystem::path& absFile, std::string* error, unsigned timeoutMs = 3000);
}
