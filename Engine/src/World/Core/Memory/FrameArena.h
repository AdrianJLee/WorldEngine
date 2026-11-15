#pragma once

#include "World/Core/Export.h"

#include "World/Core/Memory/Allocator.h"
#include "World/Core/Memory/LinearAllocator.h"

#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace World
{

	//
	class WLD_API FrameArena final : public Allocator
	{
	public:
		FrameArena(const FrameArena&) = delete;
		FrameArena& operator=(const FrameArena&) = delete;
		static FrameArena& Get();
		static void ResetAll();
		static void Shutdown();
		static size_t CollectStats(std::vector<AllocatorStats>& out);
		static void TotalUsage(size_t& usedBytes, size_t& reservedBytes);

		void* Allocate(size_t size, size_t alignment = 8) override;
		void Reset();
		bool IsOwnerThread() const { return m_Owner == std::this_thread::get_id(); }
		size_t GetPageCount() const { return m_Pages.size(); }

	private:
		struct Page
		{
			std::unique_ptr<LinearAllocator> Alloc;
			void* Raw = nullptr;
			size_t Size = 0;
		};

		explicit FrameArena(size_t firstPageSize);
	public:
		~FrameArena() override;
	private:

	protected:
		void RegisterDestructor(void* obj, DestructorFunc func) override;

	private:
		void ReleaseDestructors();
		LinearAllocator* CurrentPage();
		void AppendPage(size_t size);
		void RefreshUsage();

		std::thread::id m_Owner;
		size_t m_NextPageSize = 0;
		std::vector<Page> m_Pages;
		size_t m_CurrentPage = 0;
		DestructorNode* m_DestructorChain = nullptr;
	};
}
