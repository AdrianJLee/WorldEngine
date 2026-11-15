#include "wldpch.h"
#include "World/Core/Memory/DualTrackAllocator.h"
#include "World/Core/Memory/LinearAllocator.h"
namespace World
{
	DualTrackAllocator::DualTrackAllocator(const char* debugName, size_t pageSize)
		: Allocator(0, nullptr, debugName, AllocatorType::DualTrack), m_PageSize(pageSize)
	{
		m_Threshold = m_PageSize / 4;

		m_HeadSOS = CreateSOSPage(m_PageSize);
		m_CurrentSOS = m_HeadSOS;
	}

	void DualTrackAllocator::Reset()
	{
		DestructorNode* curr = m_DestructorChain;
		while (curr != nullptr)
		{
			if (curr->Callback)
			{
				curr->Callback(curr->Object);
			}
			curr = curr->Next;
		}
		m_DestructorChain = nullptr;

		SOSPage* currSOS = m_HeadSOS;
		while (currSOS)
		{
			currSOS->Alloc->Reset();
			currSOS = currSOS->Next;
		}
		m_CurrentSOS = m_HeadSOS;

		LOSPage* currLOS = m_HeadLOS;
		while (currLOS)
		{
			LOSPage* toDelete = currLOS;
			currLOS = currLOS->Next;

			m_Size -= toDelete->Size;

			_aligned_free(toDelete->Data);
			delete toDelete;
		}
		m_HeadLOS = nullptr;
		m_UsedMemory = 0;
		m_NumAllocations = 0;
	}
	DualTrackAllocator::~DualTrackAllocator()
	{
		Reset();
		SOSPage* currSOS = m_HeadSOS;
		while (currSOS)
		{
			SOSPage* toDelete = currSOS;
			currSOS = currSOS->Next;
			delete toDelete->Alloc;
			_aligned_free(toDelete->RawMemory);
			delete toDelete;
		}
		m_HeadSOS = nullptr;
		LOSPage* currLOS = m_HeadLOS;
		while (currLOS)
		{
			LOSPage* toDelete = currLOS;
			currLOS = currLOS->Next;
			_aligned_free(toDelete->Data);
			delete toDelete;
		}
		m_HeadLOS = nullptr;
	}
	void* DualTrackAllocator::Allocate(size_t size, size_t alignment)
	{
		if (size > m_Threshold)
		{
			return AllocateLOS(size, alignment);
		}

		void* ptr = m_CurrentSOS->Alloc->Allocate(size, alignment);

		if (!ptr)
		{
			if (m_CurrentSOS->Next)
			{
				m_CurrentSOS = m_CurrentSOS->Next;
				m_CurrentSOS->Alloc->Reset();
			}
			else
			{
				SOSPage* newPage = CreateSOSPage(m_PageSize);
				m_CurrentSOS->Next = newPage;
				m_CurrentSOS = newPage;
			}
			ptr = m_CurrentSOS->Alloc->Allocate(size, alignment);
		}

		m_UsedMemory += size;
		m_NumAllocations++;
		return ptr;
	}

	void DualTrackAllocator::RegisterDestructor(void* obj, DestructorFunc func)
	{
		void* nodeMem = this->Allocate(sizeof(DestructorNode), alignof(DestructorNode));
		DestructorNode* node = reinterpret_cast<DestructorNode*>(nodeMem);

		node->Callback = func;
		node->Object = obj;

		node->Next = m_DestructorChain;
		m_DestructorChain = node;
	}

	SOSPage* DualTrackAllocator::CreateSOSPage(size_t size)
	{
		void* raw = _aligned_malloc(size, 64);

		std::string debugName = (std::string(m_DebugName) + "_SOSPage");
		SOSPage* sosPage = new SOSPage { nullptr, raw, nullptr,debugName };
		LinearAllocator* linear = new LinearAllocator(size, raw, sosPage->DebugName.c_str());
		sosPage->Alloc = linear;

		m_Size += size;

		return sosPage;
	}


	void* DualTrackAllocator::AllocateLOS(size_t size, size_t alignment)
	{
		void* raw = _aligned_malloc(size, alignment);

		LOSPage* newPage = new LOSPage { raw, size, m_HeadLOS };
		m_HeadLOS = newPage;

		m_Size += size;
		m_UsedMemory += size;
		m_NumAllocations++;

		return raw;
	}
}