#include "wldpch.h"
#include "World/RHI/Vulkan/VulkanCommand.h"
#include "World/RHI/Vulkan/VulkanDevice.h"
#include "World/RHI/Vulkan/VulkanPipeline.h"
#include "World/RHI/Vulkan/VulkanResources.h"
#include "World/Core/Log.h"

#include <vector>

namespace World::Rhi::Vulkan
{
	namespace
	{
		VkIndexType IndexTypeToVk(IndexType type)
		{
			return type == IndexType::UInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
		}

		VkImageLayout AttachmentLayoutToVk(AttachmentLayout layout)
		{
			switch (layout)
			{
			case AttachmentLayout::ColorAttachment: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			case AttachmentLayout::DepthStencilAttachment: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			case AttachmentLayout::Present: return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			case AttachmentLayout::ShaderReadOnly: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			case AttachmentLayout::TransferSrc: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			case AttachmentLayout::TransferDst: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			case AttachmentLayout::Undefined: break;
			}
			return VK_IMAGE_LAYOUT_UNDEFINED;
		}

		VkImageLayout ResourceStateToVk(ResourceState state)
		{
			switch (state)
			{
			case ResourceState::General: return VK_IMAGE_LAYOUT_GENERAL;
			case ResourceState::ColorAttachment: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			case ResourceState::DepthStencilAttachment: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			case ResourceState::Present: return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			case ResourceState::ShaderReadOnly: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			case ResourceState::CopySrc: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			case ResourceState::CopyDst: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			case ResourceState::Undefined:
			case ResourceState::VertexBuffer:
			case ResourceState::IndexBuffer:
			case ResourceState::UniformBuffer:
				break;
			}
			return VK_IMAGE_LAYOUT_GENERAL;
		}

		VkAccessFlags LayoutToAccess(VkImageLayout layout)
		{
			switch (layout)
			{
			case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
				return VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
			case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
				return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
			case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
				return VK_ACCESS_SHADER_READ_BIT;
			case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
				return VK_ACCESS_TRANSFER_READ_BIT;
			case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
				return VK_ACCESS_TRANSFER_WRITE_BIT;
			case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
				return VK_ACCESS_MEMORY_READ_BIT;
			default:
				return VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
			}
		}

		bool IsDepthStencilFormat(Format format)
		{
			return format == Format::D16_UNORM || format == Format::D32_SFLOAT ||
				format == Format::D24_UNORM_S8_UINT || format == Format::D32_SFLOAT_S8_UINT;
		}

		VkImageAspectFlags AspectMaskForFormat(Format format)
		{
			switch (format)
			{
			case Format::D16_UNORM:
			case Format::D32_SFLOAT:
				return VK_IMAGE_ASPECT_DEPTH_BIT;
			case Format::D24_UNORM_S8_UINT:
			case Format::D32_SFLOAT_S8_UINT:
				return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
			default:
				return VK_IMAGE_ASPECT_COLOR_BIT;
			}
		}

