//
#include "World/Core/Thread/JobSystem.h"
#include "World/Gameplay/Runtime/SystemRegistry.h"
#include "World/Profiling/MemoryTrack.h"
#include "World/Profiling/ProfilingMacros.h"
#include "World/Profiling/Telemetry.h"
#include "World/Profiling/TraceBuffer.h"

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
	constexpr int kConcurrentThreads = 4;
	constexpr int kScopesPerThread = 200;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	using namespace World::Profiling;

	void SleepMs(int milliseconds)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
	}

	void RunFrame(int workMs = 0, int scopeCount = 3)
	{
		Telemetry::BeginFrame();
		if (workMs > 0)
			SleepMs(workMs);
		for (int i = 0; i < scopeCount; ++i)
		{
			WLD_TRACE_SCOPE("telemetry.test.scope");
		}
		Telemetry::EndFrame();
	}

	std::string ReadFileText(const std::string& path)
	{
		std::ifstream stream(path, std::ios::binary);
		if (!stream)
			throw std::runtime_error("cannot read trace file: " + path);
		std::ostringstream buffer;
		buffer << stream.rdbuf();
		return buffer.str();
	}

	size_t CountOccurrences(const std::string& text, const std::string& needle)
	{
		size_t count = 0;
		for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size()))
			++count;
		return count;
	}

	bool Contains(const std::string& text, const std::string& needle)
	{
		return text.find(needle) != std::string::npos;
	}
}

