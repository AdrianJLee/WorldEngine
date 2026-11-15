#pragma once

#include "World/Profiling/TraceEvents.h"

#include <cstdint>
#include <string>

namespace World::Profiling
{
	// ---------------------------------------------------------------------------
	//
	//
	// ---------------------------------------------------------------------------
	inline constexpr uint32_t kMaxThreads = 64;

	struct TraceWriteRequest
	{
		const TraceEvent* Events = nullptr;
		uint32_t EventCount = 0;
		uint64_t DroppedEvents = 0;
		const TraceMeta* Meta = nullptr;
		uint32_t MetaCount = 0;
		const char* ThreadNames[kMaxThreads] = {};
		uint32_t ThreadNameCount = 0;
		uint32_t SchemaVersion = kSchemaVersion;
	};

	bool WriteChromeTrace(const std::string& path, const TraceWriteRequest& request, std::string* error);
}