		void RecordResolveLayoutBarrier(VkCommandBuffer commandBuffer, VulkanTexture& texture,
			VkImageLayout oldLayout, VkImageLayout newLayout, uint32_t mip, uint32_t layer,
			VkAccessFlags srcAccess, VkAccessFlags dstAccess)
		{
			if (oldLayout == newLayout)
				return;
			VkImageMemoryBarrier barrier{};
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			barrier.oldLayout = oldLayout;
			barrier.newLayout = newLayout;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = texture.GetImage();
			barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, layer, 1 };
			barrier.srcAccessMask = srcAccess;
			barrier.dstAccessMask = dstAccess;
			vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
				VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
			texture.SetLayout(newLayout);
		}
	}

	VulkanCommandBuffer::VulkanCommandBuffer(VulkanDevice& device, std::string debugName)
		: m_Device(device), m_DebugName(std::move(debugName))
	{
		VkCommandBufferAllocateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		m_Pool = device.GetThreadCommandPool();
		info.commandPool = m_Pool;
		info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		info.commandBufferCount = 1;
		vkAllocateCommandBuffers(device.GetNativeDevice(), &info, &m_CommandBuffer);
	}

	VulkanCommandBuffer::~VulkanCommandBuffer()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		vkFreeCommandBuffers(m_Device.GetNativeDevice(), m_Pool, 1, &m_CommandBuffer);
	}

	void VulkanCommandBuffer::Begin()
	{
		static const bool traceBegin = std::getenv("WLD_VK_CMDBUF_TRACE") != nullptr;
		if (traceBegin)
			WLD_CORE_INFO("[vk-cmdbuf] begin '{0}' handle={1}",
				m_DebugName.empty() ? "(unnamed)" : m_DebugName,
				static_cast<const void*>(m_CommandBuffer));
		m_PendingDescriptorSets.clear();
		m_TransientBuffers.clear();
		m_ActivePassAttachments.clear();
		m_ActivePass = nullptr;
		m_LastPipelineLayout = VK_NULL_HANDLE;
		m_LastBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		VkCommandBufferBeginInfo info{};
		info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(m_CommandBuffer, &info);
	}

	void VulkanCommandBuffer::End()
	{
		vkEndCommandBuffer(m_CommandBuffer);
	}

	void VulkanCommandBuffer::BeginLabel(const std::string&) {}
	void VulkanCommandBuffer::EndLabel() {}

	void VulkanCommandBuffer::BeginRenderPass(const Handle<RenderPass>& pass,
		const Handle<Framebuffer>& framebuffer, const std::vector<ClearValue>& clears)
	{
		m_LastPipelineLayout = VK_NULL_HANDLE;
		m_LastBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		m_PendingDescriptorSets.clear();
		const auto vulkanPass = std::static_pointer_cast<VulkanRenderPass>(pass);
		const auto vulkanFramebuffer = std::static_pointer_cast<VulkanFramebuffer>(framebuffer);
		const RenderPassDesc& passDesc = vulkanPass->GetDesc();
		const size_t neededClears = std::max(clears.size(), passDesc.Attachments.size());
		std::vector<VkClearValue> clearValues(neededClears);
		for (size_t i = 0; i < neededClears; ++i)
		{
			const ClearValue& src = (i < clears.size()) ? clears[i] : passDesc.Attachments[i].Clear;
			if (src.IsDepthStencil)
				clearValues[i].depthStencil = { src.DepthStencil.Depth, src.DepthStencil.Stencil };
			else
				std::memcpy(clearValues[i].color.float32, &src.Color, sizeof(src.Color));
		}
		VkRenderPassBeginInfo info{};
		info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
		info.renderPass = vulkanPass->GetRenderPass();
		info.framebuffer = vulkanFramebuffer->GetFramebuffer();
		info.renderArea.extent = { framebuffer->GetDesc().Extent.Width, framebuffer->GetDesc().Extent.Height };
		info.clearValueCount = static_cast<uint32_t>(clearValues.size());
		info.pClearValues = clearValues.empty() ? nullptr : clearValues.data();
		vkCmdBeginRenderPass(m_CommandBuffer, &info, VK_SUBPASS_CONTENTS_INLINE);

		m_ActivePassAttachments.clear();
		m_ActivePass = pass;
		const RenderPassDesc& desc = vulkanPass->GetDesc();
		const std::vector<Handle<Texture>>& attachments = framebuffer->GetDesc().Attachments;
		m_ActivePassAttachments.insert(m_ActivePassAttachments.end(), attachments.begin(), attachments.end());
		const size_t count = std::min(attachments.size(), desc.Attachments.size());
		for (size_t i = 0; i < count; ++i)
			if (const auto texture = std::dynamic_pointer_cast<VulkanTexture>(attachments[i]))
				texture->SetLayout(AttachmentLayoutToVk(desc.Attachments[i].InitialLayout));
	}

	void VulkanCommandBuffer::NextSubpass() { vkCmdNextSubpass(m_CommandBuffer, VK_SUBPASS_CONTENTS_INLINE); }

	void VulkanCommandBuffer::EndRenderPass()
	{
		vkCmdEndRenderPass(m_CommandBuffer);
		if (const auto pass = std::dynamic_pointer_cast<VulkanRenderPass>(m_ActivePass))
		{
			const RenderPassDesc& desc = pass->GetDesc();
			const size_t count = std::min(m_ActivePassAttachments.size(), desc.Attachments.size());
			for (size_t i = 0; i < count; ++i)
				if (const auto texture = std::dynamic_pointer_cast<VulkanTexture>(m_ActivePassAttachments[i]))
					texture->SetLayout(AttachmentLayoutToVk(desc.Attachments[i].FinalLayout));
		}
		m_ActivePassAttachments.clear();
		m_ActivePass = nullptr;
		m_LastPipelineLayout = VK_NULL_HANDLE;
		m_LastBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		m_PendingDescriptorSets.clear();
	}

	void VulkanCommandBuffer::SetViewport(const Viewport& viewport)
	{
		VkViewport out{ viewport.X, viewport.Y, viewport.Width, viewport.Height, viewport.MinDepth, viewport.MaxDepth };
		vkCmdSetViewport(m_CommandBuffer, 0, 1, &out);
	}

	void VulkanCommandBuffer::SetScissor(const Scissor& scissor)
	{
		VkRect2D out{ { scissor.X, scissor.Y }, { scissor.Width, scissor.Height } };
		vkCmdSetScissor(m_CommandBuffer, 0, 1, &out);
	}

	void VulkanCommandBuffer::BindPipeline(const Handle<Pipeline>& pipeline)
	{
		if (const auto vulkan = std::dynamic_pointer_cast<VulkanPipeline>(pipeline))
		{
			m_LastBindPoint = vulkan->IsCompute() ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
			vkCmdBindPipeline(m_CommandBuffer, m_LastBindPoint, vulkan->GetPipeline());
			m_LastPipelineLayout = vulkan->GetLayout();
			for (const auto& [firstSet, descriptorSet] : m_PendingDescriptorSets)
			{
				const auto pendingVulkan = std::dynamic_pointer_cast<VulkanDescriptorSet>(descriptorSet);
				if (!pendingVulkan)
					continue;
				const VkDescriptorSet set = pendingVulkan->GetSet();
				vkCmdBindDescriptorSets(m_CommandBuffer, m_LastBindPoint,
					vulkan->GetLayout(), firstSet, 1, &set, 0, nullptr);
			}
			m_PendingDescriptorSets.clear();
		}
	}

	void VulkanCommandBuffer::BindDescriptorSet(const Handle<DescriptorSet>& set, uint32_t firstSet)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanDescriptorSet>(set);
		if (!vulkan)
			return;
		if (!m_LastPipelineLayout)
		{
			m_PendingDescriptorSets.push_back({ firstSet, set });
			return;
		}
		const VkDescriptorSet descriptorSet = vulkan->GetSet();
		vkCmdBindDescriptorSets(m_CommandBuffer, m_LastBindPoint,
			m_LastPipelineLayout, firstSet, 1, &descriptorSet, 0, nullptr);
	}

	void VulkanCommandBuffer::BindVertexBuffer(uint32_t binding, const Handle<Buffer>& buffer, uint64_t offset)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanBuffer>(buffer);
		if (!vulkan)
			return;
		VkDeviceSize offsets[] = { offset };
		VkBuffer native = vulkan->GetBuffer();
		vkCmdBindVertexBuffers(m_CommandBuffer, binding, 1, &native, offsets);
	}

	void VulkanCommandBuffer::BindIndexBuffer(const Handle<Buffer>& buffer, uint64_t offset, IndexType indexType)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanBuffer>(buffer);
		if (vulkan)
			vkCmdBindIndexBuffer(m_CommandBuffer, vulkan->GetBuffer(), offset, IndexTypeToVk(indexType));
	}

	void VulkanCommandBuffer::PushConstants(ShaderStageFlags stages, uint32_t offset, uint32_t size, const void* data)
	{
		vkCmdPushConstants(m_CommandBuffer, m_Device.GetLastPipelineLayout(),
			static_cast<VkShaderStageFlags>(stages), offset, size, data);
	}

	void VulkanCommandBuffer::Draw(uint32_t vertexCount, uint32_t instanceCount,
		uint32_t firstVertex, uint32_t firstInstance)
	{
		vkCmdDraw(m_CommandBuffer, vertexCount, instanceCount, firstVertex, firstInstance);
	}

	void VulkanCommandBuffer::DrawIndexed(uint32_t indexCount, uint32_t instanceCount,
		uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance)
	{
		vkCmdDrawIndexed(m_CommandBuffer, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
	}

	void VulkanCommandBuffer::DrawIndirect(const Handle<Buffer>& args, uint64_t offset,
		uint32_t drawCount, uint32_t stride)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanBuffer>(args);
		if (vulkan)
			vkCmdDrawIndirect(m_CommandBuffer, vulkan->GetBuffer(), offset, drawCount, stride);
	}

	void VulkanCommandBuffer::DrawIndexedIndirect(const Handle<Buffer>& args, uint64_t offset,
		uint32_t drawCount, uint32_t stride)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanBuffer>(args);
		if (vulkan)
			vkCmdDrawIndexedIndirect(m_CommandBuffer, vulkan->GetBuffer(), offset, drawCount, stride);
	}

	void VulkanCommandBuffer::Dispatch(uint32_t groupX, uint32_t groupY, uint32_t groupZ)
	{
		vkCmdDispatch(m_CommandBuffer, groupX, groupY, groupZ);
	}

	void VulkanCommandBuffer::PipelineBarrier(const std::vector<ResourceBarrier>& barriers)
	{
		for (const ResourceBarrier& barrier : barriers)
		{
			if (const auto buffer = std::dynamic_pointer_cast<VulkanBuffer>(barrier.Buffer))
			{
				VkBufferMemoryBarrier bufBarrier{};
				bufBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
				bufBarrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
				bufBarrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
				bufBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				bufBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				bufBarrier.buffer = buffer->GetBuffer();
				bufBarrier.offset = 0;
				bufBarrier.size = VK_WHOLE_SIZE;
				vkCmdPipelineBarrier(m_CommandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
					VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 1, &bufBarrier, 0, nullptr);
				continue;
			}
			const auto texture = std::dynamic_pointer_cast<VulkanTexture>(barrier.Texture);
			if (!texture)
				continue;
			const VkImageLayout oldLayout = texture->GetLayout();
			const VkImageLayout newLayout = ResourceStateToVk(barrier.After);
			if (oldLayout == newLayout && newLayout != VK_IMAGE_LAYOUT_GENERAL)
				continue;
			VkImageMemoryBarrier out{};
			out.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			out.srcAccessMask = oldLayout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : LayoutToAccess(oldLayout);
			out.dstAccessMask = LayoutToAccess(newLayout);
			out.oldLayout = oldLayout;
			out.newLayout = newLayout;
			out.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			out.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			out.image = texture->GetImage();
			out.subresourceRange = { AspectMaskForFormat(texture->GetDesc().Format),
				barrier.BaseMipLevel, barrier.MipLevelCount,
				barrier.BaseArrayLayer, barrier.ArrayLayerCount };
			vkCmdPipelineBarrier(m_CommandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
				VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &out);
			texture->SetLayout(newLayout);
		}
	}

	void VulkanCommandBuffer::CopyBuffer(const Handle<Buffer>& src, const Handle<Buffer>& dst,
		uint64_t srcOffset, uint64_t dstOffset, uint64_t size)
	{
		const auto srcVk = std::dynamic_pointer_cast<VulkanBuffer>(src);
		const auto dstVk = std::dynamic_pointer_cast<VulkanBuffer>(dst);
		if (srcVk && dstVk)
		{
			VkBufferCopy region{ srcOffset, dstOffset, size };
			vkCmdCopyBuffer(m_CommandBuffer, srcVk->GetBuffer(), dstVk->GetBuffer(), 1, &region);
		}
	}

	void VulkanCommandBuffer::CopyBufferToTexture(const Handle<Buffer>&, const Handle<Texture>&, uint64_t, uint32_t, uint32_t) {}

	void VulkanCommandBuffer::UpdateBuffer(const Handle<Buffer>& dst, const void* data, uint64_t size,
		uint64_t offset)
	{
		const auto dstVk = std::dynamic_pointer_cast<VulkanBuffer>(dst);
		if (!dstVk || !data || size == 0)
			return;
		constexpr uint64_t kMaxDirectUpdate = 64 * 1024;
		if (size <= kMaxDirectUpdate)
		{
			vkCmdUpdateBuffer(m_CommandBuffer, dstVk->GetBuffer(), offset, size, data);
			return;
		}

		Rhi::BufferDesc stagingDesc;
		stagingDesc.Size = size;
		stagingDesc.Usage = Rhi::BufferUsageTransferSrc;
		stagingDesc.Memory = Rhi::MemoryHint::HostVisible;
		stagingDesc.DebugName = "CmdUpdateStaging";
		Handle<Buffer> staging = m_Device.CreateBuffer(stagingDesc);
		if (!staging)
			return;
		staging->SetData(data, size, 0);
		CopyBuffer(staging, dst, 0, offset, size);
		m_TransientBuffers.push_back(std::move(staging));
	}
	void VulkanCommandBuffer::CopyTextureToBuffer(const Handle<Texture>& src, const Handle<Buffer>& dst,
		uint64_t dstOffset, uint32_t mip, uint32_t layer)
	{
		const auto srcVk = std::dynamic_pointer_cast<VulkanTexture>(src);
		const auto dstVk = std::dynamic_pointer_cast<VulkanBuffer>(dst);
		if (!srcVk || !dstVk)
			return;
		const VkImageLayout original = srcVk->GetLayout();
		if (original != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
			RecordImageLayoutTransition(srcVk, original, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, mip, layer);
		const TextureDesc& desc = srcVk->GetDesc();
		VkBufferImageCopy region{};
		region.bufferOffset = dstOffset;
		region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.imageSubresource.mipLevel = mip;
		region.imageSubresource.baseArrayLayer = layer;
		region.imageSubresource.layerCount = 1;
		region.imageExtent = {
			std::max(1u, desc.Extent.Width >> mip),
			std::max(1u, desc.Extent.Height >> mip),
			std::max(1u, desc.Extent.Depth >> mip) };
		vkCmdCopyImageToBuffer(m_CommandBuffer, srcVk->GetImage(),
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstVk->GetBuffer(), 1, &region);
		if (original != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
			RecordImageLayoutTransition(srcVk, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, original, mip, layer);
	}

	void VulkanCommandBuffer::RecordImageLayoutTransition(const Handle<Texture>& texture,
		VkImageLayout oldLayout, VkImageLayout newLayout, uint32_t mip, uint32_t layer)
	{
		const auto textureVk = std::dynamic_pointer_cast<VulkanTexture>(texture);
		if (!textureVk || oldLayout == newLayout)
			return;

		const bool intoTransferSrc = newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		VkImageMemoryBarrier barrier{};
		barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barrier.oldLayout = oldLayout;
		barrier.newLayout = newLayout;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = textureVk->GetImage();
		barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		barrier.subresourceRange.baseMipLevel = mip;
		barrier.subresourceRange.levelCount = 1;
		barrier.subresourceRange.baseArrayLayer = layer;
		barrier.subresourceRange.layerCount = 1;
		barrier.srcAccessMask = intoTransferSrc ? (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)
			: VK_ACCESS_TRANSFER_READ_BIT;
		switch (newLayout)
		{
		case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
			barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			break;
		case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
			barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
			break;
		case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			break;
		case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
			barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			break;
		default:
			barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
			break;
		}
		vkCmdPipelineBarrier(m_CommandBuffer,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			intoTransferSrc ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			0, 0, nullptr, 0, nullptr, 1, &barrier);
	}
	void VulkanCommandBuffer::CopyTexture(const Handle<Texture>&, const Handle<Texture>&, uint32_t, uint32_t, uint32_t, uint32_t) {}

	void VulkanCommandBuffer::ResolveTexture(const Handle<Texture>& src, const Handle<Texture>& dst,
		uint32_t srcMip, uint32_t dstMip, uint32_t layer)
	{
		const auto srcVk = std::dynamic_pointer_cast<VulkanTexture>(src);
		const auto dstVk = std::dynamic_pointer_cast<VulkanTexture>(dst);
		if (!srcVk || !dstVk || srcVk.get() == dstVk.get())
			return;

		const TextureDesc& srcDesc = srcVk->GetDesc();
		const TextureDesc& dstDesc = dstVk->GetDesc();
		if (srcDesc.Format != dstDesc.Format || IsDepthStencilFormat(srcDesc.Format))
		{
			WLD_CORE_WARN("[RHI-VK] ResolveTexture requires identical, non-depth/stencil formats "
				"(src='{0}' {1} vs dst='{2}' {3}); skipped",
				srcDesc.DebugName, static_cast<int>(srcDesc.Format),
				dstDesc.DebugName, static_cast<int>(dstDesc.Format));
			return;
		}
		if (srcDesc.Samples == SampleCount::Count1 || dstDesc.Samples != SampleCount::Count1)
		{
			WLD_CORE_WARN("[RHI-VK] ResolveTexture needs a multisampled src ('{0}' samples={1}) and a "
				"single-sampled dst ('{2}' samples={3}); skipped",
				srcDesc.DebugName, static_cast<uint32_t>(srcDesc.Samples),
				dstDesc.DebugName, static_cast<uint32_t>(dstDesc.Samples));
			return;
		}

		const VkImageLayout srcOriginal = srcVk->GetLayout();
		const VkImageLayout dstOriginal = dstVk->GetLayout();
		RecordResolveLayoutBarrier(m_CommandBuffer, *srcVk, srcOriginal,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcMip, layer,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		RecordResolveLayoutBarrier(m_CommandBuffer, *dstVk, dstOriginal,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, dstMip, layer,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

		VkImageResolve region{};
		region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, srcMip, layer, 1 };
		region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, dstMip, layer, 1 };
		region.srcOffset = { 0, 0, 0 };
		region.dstOffset = { 0, 0, 0 };
		region.extent = {
			std::min(std::max(1u, srcDesc.Extent.Width >> srcMip), std::max(1u, dstDesc.Extent.Width >> dstMip)),
			std::min(std::max(1u, srcDesc.Extent.Height >> srcMip), std::max(1u, dstDesc.Extent.Height >> dstMip)),
			1 };
		vkCmdResolveImage(m_CommandBuffer, srcVk->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			dstVk->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

		RecordResolveLayoutBarrier(m_CommandBuffer, *dstVk, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			dstOriginal, dstMip, layer, VK_ACCESS_TRANSFER_WRITE_BIT, LayoutToAccess(dstOriginal));
		RecordResolveLayoutBarrier(m_CommandBuffer, *srcVk, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			srcOriginal, srcMip, layer, VK_ACCESS_TRANSFER_READ_BIT, LayoutToAccess(srcOriginal));
	}

	void VulkanCommandBuffer::GenerateMipmaps(const Handle<Texture>&) {}

	void VulkanCommandBuffer::ResetQueryPool(const Handle<QueryPool>& pool, uint32_t first, uint32_t count)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanQueryPool>(pool);
		if (vulkan)
			vkCmdResetQueryPool(m_CommandBuffer, vulkan->GetPool(), first,
				count ? count : vulkan->GetCount() - first);
	}

	void VulkanCommandBuffer::BeginQuery(const Handle<QueryPool>& pool, uint32_t index, QueryType type)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanQueryPool>(pool);
		if (vulkan)
			vkCmdBeginQuery(m_CommandBuffer, vulkan->GetPool(), index, 0);
		(void)type;
	}

	void VulkanCommandBuffer::EndQuery(const Handle<QueryPool>& pool, uint32_t index)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanQueryPool>(pool);
		if (vulkan)
			vkCmdEndQuery(m_CommandBuffer, vulkan->GetPool(), index);
	}

	void VulkanCommandBuffer::WriteTimestamp(const Handle<QueryPool>& pool, uint32_t index)
	{
		const auto vulkan = std::dynamic_pointer_cast<VulkanQueryPool>(pool);
		if (vulkan)
			vkCmdWriteTimestamp(m_CommandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, vulkan->GetPool(), index);
	}

	void VulkanCommandBuffer::CopyQueryResults(const Handle<QueryPool>& pool, const Handle<Buffer>& dst,
		uint32_t first, uint32_t count)
	{
		const auto poolVk = std::dynamic_pointer_cast<VulkanQueryPool>(pool);
		const auto dstVk = std::dynamic_pointer_cast<VulkanBuffer>(dst);
		if (poolVk && dstVk)
			vkCmdCopyQueryPoolResults(m_CommandBuffer, poolVk->GetPool(), first,
				count ? count : poolVk->GetCount() - first, dstVk->GetBuffer(), 0,
				sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
	}

	// ---- Queue ----
	VulkanCommandQueue::VulkanCommandQueue(VulkanDevice& device) : m_Device(device) {}

	void VulkanCommandQueue::Submit(const SubmitInfo& info)
	{
		TrySubmit(info);
	}

	bool VulkanCommandQueue::TrySubmit(const SubmitInfo& info)
	{
		if (m_Device.IsDeviceLost())
			return false;
		std::vector<VkCommandBuffer> commandBuffers;
		for (const Handle<CommandBuffer>& commandBuffer : info.CommandBuffers)
			if (const auto vulkan = std::dynamic_pointer_cast<VulkanCommandBuffer>(commandBuffer))
				commandBuffers.push_back(vulkan->GetCommandBuffer());
		std::vector<VkSemaphore> waitSemaphores;
		std::vector<VkPipelineStageFlags> waitStages;
		for (const Handle<Semaphore>& semaphore : info.WaitSemaphores)
			if (const auto vulkan = std::dynamic_pointer_cast<VulkanSemaphore>(semaphore))
			{
				waitSemaphores.push_back(vulkan->GetSemaphore());
				waitStages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
			}
		std::vector<VkSemaphore> signalSemaphores;
		for (const Handle<Semaphore>& semaphore : info.SignalSemaphores)
			if (const auto vulkan = std::dynamic_pointer_cast<VulkanSemaphore>(semaphore))
				signalSemaphores.push_back(vulkan->GetSemaphore());

		VkSubmitInfo submit{};
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.waitSemaphoreCount = static_cast<uint32_t>(waitSemaphores.size());
		submit.pWaitSemaphores = waitSemaphores.empty() ? nullptr : waitSemaphores.data();
		submit.pWaitDstStageMask = waitStages.empty() ? nullptr : waitStages.data();
		submit.commandBufferCount = static_cast<uint32_t>(commandBuffers.size());
		submit.pCommandBuffers = commandBuffers.empty() ? nullptr : commandBuffers.data();
		submit.signalSemaphoreCount = static_cast<uint32_t>(signalSemaphores.size());
		submit.pSignalSemaphores = signalSemaphores.empty() ? nullptr : signalSemaphores.data();
		const VkFence fence = info.Fence
			? std::dynamic_pointer_cast<VulkanFence>(info.Fence)->GetFence() : VK_NULL_HANDLE;
		const VkResult result = vkQueueSubmit(m_Device.GetGraphicsQueue(), 1, &submit, fence);
		if (result != VK_SUCCESS)
		{
			std::string names;
			for (const Handle<CommandBuffer>& commandBuffer : info.CommandBuffers)
				if (const auto vulkan = std::dynamic_pointer_cast<VulkanCommandBuffer>(commandBuffer))
				{
					if (!names.empty()) names += ", ";
					names += vulkan->DebugName().empty() ? "<unnamed>" : vulkan->DebugName();
				}
			if (result == VK_ERROR_DEVICE_LOST)
			{
				const bool firstLoss = !m_Device.IsDeviceLost();
				m_Device.NotifyDeviceLost(names.empty() ? "queue-submit" : names.c_str());
				if (firstLoss)
					WLD_CORE_ERROR("[RHI-VK] vkQueueSubmit device lost, commandBuffers=[{0}]", names);
			}
			else
			{
				WLD_CORE_ERROR("[RHI-VK] vkQueueSubmit failed result={0} (commandBuffers=[{1}])",
					static_cast<int>(result), names);
			}
			return false;
		}
		return true;
	}

	void VulkanCommandQueue::WaitIdle()
	{
		if (m_Device.IsDeviceLost())
			return;
		vkQueueWaitIdle(m_Device.GetGraphicsQueue());
	}

	void VulkanCommandQueue::ExecuteImmediate(const std::function<void(CommandBuffer&)>& record)
	{
		if (m_Device.IsDeviceLost())
			return;
		VulkanCommandBuffer buffer(m_Device);
		buffer.Begin();
		record(buffer);
		buffer.End();
		VkCommandBuffer native = buffer.GetCommandBuffer();
		VkSubmitInfo submit{};
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &native;
		const VkResult submitResult = vkQueueSubmit(m_Device.GetGraphicsQueue(), 1, &submit, VK_NULL_HANDLE);
		if (submitResult == VK_ERROR_DEVICE_LOST)
			m_Device.NotifyDeviceLost("immediate submit");
		vkQueueWaitIdle(m_Device.GetGraphicsQueue());
	}
}
