#pragma once

#include "World/Ai/CommandRegistry.h"
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace World
{
	// All document access and job transitions happen on the editor thread.
	class UiArtJobs final
	{
	public:
		using Args = std::map<std::string, std::string>;
		using Register = std::function<void(const std::string&, const std::string&, Ai::CommandEffect, const std::string&)>;
		static void RegisterCommands(const Register& add);
		static bool Execute(const std::string& cmd, const Args& args, std::string& result, std::string& error);
		static void SetSelection(const std::filesystem::path& path, const std::vector<std::string>& nodeKeys);
		static std::string CurrentJobId();
		static std::vector<std::string> ProjectJobs();
		static std::string TargetLabel(const std::string& jobId);
		static std::filesystem::path PreviewPath(const std::string& jobId);
		static std::string Status(const std::string& jobId);
		static std::string Diagnostic(const std::string& jobId);
		static bool ServiceConfigured();
		static void Poll();
	};
}
