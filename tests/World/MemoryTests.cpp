//
//
#include "World/Core/Memory/DualTrackAllocator.h"
#include "World/Core/Memory/FrameArena.h"
#include "World/Core/Memory/LinearAllocator.h"
#include "World/Profiling/MemoryTrack.h"
#include "World/Profiling/ProfilingMacros.h"
#include "World/RHI/RhiTexture.h"

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
	int g_Checks = 0;

	void Check(bool condition, const char* expression, int line)
	{
		++g_Checks;
		if (!condition)
			throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + expression);
	}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

	struct Tracked
	{
		static std::atomic<int> Live;
		static std::atomic<int> Destroyed;
		uint32_t Value = 0;

		explicit Tracked(uint32_t value) : Value(value) { ++Live; }
		~Tracked() { --Live; ++Destroyed; }
	};
	std::atomic<int> Tracked::Live { 0 };
	std::atomic<int> Tracked::Destroyed { 0 };

	using TagStat = World::Profiling::MemoryTrack::TagStat;
	using AllocatorStat = World::Profiling::MemoryTrack::AllocatorStat;
	using GpuOwnerStat = World::Profiling::MemoryTrack::GpuOwnerStat;
	using LeakEntry = World::Profiling::MemoryTrack::LeakEntry;

	LeakEntry g_LeakScan[65536];

	uint64_t TagLiveBytes(const char* name)
	{
		TagStat stats[World::Profiling::MemoryTrack::kMaxTags];
		const size_t count = World::Profiling::MemoryTrack::CollectTags(stats, World::Profiling::MemoryTrack::kMaxTags);
		for (size_t i = 0; i < count; ++i)
			if (stats[i].Name && std::strcmp(stats[i].Name, name) == 0)
				return stats[i].LiveBytes;
		return 0;
	}

	uint64_t TagPeakBytes(const char* name)
	{
		TagStat stats[World::Profiling::MemoryTrack::kMaxTags];
		const size_t count = World::Profiling::MemoryTrack::CollectTags(stats, World::Profiling::MemoryTrack::kMaxTags);
		for (size_t i = 0; i < count; ++i)
			if (stats[i].Name && std::strcmp(stats[i].Name, name) == 0)
				return stats[i].PeakBytes;
		return 0;
	}
}

