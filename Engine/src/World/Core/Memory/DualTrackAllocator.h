#pragma once

#include "World/Core/Export.h"
#include "World/Core/Memory/Allocator.h"
#include "World/Core/Memory/FrameArena.h"

namespace World
{
	#pragma region Macro

	#define WLD_FRAME_NEW(T, ...) ::World::FrameArena::Get().New<T>(__VA_ARGS__)
	#define WLD_ENGINE_NEW(T, ...) Application::Get().GetEngineAllocator().New<T>(__VA_ARGS__)

	#pragma endregion

	class LinearAllocator;

	struct SOSPage
	{
		LinearAllocator* Alloc = nullptr;
		void* RawMemory = nullptr;
		SOSPage* Next = nullptr;
		std::string DebugName;
	};

	struct LOSPage
	{
		void* Data = nullptr;
		size_t Size = 0;
		LOSPage* Next = nullptr;
	};

	class WLD_API DualTrackAllocator : public Allocator
	{
	public:
		DualTrackAllocator(const char* debugName, size_t pageSize = 2 * 1024 * 1024);

		void Reset();

		~DualTrackAllocator()override;

		void* Allocate(size_t size, size_t alignment = 8) override;

	protected:
		void RegisterDestructor(void* obj, DestructorFunc func) override;
	private:
		SOSPage* CreateSOSPage(size_t size);

		void* AllocateLOS(size_t size, size_t alignment);
	private:
		size_t m_PageSize = 0;
		size_t m_Threshold = 0;
		DestructorNode* m_DestructorChain = nullptr;
		SOSPage* m_HeadSOS = nullptr;
		SOSPage* m_CurrentSOS = nullptr;
		LOSPage* m_HeadLOS = nullptr;
	};
}

