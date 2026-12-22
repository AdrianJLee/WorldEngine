#include "wldpch.h"
#include "World/Core/Thread/JobSystem.h"

#include "World/Core/Thread/JobQueue.h"
#include "World/Core/Thread/FrameScheduling.h"

#include <algorithm>
#include <cstdlib>
#include <chrono>

namespace World
{
	namespace
	{
		constexpr uint32_t kPriorityCount = static_cast<uint32_t>(JobPriority::Count);
		constexpr uint32_t kMaxWorkers = 64;
		thread_local FrameScheduling* s_FrameHost = nullptr;

		// Keep short dependency chains on the current time slice. An OS yield
		// on every miss can deschedule a thread for much longer than the job.
		inline void PauseForWork()
		{
#if defined(WLD_PLATFORM_WINDOWS)
			for (unsigned i = 0; i < 4; ++i)
				YieldProcessor();
#else
			std::this_thread::yield();
#endif
		}

		std::vector<std::thread> s_Workers;
		// Only the pool owner publishes worker handles. A shutdown on a
		// different thread cannot release a new pool's speed hints by slot.
		std::mutex s_WorkerHandles;
		std::atomic<uint64_t> s_PoolGeneration {0};
		JobQueue* s_Queues = nullptr;         // [queueCount][kPriorityCount]
		uint32_t s_WorkerCount = 0;
		template <typename T>
		struct alignas(64) ConcurrencyOwned { T Value; };

		ConcurrencyOwned<std::atomic<bool>> s_Running;
		ConcurrencyOwned<std::atomic<int>> s_PendingJobs;
		// Pending includes jobs already running. Only unclaimed jobs justify
		// scanning the other queues and taking the overflow mutex.
		ConcurrencyOwned<std::atomic<int>> s_QueuedJobs;

		std::mutex s_OverflowMutex;
		std::deque<JobDecl> s_Overflow;
		std::atomic<bool> s_HasOverflow { false };

		std::mutex s_WakeMutex;
		std::condition_variable s_WakeCv;
		ConcurrencyOwned<std::atomic<uint32_t>> s_WaiterCount;
		std::mutex s_CompletionMutex;
		std::condition_variable s_CompletionCv;
		ConcurrencyOwned<std::atomic<uint32_t>> s_CompletionWaiters;

		ConcurrencyOwned<std::atomic<uint64_t>> s_StatExecuted;
		ConcurrencyOwned<std::atomic<uint64_t>> s_StatStolen;
		ConcurrencyOwned<std::atomic<uint64_t>> s_StatExecutedWhileWaiting;
		ConcurrencyOwned<std::atomic<uint64_t>> s_StatOverflowPushes;
		ConcurrencyOwned<std::atomic<uint64_t>> s_StatQueueHighWater;
		ConcurrencyOwned<std::atomic<uint64_t>> s_StatWaits;

		static_assert(alignof(ConcurrencyOwned<std::atomic<int>>) == 64, "concurrency-owned fields must own a cache line (R3)");
		static_assert(alignof(ConcurrencyOwned<std::atomic<uint64_t>>) == 64, "concurrency-owned fields must own a cache line (R3)");
	}

	FrameScheduling::FrameScheduling()
	{
		if (!s_FrameHost) s_FrameHost = this;
	}

	FrameScheduling::~FrameScheduling()
	{
		if (s_FrameHost != this) return;
		SetInteractive(false);
		s_FrameHost = nullptr;
	}

	void FrameScheduling::RequestInteractiveWork()
	{
		if (!s_FrameHost || !JobSystem::IsRunning()) return;
		// Physics and display run on different clocks. Bridge displays with
		// no physics tick without making a system call per tiny worker job.
		s_FrameHost->m_Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
		s_FrameHost->SetInteractive(true);
	}

