#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <type_traits>
#include <utility>

namespace World
{
	enum class JobPriority : uint8_t
	{
		Low = 0,
		Normal = 1,
		High = 2,
		Count = 3,
	};

	struct JobCounter
	{
		std::atomic<int> Count { 0 };
		std::atomic<bool> Cancelled { false };

		bool IsComplete() const { return Count.load(std::memory_order_acquire) == 0; }
		void Cancel() { Cancelled.store(true, std::memory_order_release); }
		bool IsCancelled() const { return Cancelled.load(std::memory_order_acquire); }
	};

	inline constexpr uint32_t JOB_INLINE_SIZE = 128;

	struct JobDecl
	{
		alignas(16) uint8_t Storage[JOB_INLINE_SIZE] {};
		void (*Entry)(void*) = nullptr;
		void (*Destroy)(void*) = nullptr;
		void* HeapPayload = nullptr;
		size_t HeapAlignment = 16;
		JobCounter* Counter = nullptr;
		JobPriority Priority = JobPriority::Normal;

		JobDecl() = default;

		void* Data() { return HeapPayload ? HeapPayload : Storage; }
		const void* Data() const { return HeapPayload ? HeapPayload : Storage; }

		template <typename T>
		void Emplace(T&& data)
		{
			using Payload = std::decay_t<T>;
			Release();
			if constexpr (sizeof(Payload) <= JOB_INLINE_SIZE)
			{
				new (Storage) Payload(std::forward<T>(data));
				SetDestroyer<Payload>();
			}
			else
			{
				HeapPayload = ::operator new(sizeof(Payload), std::align_val_t { alignof(Payload) });
				HeapAlignment = alignof(Payload);
				new (HeapPayload) Payload(std::forward<T>(data));
				SetDestroyer<Payload>();
			}
		}

		void Release()
		{
			if (Destroy)
			{
				Destroy(Data());
				Destroy = nullptr;
			}
			if (HeapPayload)
			{
				::operator delete(HeapPayload, std::align_val_t { HeapAlignment });
				HeapPayload = nullptr;
				HeapAlignment = 16;
			}
			Entry = nullptr;
			Priority = JobPriority::Normal;
		}

	private:
		template <typename Payload>
		void SetDestroyer()
		{
			if constexpr (std::is_trivially_destructible_v<Payload>)
				Destroy = nullptr;
			else
				Destroy = [](void* memory) { static_cast<Payload*>(memory)->~Payload(); };
		}
	};
}
