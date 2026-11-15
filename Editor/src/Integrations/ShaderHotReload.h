#pragma once

#include "World/Renderer/MaterialSurface.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace World::Editor
{
	//
	//
	class ShaderHotReload
	{
	public:
		ShaderHotReload() = default;
		~ShaderHotReload();

		ShaderHotReload(const ShaderHotReload&) = delete;
		ShaderHotReload& operator=(const ShaderHotReload&) = delete;

		void Enqueue(const std::string& logicalPath);

		void Pump();

		void Shutdown();

	private:
		struct CompileRequest
		{
			uint64_t Serial = 0;
			std::string LogicalPath;
			std::string Source;
			SurfaceShaderBackend Backend = SurfaceShaderBackend::VulkanSpirV;
			std::vector<std::filesystem::path> IncludeRoots;
		};

		struct CompileOutcome
		{
			uint64_t Serial = 0;
			std::string LogicalPath;
			bool Success = false;
			SurfaceArtifact Artifact;
			std::string Error;
			double ElapsedMilliseconds = 0.0;
		};

		void WorkerLoop();

		std::thread m_Worker;
		std::mutex m_Mutex;
		std::condition_variable m_Cv;
		std::unordered_map<std::string, CompileRequest> m_Pending;
		std::deque<std::string> m_PendingOrder;
		std::unordered_map<std::string, CompileOutcome> m_Ready;
		std::deque<std::string> m_ReadyOrder;
		uint64_t m_Serial = 0;
		bool m_Shutdown = false;
	};
}