	void FrameScheduling::EndFrame(bool suspended)
	{
		if (s_FrameHost && (s_FrameHost->m_Active || s_FrameHost->m_Host || s_FrameHost->m_Workers) &&
			(suspended || std::chrono::steady_clock::now() >= s_FrameHost->m_Deadline))
			s_FrameHost->SetInteractive(false);
	}

	void FrameScheduling::SetInteractive(bool enable)
	{
		if (enable && m_Active && m_Generation == s_PoolGeneration.load(std::memory_order_acquire)) return;
		if (!enable && !m_Active && !m_Host && !m_Workers) return;
		m_Active = enable;
		std::lock_guard<std::mutex> lock(s_WorkerHandles);
		const uint64_t generation = s_PoolGeneration.load(std::memory_order_relaxed);
		if (m_Generation != generation)
		{
			m_Workers = 0;
			m_Generation = generation;
		}
#if defined(WLD_PLATFORM_WINDOWS) && defined(THREAD_POWER_THROTTLING_EXECUTION_SPEED)
		// Hidden or occluded windows can have their entire parallel frame
		// queued on the efficiency cores. Hint execution speed only. Leave
		// core selection, thread priorities and the power plan to Windows.
		auto hint = [enable](HANDLE thread) {
			THREAD_POWER_THROTTLING_STATE state {};
			state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
			if (enable)
			{
				// Older Windows versions support setting this hint but not
				// querying it. Only the engine's own threads participate.
				if (GetThreadInformation(thread, ThreadPowerThrottling, &state, sizeof(state)))
				{
					if (state.ControlMask) return false;
				}
				else if (GetLastError() != ERROR_INVALID_PARAMETER) return false;
				state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
				state.StateMask = 0;
			}
			return SetThreadInformation(thread, ThreadPowerThrottling, &state, sizeof(state)) != FALSE;
		};
		// Keep a failed restore pending for the next idle frame or teardown.
		if (enable != m_Host && hint(GetCurrentThread())) m_Host = enable;
		if (!JobSystem::IsRunning() || !JobSystem::ParallelAllowed()) return;
		for (size_t i = 0; i < s_Workers.size(); ++i)
		{
			const uint64_t bit = uint64_t(1) << i;
			if (bool(m_Workers & bit) != enable && hint(s_Workers[i].native_handle()))
				m_Workers ^= bit;
		}
#endif
	}

	uint32_t& JobSystem::LocalIndex()
	{
		static thread_local uint32_t index = 0;
		return index;
	}

	uint32_t JobSystem::QueueCount()
	{
		return s_WorkerCount + 1;
	}

	bool JobSystem::IsRunning()
	{
		return s_Running.Value.load(std::memory_order_acquire);
	}

	bool JobSystem::ParallelAllowed()
	{
		static const bool allowed = []
		{
			const char* value = std::getenv("WLD_NO_PARALLEL");
			return !(value != nullptr && value[0] != '\0' && value[0] != '0');
		}();
		return allowed;
	}

	uint32_t JobSystem::WorkerCount()
	{
		return s_WorkerCount;
	}

	void JobSystem::Init(uint32_t threadCount)
	{
		if (s_Running.Value.load(std::memory_order_acquire))
			return;

		if (threadCount == 0)
		{
			if (const char* fromEnvironment = std::getenv("WLD_JOB_THREADS"))
			{
				const int parsed = std::atoi(fromEnvironment);
				if (parsed > 0)
					threadCount = static_cast<uint32_t>(parsed);
			}
		}
		if (threadCount == 0)
		{
			const uint32_t hardware = std::thread::hardware_concurrency();
			threadCount = hardware > 1 ? hardware - 1 : 1;
		}
		threadCount = std::min(threadCount, kMaxWorkers);

		std::lock_guard<std::mutex> handles(s_WorkerHandles);
		s_WorkerCount = threadCount;
		s_Queues = new JobQueue[QueueCount() * kPriorityCount];
		s_PendingJobs.Value.store(0, std::memory_order_relaxed);
		s_QueuedJobs.Value.store(0, std::memory_order_relaxed);
		s_Running.Value.store(true, std::memory_order_release);

		LocalIndex() = s_WorkerCount;

		for (uint32_t i = 0; i < s_WorkerCount; ++i)
		{
			s_Workers.emplace_back([i]()
			{
				LocalIndex() = i;
				WorkerLoop();
			});
		}

		s_PoolGeneration.fetch_add(1,std::memory_order_release);
		WLD_CORE_INFO("JobSystem initialized with {0} worker thread(s)", s_WorkerCount);
	}

