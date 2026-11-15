#pragma once

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>
#include <thread>

namespace World::Editor
{
	//
	//
	//
	class ProjectBuildRunner
	{
	public:
		ProjectBuildRunner() = default;
		~ProjectBuildRunner();

		ProjectBuildRunner(const ProjectBuildRunner&) = delete;
		ProjectBuildRunner& operator=(const ProjectBuildRunner&) = delete;

		bool Start(const std::filesystem::path& projectRoot, const std::string& engineRoot,
			const std::string& configuration, std::string* error = nullptr);

		//
		//     `cmake --build <buildDir> --config <cfg> --target <target> --parallel`;
		//     `cmake -S <sourceDir> -B <buildDir> -G "Visual Studio 18 2026" -A x64
		//
		bool StartCMakeTarget(const std::filesystem::path& sourceDir,
			const std::filesystem::path& buildDir, const std::string& target,
			const std::string& configuration, const std::string& engineRoot,
			std::string* error = nullptr);

		void Poll();

		bool IsRunning() const { return m_Running; }
		bool HasResult() const { return m_HasResult; }
		int ExitCode() const { return m_ExitCode; }
		const std::string& OutputTail() const { return m_OutputTail; }

		void Shutdown();

		static constexpr std::size_t kTailLines = 40;

	private:
		struct Outcome
		{
			int ExitCode = -1;
			std::string Tail;
		};

		void JoinWorker();
		void CloseChildHandles();
		bool StartCommand(const std::wstring& commandLine, const std::filesystem::path& workingDirectory,
			const std::string& description, std::string* error);

		std::thread m_Worker;
		std::atomic<bool> m_Finished { false };
		Outcome m_Outcome;

		void* m_ProcessHandle = nullptr;
		void* m_JobHandle = nullptr;
		void* m_PipeReadHandle = nullptr;

		bool m_Running = false;
		bool m_HasResult = false;
		int m_ExitCode = -1;
		std::string m_OutputTail;
	};
}
