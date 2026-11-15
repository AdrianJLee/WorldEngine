#include "World/RHI/Rhi.h"
#include "World/RHI/Vulkan/VulkanDevice.h"
#include "World/RHI/Vulkan/VulkanUploadRing.h"

#include <cstring>
#include <cstdio>

int main()
{
	std::string error;
	const World::Rhi::Handle<World::Rhi::Device> device =
		World::Rhi::CreateDevice(World::Rhi::Backend::Vulkan, {}, &error);
	if (!device)
	{
		std::printf("World.VulkanDevice: skipped (%s)\n", error.c_str());
		return 0;
	}

	const World::Rhi::Capabilities& capabilities = device->GetCapabilities();
	const World::Rhi::DeviceLimits limits = device->GetLimits();
	std::printf("World.VulkanDevice: %s (api %u.%u, maxTexture=%u, samples=%u, push=%u)\n",
		capabilities.RendererName.c_str(), capabilities.ApiMajor, capabilities.ApiMinor,
		capabilities.MaxTextureSize, capabilities.MaxSampleCount, capabilities.MaxPushConstantSize);
	if (limits.MinUniformBufferOffsetAlignment == 0)
	{
		std::fprintf(stderr, "World.VulkanDevice: invalid device limits\n");
		return 1;
	}

	World::Rhi::Handle<World::Rhi::RenderPass> pass;
	World::Rhi::Handle<World::Rhi::Framebuffer> framebuffer;
	{
		using namespace World::Rhi;
		BufferDesc bufferDesc;
		bufferDesc.Size = 256;
		bufferDesc.Usage = BufferUsageVertex | BufferUsageUniform;
		const Handle<Buffer> buffer = device->CreateBuffer(bufferDesc);
		if (!buffer)
			return 1;
		buffer->SetData("hello", 5);

		TextureDesc textureDesc;
		textureDesc.Type = TextureType::Texture2D;
		textureDesc.Format = Format::R8G8B8A8_UNORM;
		textureDesc.Extent = { 4, 4, 1 };
		textureDesc.Usage = TextureUsageSampled;
		const Handle<Texture> texture = device->CreateTexture(textureDesc);
		if (!texture)
			return 1;
		texture->SetData("1234567890123456", 16);

		SamplerDesc samplerDesc;
		if (!device->CreateSampler(samplerDesc))
			return 1;

		RenderPassDesc passDesc;
		RenderPassAttachment color;
		color.Format = Format::R8G8B8A8_UNORM;
		color.Load = LoadOp::Clear;
		color.Store = StoreOp::Store;
		passDesc.Attachments = { color };
		SubpassDesc subpass;
		subpass.ColorAttachments = { { 0, AttachmentLayout::ColorAttachment } };
		passDesc.Subpasses = { subpass };
		pass = device->CreateRenderPass(passDesc);
		if (!pass)
			return 1;

		FramebufferDesc framebufferDesc;
		framebufferDesc.RenderPass = pass;
		framebufferDesc.Extent = { 4, 4 };
		framebufferDesc.Attachments = { texture };
		framebuffer = device->CreateFramebuffer(framebufferDesc);
		if (!framebuffer)
			return 1;

		DescriptorSetLayoutDesc layoutDesc;
		layoutDesc.Bindings.push_back({ 0, DescriptorType::UniformBuffer,
			ShaderStageFlag(ShaderStage::Vertex), 1 });
		const Handle<DescriptorSetLayout> layout = device->CreateDescriptorSetLayout(layoutDesc);
		const Handle<DescriptorSet> set = device->CreateDescriptorSet(layout);
		if (!set)
			return 1;
		DescriptorWrite write;
		write.Binding = 0;
		write.Type = DescriptorType::UniformBuffer;
		write.Buffer = buffer;
		set->Update({ write });

		if (!device->CreateFence(false) || !device->CreateFence(true))
			return 1;
		SemaphoreCreateDesc timelineDesc;
		timelineDesc.Timeline = true;
		if (!device->CreateSemaphore() || !device->CreateSemaphore(timelineDesc))
			return 1;
		if (!device->CreateQueryPool(QueryType::Occlusion, 2))
			return 1;
	}

	{
		using namespace World::Rhi;
		const Handle<CommandQueue> queue = device->CreateQueue();
		const Handle<CommandBuffer> commandBuffer = device->CreateCommandBuffer();
		const Handle<Fence> fence = device->CreateFence(false);
		if (!queue || !commandBuffer || !fence)
			return 1;
		commandBuffer->Begin();
		std::vector<ClearValue> clears(1);
		clears[0].Color = { 0.1f, 0.2f, 0.3f, 1.0f };
		commandBuffer->BeginRenderPass(pass, framebuffer, clears);
		commandBuffer->SetViewport({ 0, 0, 4, 4 });
		commandBuffer->SetScissor({ 0, 0, 4, 4 });
		commandBuffer->EndRenderPass();
		commandBuffer->End();
		queue->Submit({ { commandBuffer }, {}, {}, fence });
		fence->Wait();
	}
	device->WaitIdle();

	if (const auto vulkanDevice = std::dynamic_pointer_cast<World::Rhi::Vulkan::VulkanDevice>(device))
	{
		using namespace World::Rhi::Vulkan;
		VulkanUploadRing& ring = vulkanDevice->GetUploadRing();
		for (int i = 0; i < 16; i++)
		{
			const VulkanUploadAllocation allocation = ring.Allocate(4096, 4);
			if (!allocation.IsValid())
			{
				std::fprintf(stderr, "World.VulkanDevice: upload ring allocation %d failed\n", i);
				return 1;
			}
			std::memset(allocation.Mapped, i, static_cast<size_t>(allocation.Size));
			if (!ring.Submit([](VkCommandBuffer) {}))
			{
				std::fprintf(stderr, "World.VulkanDevice: upload ring submit %d failed\n", i);
				return 1;
			}
		}
		if (ring.GetSegmentCount() < 2)
		{
			std::fprintf(stderr, "World.VulkanDevice: upload ring did not rotate segments\n");
			return 1;
		}
		ring.WaitAll();
		const uint32_t segmentsAfterWait = ring.GetSegmentCount();
		for (int i = 0; i < 32; i++)
		{
			const VulkanUploadAllocation allocation = ring.Allocate(4096, 4);
			if (!allocation.IsValid() || !ring.Submit([](VkCommandBuffer) {}))
				return 1;
			ring.WaitAll();
		}
		if (ring.GetSegmentCount() > segmentsAfterWait)
		{
			std::fprintf(stderr, "World.VulkanDevice: upload ring did not recycle after WaitAll\n");
			return 1;
		}
		if (ring.GetSegmentCount() > 8)
		{
			std::fprintf(stderr, "World.VulkanDevice: upload ring exceeded segment cap\n");
			return 1;
		}
		ring.WaitAll();
		device->WaitIdle();
	}
	std::printf("World.VulkanDevice: ok\n");
	return 0;
}