	void JobSystem::Shutdown()
	{
		if (!s_Running.Value.exchange(false, std::memory_order_acq_rel))
			return;

		FrameScheduling::EndFrame(true);
		{
			// A worker that exits needs no restoration. Invalidate the
			// handles before joining, without holding a lock across the join.
			std::lock_guard<std::mutex> handles(s_WorkerHandles);
			s_PoolGeneration.fetch_add(1,std::memory_order_release);
		}
		NotifyAll();
		for (std::thread& worker : s_Workers)
			if (worker.joinable())
				worker.join();
		s_Workers.clear();

		{
			std::lock_guard<std::mutex> lock(s_OverflowMutex);
			for (JobDecl& job : s_Overflow)
				Complete(job);
			s_Overflow.clear();
			s_HasOverflow.store(false, std::memory_order_release);
		}

		delete[] s_Queues;
		s_Queues = nullptr;
		s_WorkerCount = 0;
		LocalIndex() = 0;
		WLD_CORE_INFO("JobSystem shutdown successfully.");
	}

	void JobSystem::Kick(JobDecl job, JobPriority priority)
	{
		if (!s_Running.Value.load(std::memory_order_acquire))
		{
			JobDecl local = std::move(job);
			if (local.Counter)
				local.Counter->Count.fetch_add(1, std::memory_order_release);
			Execute(local, false);
			local.Release();
			if (local.Counter)
			{
				local.Counter->Count.fetch_sub(1, std::memory_order_acq_rel);
				local.Counter = nullptr;
			}
			return;
		}

		job.Priority = priority;
		if (job.Counter)
			job.Counter->Count.fetch_add(1, std::memory_order_release);
		s_PendingJobs.Value.fetch_add(1, std::memory_order_acq_rel);

		// Count before publishing: a thief may take the job as soon as Push
		// releases it. A concurrent scan may miss it and will retry on wake.
		// Pair the queue publication and waiter check with the inverse pair
		// in WorkerLoop. They cannot both observe zero and miss the wake.
		s_QueuedJobs.Value.fetch_add(1, std::memory_order_seq_cst);
		const uint32_t queueIndex = LocalIndex() * kPriorityCount + static_cast<uint32_t>(priority);
		if (!s_Queues[queueIndex].Push(job))
			PushOverflow(job);

		const uint64_t queued = static_cast<uint64_t>(s_PendingJobs.Value.load(std::memory_order_relaxed));
		uint64_t high = s_StatQueueHighWater.Value.load(std::memory_order_relaxed);
		while (queued > high && !s_StatQueueHighWater.Value.compare_exchange_weak(high, queued, std::memory_order_relaxed))
		{
		}

		// One newly published job can be claimed by only one idle worker.
		// Counter waiters have a separate condition and cannot eat this wake.
		if (s_WaiterCount.Value.load(std::memory_order_seq_cst))
		{
			std::lock_guard<std::mutex> lock(s_WakeMutex);
			s_WakeCv.notify_one();
		}
		else if (s_CompletionWaiters.Value.load(std::memory_order_relaxed))
		{
			// All workers are busy. A thread waiting on a counter (including
			// WaitAll) can claim a nested job immediately instead of timing out.
			std::lock_guard<std::mutex> lock(s_CompletionMutex);
			s_CompletionCv.notify_one();
		}
	}

