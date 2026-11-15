#include "wldpch.h"
#include "World/Profiling/MemoryTrack.h"

#include "World/Core/Memory/Allocator.h"
#include "World/Profiling/SymbolResolver.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

#if defined(WLD_PLATFORM_WINDOWS)
#include <intrin.h>
#endif
#include <thread>
#include <vector>

#if defined(WLD_PLATFORM_WINDOWS)
#include <intrin.h>
#endif

namespace World::Profiling
{
	namespace
	{
		struct Slot
		{
			uintptr_t Key = 0;
			uint64_t Size = 0;
			void* Origin = nullptr;
			uint32_t Tag = 0;
			uint32_t SiteIndex = 0xFFFFFFFFu;
		};

		constexpr uint32_t kShardCount = 64;
		class SpinLock
		{
		public:
			void Lock() noexcept
			{
				int spins = 0;
				while (m_Flag.test_and_set(std::memory_order_acquire))
				{
					if (++spins > 64)
					{
						std::this_thread::yield();
						spins = 0;
					}
				}
			}
			void Unlock() noexcept { m_Flag.clear(std::memory_order_release); }
		private:
			std::atomic_flag m_Flag = ATOMIC_FLAG_INIT;
		};

		struct TagSlot
		{
			std::atomic<const char*> Name { nullptr };
			std::atomic<uint64_t> LiveBytes { 0 };
			std::atomic<uint64_t> PeakBytes { 0 };
			std::atomic<uint64_t> LiveCount { 0 };
			std::atomic<uint64_t> TotalAllocs { 0 };
			std::atomic<uint64_t> TotalFrees { 0 };
		};

		struct AllocatorSlot
		{
			std::atomic<Allocator*> Ptr { nullptr };
			std::atomic<uint64_t> PeakBytes { 0 };
		};

		struct GpuSlot
		{
			std::atomic<const char*> Name { nullptr };
			std::atomic<uint64_t> Bytes { 0 };
			std::atomic<uint64_t> LiveCount { 0 };
		};
	}

	class MemoryTrackState
	{
	public:
		bool Enabled = false;
		uint32_t Capacity = 0;
		uint32_t Mask = 0;
		Slot* Slots = nullptr;
		SpinLock Shards[kShardCount];

		TagSlot Tags[MemoryTrack::kMaxTags];
		std::atomic<uint32_t> TagCount { 0 };

		AllocatorSlot Allocators[MemoryTrack::kMaxAllocators];
		std::atomic<uint32_t> AllocatorCount { 0 };
		std::mutex AllocatorMutex;

		GpuSlot Gpu[MemoryTrack::kMaxGpuOwners];
		std::atomic<uint32_t> GpuCount { 0 };

		std::atomic<uint64_t> HeapLive { 0 };
		std::atomic<uint64_t> HeapPeak { 0 };
		std::atomic<uint64_t> HeapLiveCount { 0 };
		std::atomic<uint64_t> TotalAllocs { 0 };
		std::atomic<uint64_t> UnknownFrees { 0 };
		std::atomic<uint64_t> GpuTotal { 0 };
		std::atomic<uint64_t> InsertFailures { 0 };

		static constexpr uint32_t kMaxSites = 4096;
		struct SiteSlot
		{
			std::atomic<void*> Origin { nullptr };
			std::atomic<uint64_t> LiveBytes { 0 };
			std::atomic<uint64_t> LiveCount { 0 };
			std::atomic<uint64_t> TotalAllocs { 0 };
		};
		SiteSlot Sites[kMaxSites];
		std::atomic<uint32_t> SiteCount { 0 };
		std::atomic<uint32_t> SiteSampling { 0 };
		std::atomic<uint64_t> SiteSampleCounter { 0 };

		uint64_t TrendLive[MemoryTrack::kMaxTrendFrames] = {};
		uint64_t TrendGpu[MemoryTrack::kMaxTrendFrames] = {};
		uint32_t TrendWrite = 0;
		uint32_t TrendCount = 0;

		static uint32_t NextPow2(uint32_t value)
		{
			uint32_t result = 1;
			while (result < value)
				result <<= 1;
			return result;
		}
	};

	namespace
	{
		MemoryTrackState& State()
		{
			static MemoryTrackState state;
			return state;
		}

		constexpr uint32_t kNoSite = 0xFFFFFFFFu;

		void* AddressOfCaller() noexcept
		{
#if defined(WLD_PLATFORM_WINDOWS)
			return _ReturnAddress();
#else
			return nullptr;
#endif
		}

