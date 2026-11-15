#pragma once

#include "World/RHI/RhiSwapchain.h"

namespace World::Rhi::OpenGL
{
	class OpenGLSwapchain : public Swapchain
	{
	public:
		explicit OpenGLSwapchain(const SwapchainDesc& desc)
			: m_Desc(desc) {}

		AcquireResult AcquireNext(const Handle<Semaphore>& signalWhenReady = nullptr) override
		{
			return AcquireResult{ 0, nullptr, false, false, false };
		}
		void Present(const Handle<Semaphore>& waitBeforePresent = nullptr) override
		{
		}
		Extent2D GetExtent() const override { return m_Extent; }
		uint32_t GetImageCount() const override { return 1; }
		void Resize(Extent2D extent) override { m_Extent = extent; }

	private:
		SwapchainDesc m_Desc;
		Extent2D m_Extent;
	};
}