	void JobSystem::PushOverflow(JobDecl& job)
	{
		std::lock_guard<std::mutex> lock(s_OverflowMutex);
		JobDecl moved = std::move(job);
		s_Overflow.push_back(std::move(moved));
		s_HasOverflow.store(true, std::memory_order_release);
		s_StatOverflowPushes.Value.fetch_add(1, std::memory_order_relaxed);
	}

	bool JobSystem::TryGetOverflow(JobDecl& outJob)
	{
		if (!s_HasOverflow.load(std::memory_order_acquire))
			return false;
		std::lock_guard<std::mutex> lock(s_OverflowMutex);
		if (s_Overflow.empty())
			return false;
		outJob = std::move(s_Overflow.front());
		s_Overflow.pop_front();
		if (s_Overflow.empty())
			s_HasOverflow.store(false, std::memory_order_release);
		return true;
	}

	bool JobSystem::PopLocal(JobDecl& outJob)
	{
		const uint32_t base = LocalIndex() * kPriorityCount;
		for (uint32_t priority = kPriorityCount; priority-- > 0;)
			if (s_Queues[base + priority].Pop(outJob))
				return true;
		return false;
	}

	bool JobSystem::TryGetJob(JobDecl& outJob, bool& stolen)
	{
		stolen = false;
		if (s_QueuedJobs.Value.load(std::memory_order_acquire) == 0)
			return false;
		if (PopLocal(outJob) || TryGetOverflow(outJob))
		{
			s_QueuedJobs.Value.fetch_sub(1, std::memory_order_relaxed);
			return true;
		}
		for (uint32_t priority = kPriorityCount; priority-- > 0;)
		{
			for (uint32_t i = 0; i < QueueCount(); ++i)
			{
				if (i == LocalIndex())
					continue;
				auto& queue = s_Queues[i * kPriorityCount + priority];
				// Size is just a hint. Steal still validates and claims the slot.
				if (queue.Size() > 0 && queue.Steal(outJob))
				{
					s_QueuedJobs.Value.fetch_sub(1, std::memory_order_relaxed);
					stolen = true;
					return true;
				}
			}
		}
		return false;
	}

	void JobSystem::Execute(JobDecl& job, bool whileWaiting)
	{
		const bool cancelled = job.Counter && job.Counter->IsCancelled();
		if (job.Entry && !cancelled)
		{
			job.Entry(job.Data());
			s_StatExecuted.Value.fetch_add(1, std::memory_order_relaxed);
			if (whileWaiting)
				s_StatExecutedWhileWaiting.Value.fetch_add(1, std::memory_order_relaxed);
		}
	}

	void JobSystem::Complete(JobDecl& job)
	{
		job.Release();
		bool completed = false;
		if (job.Counter)
		{
			completed = job.Counter->Count.fetch_sub(1, std::memory_order_acq_rel) == 1;
			job.Counter = nullptr;
		}
		const bool drained = s_PendingJobs.Value.fetch_sub(1, std::memory_order_acq_rel) == 1;
		if ((completed || drained) && s_CompletionWaiters.Value.load(std::memory_order_relaxed))
		{
			std::lock_guard<std::mutex> lock(s_CompletionMutex);
			s_CompletionCv.notify_all();
		}
	}

	void JobSystem::NotifyAll()
	{
		// Serialize shutdown with the last predicate check before sleeping.
		std::lock_guard<std::mutex> lock(s_WakeMutex);
		s_WakeCv.notify_all();
	}

