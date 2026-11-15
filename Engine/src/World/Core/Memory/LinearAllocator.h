#pragma once

#include "World/Core/Export.h"
#include "World/Core/Memory/Allocator.h"

namespace World
{
	class WLD_API LinearAllocator : public Allocator
	{
	public:
		LinearAllocator(size_t size, void* start, const char* debugName);

		~LinearAllocator() override = default;

		void* Allocate(size_t size, size_t alignment = 8) override;

		void Reset();

	private:
		void* m_CurrentPos;
	};
}