int main()
{
	try
	{
		World::Profiling::MemoryTrack::Init();

		{
			World::FrameArena& arena = World::FrameArena::Get();
			void* a = arena.Allocate(64, 64);
			void* b = arena.Allocate(32, 16);
			CHECK(a != nullptr && b != nullptr);
			CHECK(reinterpret_cast<uintptr_t>(a) % 64 == 0);
			CHECK(reinterpret_cast<uintptr_t>(b) % 16 == 0);
			CHECK(arena.GetUsedMemory() >= 96);
			CHECK(arena.IsOwnerThread());
			arena.Reset();
			CHECK(arena.GetUsedMemory() == 0);
		}

		{
			World::FrameArena& arena = World::FrameArena::Get();
			Tracked::Destroyed = 0;
			auto* object = arena.New<Tracked>(7u);
			CHECK(object->Value == 7);
			CHECK(Tracked::Live.load() == 1);
			arena.Reset();
			CHECK(Tracked::Destroyed.load() == 1);
			CHECK(Tracked::Live.load() == 0);
		}

		{
			World::FrameArena& mainArena = World::FrameArena::Get();
			mainArena.Reset();
			const size_t usedBefore = mainArena.GetUsedMemory();

			std::atomic<size_t> workerUsed { 0 };
			std::atomic<bool> workerOwned { false };
			std::thread worker([&]()
			{
				World::FrameArena& workerArena = World::FrameArena::Get();
				void* memory = workerArena.Allocate(256, 32);
				workerOwned = memory != nullptr && workerArena.IsOwnerThread();
				workerUsed = workerArena.GetUsedMemory();
			});
			worker.join();

			CHECK(workerOwned.load());
			CHECK(workerUsed.load() >= 256);
			CHECK(mainArena.GetUsedMemory() == usedBefore);

			std::vector<World::AllocatorStats> stats;
			CHECK(World::FrameArena::CollectStats(stats) >= 1);
			size_t used = 0, reserved = 0;
			World::FrameArena::TotalUsage(used, reserved);
			CHECK(used >= workerUsed.load());
			CHECK(reserved > 0);

			World::FrameArena::ResetAll();
			World::FrameArena::TotalUsage(used, reserved);
			CHECK(used == 0);
		}

		{
			World::FrameArena& arena = World::FrameArena::Get();
			arena.Reset();
			std::vector<void*> blocks;
			for (int i = 0; i < 64; ++i)
				blocks.push_back(arena.Allocate(256 * 1024, 64));
			bool allValid = true;
			for (void* block : blocks)
				allValid = allValid && block != nullptr;
			CHECK(allValid);
			CHECK(arena.GetPageCount() > 1);
			arena.Reset();
		}

		{
			World::DualTrackAllocator allocator("MemoryTest", 512 * 1024);
			void* small = allocator.Allocate(1024, 16);
			void* large = allocator.Allocate(2 * 1024 * 1024, 64);
			CHECK(small != nullptr && large != nullptr);
			CHECK(reinterpret_cast<uintptr_t>(large) % 64 == 0);
			allocator.Reset();
		}

		using namespace World::Profiling;

		{
			CHECK(MemoryTrack::Enabled());

			const uint64_t beforeLive = TagLiveBytes("MemoryTest.Tag");

			void* tagged = nullptr;
			{
				WLD_MEM_TAG("MemoryTest.Tag");
				tagged = ::operator new(64 * 1024);
			}
			CHECK(TagLiveBytes("MemoryTest.Tag") == beforeLive + 64 * 1024);

			MemoryTrack::Tick();
			CHECK(TagPeakBytes("MemoryTest.Tag") >= beforeLive + 64 * 1024);

			::operator delete(tagged);
			CHECK(TagLiveBytes("MemoryTest.Tag") == beforeLive);

			void* untagged = ::operator new(2048);
			CHECK(TagLiveBytes("MemoryTest.Tag") == beforeLive);
			::operator delete(untagged);

			std::vector<uint64_t> trend(8, 0);
			const size_t trendCount = MemoryTrack::CollectTrend(trend.data(), nullptr, trend.size());
			CHECK(trendCount > 0);
		}

		{
			std::vector<uint8_t> buffer(64 * 1024);
			World::LinearAllocator allocator(buffer.size(), buffer.data(), "MemoryTestTracked");
			(void)allocator.Allocate(1024, 8);

			MemoryTrack::Tick();
			AllocatorStat stats[MemoryTrack::kMaxAllocators];
			const size_t count = MemoryTrack::CollectAllocators(stats, MemoryTrack::kMaxAllocators);
			size_t occurrences = 0;
			for (size_t i = 0; i < count; ++i)
			{
				if (stats[i].Name && std::strcmp(stats[i].Name, "MemoryTestTracked") == 0)
				{
					++occurrences;
					CHECK(stats[i].UsedBytes >= 1024);
					CHECK(stats[i].PeakBytes >= stats[i].UsedBytes);
					CHECK(stats[i].TotalReserved == 64 * 1024);
				}
			}
			CHECK(occurrences == 1);
		}

		//
		{
			constexpr size_t kWindow = 8;
			uint64_t trend[kWindow] = {};
			size_t count = 0;

			for (uint32_t frame = 0; frame < 40; ++frame)
			{
				MemoryTrack::AddGpuResident("MemoryTest.Trend", 1024);
				MemoryTrack::Tick();
				count = MemoryTrack::CollectTrend(nullptr, trend, kWindow);
			}
			CHECK(count == kWindow);

			const uint64_t current = MemoryTrack::GpuResidentBytes();
			CHECK(trend[kWindow - 1] == current);
			CHECK(trend[0] < trend[kWindow - 1]);

			for (uint32_t frame = 0; frame < 40; ++frame)
				MemoryTrack::RemoveGpuResident("MemoryTest.Trend", 1024);
		}

		{
			const uint64_t before = MemoryTrack::GpuResidentBytes();

			MemoryTrack::AddGpuResident("MemoryTest.Gpu", 4 * 1024 * 1024);
			MemoryTrack::AddGpuResident("MemoryTest.Gpu", 1 * 1024 * 1024);
			CHECK(MemoryTrack::GpuResidentBytes() == before + 5 * 1024 * 1024);

			{
				GpuOwnerStat owners[MemoryTrack::kMaxGpuOwners];
				const size_t count = MemoryTrack::CollectGpuOwners(owners, MemoryTrack::kMaxGpuOwners);
				bool found = false;
				for (size_t i = 0; i < count; ++i)
					if (owners[i].Name && std::strcmp(owners[i].Name, "MemoryTest.Gpu") == 0)
					{
						found = true;
						CHECK(owners[i].Bytes == 5 * 1024 * 1024);
						CHECK(owners[i].LiveCount == 2);
					}
				CHECK(found);
			}

			MemoryTrack::RemoveGpuResident("MemoryTest.Gpu", 4 * 1024 * 1024);
			MemoryTrack::RemoveGpuResident("MemoryTest.Gpu", 1 * 1024 * 1024);
			CHECK(MemoryTrack::GpuResidentBytes() == before);

			MemoryTrack::RemoveGpuResident("MemoryTest.Gpu", 999);
			CHECK(MemoryTrack::GpuResidentBytes() == before);
		}

		{
			using namespace World::Rhi;
			{
				TextureDesc desc;
				desc.Format = Format::R8G8B8A8_UNORM;
				desc.Extent = { 256, 256, 1 };
				desc.MipLevels = 1;
				CHECK(EstimateTextureBytes(desc) == 256ull * 256ull * 4ull);
			}
			{
				TextureDesc desc;
				desc.Format = Format::R8G8B8A8_UNORM;
				desc.Extent = { 256, 256, 1 };
				desc.MipLevels = 9;
				const uint64_t expected =
					(256ull * 256 + 128 * 128 + 64 * 64 + 32 * 32 + 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2 + 1 * 1) * 4;
				CHECK(EstimateTextureBytes(desc) == expected);
			}
			{
				TextureDesc desc;
				desc.Format = Format::BC1_UNORM;
				desc.Extent = { 64, 64, 1 };
				desc.MipLevels = 1;
				CHECK(EstimateTextureBytes(desc) == 16ull * 16ull * 8ull);
			}
			{
				const uint64_t beforeUnaccounted = UnaccountedTextureCount();
				TextureDesc desc;
				desc.Format = Format::Undefined;
				desc.Extent = { 64, 64, 1 };
				desc.MipLevels = 1;
				CHECK(EstimateTextureBytes(desc) == 0);
				CHECK(UnaccountedTextureCount() == beforeUnaccounted + 1);
			}
		}

		{
			void* leaked = ::operator new(1234);
			{
				const size_t count = MemoryTrack::CollectLeaks(g_LeakScan, 65536);
				bool found = false;
				for (size_t i = 0; i < count; ++i)
					if (g_LeakScan[i].Address == leaked)
					{
						found = true;
						CHECK(g_LeakScan[i].Size == 1234);
					}
				CHECK(found);
			}
			::operator delete(leaked);
		}

		CHECK(g_Checks >= 44);

		World::Profiling::MemoryTrack::Shutdown();

		std::printf("World.Memory: all checks passed (%d checks)\n", g_Checks);
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "World.Memory: FAILED after %d checks: %s\n", g_Checks, error.what());
		return 1;
	}
}
