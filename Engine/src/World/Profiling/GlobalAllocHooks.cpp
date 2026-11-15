// =============================================================================
//
//
//
// =============================================================================

#include "wldpch.h"
#include "World/Profiling/MemoryTrack.h"

#include <cstdlib>

#if defined(WLD_PLATFORM_WINDOWS)
#include <intrin.h>

extern "C" __declspec(dllimport) unsigned short __stdcall CaptureStackBackTrace(
	unsigned long FramesToSkip,
	unsigned long FramesToCapture,
	void** BackTrace,
	unsigned long* BackTraceHash);

namespace
{
	inline void* CaptureCallerFrame() noexcept
	{
		void* stack[4] = {};
		const unsigned short count = CaptureStackBackTrace(1, 4, stack, nullptr);
		if (count > 2 && stack[2])
			return stack[2];
		if (count > 1 && stack[1])
			return stack[1];
		return stack[0] ? stack[0] : _ReturnAddress();
	}
}
#else
namespace
{
	inline void* CaptureCallerFrame() noexcept { return nullptr; }
}
#endif
#include <new>

namespace
{
	thread_local int t_HookDepth = 0;

	struct HookGuard
	{
		HookGuard() noexcept { ++t_HookDepth; }
		~HookGuard() { --t_HookDepth; }
		bool ShouldRecord() const noexcept { return t_HookDepth == 1; }
	};
}

void* operator new(size_t size)
{
	if (void* memory = std::malloc(size ? size : 1))
	{
		HookGuard guard;
		if (guard.ShouldRecord())
			World::Profiling::MemoryTrack::RecordAllocate(memory, size, World::Profiling::MemoryTrack::ShouldSampleSite() ? CaptureCallerFrame() : nullptr);
		return memory;
	}
	throw std::bad_alloc();
}

void* operator new[](size_t size)
{
	return ::operator new(size);
}

void* operator new(size_t size, const std::nothrow_t&) noexcept
{
	void* memory = std::malloc(size ? size : 1);
	if (!memory)
		return nullptr;
	HookGuard guard;
	if (guard.ShouldRecord())
		World::Profiling::MemoryTrack::RecordAllocate(memory, size, World::Profiling::MemoryTrack::ShouldSampleSite() ? CaptureCallerFrame() : nullptr);
	return memory;
}

void* operator new[](size_t size, const std::nothrow_t& tag) noexcept
{
	return ::operator new(size, tag);
}

void operator delete(void* memory) noexcept
{
	if (!memory)
		return;
	HookGuard guard;
	if (guard.ShouldRecord())
		World::Profiling::MemoryTrack::RecordDeallocate(memory);
	std::free(memory);
}

void operator delete[](void* memory) noexcept
{
	::operator delete(memory);
}

void operator delete(void* memory, size_t) noexcept
{
	::operator delete(memory);
}

void operator delete[](void* memory, size_t) noexcept
{
	::operator delete(memory);
}

void operator delete(void* memory, const std::nothrow_t&) noexcept
{
	::operator delete(memory);
}

void operator delete[](void* memory, const std::nothrow_t&) noexcept
{
	::operator delete(memory);
}

void* operator new(size_t size, std::align_val_t alignment)
{
	const size_t aligned = static_cast<size_t>(alignment);
	const size_t rounded = (size + aligned - 1) & ~(aligned - 1);
	void* memory = _aligned_malloc(rounded ? rounded : aligned, aligned);
	if (!memory)
		throw std::bad_alloc();
	return memory;
}

void* operator new[](size_t size, std::align_val_t alignment)
{
	return ::operator new(size, alignment);
}

void operator delete(void* memory, std::align_val_t alignment) noexcept
{
	if (memory)
		_aligned_free(memory);
}

void operator delete[](void* memory, std::align_val_t alignment) noexcept
{
	::operator delete(memory, alignment);
}

void operator delete(void* memory, size_t, std::align_val_t alignment) noexcept
{
	::operator delete(memory, alignment);
}

void operator delete[](void* memory, size_t, std::align_val_t alignment) noexcept
{
	::operator delete(memory, alignment);
}