	void JobSystem::Wait(JobCounter* counter)
	{
		if (!counter)
			return;
		s_StatWaits.Value.fetch_add(1, std::memory_order_relaxed);

		uint32_t spin = 0;
		while (!counter->IsComplete())
		{
			JobDecl job;
			bool stolen = false;
			if (TryGetJob(job, stolen))
			{
				if (stolen)
					s_StatStolen.Value.fetch_add(1, std::memory_order_relaxed);
				Execute(job, true);
				Complete(job);
				spin = 0;
				continue;
			}

			if (spin++ < 64)
			{
				PauseForWork();
				continue;
			}

			std::unique_lock<std::mutex> lock(s_CompletionMutex);
			s_CompletionWaiters.Value.fetch_add(1, std::memory_order_relaxed);
			s_CompletionCv.wait_for(lock, std::chrono::milliseconds(1), [counter]()
			{
				return counter->IsComplete() || s_QueuedJobs.Value.load(std::memory_order_acquire) != 0;
			});
			s_CompletionWaiters.Value.fetch_sub(1, std::memory_order_relaxed);
		}
	}

	void JobSystem::WaitAll()
	{
		uint32_t spin = 0;
		while (s_PendingJobs.Value.load(std::memory_order_acquire) > 0)
		{
			JobDecl job;
			bool stolen = false;
			if (TryGetJob(job, stolen))
			{
				if (stolen)
					s_StatStolen.Value.fetch_add(1, std::memory_order_relaxed);
				Execute(job, true);
				Complete(job);
				spin = 0;
				continue;
			}
			if (spin++ < 64)
			{
				PauseForWork();
				continue;
			}
			std::unique_lock<std::mutex> lock(s_CompletionMutex);
			s_CompletionWaiters.Value.fetch_add(1, std::memory_order_relaxed);
			s_CompletionCv.wait_for(lock, std::chrono::milliseconds(1), [] {
				return s_PendingJobs.Value.load(std::memory_order_acquire) == 0
					|| s_QueuedJobs.Value.load(std::memory_order_acquire) != 0;
			});
			s_CompletionWaiters.Value.fetch_sub(1, std::memory_order_relaxed);
		}
	}

	void JobSystem::WorkerLoop()
	{
		uint32_t spin = 0;
		while (s_Running.Value.load(std::memory_order_acquire))
		{
			JobDecl job;
			bool stolen = false;
			if (TryGetJob(job, stolen))
			{
				spin = 0;
				if (stolen)
					s_StatStolen.Value.fetch_add(1, std::memory_order_relaxed);
				Execute(job, false);
				Complete(job);
				continue;
			}

			if (spin++ < 256)
			{
				PauseForWork();
				continue;
			}

			std::unique_lock<std::mutex> lock(s_WakeMutex);
			s_WaiterCount.Value.fetch_add(1, std::memory_order_seq_cst);
			s_WakeCv.wait(lock, [] {
				return !s_Running.Value.load(std::memory_order_acquire)
					|| s_QueuedJobs.Value.load(std::memory_order_seq_cst) != 0;
			});
			s_WaiterCount.Value.fetch_sub(1, std::memory_order_seq_cst);
		}
	}

	JobSystem::Stats JobSystem::GetStats()
	{
		Stats stats;
		stats.Executed = s_StatExecuted.Value.load(std::memory_order_relaxed);
		stats.Stolen = s_StatStolen.Value.load(std::memory_order_relaxed);
		stats.ExecutedWhileWaiting = s_StatExecutedWhileWaiting.Value.load(std::memory_order_relaxed);
		stats.OverflowPushes = s_StatOverflowPushes.Value.load(std::memory_order_relaxed);
		stats.QueueHighWater = s_StatQueueHighWater.Value.load(std::memory_order_relaxed);
		stats.Waits = s_StatWaits.Value.load(std::memory_order_relaxed);
		return stats;
	}

	std::string JobSystem::DescribeStats()
	{
		const Stats stats = GetStats();
		return "workers=" + std::to_string(s_WorkerCount) +
			" executed=" + std::to_string(stats.Executed) +
			" stolen=" + std::to_string(stats.Stolen) +
			" helped=" + std::to_string(stats.ExecutedWhileWaiting) +
			" overflow=" + std::to_string(stats.OverflowPushes) +
			" highWater=" + std::to_string(stats.QueueHighWater) +
			" waits=" + std::to_string(stats.Waits);
	}
}

