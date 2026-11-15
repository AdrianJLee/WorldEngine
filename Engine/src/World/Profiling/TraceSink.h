#pragma once

#include "World/Core/Export.h"
#include "World/Profiling/TraceWriter.h"

#include <string>

namespace World::Profiling
{
	// ---------------------------------------------------------------------------
	//
	//
	// ---------------------------------------------------------------------------
	class WLD_API ITraceSink
	{
	public:
		virtual ~ITraceSink() = default;
		virtual const char* Name() const = 0;
		virtual bool Write(const std::string& path, const TraceWriteRequest& request, std::string* error) = 0;
	};

	WLD_API void SetTraceSink(ITraceSink* sink);
	WLD_API ITraceSink* GetTraceSink();
	WLD_API const char* ActiveTraceSinkName();
}
