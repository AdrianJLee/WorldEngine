#pragma once

#include "World/Profiling/TraceEvents.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>

namespace World::Profiling
{
	// ---------------------------------------------------------------------------
	//
	//
	// ---------------------------------------------------------------------------
	class TraceBuffer
	{
	public:
		static constexpr uint32_t kDefaultCapacity = 1u << 19;
		static constexpr uint32_t kSmallCapacity = 1u << 12;

		bool EnsureAllocated(uint32_t capacity)
		{
			if (m_Events && m_Capacity >= capacity)
				return true;
			std::unique_ptr<TraceEvent[]> storage(new (std::nothrow) TraceEvent[capacity]);
			if (!storage)
				return false;
			m_Events = std::move(storage);
			m_Capacity = capacity;
			Reset();
			return true;
		}

		void Release()
		{
			m_Events.reset();
			m_Capacity = 0;
			Reset();
		}

		void Reset()
		{
			m_Write.store(0, std::memory_order_relaxed);
			m_Dropped.store(0, std::memory_order_relaxed);
		}

		void Push(const TraceEvent& event) noexcept
		{
			const uint32_t slot = m_Write.fetch_add(1, std::memory_order_acq_rel);
			if (slot >= m_Capacity)
			{
				m_Dropped.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			m_Events[slot] = event;
		}

		uint32_t Capacity() const noexcept { return m_Capacity; }
		uint32_t Size() const noexcept
		{
			const uint32_t written = m_Write.load(std::memory_order_acquire);
			return written < m_Capacity ? written : m_Capacity;
		}
		uint64_t Dropped() const noexcept { return m_Dropped.load(std::memory_order_relaxed); }
		const TraceEvent* Data() const noexcept { return m_Events.get(); }
		size_t BytesInUse() const noexcept
		{
			return static_cast<size_t>(m_Capacity) * sizeof(TraceEvent);
		}

	private:
		std::unique_ptr<TraceEvent[]> m_Events;
		std::atomic<uint32_t> m_Write { 0 };
		std::atomic<uint64_t> m_Dropped { 0 };
		uint32_t m_Capacity = 0;
	};
}
