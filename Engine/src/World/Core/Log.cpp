#include "wldpch.h"
#include "World/Core/Log.h"

#include "spdlog/sinks/base_sink.h"
#include "spdlog/sinks/rotating_file_sink.h"
#include "spdlog/sinks/stdout_color_sinks.h"

#include <clocale>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace World
{
	namespace
	{
		struct RecentLogBuffer
		{
			std::mutex Mutex;
			std::deque<std::string> Lines;
			size_t Capacity = 400;
		};

		RecentLogBuffer& Buffer()
		{
			static RecentLogBuffer buffer;
			return buffer;
		}

		class RecentLinesSink : public spdlog::sinks::base_sink<std::mutex>
		{
		public:
		protected:
			void sink_it_(const spdlog::details::log_msg& msg) override
			{
				spdlog::memory_buf_t formatted;
				formatter_->format(msg, formatted);
				std::string line(formatted.data(), formatted.size());
				while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
					line.pop_back();
				RecentLogBuffer& buffer = Buffer();
				std::lock_guard<std::mutex> guard(buffer.Mutex);
				buffer.Lines.push_back(std::move(line));
				while (buffer.Lines.size() > buffer.Capacity)
					buffer.Lines.pop_front();
			}

			void flush_() override {}
		};
	}

	std::shared_ptr<spdlog::logger> Log::s_CoreLogger;
	std::shared_ptr<spdlog::logger> Log::s_ClientLogger;

	std::vector<std::string> Log::RecentLines(size_t maxLines)
	{
		RecentLogBuffer& buffer = Buffer();
		std::lock_guard<std::mutex> guard(buffer.Mutex);
		std::vector<std::string> lines;
		const size_t count = std::min(maxLines, buffer.Lines.size());
		lines.assign(buffer.Lines.end() - static_cast<std::ptrdiff_t>(count), buffer.Lines.end());
		return lines;
	}

	void Log::Init()
	{
#if defined(_WIN32)
		::SetConsoleOutputCP(CP_UTF8);
		::SetConsoleCP(CP_UTF8);
#endif
		std::setlocale(LC_ALL, ".UTF-8");

		spdlog::set_pattern("%^[%T] %n: %v%$");
		std::shared_ptr<RecentLinesSink> recent = std::make_shared<RecentLinesSink>();
		recent->set_pattern("%^[%T] %n: %v%$");
		std::set_terminate([]()
		{
			try
			{
				throw;
			}
			catch (const std::exception& exception)
			{
				WLD_CORE_CRITICAL("std::terminate: unhandled exception: {0}", exception.what());
			}
			catch (...)
			{
				WLD_CORE_CRITICAL("std::terminate: unhandled non-standard exception");
			}
			std::abort();
		});
		spdlog::level::level_enum defaultLevel = spdlog::level::info;
		if (const char* envLevel = std::getenv("WLD_LOG_LEVEL"))
		{
			std::string val = envLevel;
			if (val == "trace") defaultLevel = spdlog::level::trace;
			else if (val == "debug") defaultLevel = spdlog::level::debug;
			else if (val == "info") defaultLevel = spdlog::level::info;
			else if (val == "warn") defaultLevel = spdlog::level::warn;
			else if (val == "err" || val == "error") defaultLevel = spdlog::level::err;
		}

		s_CoreLogger = spdlog::stdout_color_mt("WE");
		s_CoreLogger->set_level(defaultLevel);
		s_CoreLogger->sinks().push_back(recent);
		s_CoreLogger->flush_on(spdlog::level::warn);

		s_ClientLogger = spdlog::stdout_color_mt("APP");
		s_ClientLogger->set_level(defaultLevel);
		s_ClientLogger->flush_on(spdlog::level::err);

		const char* request = std::getenv("WLD_LOG_FILE");
		if (request && request[0] == '0' && request[1] == '\0')
			return;
		std::filesystem::path logPath;
		if (request && request[0])
			logPath = request;
		if (logPath.empty())
		{
			wchar_t modulePath[MAX_PATH] = {};
			const DWORD length = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
			std::filesystem::path exePath = length ? std::filesystem::path(modulePath) : std::filesystem::path("Editor");
			logPath = std::filesystem::path(WLD_OUTPUT_DIR) / (exePath.stem().string() + ".log");
		}
		try
		{
			std::error_code ec;
			if (!std::filesystem::exists(logPath, ec) || std::filesystem::file_size(logPath, ec) == 0)
			{
				std::filesystem::create_directories(logPath.parent_path(), ec);
				std::ofstream bomFile(logPath, std::ios::binary);
				if (bomFile.is_open())
				{
					const unsigned char bom[] = { 0xEF, 0xBB, 0xBF };
					bomFile.write(reinterpret_cast<const char*>(bom), sizeof(bom));
					bomFile.close();
				}
			}
			else
			{
				std::ifstream checkFile(logPath, std::ios::binary);
				unsigned char header[3] = {};
				checkFile.read(reinterpret_cast<char*>(header), 3);
				checkFile.close();
				if (!(header[0] == 0xEF && header[1] == 0xBB && header[2] == 0xBF))
				{
					std::ifstream inFile(logPath, std::ios::binary);
					std::string content((std::istreambuf_iterator<char>(inFile)), std::istreambuf_iterator<char>());
					inFile.close();
					std::ofstream outFile(logPath, std::ios::binary | std::ios::trunc);
					const unsigned char bom[] = { 0xEF, 0xBB, 0xBF };
					outFile.write(reinterpret_cast<const char*>(bom), sizeof(bom));
					outFile.write(content.data(), content.size());
					outFile.close();
				}
			}

			auto fileSink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
				logPath.string(), 5 * 1024 * 1024, 3);
			fileSink->set_pattern("%^[%Y-%m-%d %T] %n: %v%$");
			fileSink->set_level(spdlog::level::trace);
			s_CoreLogger->sinks().push_back(fileSink);
			s_ClientLogger->sinks().push_back(fileSink);
			WLD_CORE_INFO("Log file: {0}", logPath.string());
		}
		catch (const std::exception& exception)
		{
			WLD_CORE_WARN("Log file unavailable ({0}): {1}", logPath.string(), exception.what());
		}
	}
}
