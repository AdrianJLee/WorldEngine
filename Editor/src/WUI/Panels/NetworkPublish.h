#pragma once

#include <atomic>
#include <filesystem>
#include <future>

namespace World
{
	// One job per panel. The worker only sees a snapshot of the request and the
	// cancellation flag. WUI, project selection and localization stay on the UI thread.
	class NetworkPublish
	{
	public:
		enum class Phase { Ready, Compiling, Publishing, Compiled, Published, Failed };
		enum class Error { None, Project, Python, Tool, Build, Module, Destination, Launch, Protocol, Package, Inventory };
		struct Result
		{
			Error Failure = Error::None;
			std::filesystem::path Output;
			size_t Files = 0, Entries = 0, Scripts = 0;
		};

		NetworkPublish();
		~NetworkPublish();
		void Submit(bool compile, int role, bool native);
		void Poll();
		void Reset();
		bool Busy() const { return m_Work.valid(); }
		Phase State() const { return m_Phase; }
		const Result& Last() const { return m_Result; }
		const std::filesystem::path& ModulePath() const { return m_Module; }

	private:
		std::filesystem::path m_Project, m_Module;
		Phase m_Phase = Phase::Ready;
		Result m_Result;
		std::atomic_bool m_Stop { false };
		std::future<Result> m_Work;
	};
}
