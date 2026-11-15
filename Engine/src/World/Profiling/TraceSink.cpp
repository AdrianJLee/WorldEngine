#include "wldpch.h"
#include "World/Profiling/TraceSink.h"

#include <atomic>

namespace World::Profiling
{
	namespace
	{
		class ChromeTraceSink final : public ITraceSink
		{
		public:
			const char* Name() const override { return "chrome-trace"; }
			bool Write(const std::string& path, const TraceWriteRequest& request, std::string* error) override
			{
				return WriteChromeTrace(path, request, error);
			}
		};

		ChromeTraceSink& DefaultSink()
		{
			static ChromeTraceSink sink;
			return sink;
		}

		std::atomic<ITraceSink*> g_Active { nullptr };
	}

	void SetTraceSink(ITraceSink* sink)
	{
		g_Active.store(sink, std::memory_order_release);
	}

	ITraceSink* GetTraceSink()
	{
		ITraceSink* sink = g_Active.load(std::memory_order_acquire);
		return sink ? sink : &DefaultSink();
	}

	const char* ActiveTraceSinkName()
	{
		return GetTraceSink()->Name();
	}
}
