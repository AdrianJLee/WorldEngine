#pragma once

#include "World/RHI/RhiDevice.h"

#include <volk.h>

#include <memory>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace World::Rhi::Vulkan
{
	class VulkanUploadRing;

	class VulkanDevice final : public Device
	{
	public:
		explicit VulkanDevice(const DeviceDesc& desc);
		~VulkanDevice() override;

		const Capabilities& GetCapabilities() const override { return m_Capabilities; }
		DeviceLimits GetLimits() const override { return m_Limits; }
		void WaitIdle() override;

		Handle<CommandQueue> CreateQueue(const std::string& name = {}) override;
		Handle<CommandBuffer> CreateCommandBuffer(const std::string& name = {}) override;
		Handle<Swapchain> CreateSwapchain(const SwapchainDesc& desc) override;
		Handle<RenderPass> CreateRenderPass(const RenderPassDesc& desc) override;
		Handle<Framebuffer> CreateFramebuffer(const FramebufferDesc& desc) override;
		Handle<Pipeline> CreatePipeline(const PipelineDesc& desc) override;
		Handle<Shader> CreateShader(const ShaderDesc& desc) override;
		Handle<Buffer> CreateBuffer(const BufferDesc& desc) override;
		Handle<Texture> CreateTexture(const TextureDesc& desc) override;
		Handle<Sampler> CreateSampler(const SamplerDesc& desc) override;
		Handle<DescriptorSetLayout> CreateDescriptorSetLayout(const DescriptorSetLayoutDesc& desc) override;
		Handle<DescriptorSet> CreateDescriptorSet(const Handle<DescriptorSetLayout>& layout) override;
		Handle<Fence> CreateFence(bool signaled = false) override;
		Handle<Semaphore> CreateSemaphore(const SemaphoreCreateDesc& desc = {}) override;
		Handle<QueryPool> CreateQueryPool(QueryType type, uint32_t count) override;
		double GetTimestampPeriodNanoseconds() const override { return m_TimestampPeriodNs; }
		void BeginFrame() override {}
		void EndFrame() override {}

		static Handle<VulkanDevice> Create(const DeviceDesc& desc, std::string* error);

		VkDevice GetNativeDevice() const { return m_Device; }
		VkInstance GetInstance() const { return m_Instance; }
		VkPhysicalDevice GetPhysicalDevice() const { return m_PhysicalDevice; }
		VkQueue GetGraphicsQueue() const { return m_GraphicsQueue; }
		uint32_t GetGraphicsQueueFamily() const { return m_GraphicsFamily; }
		VkCommandPool GetCommandPool() const { return m_CommandPool; }
		VkCommandPool GetThreadCommandPool();
		void SetLastPipelineLayout(VkPipelineLayout layout) { m_LastPipelineLayout = layout; }
		VkPipelineLayout GetLastPipelineLayout() const { return m_LastPipelineLayout; }
		VulkanUploadRing& GetUploadRing() { return *m_UploadRing; }
		bool SubmitOneShot(const std::function<void(VkCommandBuffer)>& record, bool wait,
			VkSemaphore waitSemaphore = VK_NULL_HANDLE, VkSemaphore signalSemaphore = VK_NULL_HANDLE,
			const char* label = nullptr);

		bool IsDeviceLost() const { return m_DeviceLost; }
		void NotifyDeviceLost(const char* source, bool simulated = false);
		bool SkipNativeDestroy() const { return m_DeviceLost && !m_SimulatedLoss; }
		void LogDeviceFault(const char* where);

	private:
		bool Initialize(const DeviceDesc& desc, std::string* error);

		DeviceDesc m_Desc;
		Capabilities m_Capabilities;
		DeviceLimits m_Limits;
		double m_TimestampPeriodNs = 1.0;   // D8b:limits.timestampPeriod(ns / tick)
		VkInstance m_Instance = VK_NULL_HANDLE;
		VkPhysicalDevice m_PhysicalDevice = VK_NULL_HANDLE;
		VkDevice m_Device = VK_NULL_HANDLE;
		VkQueue m_GraphicsQueue = VK_NULL_HANDLE;
		uint32_t m_GraphicsFamily = 0;
		VkCommandPool m_CommandPool = VK_NULL_HANDLE;
		std::mutex m_PoolMutex;
		std::unordered_map<std::thread::id, VkCommandPool> m_ThreadPools;
		VkPipelineLayout m_LastPipelineLayout = VK_NULL_HANDLE;
		VkDebugUtilsMessengerEXT m_DebugMessenger = VK_NULL_HANDLE;
		bool m_DeviceLost = false;
		bool m_SimulatedLoss = false;
		bool m_DeviceFaultSupported = false;
		std::unique_ptr<VulkanUploadRing> m_UploadRing;
		struct OneShotSlot
		{
			VkCommandBuffer CommandBuffer = VK_NULL_HANDLE;
			VkFence Fence = VK_NULL_HANDLE;
		};
		VkCommandPool m_TransientPool = VK_NULL_HANDLE;
		std::vector<OneShotSlot> m_OneShotSlots;
		size_t m_NextOneShot = 0;
		std::mutex m_OneShotMutex;
	};
}
