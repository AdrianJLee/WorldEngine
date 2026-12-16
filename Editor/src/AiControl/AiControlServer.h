#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <condition_variable>

namespace World::Editor
{
	//
	class AiControlServer
	{
	public:
		using Args = std::map<std::string, std::string>;
		using Handler = std::function<bool(const std::string& cmd, const Args& args,
			std::string& result, std::string& error)>;

		static bool ParseFlatJson(const std::string& text, Args* fields, std::string* error);

		AiControlServer() = default;
		~AiControlServer();

		bool Start(uint16_t port, Handler handler);
		void Stop();
		bool Running() const { return m_Running.load(); }
		uint16_t Port() const { return m_Port; }
		bool HasPending() const;

		void Pump();
		// Called only by an otherwise idle headless host, on the pump thread.
		void WaitForActivity();

	private:
		struct Request
		{
			uint64_t Seq = 0;
			std::string Command;
			Args Arguments;
			std::string Response;
			bool Done = false;
			std::mutex Mutex;
			std::condition_variable Cv;
		};

		void ListenLoop();
		void SessionLoop(void* clientSocket);

		static constexpr uintptr_t kInvalidSocket = static_cast<uintptr_t>(~0ull);

		Handler m_Handler;
		std::atomic<bool> m_Running { false };
		uint16_t m_Port = 0;
		uintptr_t m_ListenSocket = kInvalidSocket;
		std::thread m_ListenThread;
		mutable std::mutex m_QueueMutex;
		std::condition_variable m_QueueCv;
		std::deque<std::shared_ptr<Request>> m_Queue;
		std::chrono::steady_clock::time_point m_LastActivity {};
	};
}
