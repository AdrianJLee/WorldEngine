#pragma once

#include "World/Core/Export.h"

#include <cstddef>
#include <cstdint>

namespace World
{
	class Allocator;
}

namespace World::Profiling
{
	// =============================================================================
	//
	//
	//
	// =============================================================================
	class WLD_API MemoryTrack
	{
	public:
		static constexpr uint32_t kMaxTags = 256;
		static constexpr uint32_t kMaxGpuOwners = 64;
		static constexpr uint32_t kMaxAllocators = 64;
		static constexpr uint32_t kMaxTrendFrames = 3600;

		struct AllocatorStat
		{
			const char* Name = nullptr;
			size_t UsedBytes = 0;
			size_t TotalReserved = 0;
			size_t NumAllocations = 0;
			uint64_t PeakBytes = 0;
		};

		struct TagStat
		{
			const char* Name = nullptr;
			uint64_t LiveBytes = 0;
			uint64_t PeakBytes = 0;
			uint64_t LiveCount = 0;
			uint64_t TotalAllocs = 0;
			uint64_t TotalFrees = 0;
		};

		struct GpuOwnerStat
		{
			const char* Name = nullptr;
			uint64_t Bytes = 0;
			uint64_t LiveCount = 0;
		};

		struct SiteStat
		{
			void* Origin = nullptr;
			uint64_t LiveBytes = 0;
			uint64_t LiveCount = 0;
			uint64_t TotalAllocs = 0;
		};

		struct LeakEntry
		{
			const char* Tag = nullptr;
			void* Address = nullptr;
			uint64_t Size = 0;
			void* Origin = nullptr;
		};

		static MemoryTrack& Get();

		static void Init();
		static void Shutdown();
		static bool Enabled() noexcept;

		static void PushTag(const char* tag) noexcept;
		static void PopTag() noexcept;
		static const char* CurrentTagName() noexcept;

		static void RegisterAllocator(Allocator* allocator) noexcept;
		static void UnregisterAllocator(Allocator* allocator) noexcept;

		static bool ShouldSampleSite() noexcept;

		static void RecordAllocate(void* ptr, size_t size, void* origin = nullptr) noexcept;
		static void RecordDeallocate(void* ptr) noexcept;

		static void AddGpuResident(const char* owner, uint64_t bytes) noexcept;
		static void RemoveGpuResident(const char* owner, uint64_t bytes) noexcept;

		static void Tick();

		static size_t CollectAllocators(AllocatorStat* out, size_t capacity);
		static size_t CollectTags(TagStat* out, size_t capacity);
		static size_t CollectGpuOwners(GpuOwnerStat* out, size_t capacity);
		static size_t CollectLeaks(LeakEntry* out, size_t capacity);
		static size_t CollectSites(SiteStat* out, size_t capacity);
		static uint32_t SiteSamplingRate() noexcept;
		static size_t DumpReport(const char* path, size_t topSites = 24);
		static size_t CollectTrend(uint64_t* liveBytes, uint64_t* gpuBytes, size_t capacity);

		static uint64_t HeapLiveBytes();
		static uint64_t HeapPeakBytes();
		static uint64_t PoolUsedBytes();
		static uint64_t GpuResidentBytes();
		static uint64_t LiveAllocationCount();
		static uint64_t UnknownFrees();

		static std::string DescribeText();
		static std::string DescribeJson();

		class MemoryTagScope
		{
		public:
			explicit MemoryTagScope(const char* tag) noexcept
			{
				MemoryTrack::PushTag(tag);
			}
			~MemoryTagScope()
			{
				MemoryTrack::PopTag();
			}
			MemoryTagScope(const MemoryTagScope&) = delete;
			MemoryTagScope& operator=(const MemoryTagScope&) = delete;
		};

	private:
		MemoryTrack() = default;
		MemoryTrack(const MemoryTrack&) = delete;
		MemoryTrack& operator=(const MemoryTrack&) = delete;

		uint32_t AcquireTag(const char* name) noexcept;
		void ReleaseTag(uint32_t tagId) noexcept;

		void InsertRecord(void* ptr, size_t size, uint32_t tagId, void* origin, uint32_t siteIndex) noexcept;
		uint32_t AcquireSite(void* origin) noexcept;
		bool EraseRecord(void* ptr, size_t* sizeOut, uint32_t* tagOut, uint32_t* siteOut) noexcept;
	};
}