int main()
{
	try
	{
		Telemetry::Init();

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		{
			for (int i = 0; i < 60; ++i)
				RunFrame(0);
			for (int i = 0; i < 8; ++i)
				RunFrame(50);

			const Telemetry::StatsSnapshot snapshot = Telemetry::GetStats();
			std::printf("A: p50=%.2f p95=%.2f p99=%.2f max=%.2f jank=%u samples=%u\n",
				snapshot.Frame.P50Ms, snapshot.Frame.P95Ms, snapshot.Frame.P99Ms,
				snapshot.Frame.MaxMs, snapshot.Frame.JankCount, snapshot.Frame.SampleCount);
			CHECK(snapshot.Frame.SampleCount == 68);
			CHECK(snapshot.Frame.P50Ms > 0.0f);
			CHECK(snapshot.Frame.P50Ms < 5.0f);
			CHECK(snapshot.Frame.P95Ms >= 20.0f);
			CHECK(snapshot.Frame.P99Ms >= 20.0f);
			CHECK(snapshot.Frame.P99Ms >= snapshot.Frame.P95Ms);
			CHECK(snapshot.Frame.P95Ms >= snapshot.Frame.P50Ms);
			CHECK(snapshot.Frame.MaxMs >= 45.0f);
			CHECK(snapshot.Frame.P99Ms > snapshot.Frame.P50Ms * 4.0f);
			CHECK(snapshot.Frame.JankCount > 0);
			CHECK(snapshot.Frame.EmaFps > 0.0f);
			CHECK(snapshot.Frame.WindowFrames <= 3600);
		}

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		const std::string tracePath = "tmp/telemetry-tests/capture.json";
		std::error_code ec;
		std::filesystem::remove_all("tmp/telemetry-tests", ec);
		{
			Telemetry::CaptureDesc desc;
			desc.Frames = 4;
			desc.OutputPath = tracePath;
			CHECK(Telemetry::RequestCapture(desc));
			CHECK(!Telemetry::RequestCapture(desc));

			for (int i = 0; i < 4; ++i)
				RunFrame(0, 4);

			const Telemetry::CaptureStatus status = Telemetry::GetCaptureStatus();
			CHECK(!status.Active);
			CHECK(status.HasResult);
			CHECK(status.FramesCaptured == 4);
			CHECK(status.DroppedEvents == 0);
			CHECK(status.EventCount > 0);
			CHECK(status.LastError.empty());
			CHECK(status.OutputPath == tracePath);

			const std::string text = ReadFileText(tracePath);
			CHECK(Contains(text, "\"schemaVersion\":2"));
			CHECK(Contains(text, "\"droppedEvents\":0"));
			CHECK(Contains(text, "\"process_name\""));
			CHECK(Contains(text, "\"thread_name\""));
			CHECK(CountOccurrences(text, "\"name\":\"Frame\"") == 4);
			CHECK(CountOccurrences(text, "\"name\":\"frameUs\"") == 4);
			CHECK(CountOccurrences(text, "\"cat\":\"scope\"") == 16);
			CHECK(Contains(text, "telemetry.test.scope"));
		}

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		{
			Telemetry::CaptureDesc desc;
			desc.Frames = 3;
			desc.OutputPath = "tmp/telemetry-tests/overflow.json";
			desc.Capacity = TraceBuffer::kSmallCapacity;
			CHECK(Telemetry::RequestCapture(desc));
			for (int frame = 0; frame < 3; ++frame)
			{
				Telemetry::BeginFrame();
				for (int i = 0; i < 4000; ++i)
				{
					WLD_TRACE_SCOPE("telemetry.test.flood");
				}
				Telemetry::EndFrame();
			}
			const Telemetry::CaptureStatus status = Telemetry::GetCaptureStatus();
			CHECK(status.HasResult);
			CHECK(status.DroppedEvents > 0);
			const std::string text = ReadFileText(status.OutputPath);
			CHECK(Contains(text, "\"droppedEvents\":"));
			CHECK(!Contains(text, "\"droppedEvents\":0"));
		}

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		{
			Telemetry::CaptureDesc desc;
			desc.Frames = 1;
			desc.OutputPath = "tmp/telemetry-tests/concurrent.json";
			CHECK(Telemetry::RequestCapture(desc));

			Telemetry::BeginFrame();
			std::vector<std::thread> workers;
			for (int t = 0; t < kConcurrentThreads; ++t)
				workers.emplace_back([]()
					{
						WLD_TRACE_THREAD_NAME("Worker");
						for (int i = 0; i < kScopesPerThread; ++i)
						{
							WLD_TRACE_SCOPE("telemetry.test.parallel");
						}
					});
			for (std::thread& worker : workers)
				worker.join();
			Telemetry::EndFrame();

			const Telemetry::CaptureStatus status = Telemetry::GetCaptureStatus();
			CHECK(status.HasResult);
			CHECK(status.DroppedEvents == 0);
			const std::string text = ReadFileText(status.OutputPath);
			CHECK(CountOccurrences(text, "telemetry.test.parallel") == kConcurrentThreads * kScopesPerThread);
		}

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		{
			Telemetry::CaptureDesc desc;
			desc.Frames = 1;
			desc.OutputPath = "tmp/telemetry-tests/reuse-a.json";
			CHECK(Telemetry::RequestCapture(desc));
			RunFrame(0, 2);
			const uint64_t firstEvents = Telemetry::GetCaptureStatus().EventCount;
			CHECK(firstEvents > 0);

			desc.OutputPath = "tmp/telemetry-tests/reuse-b.json";
			CHECK(Telemetry::RequestCapture(desc));
			RunFrame(0, 2);
			const uint64_t secondEvents = Telemetry::GetCaptureStatus().EventCount;
			CHECK(secondEvents == firstEvents);
		}

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		{
			Telemetry::CaptureDesc desc;
			desc.Frames = 1000;
			desc.OutputPath = "tmp/telemetry-tests/cancelled.json";
			CHECK(Telemetry::RequestCapture(desc));
			RunFrame(0, 1);
			CHECK(Telemetry::GetCaptureStatus().Active);
			Telemetry::CancelCapture();
			CHECK(!Telemetry::GetCaptureStatus().Active);
			CHECK(!std::filesystem::exists("tmp/telemetry-tests/cancelled.json"));
		}

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		{
			const Telemetry::StatsSnapshot snapshotMemory = Telemetry::GetStats();
			const std::string json = Telemetry::DescribeStatsJson();
			CHECK(Contains(json, "\"frameIndex\":"));
			CHECK(Contains(json, "\"frameMs\":{"));
			CHECK(Contains(json, "\"p99\":"));
			CHECK(Contains(json, "\"jank\":"));
			CHECK(Contains(json, "\"mem\":{\"collected\":true"));
			CHECK(snapshotMemory.Memory.Collected);
			CHECK(snapshotMemory.Memory.CpuTotalBytes >= 0);
			CHECK(snapshotMemory.Memory.GpuResidentBytes >= 0);
			CHECK(Contains(json, "\"capture\":{"));
			const std::string text = Telemetry::DescribeStatsText();
			CHECK(Contains(text, "Frame "));
		}

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		{
			using namespace World::Gameplay;
			World::JobSystem::Init();
			CHECK(World::JobSystem::IsRunning());

			SystemRegistry registry;
			SystemDesc serial;
			serial.Name = "telemetry.test.system.serial";
			serial.Phase = SystemPhase::Update;
			CHECK(registry.Register(serial, [](World::Timestep) {}));

			SystemDesc parallelA;
			parallelA.Name = "telemetry.test.system.parallelA";
			parallelA.Phase = SystemPhase::Update;
			parallelA.ParallelSafe = true;
			CHECK(registry.Register(parallelA, [](World::Timestep) {}));

			SystemDesc parallelB;
			parallelB.Name = "telemetry.test.system.parallelB";
			parallelB.Phase = SystemPhase::Update;
			parallelB.ParallelSafe = true;
			CHECK(registry.Register(parallelB, [](World::Timestep) {}));

			Telemetry::CaptureDesc desc;
			desc.Frames = 1;
			desc.OutputPath = "tmp/telemetry-tests/systems.json";
			CHECK(Telemetry::RequestCapture(desc));

			Telemetry::BeginFrame();
			const uint32_t executed = registry.RunPhase(SystemPhase::Update, World::Timestep(1.0f / 60.0f));
			Telemetry::EndFrame();

			CHECK(executed == 3);
			const Telemetry::CaptureStatus status = Telemetry::GetCaptureStatus();
			CHECK(status.HasResult);
			CHECK(status.DroppedEvents == 0);

			const std::string text = ReadFileText(status.OutputPath);
			CHECK(Contains(text, "telemetry.test.system.serial"));
			CHECK(Contains(text, "telemetry.test.system.parallelA"));
			CHECK(Contains(text, "telemetry.test.system.parallelB"));
			CHECK(CountOccurrences(text, "\"cat\":\"scope\"") >= 3);
			CHECK(Contains(text, "systems.executed"));

			World::JobSystem::Shutdown();
		}

		// ---------------------------------------------------------------
		// ---------------------------------------------------------------
		{
			using namespace World::Profiling;

			Telemetry::CaptureDesc desc;
			desc.Frames = 0;
			desc.OutputPath = "tmp/telemetry-tests/noalloc.json";
			CHECK(Telemetry::RequestCapture(desc));
			CHECK(Telemetry::GetStats().Capture.Active);

			Telemetry::BeginFrame();
			WLD_TRACE_SCOPE("telemetry.test.warmup");
			WLD_TRACE_COUNTER("telemetry.test.warmup", 1);
			Telemetry::EndFrame();

			CHECK(Telemetry::GetStats().Capture.Active);

			const uint64_t before = MemoryTrack::LiveAllocationCount();
			const uint64_t beforeBytes = MemoryTrack::HeapLiveBytes();

			Telemetry::BeginFrame();
			for (int i = 0; i < 2000; ++i)
			{
				WLD_TRACE_SCOPE("telemetry.test.noalloc");
				WLD_TRACE_COUNTER("telemetry.test.noalloc", i);
			}
			Telemetry::EndFrame();

			const uint64_t after = MemoryTrack::LiveAllocationCount();
			const uint64_t afterBytes = MemoryTrack::HeapLiveBytes();

			CHECK(after == before);
			CHECK(afterBytes == beforeBytes);

			CHECK(Telemetry::GetStats().Capture.EventCount > 2000);
			Telemetry::CancelCapture();
		}

		Telemetry::Shutdown();
		std::printf("telemetry tests passed\n");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "telemetry tests FAILED: %s\n", error.what());
		return 1;
	}
}
