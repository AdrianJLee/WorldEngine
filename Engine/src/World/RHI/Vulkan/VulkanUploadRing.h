#pragma once

#include "World/Core/Export.h"

#include <volk.h>

#include <cstdint>
#include <functional>
#include <vector>

namespace World::Rhi::Vulkan
{
	class VulkanDevice;

	struct VulkanUploadAllocation
	{
		VkBuffer Buffer = VK_NULL_HANDLE;
		uint64_t Offset = 0;
		uint64_t Size = 0;
		void* Mapped = nullptr;

		bool IsValid() const { return Buffer != VK_NULL_HANDLE && Mapped != nullptr; }
	};

	//
	//
	class WLD_API VulkanUploadRing
	{
	public:
		VulkanUploadRing(VulkanDevice& device, uint64_t segmentSize = 4ull * 1024 * 1024,
			uint32_t maxSegments = 8);
		~VulkanUploadRing();

		VulkanUploadRing(const VulkanUploadRing&) = delete;
		VulkanUploadRing& operator=(const VulkanUploadRing&) = delete;

		VulkanUploadAllocation Allocate(uint64_t size, uint64_t alignment = 4);
		bool Submit(const std::function<void(VkCommandBuffer)>& record);
		void WaitAll();

		uint32_t GetSegmentCount() const { return static_cast<uint32_t>(m_Segments.size()); }
		uint64_t GetSegmentSize() const { return m_SegmentSize; }
		uint64_t GetSubmitCount() const { return m_SubmitCount; }
		uint64_t GetGrowCount() const { return m_GrowCount; }
		uint64_t GetStallCount() const { return m_StallCount; }
		uint64_t GetPendingBytes() const { return m_PendingBytes; }

	private:
		struct Segment
		{
			VkBuffer Buffer = VK_NULL_HANDLE;
			VkDeviceMemory Memory = VK_NULL_HANDLE;
			void* Mapped = nullptr;
			uint64_t Capacity = 0;
			uint64_t Offset = 0;
			VkFence OwnFence = VK_NULL_HANDLE;
			VkFence GuardFence = VK_NULL_HANDLE;
			VkCommandBuffer Cmd = VK_NULL_HANDLE;
			bool Submitted = false;
			bool Dirty = false;
		};

		Segment& Advance(uint64_t required);
		bool TryRecycle(Segment& segment);
		bool CreateSegment(Segment& segment, uint64_t capacity);

		VulkanDevice& m_Device;
		VkCommandPool m_Pool = VK_NULL_HANDLE;
		std::vector<Segment> m_Segments;
		size_t m_Current = 0;
		uint64_t m_SegmentSize;
		uint32_t m_MaxSegments;
		uint64_t m_SubmitCount = 0;
		uint64_t m_GrowCount = 0;
		uint64_t m_StallCount = 0;
		uint64_t m_PendingBytes = 0;
	};
}
