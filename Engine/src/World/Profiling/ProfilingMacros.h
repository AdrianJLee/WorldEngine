#pragma once

// =============================================================================
//
//
// =============================================================================

#include "World/Profiling/MemoryTrack.h"
#include "World/Profiling/Telemetry.h"

#define WLD_TELEMETRY_CONCAT_INNER(a, b) a##b
#define WLD_TELEMETRY_CONCAT(a, b) WLD_TELEMETRY_CONCAT_INNER(a, b)

#ifndef WLD_TELEMETRY_ENABLED
#define WLD_TELEMETRY_ENABLED 1
#endif

#if WLD_TELEMETRY_ENABLED

#define WLD_TRACE_SCOPE(name) \
	::World::Profiling::TraceScope WLD_TELEMETRY_CONCAT(_wldTraceScope_, __COUNTER__)(name)

#define WLD_TRACE_FUNCTION() WLD_TRACE_SCOPE(__FUNCTION__)

#define WLD_TRACE_COUNTER(name, value) \
	::World::Profiling::Telemetry::SetCounter(name, static_cast<int64_t>(value))

#define WLD_TRACE_THREAD_NAME(name) ::World::Profiling::Telemetry::SetThreadName(name)

#define WLD_MEM_TAG(name) \
	::World::Profiling::MemoryTrack::MemoryTagScope WLD_TELEMETRY_CONCAT(_wldMemTag_, __COUNTER__)(name)

#else

#define WLD_TRACE_SCOPE(name) ((void)0)
#define WLD_TRACE_FUNCTION() ((void)0)
#define WLD_TRACE_COUNTER(name, value) ((void)0)
#define WLD_TRACE_THREAD_NAME(name) ((void)0)
#define WLD_MEM_TAG(name) ((void)0)

#endif