		thread_local int t_TrackDepth = 0;
		thread_local uint32_t t_TagStack[64] = {};
		thread_local uint32_t t_TagDepth = 0;
		thread_local const char* t_LastTagName = nullptr;
		thread_local uint32_t t_LastTagId = 0;

		class ReentryGuard
		{
		public:
			ReentryGuard() noexcept { ++t_TrackDepth; }
			~ReentryGuard() { --t_TrackDepth; }
		};

		uint32_t ShardFor(uintptr_t key) noexcept
		{
			uint64_t mixed = static_cast<uint64_t>(key) >> 4;
			mixed ^= mixed >> 33;
			mixed *= 0xff51afd7ed558ccdull;
			mixed ^= mixed >> 33;
			return static_cast<uint32_t>(mixed) & (kShardCount - 1);
		}

		size_t ProbeStart(uintptr_t key, uint32_t capacity) noexcept
		{
			uint64_t mixed = static_cast<uint64_t>(key) >> 4;
			mixed ^= mixed >> 33;
			mixed *= 0xc4ceb9fe1a85ec53ull;
			mixed ^= mixed >> 33;
			return static_cast<size_t>(mixed & (capacity - 1));
		}
	}

	MemoryTrack& MemoryTrack::Get()
	{
		static MemoryTrack instance;
		return instance;
	}

