#pragma once

#include "World/Core/Export.h"

#include <chrono>
#include <cstdint>

namespace World
{
	class Application;
	// Private to the host frame loop and its job pool. Library callers,
	// importers and jobs running on other threads cannot opt the host in.
	class FrameScheduling final
	{
	public:
		FrameScheduling(const FrameScheduling&) = delete;
		FrameScheduling& operator=(const FrameScheduling&) = delete;

		// Only the engine's executable entry point owns its calling thread.
		// Embedders keep the ordinary Application::Run contract.
		static WLD_API void RunHost(Application& app);
		static void RequestInteractiveWork();
		static void EndFrame(bool suspended);

	private:
		FrameScheduling();
		~FrameScheduling();
		void SetInteractive(bool enable);
		std::chrono::steady_clock::time_point m_Deadline {};
		uint64_t m_Generation = 0;
		uint64_t m_Workers = 0;
		bool m_Host = false, m_Active = false;
	};
}
