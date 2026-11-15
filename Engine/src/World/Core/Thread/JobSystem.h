#pragma once

#include "World/Core/Thread/Thread.h"

#include "World/Core/Export.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace World
{
	class JobQueue;

	class WLD_API JobSystem
	{
	public:
		static void Init(uint32_t threadCount = 0);
		static void Shutdown();
		static bool IsRunning();
		static bool ParallelAllowed();

		static void Kick(JobDecl job, JobPriority priority = JobPriority::Normal);

		static void Wait(JobCounter* counter);
		static void WaitAll();

		template <typename F>
		static void ParallelFor(uint32_t count, uint32_t batchSize, F&& func)
		{
			if (count == 0 || batchSize == 0)
				return;
			struct Range
			{
				F Func;
				uint32_t Begin = 0;
				uint32_t End = 0;
			};

			JobCounter counter;
			for (uint32_t begin = 0; begin < count; begin += batchSize)
			{
				const uint32_t end = (begin + batchSize < count) ? begin + batchSize : count;
				JobDecl job;
				Range range { func, begin, end };
				job.Emplace(std::move(range));
				job.Entry = [](void* data)
				{
					auto* range = static_cast<Range*>(data);
					for (uint32_t i = range->Begin; i < range->End; ++i)
						range->Func(i);
				};
				job.Priority = JobPriority::Normal;
				job.Counter = &counter;
				Kick(std::move(job));
			}
			Wait(&counter);
		}

		static uint32_t WorkerCount();

		struct Stats
		{
			uint64_t Executed = 0;
			uint64_t Stolen = 0;
			uint64_t ExecutedWhileWaiting = 0;
			uint64_t OverflowPushes = 0;
			uint64_t QueueHighWater = 0;
			uint64_t Waits = 0;
		};
		static Stats GetStats();
		static std::string DescribeStats();

	private:
		static bool PopLocal(JobDecl& outJob);
		static bool TryGetJob(JobDecl& outJob, bool& stolen);
		static bool TryGetOverflow(JobDecl& outJob);
		static void Execute(JobDecl& job, bool whileWaiting);
		static void Complete(JobDecl& job);
		static void PushOverflow(JobDecl& job);
		static void NotifyAll();
		static void WorkerLoop();
		static uint32_t& LocalIndex();
		static uint32_t QueueCount();
	};
}
