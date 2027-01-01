#pragma once

#include "World/RHI/RhiSwapchain.h"
#include "World/RHI/Vulkan/VulkanResources.h"

#include <volk.h>

namespace World::Rhi::Vulkan
{
	class VulkanDevice;

	class VulkanSwapchain final : public Swapchain
	{
	public:
		VulkanSwapchain(VulkanDevice& device, const SwapchainDesc& desc);
		~VulkanSwapchain() override;
		AcquireResult AcquireNext(const Handle<Semaphore>& signalWhenReady = nullptr) override;
		AcquireResult AcquireNextWithTimeout(const Handle<Semaphore>& signalWhenReady, uint64_t timeoutNs);
		VkResult LastAcquireResult() const { return m_LastAcquire; }
		void Present(const Handle<Semaphore>& waitBeforePresent = nullptr) override;
		VkResult LastPresentResult() const { return m_LastPresent; }
		Extent2D GetExtent() const override;
		void Resize(Extent2D extent) override;
		VkSwapchainKHR GetSwapchain() const { return m_Swapchain; }
		uint32_t GetImageCount() const override { return static_cast<uint32_t>(m_ImageTextures.size()); }
		bool TransitionImage(uint32_t index, VkImageLayout layout,
			const Handle<Semaphore>& signalAfter = nullptr, const Handle<Semaphore>& waitBefore = nullptr);
	private:
		VulkanDevice& m_Device;
		VkResult m_LastAcquire = VK_NOT_READY;
		VkResult m_LastPresent = VK_NOT_READY;
		SwapchainDesc m_Desc;
		VkSurfaceKHR m_Surface = VK_NULL_HANDLE;
		VkSwapchainKHR m_Swapchain = VK_NULL_HANDLE;
		uint32_t m_CurrentImageIndex = 0;
		std::vector<Handle<VulkanTexture>> m_ImageTextures;
		Extent2D m_Extent {};
	};
}
