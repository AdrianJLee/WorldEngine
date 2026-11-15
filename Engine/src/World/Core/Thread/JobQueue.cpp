#include "wldpch.h"
#include "World/Core/Thread/JobQueue.h"
#include "World/Core/Thread/Thread.h"

namespace World
{
	JobQueue::JobQueue()
	{
		m_Jobs = new JobDecl[CAPACITY];
	}
	JobQueue::~JobQueue()
	{
		delete[] m_Jobs;
	}
	bool JobQueue::Push(JobDecl& job)
	{

		int64_t b = m_Bottom.load(std::memory_order_relaxed);
		int64_t t = m_Top.load(std::memory_order_acquire);


		if (b - t >= CAPACITY)
		{
			return false;
		}


		m_Jobs[b & (CAPACITY - 1)] = job;

		std::atomic_thread_fence(std::memory_order_release);

		m_Bottom.store(b + 1, std::memory_order_relaxed);
		return true;
	}
	bool JobQueue::Pop(JobDecl& outJob)
	{
		int64_t b = m_Bottom.load(std::memory_order_relaxed) - 1;

		m_Bottom.store(b, std::memory_order_relaxed);

		std::atomic_thread_fence(std::memory_order_seq_cst);

		int64_t t = m_Top.load(std::memory_order_relaxed);

		if (t <= b)
		{
			outJob = m_Jobs[b & (CAPACITY - 1)];

			if (t == b)
			{
				if (m_Top.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed))
				{
					m_Bottom.store(b + 1, std::memory_order_relaxed);
					return true;
				}
				else
				{
					m_Bottom.store(b + 1, std::memory_order_relaxed);
					return false;
				}

			}
			else
			{
				return true;
			}

		}
		m_Bottom.store(b + 1, std::memory_order_relaxed);

		return false;
	}
	bool JobQueue::Steal(JobDecl& outJob)
	{
		int64_t t = m_Top.load(std::memory_order_acquire);
		std::atomic_thread_fence(std::memory_order_seq_cst);
		int64_t b = m_Bottom.load(std::memory_order_acquire);

		if (t < b)
		{
			outJob = m_Jobs[t & (CAPACITY - 1)];
			if (m_Top.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed))
			{
				return true;
			}
			else
			{
				return false;
			}

		}
		return false;
	}
}
