#pragma once

#include <atomic>
#include <filesystem>
#include <future>
#include <chrono>
#include <memory>
#include <string>

namespace World
{
	struct NetworkPublishScan;

	// One job per panel. The worker only sees a snapshot of the request and the
	// cancellation flag. WUI, project selection and localization stay on the UI thread.
	class NetworkPublish
	{
	public:
		enum class Phase { Ready, Compiling, Publishing, Compiled, Published, Stale, Failed };
		enum class Error { None, Project, Python, Tool, Build, Module, Destination, Launch, Protocol, Package, Inventory };
		struct Inputs
		{
			std::filesystem::path Project;
			std::string Startup, Origin, Stamp, OutputStamp;
			bool Protocol = false, Generated = false, Services = false, Module = false, ProtocolOld = false;
		};
		struct Result
		{
			Error Failure = Error::None;
			std::filesystem::path Output;
			size_t Files = 0, Entries = 0, Scripts = 0;
			std::string Stamp;
			std::string OutputStamp;
		};

		NetworkPublish();
		~NetworkPublish();
		void Submit(bool compile, int role, bool native);
		void Poll();
		const Inputs& SavedInputs() const { return m_Inputs; }
		std::string StatusText(bool dirty) const;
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
		Inputs m_Inputs;
		// Each submission has its own digest cache. A superseded inspector may
		// finish in the background but can never write the next job's cache.
		std::shared_ptr<NetworkPublishScan> m_Scan;
		std::future<Inputs> m_Inspection;
		std::chrono::steady_clock::time_point m_NextCheck {};
		uint64_t m_Revision = 0, m_InspectRevision = 0;
	};
}
