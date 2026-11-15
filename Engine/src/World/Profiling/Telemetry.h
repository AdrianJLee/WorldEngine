#pragma once

#include "World/Core/Export.h"
#include "World/Profiling/TraceBuffer.h"
#include "World/Profiling/TraceEvents.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace World::Profiling
{
	// ---------------------------------------------------------------------------
	//
	//
	//
	// ---------------------------------------------------------------------------
	class WLD_API Telemetry
	{
	public:
		struct FrameStats
		{
			float LastMs = 0.0f;
			float MaxMs = 0.0f;
			float P50Ms = -1.0f;
			float P95Ms = -1.0f;
			float P99Ms = -1.0f;
			float EmaFps = 0.0f;
			uint32_t SampleCount = 0;
			uint32_t WindowFrames = 0;
			uint32_t JankCount = 0;
			float JankThresholdMs = -1.0f;
			bool Overflowed = false;
		};

		struct CaptureDesc
		{
			uint32_t Frames = 0;
			std::string OutputPath;
			bool IncludeCounters = true;
			uint32_t Capacity = 0;           // 0 = TraceBuffer::kDefaultCapacity
		};

		struct CaptureStatus
		{
			bool Active = false;
			bool HasResult = false;
			uint32_t FramesRequested = 0;
			uint32_t FramesCaptured = 0;
			uint64_t DroppedEvents = 0;
			uint64_t EventCount = 0;
			std::string OutputPath;
			std::string LastError;
		};

		struct MemoryStats
		{
			bool Collected = false;
			int64_t CpuTotalBytes = -1;
			int64_t CpuPeakBytes = -1;
			int64_t GpuResidentBytes = -1;
		};

		struct StatsSnapshot
		{
			uint64_t FrameIndex = 0;
			FrameStats Frame;
			MemoryStats Memory;
			CaptureStatus Capture;
			uint64_t ScopeEventsThisFrame = 0;
		};

		static Telemetry& Get();

		static void Init();
		static void Shutdown();

		static void BeginFrame();
		static void EndFrame();

		static void PushScope(const char* name) noexcept;
		static void PopScope(const char* name) noexcept;
		static void SetCounter(const char* name, int64_t value) noexcept;
		static void SetThreadName(const char* name);

		static bool StatsLogEnabled() noexcept { return Get().m_StatsLogEnabled; }

		static size_t CollectFrameHistory(float* out, size_t capacity);
		static void LogStatsIfDue(double nowSeconds);
		static bool CaptureEnabled() noexcept
		{
			return Get().m_Enabled.load(std::memory_order_relaxed);
		}

		static bool RequestCapture(const CaptureDesc& desc);
		static void CancelCapture();
		static CaptureStatus GetCaptureStatus();

		static StatsSnapshot GetStats();
		static std::string DescribeStatsJson();
		static std::string DescribeStatsText();

	private:
		Telemetry() = default;
		Telemetry(const Telemetry&) = delete;
		Telemetry& operator=(const Telemetry&) = delete;

		void BeginFrameImpl();
		void EndFrameImpl();
		void BeginCapture(const CaptureDesc& desc);
		void FinishCapture();
		void ReadTelemetryEnv();
		void RecordFrameSample(float ms);
		void RecomputePercentiles();
		float PercentileMs(double fraction) const;

		struct CaptureRuntime
		{
			TraceBuffer Buffer;
			bool Active = false;
			uint32_t FramesRequested = 0;
			uint32_t FramesCaptured = 0;
			uint64_t EventCount = 0;
			CaptureDesc Desc;
		};

		CaptureRuntime m_Capture;
		std::atomic<bool> m_Enabled { false };

		uint64_t m_FrameIndex = 0;
		uint64_t m_FrameStartUs = 0;
		uint64_t m_EventsThisFrame = 0;
		uint64_t m_FrameEventStart = 0;
		bool m_EnvChecked = false;
		bool m_StatsLogEnabled = false;
		double m_MemoryDumpInterval = 0.0;
		double m_LastMemoryDump = 0.0;
		std::string m_MemoryDumpPath;
		uint32_t m_MemoryDumpCount = 0;
		double m_StatsLogInterval = 2.0;
		double m_LastStatsLog = 0.0;		bool m_Initialized = false;

		static constexpr uint32_t kFrameRingCapacity = 3600; // 60s @60fps
		static constexpr uint32_t kHistogramBuckets = 512;   // 512 × 0.25ms = 0..128ms
		static constexpr float kHistogramBucketMs = 0.25f;

		float m_FrameRing[kFrameRingCapacity] = {};
		uint32_t m_FrameRingCount = 0;
		uint32_t m_FrameRingWrite = 0;
		uint32_t m_Histogram[kHistogramBuckets] = {};
		uint32_t m_HistogramOverflow = 0;
		uint32_t m_HistogramSamples = 0;

		FrameStats m_Frame;
		uint32_t m_JankBaselineTimer = 0;

		MemoryStats m_Memory;
		CaptureStatus m_LastCapture;
	};

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------
	class TraceScope
	{
	public:
		explicit TraceScope(const char* name) noexcept
			: m_Name(name), m_Active(name != nullptr && Telemetry::CaptureEnabled())
		{
			if (m_Active)
				Telemetry::PushScope(m_Name);
		}

		~TraceScope()
		{
			if (m_Active)
				Telemetry::PopScope(m_Name);
		}

		TraceScope(const TraceScope&) = delete;
		TraceScope& operator=(const TraceScope&) = delete;

	private:
		const char* m_Name;
		bool m_Active;
	};
}