	bool MemoryTrack::Enabled() noexcept
	{
		return State().Enabled;
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void MemoryTrack::Init()
	{
		MemoryTrackState& state = State();
		if (state.Enabled)
			return;

		uint32_t slots = 1u << 19;
		if (const char* env = std::getenv("WLD_MEMORY_TRACK_SLOTS"))
		{
			const long parsed = std::strtol(env, nullptr, 10);
			if (parsed > 0)
				slots = MemoryTrackState::NextPow2(static_cast<uint32_t>(parsed));
		}
		state.Capacity = slots;
		state.Mask = slots - 1;
		state.Slots = new (std::nothrow) Slot[slots];
		if (!state.Slots)
		{
			WLD_CORE_ERROR("[memory] MemoryTrack: allocation table ({0} slots) failed; tracking disabled", slots);
			state.Capacity = 0;
			return;
		}
		std::memset(state.Slots, 0, sizeof(Slot) * slots);
		{
			uint32_t rate = 64;
			if (const char* env = std::getenv("WLD_MEMORY_SITES"))
			{
				const long parsed = std::strtol(env, nullptr, 10);
				rate = parsed <= 0 ? 0u : static_cast<uint32_t>(parsed);
			}
			state.SiteSampling.store(rate, std::memory_order_relaxed);
		}
		state.Enabled = true;
		WLD_CORE_INFO("[memory] MemoryTrack enabled ({0} slots, ~{1} MiB)", slots,
			(sizeof(Slot) * slots) / (1024 * 1024));
	}

	void MemoryTrack::Shutdown()
	{
		MemoryTrackState& state = State();
		if (!state.Enabled)
			return;
		{
			char buffer[256];
			const uint64_t live = state.HeapLive.load(std::memory_order_relaxed);
			const uint64_t count = state.HeapLiveCount.load(std::memory_order_relaxed);
			if (count > 0)
			{
				std::snprintf(buffer, sizeof(buffer),
					"[memory] %llu live heap allocation(s), %llu bytes at shutdown",
					static_cast<unsigned long long>(count), static_cast<unsigned long long>(live));
				WLD_CORE_WARN("{0}", buffer);
			}
			else
			{
				WLD_CORE_INFO("[memory] heap balanced at shutdown (all tracked allocations released)");
			}
			const uint64_t unknown = state.UnknownFrees.load(std::memory_order_relaxed);
			const uint64_t failures = state.InsertFailures.load(std::memory_order_relaxed);
			if (unknown > 0 || failures > 0)
			{
				WLD_CORE_WARN("[memory] attribution imperfect: {0} untracked free(s), {1} insert failure(s)",
					unknown, failures);
			}
		}

		state.Enabled = false;
		delete[] state.Slots;
		state.Slots = nullptr;
		state.Capacity = 0;
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	uint32_t MemoryTrack::AcquireTag(const char* name) noexcept
	{
		if (!name || name[0] == '\0')
			return 0;
		if (name == t_LastTagName)
			return t_LastTagId;

		MemoryTrackState& state = State();
		const uint32_t count = state.TagCount.load(std::memory_order_acquire);
		for (uint32_t i = 0; i < count; ++i)
		{
			const char* existingName = state.Tags[i].Name.load(std::memory_order_relaxed);
			if (existingName == name || (existingName && std::strcmp(existingName, name) == 0))
			{
				t_LastTagName = name;
				t_LastTagId = i + 1;
				return i + 1;
			}
		}

		const uint32_t slotIndex = count;
		if (slotIndex >= kMaxTags)
			return 0;
		state.Tags[slotIndex].Name.store(name, std::memory_order_relaxed);
		state.TagCount.store(slotIndex + 1, std::memory_order_release);
		t_LastTagName = name;
		t_LastTagId = slotIndex + 1;
		return slotIndex + 1;
	}

	void MemoryTrack::PushTag(const char* tag) noexcept
	{
		if (!State().Enabled)
			return;
		const uint32_t id = Get().AcquireTag(tag);
		if (t_TagDepth < 64)
			t_TagStack[t_TagDepth++] = id;
	}

	void MemoryTrack::PopTag() noexcept
	{
		if (t_TagDepth > 0)
			--t_TagDepth;
	}

	const char* MemoryTrack::CurrentTagName() noexcept
	{
		if (t_TagDepth == 0)
			return nullptr;
		MemoryTrackState& state = State();
		const uint32_t id = t_TagStack[t_TagDepth - 1];
		if (id == 0)
			return nullptr;
		return state.Tags[id - 1].Name.load(std::memory_order_relaxed);
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	bool MemoryTrack::ShouldSampleSite() noexcept
	{
		MemoryTrackState& state = State();
		if (!state.Enabled || SymbolResolver::Suppressed())
			return false;
		const uint32_t rate = state.SiteSampling.load(std::memory_order_relaxed);
		if (rate == 0)
			return false;
		return (state.SiteSampleCounter.fetch_add(1, std::memory_order_relaxed) % rate) == 0;
	}

	void MemoryTrack::RecordAllocate(void* ptr, size_t size, void* origin) noexcept
	{
		MemoryTrackState& state = State();
		if (!state.Enabled || !ptr || SymbolResolver::Suppressed())
			return;

		const uint32_t tagId = (t_TagDepth > 0) ? t_TagStack[t_TagDepth - 1] : 0;

		const uint32_t rate = state.SiteSampling.load(std::memory_order_relaxed);
		if (rate == 0 || (state.SiteSampleCounter.fetch_add(1, std::memory_order_relaxed) % rate) != 0)
			origin = nullptr;

		const uint32_t siteIndex = origin ? Get().AcquireSite(origin) : kNoSite;
		if (siteIndex != kNoSite)
		{
			MemoryTrackState::SiteSlot& site = state.Sites[siteIndex];
			site.LiveBytes.fetch_add(size, std::memory_order_relaxed);
			site.LiveCount.fetch_add(1, std::memory_order_relaxed);
			site.TotalAllocs.fetch_add(1, std::memory_order_relaxed);
		}

		Get().InsertRecord(ptr, size, tagId, origin, siteIndex);

		state.HeapLive.fetch_add(size, std::memory_order_relaxed);
		state.HeapLiveCount.fetch_add(1, std::memory_order_relaxed);
		state.TotalAllocs.fetch_add(1, std::memory_order_relaxed);
		if (tagId != 0)
		{
			TagSlot& slot = state.Tags[tagId - 1];
			slot.LiveBytes.fetch_add(size, std::memory_order_relaxed);
			slot.LiveCount.fetch_add(1, std::memory_order_relaxed);
			slot.TotalAllocs.fetch_add(1, std::memory_order_relaxed);
		}
	}

	void MemoryTrack::RecordDeallocate(void* ptr) noexcept
	{
		MemoryTrackState& state = State();
		if (!state.Enabled || !ptr || SymbolResolver::Suppressed())
			return;

		size_t size = 0;
		uint32_t tagId = 0;
		uint32_t siteIndex = kNoSite;
		if (!Get().EraseRecord(ptr, &size, &tagId, &siteIndex))
		{
			state.UnknownFrees.fetch_add(1, std::memory_order_relaxed);
			return;
		}

		state.HeapLive.fetch_sub(size, std::memory_order_relaxed);
		state.HeapLiveCount.fetch_sub(1, std::memory_order_relaxed);
		if (siteIndex != kNoSite && siteIndex < MemoryTrackState::kMaxSites)
		{
			MemoryTrackState::SiteSlot& site = state.Sites[siteIndex];
			const uint64_t current = site.LiveBytes.load(std::memory_order_relaxed);
			site.LiveBytes.store(current >= size ? current - size : 0, std::memory_order_relaxed);
			const uint64_t count = site.LiveCount.load(std::memory_order_relaxed);
			if (count > 0)
				site.LiveCount.store(count - 1, std::memory_order_relaxed);
		}
		if (tagId != 0)
		{
			TagSlot& slot = state.Tags[tagId - 1];
			slot.LiveBytes.fetch_sub(size, std::memory_order_relaxed);
			slot.LiveCount.fetch_sub(1, std::memory_order_relaxed);
			slot.TotalFrees.fetch_add(1, std::memory_order_relaxed);
		}
	}

	void MemoryTrack::InsertRecord(void* ptr, size_t size, uint32_t tagId, void* origin, uint32_t siteIndex) noexcept
	{
		MemoryTrackState& state = State();
		const uintptr_t key = reinterpret_cast<uintptr_t>(ptr);
		const uint32_t shard = ShardFor(key);
		SpinLock& lock = state.Shards[shard];
		lock.Lock();

		const uint32_t capacity = state.Capacity;
		size_t index = ProbeStart(key, capacity);
		for (uint32_t probe = 0; probe < capacity; ++probe)
		{
			Slot& slot = state.Slots[index];
			if (slot.Key == 0)
			{
				slot.Key = key;
				slot.Size = size;
				slot.Tag = tagId;
				slot.Origin = origin;
				slot.SiteIndex = siteIndex;
				lock.Unlock();
				return;
			}
			if (slot.Key == key)
			{
				slot.Size = size;
				slot.Tag = tagId;
				lock.Unlock();
				return;
			}
			index = (index + 1) & state.Mask;
		}

		state.InsertFailures.fetch_add(1, std::memory_order_relaxed);
		lock.Unlock();
	}

	bool MemoryTrack::EraseRecord(void* ptr, size_t* sizeOut, uint32_t* tagOut, uint32_t* siteOut) noexcept
	{
		MemoryTrackState& state = State();
		const uintptr_t key = reinterpret_cast<uintptr_t>(ptr);
		const uint32_t shard = ShardFor(key);
		SpinLock& lock = state.Shards[shard];
		lock.Lock();

		size_t index = ProbeStart(key, state.Capacity);
		for (uint32_t probe = 0; probe < state.Capacity; ++probe)
		{
			Slot& slot = state.Slots[index];
			if (slot.Key == 0)
			{
				lock.Unlock();
				return false;
			}
			if (slot.Key == key)
			{
				*sizeOut = slot.Size;
				*tagOut = slot.Tag;

				size_t hole = index;
				size_t scan = (hole + 1) & state.Mask;
				while (state.Slots[scan].Key != 0)
				{
					const size_t home = ProbeStart(state.Slots[scan].Key, state.Capacity);
					const bool movable = (hole <= scan)
						? (home > hole && home <= scan)
						: (home > hole || home <= scan);
					if (!movable)
					{
						std::memcpy(&state.Slots[hole], &state.Slots[scan], sizeof(Slot));
						hole = scan;
					}
					scan = (scan + 1) & state.Mask;
				}
				std::memset(&state.Slots[hole], 0, sizeof(Slot));
				lock.Unlock();
				return true;
			}
			index = (index + 1) & state.Mask;
		}

		lock.Unlock();
		return false;
	}
	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	uint32_t MemoryTrack::AcquireSite(void* origin) noexcept
	{
		if (!origin)
			return kNoSite;
		MemoryTrackState& state = State();
		const uint32_t count = state.SiteCount.load(std::memory_order_acquire);
		for (uint32_t i = 0; i < count; ++i)
		{
			if (state.Sites[i].Origin.load(std::memory_order_relaxed) == origin)
				return i;
		}
		if (count >= MemoryTrackState::kMaxSites)
			return kNoSite;
		state.Sites[count].Origin.store(origin, std::memory_order_relaxed);
		state.SiteCount.store(count + 1, std::memory_order_release);
		return count;
	}

	void MemoryTrack::RegisterAllocator(Allocator* allocator) noexcept
	{
		if (!allocator)
			return;
		MemoryTrackState& state = State();
		std::lock_guard<std::mutex> guard(state.AllocatorMutex);
		const uint32_t count = state.AllocatorCount.load(std::memory_order_relaxed);
		if (count >= kMaxAllocators)
			return;
		state.Allocators[count].Ptr.store(allocator, std::memory_order_relaxed);
		state.Allocators[count].PeakBytes.store(0, std::memory_order_relaxed);
		state.AllocatorCount.store(count + 1, std::memory_order_release);
	}

	void MemoryTrack::UnregisterAllocator(Allocator* allocator) noexcept
	{
		if (!allocator)
			return;
		MemoryTrackState& state = State();
		std::lock_guard<std::mutex> guard(state.AllocatorMutex);
		const uint32_t count = state.AllocatorCount.load(std::memory_order_relaxed);
		for (uint32_t i = 0; i < count; ++i)
		{
			if (state.Allocators[i].Ptr.load(std::memory_order_relaxed) != allocator)
				continue;
			state.Allocators[i].PeakBytes.store(0, std::memory_order_relaxed);
			state.Allocators[i].Ptr.store(nullptr, std::memory_order_release);
			return;
		}
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	namespace
	{
		GpuSlot* FindOrCreateGpuSlot(MemoryTrackState& state, const char* owner) noexcept
		{
			if (!owner || owner[0] == '\0')
				owner = "<gpu>";
			const uint32_t count = state.GpuCount.load(std::memory_order_acquire);
			for (uint32_t i = 0; i < count; ++i)
			{
				const char* existingOwner = state.Gpu[i].Name.load(std::memory_order_relaxed);
				if (existingOwner == owner || (existingOwner && std::strcmp(existingOwner, owner) == 0))
					return &state.Gpu[i];
			}
			if (count >= MemoryTrack::kMaxGpuOwners)
				return nullptr;
			state.Gpu[count].Name.store(owner, std::memory_order_relaxed);
			state.GpuCount.store(count + 1, std::memory_order_release);
			return &state.Gpu[count];
		}
	}

	void MemoryTrack::AddGpuResident(const char* owner, uint64_t bytes) noexcept
	{
		MemoryTrackState& state = State();
		if (!state.Enabled || bytes == 0)
			return;
		if (GpuSlot* slot = FindOrCreateGpuSlot(state, owner))
		{
			slot->Bytes.fetch_add(bytes, std::memory_order_relaxed);
			slot->LiveCount.fetch_add(1, std::memory_order_relaxed);
		}
		state.GpuTotal.fetch_add(bytes, std::memory_order_relaxed);
	}

	void MemoryTrack::RemoveGpuResident(const char* owner, uint64_t bytes) noexcept
	{
		MemoryTrackState& state = State();
		if (!state.Enabled || bytes == 0)
			return;
		if (GpuSlot* slot = FindOrCreateGpuSlot(state, owner))
		{
			const uint64_t current = slot->Bytes.load(std::memory_order_relaxed);
			slot->Bytes.store(current >= bytes ? current - bytes : 0, std::memory_order_relaxed);
			const uint64_t count = slot->LiveCount.load(std::memory_order_relaxed);
			if (count > 0)
				slot->LiveCount.store(count - 1, std::memory_order_relaxed);
		}
		const uint64_t total = state.GpuTotal.load(std::memory_order_relaxed);
		state.GpuTotal.store(total >= bytes ? total - bytes : 0, std::memory_order_relaxed);
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	void MemoryTrack::Tick()
	{
		MemoryTrackState& state = State();
		if (!state.Enabled)
			return;

		{
			std::lock_guard<std::mutex> guard(state.AllocatorMutex);
			const uint32_t count = state.AllocatorCount.load(std::memory_order_relaxed);
			for (uint32_t i = 0; i < count; ++i)
			{
				Allocator* allocator = state.Allocators[i].Ptr.load(std::memory_order_acquire);
				if (!allocator)
					continue;
				const uint64_t used = allocator->GetUsedMemory();
				const uint64_t current = state.Allocators[i].PeakBytes.load(std::memory_order_relaxed);
				if (used > current)
					state.Allocators[i].PeakBytes.store(used, std::memory_order_relaxed);
			}
		}

		const uint32_t tagCount = state.TagCount.load(std::memory_order_acquire);
		for (uint32_t i = 0; i < tagCount; ++i)
		{
			const uint64_t live = state.Tags[i].LiveBytes.load(std::memory_order_relaxed);
			const uint64_t peak = state.Tags[i].PeakBytes.load(std::memory_order_relaxed);
			if (live > peak)
				state.Tags[i].PeakBytes.store(live, std::memory_order_relaxed);
		}

		const uint64_t live = state.HeapLive.load(std::memory_order_relaxed);
		const uint64_t peak = state.HeapPeak.load(std::memory_order_relaxed);
		if (live > peak)
			state.HeapPeak.store(live, std::memory_order_relaxed);

		state.TrendLive[state.TrendWrite] = live;
		state.TrendGpu[state.TrendWrite] = state.GpuTotal.load(std::memory_order_relaxed);
		state.TrendWrite = (state.TrendWrite + 1) % kMaxTrendFrames;
		if (state.TrendCount < kMaxTrendFrames)
			++state.TrendCount;
	}

	// ---------------------------------------------------------------------------
	// ---------------------------------------------------------------------------

	size_t MemoryTrack::CollectAllocators(AllocatorStat* out, size_t capacity)
	{
		MemoryTrackState& state = State();
		std::lock_guard<std::mutex> guard(state.AllocatorMutex);
		size_t written = 0;
		const uint32_t count = state.AllocatorCount.load(std::memory_order_relaxed);
		for (uint32_t i = 0; i < count && written < capacity; ++i)
		{
			Allocator* allocator = state.Allocators[i].Ptr.load(std::memory_order_acquire);
			if (!allocator)
				continue;
			AllocatorStat& stat = out[written++];
			stat.Name = allocator->GetDebugName();
			stat.UsedBytes = allocator->GetUsedMemory();
			stat.TotalReserved = allocator->GetSize();
			stat.NumAllocations = allocator->GetNumAllocations();
			stat.PeakBytes = state.Allocators[i].PeakBytes.load(std::memory_order_relaxed);
		}
		return written;
	}

	size_t MemoryTrack::CollectTags(TagStat* out, size_t capacity)
	{
		MemoryTrackState& state = State();
		size_t written = 0;
		const uint32_t count = state.TagCount.load(std::memory_order_acquire);
		for (uint32_t i = 0; i < count && written < capacity; ++i)
		{
			const char* name = state.Tags[i].Name.load(std::memory_order_relaxed);
			if (!name)
				continue;
			TagStat& stat = out[written++];
			stat.Name = name;
			stat.LiveBytes = state.Tags[i].LiveBytes.load(std::memory_order_relaxed);
			stat.PeakBytes = state.Tags[i].PeakBytes.load(std::memory_order_relaxed);
			stat.LiveCount = state.Tags[i].LiveCount.load(std::memory_order_relaxed);
			stat.TotalAllocs = state.Tags[i].TotalAllocs.load(std::memory_order_relaxed);
			stat.TotalFrees = state.Tags[i].TotalFrees.load(std::memory_order_relaxed);
		}
		return written;
	}

	size_t MemoryTrack::CollectGpuOwners(GpuOwnerStat* out, size_t capacity)
	{
		MemoryTrackState& state = State();
		size_t written = 0;
		const uint32_t count = state.GpuCount.load(std::memory_order_acquire);
		for (uint32_t i = 0; i < count && written < capacity; ++i)
		{
			const char* name = state.Gpu[i].Name.load(std::memory_order_relaxed);
			if (!name)
				continue;
			GpuOwnerStat& stat = out[written++];
			stat.Name = name;
			stat.Bytes = state.Gpu[i].Bytes.load(std::memory_order_relaxed);
			stat.LiveCount = state.Gpu[i].LiveCount.load(std::memory_order_relaxed);
		}
		return written;
	}

	size_t MemoryTrack::CollectLeaks(LeakEntry* out, size_t capacity)
	{
		MemoryTrackState& state = State();
		size_t written = 0;
		for (uint32_t index = 0; index < state.Capacity && written < capacity; ++index)
		{
			const Slot& slot = state.Slots[index];
			if (slot.Key == 0)
				continue;
			LeakEntry& entry = out[written++];
			entry.Address = reinterpret_cast<void*>(slot.Key);
			entry.Size = slot.Size;
			entry.Tag = slot.Tag != 0
				? state.Tags[slot.Tag - 1].Name.load(std::memory_order_relaxed)
				: nullptr;
		}
		return written;
	}
	size_t MemoryTrack::CollectSites(SiteStat* out, size_t capacity)
	{
		MemoryTrackState& state = State();
		const uint32_t count = state.SiteCount.load(std::memory_order_acquire);
		size_t written = 0;
		for (uint32_t i = 0; i < count && written < capacity; ++i)
		{
			SiteStat& stat = out[written++];
			stat.Origin = state.Sites[i].Origin.load(std::memory_order_relaxed);
			stat.LiveBytes = state.Sites[i].LiveBytes.load(std::memory_order_relaxed);
			stat.LiveCount = state.Sites[i].LiveCount.load(std::memory_order_relaxed);
			stat.TotalAllocs = state.Sites[i].TotalAllocs.load(std::memory_order_relaxed);
		}
		std::sort(out, out + written, [](const SiteStat& a, const SiteStat& b)
			{
				if (a.LiveBytes != b.LiveBytes)
					return a.LiveBytes > b.LiveBytes;
				return a.LiveCount > b.LiveCount;
			});
		return written;
	}

	uint32_t MemoryTrack::SiteSamplingRate() noexcept
	{
		return State().SiteSampling.load(std::memory_order_relaxed);
	}

	size_t MemoryTrack::DumpReport(const char* path, size_t topSites)
	{
		if (!path || path[0] == 0)
			return 0;

		SymbolResolver::SuppressionScope suppress;

		std::ofstream stream(path, std::ios::trunc);
		if (!stream)
			return 0;

		size_t lines = 0;
		char buffer[1024];

		const uint32_t sampling = SiteSamplingRate();
		std::snprintf(buffer, sizeof(buffer),
			"# MemoryTrack report\n"
			"heapLive=%llu heapPeak=%llu liveAllocs=%llu pools=%llu gpuResident=%llu "
			"untrackedFrees=%llu siteSampling=1/%u insertFailures=%llu\n",
			static_cast<unsigned long long>(HeapLiveBytes()),
			static_cast<unsigned long long>(HeapPeakBytes()),
			static_cast<unsigned long long>(LiveAllocationCount()),
			static_cast<unsigned long long>(PoolUsedBytes()),
			static_cast<unsigned long long>(GpuResidentBytes()),
			static_cast<unsigned long long>(UnknownFrees()),
			sampling,
			static_cast<unsigned long long>(State().InsertFailures.load(std::memory_order_relaxed)));
		stream << buffer;
		++lines;

		std::vector<SiteStat> sites(static_cast<size_t>(State().SiteCount.load(std::memory_order_relaxed)) + 1);
		const size_t siteCount = CollectSites(sites.data(), sites.size());
		stream << "\n# top live call sites (1/" << sampling << " sampled)\n";
		for (size_t i = 0; i < siteCount && i < topSites; ++i)
		{
			std::snprintf(buffer, sizeof(buffer), "%10llu B  x%-6llu  %s\n",
				static_cast<unsigned long long>(sites[i].LiveBytes),
				static_cast<unsigned long long>(sites[i].LiveCount),
				SymbolResolver::Describe(sites[i].Origin).c_str());
			stream << buffer;
			++lines;
		}

		std::vector<LeakEntry> all(65536);
		const size_t leakCount = CollectLeaks(all.data(), all.size());
		{
			struct Bucket { const char* Label; uint64_t Count; uint64_t Bytes; };
			Bucket buckets[] = {
				{ "<=64B", 0, 0 }, { "<=256B", 0, 0 }, { "<=1KB", 0, 0 },
				{ "<=16KB", 0, 0 }, { "<=1MB", 0, 0 }, { ">1MB", 0, 0 },
			};
			for (size_t i = 0; i < leakCount; ++i)
			{
				const uint64_t size = all[i].Size;
				const size_t bucket = size <= 64 ? 0 : size <= 256 ? 1 : size <= 1024 ? 2
					: size <= 16 * 1024 ? 3 : size <= 1024 * 1024 ? 4 : 5;
				buckets[bucket].Count += 1;
				buckets[bucket].Bytes += size;
			}
			stream << "\n# live allocation size histogram\n";
			for (const Bucket& bucket : buckets)
			{
				std::snprintf(buffer, sizeof(buffer), "%-8s count=%-8llu bytes=%llu\n",
					bucket.Label,
					static_cast<unsigned long long>(bucket.Count),
					static_cast<unsigned long long>(bucket.Bytes));
				stream << buffer;
				++lines;
			}
		}

		std::sort(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(leakCount),
			[](const LeakEntry& a, const LeakEntry& b) { return a.Size > b.Size; });
		stream << "\n# top live allocations by size\n";
		for (size_t i = 0; i < leakCount && i < topSites; ++i)
		{
			std::snprintf(buffer, sizeof(buffer), "%10llu B  tag=%s\n",
				static_cast<unsigned long long>(all[i].Size), all[i].Tag ? all[i].Tag : "-");
			stream << buffer;
			++lines;
			if (all[i].Origin)
			{
				stream << "              " << SymbolResolver::Describe(all[i].Origin) << "\n";
				++lines;
			}
		}

		stream.flush();
		WLD_CORE_INFO("[memory] dump written: {0} ({1} lines)", path, lines);
		return lines;
	}

	size_t MemoryTrack::CollectTrend(uint64_t* liveBytes, uint64_t* gpuBytes, size_t capacity)
	{
		MemoryTrackState& state = State();
		const size_t count = std::min<size_t>(state.TrendCount, capacity);
		//
		//
		const size_t start = (state.TrendWrite + kMaxTrendFrames - count) % kMaxTrendFrames;
		for (size_t i = 0; i < count; ++i)
		{
			const size_t index = (start + i) % kMaxTrendFrames;
			if (liveBytes)
				liveBytes[i] = state.TrendLive[index];
			if (gpuBytes)
				gpuBytes[i] = state.TrendGpu[index];
		}
		return count;
	}

	uint64_t MemoryTrack::HeapLiveBytes() { return State().HeapLive.load(std::memory_order_relaxed); }
	uint64_t MemoryTrack::HeapPeakBytes() { return State().HeapPeak.load(std::memory_order_relaxed); }
	uint64_t MemoryTrack::GpuResidentBytes() { return State().GpuTotal.load(std::memory_order_relaxed); }
	uint64_t MemoryTrack::LiveAllocationCount() { return State().HeapLiveCount.load(std::memory_order_relaxed); }
	uint64_t MemoryTrack::UnknownFrees() { return State().UnknownFrees.load(std::memory_order_relaxed); }

	uint64_t MemoryTrack::PoolUsedBytes()
	{
		MemoryTrackState& state = State();
		std::lock_guard<std::mutex> guard(state.AllocatorMutex);
		uint64_t total = 0;
		const uint32_t count = state.AllocatorCount.load(std::memory_order_relaxed);
		for (uint32_t i = 0; i < count; ++i)
		{
			if (Allocator* allocator = state.Allocators[i].Ptr.load(std::memory_order_acquire))
				total += allocator->GetUsedMemory();
		}
		return total;
	}

	std::string MemoryTrack::DescribeText()
	{
		char buffer[512];
		std::snprintf(buffer, sizeof(buffer),
			"Memory: heap live %.2f MB (peak %.2f MB, %llu allocs live) | pools %.2f MB | GPU %.2f MB | untracked frees %llu\n",
			static_cast<double>(HeapLiveBytes()) / (1024.0 * 1024.0),
			static_cast<double>(HeapPeakBytes()) / (1024.0 * 1024.0),
			static_cast<unsigned long long>(LiveAllocationCount()),
			static_cast<double>(PoolUsedBytes()) / (1024.0 * 1024.0),
			static_cast<double>(GpuResidentBytes()) / (1024.0 * 1024.0),
			static_cast<unsigned long long>(UnknownFrees()));
		return buffer;
	}

	std::string MemoryTrack::DescribeJson()
	{
		TagStat tags[16];
		const size_t tagCount = CollectTags(tags, 16);
		GpuOwnerStat gpu[8];
		const size_t gpuCount = CollectGpuOwners(gpu, 8);

		std::string out;
		out.reserve(1024);
		char buffer[512];
		std::snprintf(buffer, sizeof(buffer),
			"{\"enabled\":%s,\"heapLive\":%llu,\"heapPeak\":%llu,\"liveAllocs\":%llu,"
			"\"pools\":%llu,\"gpuResident\":%llu,\"untrackedFrees\":%llu,\"tags\":[",
			Enabled() ? "true" : "false",
			static_cast<unsigned long long>(HeapLiveBytes()),
			static_cast<unsigned long long>(HeapPeakBytes()),
			static_cast<unsigned long long>(LiveAllocationCount()),
			static_cast<unsigned long long>(PoolUsedBytes()),
			static_cast<unsigned long long>(GpuResidentBytes()),
			static_cast<unsigned long long>(UnknownFrees()));
		out += buffer;

		for (size_t i = 0; i < tagCount; ++i)
		{
			std::snprintf(buffer, sizeof(buffer),
				"%s{\"name\":\"%s\",\"live\":%llu,\"peak\":%llu,\"allocs\":%llu}",
				i == 0 ? "" : ",", tags[i].Name ? tags[i].Name : "",
				static_cast<unsigned long long>(tags[i].LiveBytes),
				static_cast<unsigned long long>(tags[i].PeakBytes),
				static_cast<unsigned long long>(tags[i].LiveCount));
			out += buffer;
		}
		out += "],\"gpu\":[";
		for (size_t i = 0; i < gpuCount; ++i)
		{
			std::snprintf(buffer, sizeof(buffer),
				"%s{\"name\":\"%s\",\"bytes\":%llu,\"count\":%llu}",
				i == 0 ? "" : ",", gpu[i].Name ? gpu[i].Name : "",
				static_cast<unsigned long long>(gpu[i].Bytes),
				static_cast<unsigned long long>(gpu[i].LiveCount));
			out += buffer;
		}
		out += "]}";
		return out;
	}
}
