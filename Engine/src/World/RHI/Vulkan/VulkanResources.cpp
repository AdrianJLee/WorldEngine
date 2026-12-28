#include "wldpch.h"
#include "World/RHI/Vulkan/VulkanResources.h"
#include "World/RHI/Vulkan/VulkanDevice.h"
#include "World/RHI/Vulkan/VulkanUploadRing.h"
#include "World/Profiling/MemoryTrack.h"

#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace World::Rhi::Vulkan
{
	namespace
	{
		uint32_t MemoryType(VkPhysicalDevice device, uint32_t typeBits, VkMemoryPropertyFlags properties)
		{
			VkPhysicalDeviceMemoryProperties memory{};
			vkGetPhysicalDeviceMemoryProperties(device, &memory);
			for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
				if ((typeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & properties) == properties)
					return i;
			return UINT32_MAX;
		}

		VkFormat ToVkFormatInternal(Format format)
		{
			switch (format)
			{
				case Format::R8_UNORM: return VK_FORMAT_R8_UNORM;
				case Format::R8G8_UNORM: return VK_FORMAT_R8G8_UNORM;
				case Format::R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
				case Format::B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
				case Format::R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
				case Format::B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
				case Format::R32_SFLOAT: return VK_FORMAT_R32_SFLOAT;
				case Format::R32G32_SFLOAT: return VK_FORMAT_R32G32_SFLOAT;
				case Format::R32G32B32_SFLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
				case Format::R32G32B32A32_SFLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
				case Format::R16_SFLOAT: return VK_FORMAT_R16_SFLOAT;
				case Format::R16G16_SFLOAT: return VK_FORMAT_R16G16_SFLOAT;
				case Format::R16G16B16A16_SFLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
				case Format::R11G11B10_SFLOAT: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
				case Format::R10G10B10A2_UNORM: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
				case Format::R32_UINT: return VK_FORMAT_R32_UINT;
				case Format::R32G32_UINT: return VK_FORMAT_R32G32_UINT;
				case Format::R32G32B32A32_UINT: return VK_FORMAT_R32G32B32A32_UINT;
				case Format::R8G8B8A8_UINT: return VK_FORMAT_R8G8B8A8_UINT;
				case Format::R32_SINT: return VK_FORMAT_R32_SINT;
				case Format::R32G32B32A32_SINT: return VK_FORMAT_R32G32B32A32_SINT;
				case Format::R8G8B8A8_SINT: return VK_FORMAT_R8G8B8A8_SINT;
				case Format::R16_UNORM: return VK_FORMAT_R16_UNORM;
				case Format::R16G16_UNORM: return VK_FORMAT_R16G16_UNORM;
				case Format::R16G16B16A16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
				case Format::R8_SNORM: return VK_FORMAT_R8_SNORM;
				case Format::R8G8_SNORM: return VK_FORMAT_R8G8_SNORM;
				case Format::R8G8B8A8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
				case Format::D16_UNORM: return VK_FORMAT_D16_UNORM;
				case Format::D32_SFLOAT: return VK_FORMAT_D32_SFLOAT;
				case Format::D24_UNORM_S8_UINT: return VK_FORMAT_D24_UNORM_S8_UINT;
				case Format::D32_SFLOAT_S8_UINT: return VK_FORMAT_D32_SFLOAT_S8_UINT;
				case Format::BC1_UNORM: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
				case Format::BC2_UNORM: return VK_FORMAT_BC2_UNORM_BLOCK;
				case Format::BC3_UNORM: return VK_FORMAT_BC3_UNORM_BLOCK;
				case Format::BC5_UNORM: return VK_FORMAT_BC5_UNORM_BLOCK;
				case Format::BC7_UNORM: return VK_FORMAT_BC7_UNORM_BLOCK;
				case Format::BC1_UNORM_SRGB: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
				case Format::BC3_UNORM_SRGB: return VK_FORMAT_BC3_SRGB_BLOCK;
				case Format::BC7_UNORM_SRGB: return VK_FORMAT_BC7_SRGB_BLOCK;
				default: return VK_FORMAT_UNDEFINED;
			}
		}

		VkImageLayout TargetLayout(const TextureDesc& desc)
		{
			if (desc.Usage & TextureUsageDepthStencilAttachment)
				return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			if (desc.Usage & TextureUsageColorAttachment)
				return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		}

		bool IsDepthFormat(Format format)
		{
			switch (format)
			{
				case Format::D16_UNORM:
				case Format::D32_SFLOAT:
				case Format::D24_UNORM_S8_UINT:
				case Format::D32_SFLOAT_S8_UINT:
					return true;
				default:
					return false;
			}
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
	}

	VkFormat ToVkFormat(Format format) { return ToVkFormatInternal(format); }

	VkImageUsageFlags ToVkImageUsage(uint32_t usage)
	{
		VkImageUsageFlags flags = 0;
		if (usage & TextureUsageSampled) flags |= VK_IMAGE_USAGE_SAMPLED_BIT;
		if (usage & TextureUsageColorAttachment) flags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		if (usage & TextureUsageDepthStencilAttachment) flags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
		if (usage & TextureUsageStorage) flags |= VK_IMAGE_USAGE_STORAGE_BIT;
		if (usage & TextureUsageTransferSrc) flags |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		if (usage & TextureUsageTransferDst) flags |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		if (usage & TextureUsageInputAttachment) flags |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
		return flags;
	}

	VkBufferUsageFlags ToVkBufferUsage(uint32_t usage)
	{
		VkBufferUsageFlags flags = 0;
		if (usage & BufferUsageVertex) flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
		if (usage & BufferUsageIndex) flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
		if (usage & BufferUsageUniform) flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
		if (usage & BufferUsageStorage) flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		if (usage & BufferUsageIndirect) flags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
		if (usage & BufferUsageTransferSrc) flags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
		if (usage & BufferUsageTransferDst) flags |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		return flags;
	}

	void ExecuteOneShot(VulkanDevice& device, const std::function<void(VkCommandBuffer)>& record)
	{
		device.SubmitOneShot(record, true, VK_NULL_HANDLE, VK_NULL_HANDLE, "resource-one-shot");
	}

	// ---- Buffer ----
	VulkanBuffer::VulkanBuffer(VulkanDevice& device, const BufferDesc& desc)
		: m_Device(device), m_Desc(desc)
	{
		const bool gpuOnly = desc.Memory == MemoryHint::GpuOnly;
		if (gpuOnly && desc.InitialData)
			throw std::invalid_argument("GpuOnly buffer cannot have CPU initial data: " + desc.DebugName);
		const auto native = device.GetNativeDevice();
		const auto fail = [&](const char* operation, VkResult result)
		{
			// A failed constructor will not run the buffer destructor.
			if (m_Buffer) vkDestroyBuffer(native, m_Buffer, nullptr);
			if (m_Memory) vkFreeMemory(native, m_Memory, nullptr);
			throw std::runtime_error(std::string(operation) + " failed for buffer '" + desc.DebugName +
				"' (VkResult " + std::to_string(static_cast<int>(result)) + ")");
		};
		VkBufferCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		info.size = desc.Size;
		info.usage = ToVkBufferUsage(desc.Usage) | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		VkBuffer buffer = VK_NULL_HANDLE;
		VkResult result = vkCreateBuffer(native, &info, nullptr, &buffer);
		if (result != VK_SUCCESS) fail("vkCreateBuffer", result);
		m_Buffer = buffer;

		VkMemoryRequirements requirements{};
		vkGetBufferMemoryRequirements(device.GetNativeDevice(), m_Buffer, &requirements);
		VkMemoryAllocateInfo allocInfo{};
		allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		allocInfo.allocationSize = requirements.size;
		// A discrete GPU can otherwise write and re-read every proxy vertex
		// over PCIe for the compute, shadow, main and velocity passes. On UMA
		// DEVICE_LOCAL may also be host visible. Never map a GPU-only allocation.
		constexpr VkMemoryPropertyFlags uploadFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		const auto physical = device.GetPhysicalDevice();
		const auto allocate = [&](VkMemoryPropertyFlags flags)
		{
			allocInfo.memoryTypeIndex = MemoryType(physical, requirements.memoryTypeBits, flags);
			if (allocInfo.memoryTypeIndex == UINT32_MAX) return VK_ERROR_FEATURE_NOT_PRESENT;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			const VkResult status = vkAllocateMemory(native, &allocInfo, nullptr, &memory);
			if (status == VK_SUCCESS) m_Memory = memory;
			return status;
		};
		// Prefer a CPU-writable local heap for mesh streams. A skinned character's
		// vertices, indices and tangents are read in several passes per frame.
		// Devices with no BAR or a full BAR retain the coherent upload path.
		const bool meshStream = desc.Memory == MemoryHint::DeviceLocal &&
			(desc.Usage & (BufferUsageVertex | BufferUsageIndex | BufferUsageStorage)) != 0;
		if (meshStream)
		{
			result = allocate(uploadFlags | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_FEATURE_NOT_PRESENT)
				result = allocate(uploadFlags);
		}
		else
			result = gpuOnly ? allocate(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) : allocate(uploadFlags);
		if (gpuOnly && (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_FEATURE_NOT_PRESENT))
		{
			WLD_CORE_WARN("[RHI-VK] No local memory for GPU-only buffer '{0}' ({1} bytes, result={2}), "
				"retrying on the upload heap", desc.DebugName, desc.Size, static_cast<int>(result));
			result = allocate(uploadFlags);
		}
		if (result != VK_SUCCESS) fail("vkAllocateMemory", result);
		result = vkBindBufferMemory(native, m_Buffer, m_Memory, 0);
		if (result != VK_SUCCESS) fail("vkBindBufferMemory", result);
		if (!gpuOnly)
		{
			VkPhysicalDeviceMemoryProperties props{};
			vkGetPhysicalDeviceMemoryProperties(physical, &props);
			m_Coherent = (props.memoryTypes[allocInfo.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
			result = vkMapMemory(native, m_Memory, 0, desc.Size, 0, &m_Mapped);
			if (result != VK_SUCCESS) fail("vkMapMemory", result);
			if (desc.InitialData)
				std::memcpy(m_Mapped, desc.InitialData, desc.Size);
		}
		m_AllocationSize = requirements.size;
		World::Profiling::MemoryTrack::AddGpuResident("Rhi.Buffer", m_AllocationSize);
	}

	VulkanBuffer::~VulkanBuffer()
	{
		World::Profiling::MemoryTrack::RemoveGpuResident("Rhi.Buffer", m_AllocationSize);
		if (m_Device.SkipNativeDestroy())
			return;
		const VkDevice device = m_Device.GetNativeDevice();
		if (m_Mapped) vkUnmapMemory(device, m_Memory);
		if (m_Buffer) vkDestroyBuffer(device, m_Buffer, nullptr);
		if (m_Memory) vkFreeMemory(device, m_Memory, nullptr);
	}

	void* VulkanBuffer::Map(uint64_t offset, uint64_t)
	{
		if (!m_Mapped) return nullptr;
		return static_cast<uint8_t*>(m_Mapped) + offset;
	}

	void VulkanBuffer::Unmap() {}

	void VulkanBuffer::SetData(const void* data, uint64_t size, uint64_t offset)
	{
		if (!m_Mapped)
		{
			WLD_CORE_ERROR("[RHI-VK] SetData rejected on GPU-only buffer '{0}'", m_Desc.DebugName);
			return;
		}
		std::memcpy(static_cast<uint8_t*>(m_Mapped) + offset, data, size);
		//
		const uint64_t atomSize = std::max<uint64_t>(1, m_Device.GetLimits().NonCoherentAtomSize);
		if (m_Coherent)
			return;
		const uint64_t alignedOffset = offset / atomSize * atomSize;
		uint64_t rangeEnd = (offset + size + atomSize - 1) / atomSize * atomSize;
		if (rangeEnd > m_AllocationSize)
			rangeEnd = m_AllocationSize / atomSize * atomSize;
		VkMappedMemoryRange range{};
		range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
		range.memory = m_Memory;
		range.offset = alignedOffset;
		range.size = rangeEnd > alignedOffset ? rangeEnd - alignedOffset : 0;
		if (range.size == 0)
			return;
		vkFlushMappedMemoryRanges(m_Device.GetNativeDevice(), 1, &range);
	}

	// ---- Texture ----
	VulkanTexture::VulkanTexture(VulkanDevice& device, const TextureDesc& desc)
		: m_Device(device), m_Desc(desc)
	{
		VkImageCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		info.imageType = desc.Type == TextureType::Texture3D ? VK_IMAGE_TYPE_3D
			: desc.Type == TextureType::Texture1D ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D;
		info.format = ToVkFormatInternal(desc.Format);
		info.extent = { desc.Extent.Width, desc.Extent.Height, desc.Extent.Depth };
		info.mipLevels = std::max(1u, desc.MipLevels);
		info.arrayLayers = desc.Type == TextureType::Cube ? std::max(1u, desc.ArrayLayers) * 6 : std::max(1u, desc.ArrayLayers);
		info.samples = static_cast<VkSampleCountFlagBits>(static_cast<uint32_t>(desc.Samples));
		info.tiling = VK_IMAGE_TILING_OPTIMAL;
		info.usage = ToVkImageUsage(desc.Usage) | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		if (desc.Type == TextureType::Cube)
			info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
		vkCreateImage(device.GetNativeDevice(), &info, nullptr, &m_Image);

		VkMemoryRequirements requirements{};
		vkGetImageMemoryRequirements(device.GetNativeDevice(), m_Image, &requirements);
		VkMemoryAllocateInfo allocInfo{};
		allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		allocInfo.allocationSize = requirements.size;
		allocInfo.memoryTypeIndex = MemoryType(device.GetPhysicalDevice(), requirements.memoryTypeBits,
			VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		vkAllocateMemory(device.GetNativeDevice(), &allocInfo, nullptr, &m_Memory);
		vkBindImageMemory(device.GetNativeDevice(), m_Image, m_Memory, 0);
		m_AllocationSize = requirements.size;
		World::Profiling::MemoryTrack::AddGpuResident("Rhi.Texture", m_AllocationSize);

		VkImageViewCreateInfo viewInfo{};
		viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		viewInfo.image = m_Image;
		viewInfo.viewType = desc.Type == TextureType::Cube ? VK_IMAGE_VIEW_TYPE_CUBE
			: desc.Type == TextureType::Texture3D ? VK_IMAGE_VIEW_TYPE_3D
			: desc.Type == TextureType::Texture1D ? VK_IMAGE_VIEW_TYPE_1D : VK_IMAGE_VIEW_TYPE_2D;
		viewInfo.format = info.format;
		viewInfo.subresourceRange.aspectMask = IsDepthFormat(desc.Format)
			? (VK_IMAGE_ASPECT_DEPTH_BIT | (desc.Format == Format::D16_UNORM || desc.Format == Format::D32_SFLOAT ? 0 : VK_IMAGE_ASPECT_STENCIL_BIT))
			: VK_IMAGE_ASPECT_COLOR_BIT;
		viewInfo.subresourceRange.levelCount = info.mipLevels;
		viewInfo.subresourceRange.layerCount = info.arrayLayers;
		vkCreateImageView(device.GetNativeDevice(), &viewInfo, nullptr, &m_View);

		const bool hasDepthAndStencil = IsDepthFormat(desc.Format)
			&& desc.Format != Format::D16_UNORM && desc.Format != Format::D32_SFLOAT;
		if (hasDepthAndStencil && (desc.Usage & (TextureUsageSampled | TextureUsageInputAttachment)) != 0)
		{
			viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
			vkCreateImageView(device.GetNativeDevice(), &viewInfo, nullptr, &m_SampleView);
		}
	}

	VulkanTexture::VulkanTexture(VulkanDevice& device, const TextureDesc& desc, VkImage image)
		: m_Device(device), m_Desc(desc), m_Image(image), m_OwnsImage(false)
	{
		VkImageViewCreateInfo viewInfo{};
		viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		viewInfo.image = m_Image;
		viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
		viewInfo.format = ToVkFormatInternal(desc.Format);
		viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		viewInfo.subresourceRange.levelCount = std::max(1u, desc.MipLevels);
		viewInfo.subresourceRange.layerCount = std::max(1u, desc.ArrayLayers);
		vkCreateImageView(device.GetNativeDevice(), &viewInfo, nullptr, &m_View);
	}

	VulkanTexture::~VulkanTexture()
	{
		if (m_OwnsImage)
			World::Profiling::MemoryTrack::RemoveGpuResident("Rhi.Texture", m_AllocationSize);
		if (m_Device.SkipNativeDestroy())
			return;
		const VkDevice device = m_Device.GetNativeDevice();
		if (m_SampleView)
		{
			vkDestroyImageView(device, m_SampleView, nullptr);
			m_SampleView = VK_NULL_HANDLE;
		}
		if (m_View)
		{
			vkDestroyImageView(device, m_View, nullptr);
			m_View = VK_NULL_HANDLE;
		}
		if (m_OwnsImage)
		{
			if (m_Image)
			{
				vkDestroyImage(device, m_Image, nullptr);
				m_Image = VK_NULL_HANDLE;
			}
			if (m_Memory)
			{
				vkFreeMemory(device, m_Memory, nullptr);
				m_Memory = VK_NULL_HANDLE;
			}
		}
	}

	namespace
	{
		void RecordImageTransition(VkCommandBuffer commandBuffer, VkImage image, const TextureDesc& desc,
			VkImageLayout oldLayout, VkImageLayout newLayout, bool sourceAllCommands)
		{
			if (oldLayout == newLayout)
				return;
			VkImageMemoryBarrier barrier{};
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			barrier.oldLayout = oldLayout;
			barrier.newLayout = newLayout;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = image;
			barrier.subresourceRange.aspectMask = IsDepthFormat(desc.Format)
				? (VK_IMAGE_ASPECT_DEPTH_BIT | (desc.Format == Format::D16_UNORM || desc.Format == Format::D32_SFLOAT ? 0 : VK_IMAGE_ASPECT_STENCIL_BIT))
				: VK_IMAGE_ASPECT_COLOR_BIT;
			barrier.subresourceRange.levelCount = std::max(1u, desc.MipLevels);
			barrier.subresourceRange.layerCount = desc.Type == TextureType::Cube ? std::max(1u, desc.ArrayLayers) * 6 : std::max(1u, desc.ArrayLayers);
			VkPipelineStageFlags srcStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
			VkPipelineStageFlags dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			barrier.srcAccessMask = 0;
			barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			if (oldLayout != VK_IMAGE_LAYOUT_UNDEFINED && sourceAllCommands)
			{
				srcStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
				barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
			}
			if (newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
			{
				srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
				dstStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
				barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			}
			else if (newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || newLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
			{
				srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
				dstStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
				barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			}
			vkCmdPipelineBarrier(commandBuffer, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
		}
	}

	void VulkanTexture::Transition(VkImageLayout oldLayout, VkImageLayout newLayout)
	{
		if (oldLayout == newLayout)
			return;
		ExecuteOneShot(m_Device, [&](VkCommandBuffer commandBuffer)
		{
			RecordImageTransition(commandBuffer, m_Image, m_Desc, oldLayout, newLayout, false);
		});
		m_Layout = newLayout;
	}

	bool VulkanTexture::UsesAsyncUploadRing() const
	{
		static const bool forceSyncUpload = std::getenv("WLD_TEX_SYNC_UPLOAD") != nullptr;
		static const bool forceRingUpload = std::getenv("WLD_TEX_RING_UPLOAD") != nullptr;
		if (!m_OwnsImage)
			return false;
		if (forceRingUpload)
			return true;
		if (forceSyncUpload)
			return false;
		return !m_Desc.SynchronousUpload && m_Desc.MipLevels <= 1;
	}

	void VulkanTexture::SetData(const void* data, uint64_t size, uint32_t layer, uint32_t mip)
	{
		if (!data || size == 0)
			return;
		UploadRows(data, size, layer, mip, 0, std::max(1u, m_Desc.Extent.Height >> mip));
	}

	bool VulkanTexture::UpdateRgba8Rows(const void* rows, uint64_t bytes, uint32_t firstRow, uint32_t rowCount)
	{
		if (!m_OwnsImage || !m_Image || m_Layout == VK_IMAGE_LAYOUT_UNDEFINED)
			return false;
		UploadRows(rows, bytes, 0, 0, firstRow, rowCount);
		return true;
	}

	void VulkanTexture::UploadRows(const void* data, uint64_t size, uint32_t layer, uint32_t mip,
		uint32_t firstRow, uint32_t rowCount)
	{
		auto copy = [&](VkCommandBuffer commandBuffer, VkBuffer buffer, VkDeviceSize offset)
		{
			VkBufferImageCopy region{};
			region.bufferOffset = offset;
			region.imageSubresource.aspectMask = IsDepthFormat(m_Desc.Format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
			region.imageSubresource.mipLevel = mip;
			region.imageSubresource.baseArrayLayer = layer;
			region.imageSubresource.layerCount = 1;
			region.imageOffset.y = static_cast<int32_t>(firstRow);
			region.imageExtent = { std::max(1u, m_Desc.Extent.Width >> mip), rowCount,
				std::max(1u, m_Desc.Extent.Depth >> mip) };
			vkCmdCopyBufferToImage(commandBuffer, buffer, m_Image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		};

		if (UsesAsyncUploadRing())
		{
			VulkanUploadRing& ring = m_Device.GetUploadRing();
			const VulkanUploadAllocation allocation = ring.Allocate(size, 16);
			if (allocation.IsValid())
			{
				std::memcpy(allocation.Mapped, data, size);
				const VkImageLayout target = TargetLayout(m_Desc);
				const VkImageLayout source = m_Layout;
				const bool submitted = ring.Submit([&](VkCommandBuffer commandBuffer)
				{
					RecordImageTransition(commandBuffer, m_Image, m_Desc, source,
						VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
					copy(commandBuffer, allocation.Buffer, allocation.Offset);
					RecordImageTransition(commandBuffer, m_Image, m_Desc,
						VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, target, false);
				});
				if (submitted)
				{
					m_Layout = target;
					return;
				}
			}
		}

		BufferDesc stagingDesc;
		stagingDesc.Size = size;
		stagingDesc.Usage = BufferUsageTransferSrc;
		stagingDesc.Memory = MemoryHint::HostVisible;
		stagingDesc.InitialData = data;
		VulkanBuffer staging(m_Device, stagingDesc);

		Transition(m_Layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_UNDEFINED : m_Layout,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		ExecuteOneShot(m_Device, [&](VkCommandBuffer commandBuffer)
		{
			copy(commandBuffer, staging.GetBuffer(), 0);
		});
		Transition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, TargetLayout(m_Desc));
	}

	void VulkanTexture::SetDataMips(const TextureMipUpload* mips, std::size_t count)
	{
		if (!mips || count == 0)
			return;
		std::vector<TextureMipUpload> uploads;
		uploads.reserve(count);
		for (std::size_t index = 0; index < count; ++index)
			if (mips[index].Data && mips[index].Size > 0)
				uploads.push_back(mips[index]);
		if (uploads.empty())
			return;

		if (UsesAsyncUploadRing())
		{
			VulkanUploadRing& ring = m_Device.GetUploadRing();
			std::vector<VulkanUploadAllocation> allocations(uploads.size());
			bool allocated = true;
			for (std::size_t index = 0; index < uploads.size(); ++index)
			{
				allocations[index] = ring.Allocate(uploads[index].Size, 16);
				if (!allocations[index].IsValid())
				{
					allocated = false;
					break;
				}
				std::memcpy(allocations[index].Mapped, uploads[index].Data, uploads[index].Size);
			}
			if (allocated)
			{
				const VkImageLayout target = TargetLayout(m_Desc);
				const VkImageLayout source = m_Layout;
				const bool submitted = ring.Submit([&](VkCommandBuffer commandBuffer)
				{
					RecordImageTransition(commandBuffer, m_Image, m_Desc, source,
						VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
					for (std::size_t index = 0; index < uploads.size(); ++index)
					{
						VkBufferImageCopy region{};
						region.bufferOffset = allocations[index].Offset;
						region.imageSubresource.aspectMask = IsDepthFormat(m_Desc.Format)
							? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
						region.imageSubresource.mipLevel = uploads[index].Mip;
						region.imageSubresource.baseArrayLayer = 0;
						region.imageSubresource.layerCount = 1;
						region.imageExtent = {
							std::max(1u, m_Desc.Extent.Width >> uploads[index].Mip),
							std::max(1u, m_Desc.Extent.Height >> uploads[index].Mip),
							std::max(1u, m_Desc.Extent.Depth >> uploads[index].Mip) };
						vkCmdCopyBufferToImage(commandBuffer, allocations[index].Buffer, m_Image,
							VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
					}
					RecordImageTransition(commandBuffer, m_Image, m_Desc,
						VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, target, false);
				});
				if (submitted)
				{
					m_Layout = target;
					return;
				}
			}
		}

		std::vector<uint64_t> offsets(uploads.size(), 0);
		uint64_t total = 0;
		for (std::size_t index = 0; index < uploads.size(); ++index)
		{
			total = (total + 15) & ~uint64_t(15);
			offsets[index] = total;
			total += uploads[index].Size;
		}
		std::vector<uint8_t> packed(static_cast<std::size_t>(total));
		for (std::size_t index = 0; index < uploads.size(); ++index)
			std::memcpy(packed.data() + offsets[index], uploads[index].Data, uploads[index].Size);

		BufferDesc stagingDesc;
		stagingDesc.Size = total;
		stagingDesc.Usage = BufferUsageTransferSrc;
		stagingDesc.Memory = MemoryHint::HostVisible;
		stagingDesc.InitialData = packed.data();
		VulkanBuffer staging(m_Device, stagingDesc);

		Transition(m_Layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_UNDEFINED : m_Layout,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		ExecuteOneShot(m_Device, [&](VkCommandBuffer commandBuffer)
		{
			for (std::size_t index = 0; index < uploads.size(); ++index)
			{
				VkBufferImageCopy region{};
				region.bufferOffset = offsets[index];
				region.imageSubresource.aspectMask = IsDepthFormat(m_Desc.Format)
					? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
				region.imageSubresource.mipLevel = uploads[index].Mip;
				region.imageSubresource.baseArrayLayer = 0;
				region.imageSubresource.layerCount = 1;
				region.imageExtent = {
					std::max(1u, m_Desc.Extent.Width >> uploads[index].Mip),
					std::max(1u, m_Desc.Extent.Height >> uploads[index].Mip),
					std::max(1u, m_Desc.Extent.Depth >> uploads[index].Mip) };
				vkCmdCopyBufferToImage(commandBuffer, staging.GetBuffer(), m_Image,
					VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
			}
		});
		Transition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, TargetLayout(m_Desc));
	}

	// ---- Sampler ----
	VulkanSampler::VulkanSampler(VulkanDevice& device, const SamplerDesc& desc)
		: m_Device(device), m_Desc(desc)
	{
		auto filter = [](Filter f) { return f == Filter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; };
		auto wrap = [](SamplerAddressMode mode)
		{
			switch (mode)
			{
				case SamplerAddressMode::MirroredRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
				case SamplerAddressMode::ClampToEdge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				case SamplerAddressMode::ClampToBorder: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
				default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
			}
		};
		VkSamplerCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
		info.magFilter = filter(desc.MagFilter);
		info.minFilter = filter(desc.MinFilter);
		info.mipmapMode = desc.MipmapMode == SamplerMipmapMode::Linear
			? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
		info.addressModeU = wrap(desc.AddressU);
		info.addressModeV = wrap(desc.AddressV);
		info.addressModeW = wrap(desc.AddressW);
		info.mipLodBias = desc.MipLodBias;
		info.minLod = desc.MinLod;
		info.maxLod = desc.MaxLod;
		info.maxAnisotropy = desc.MaxAnisotropy;
		info.anisotropyEnable = desc.MaxAnisotropy > 1.0f ? VK_TRUE : VK_FALSE;
		info.compareEnable = desc.EnableCompare ? VK_TRUE : VK_FALSE;
		info.compareOp = static_cast<VkCompareOp>(static_cast<uint8_t>(desc.Compare));
		info.unnormalizedCoordinates = desc.UnnormalizedCoordinates ? VK_TRUE : VK_FALSE;
		vkCreateSampler(device.GetNativeDevice(), &info, nullptr, &m_Sampler);
	}

	VulkanSampler::~VulkanSampler()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		if (m_Sampler) vkDestroySampler(m_Device.GetNativeDevice(), m_Sampler, nullptr);
	}

	// ---- Shader ----
	VulkanShader::VulkanShader(VulkanDevice& device, const ShaderDesc& desc)
		: m_Device(device), m_Desc(desc)
	{
		m_Modules.reserve(desc.Stages.size());
		for (const ShaderStageSource& stage : desc.Stages)
		{
			if (stage.SpirV.empty())
				continue;
			VkShaderModuleCreateInfo info{};
			info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
			info.codeSize = stage.SpirV.size();
			info.pCode = reinterpret_cast<const uint32_t*>(stage.SpirV.data());
			VkShaderModule module = VK_NULL_HANDLE;
			if (vkCreateShaderModule(device.GetNativeDevice(), &info, nullptr, &module) == VK_SUCCESS)
				m_Modules.push_back(module);
		}
	}

	VulkanShader::~VulkanShader()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		for (VkShaderModule module : m_Modules)
			vkDestroyShaderModule(m_Device.GetNativeDevice(), module, nullptr);
	}

	// ---- RenderPass ----
	VulkanRenderPass::VulkanRenderPass(VulkanDevice& device, const RenderPassDesc& desc)
		: m_Device(device), m_Desc(desc)
	{
		std::vector<VkAttachmentDescription> attachments;
		attachments.reserve(desc.Attachments.size());
		for (const RenderPassAttachment& attachment : desc.Attachments)
		{
			VkAttachmentDescription out{};
			out.format = ToVkFormatInternal(attachment.Format);
			out.samples = static_cast<VkSampleCountFlagBits>(static_cast<uint32_t>(attachment.Samples));
			out.loadOp = attachment.Load == LoadOp::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
				: attachment.Load == LoadOp::DontCare ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;
			out.storeOp = attachment.Store == StoreOp::Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
			out.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			out.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			out.initialLayout = AttachmentLayoutToVk(attachment.InitialLayout);
			out.finalLayout = attachment.FinalLayout == AttachmentLayout::Undefined
				? (IsDepthFormat(attachment.Format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
				: AttachmentLayoutToVk(attachment.FinalLayout);
			attachments.push_back(out);
		}

		std::vector<VkSubpassDescription> subpasses;
		std::vector<std::vector<VkAttachmentReference>> colorRefs(desc.Subpasses.size());
		std::vector<std::vector<VkAttachmentReference>> resolveRefs(desc.Subpasses.size());
		std::vector<VkAttachmentReference> depthRefs(desc.Subpasses.size());
		for (size_t i = 0; i < desc.Subpasses.size(); ++i)
		{
			const SubpassDesc& subpass = desc.Subpasses[i];
			for (const AttachmentRef& ref : subpass.ColorAttachments)
				colorRefs[i].push_back({ ref.Index, AttachmentLayoutToVk(ref.Layout) });
			depthRefs[i] = { subpass.DepthStencilAttachment.Index, AttachmentLayoutToVk(subpass.DepthStencilAttachment.Layout) };
			VkSubpassDescription out{};
			out.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
			out.colorAttachmentCount = static_cast<uint32_t>(colorRefs[i].size());
			out.pColorAttachments = colorRefs[i].empty() ? nullptr : colorRefs[i].data();
			out.pDepthStencilAttachment = subpass.HasDepthStencil() ? &depthRefs[i] : nullptr;

			if (!subpass.ResolveAttachments.empty())
			{
				resolveRefs[i].assign(colorRefs[i].size(),
					{ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL });
				const size_t resolveCount = std::min(subpass.ResolveAttachments.size(), colorRefs[i].size());
				for (size_t k = 0; k < resolveCount; ++k)
				{
					const uint32_t resolveIndex = subpass.ResolveAttachments[k];
					if (resolveIndex == UINT32_MAX)
						continue;
					resolveRefs[i][k] = { resolveIndex, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
					const bool indicesValid = resolveIndex < desc.Attachments.size() &&
						colorRefs[i][k].attachment < desc.Attachments.size();
					const bool samplesValid = indicesValid &&
						desc.Attachments[resolveIndex].Samples == SampleCount::Count1 &&
						desc.Attachments[colorRefs[i][k].attachment].Samples != SampleCount::Count1;
					if (!samplesValid)
						WLD_CORE_WARN("[RHI-VK] render pass '{0}' subpass {1} color#{2}: resolve target #{3} must be a "
							"single-sampled attachment resolved from a multisampled color attachment",
							desc.DebugName, i, k, resolveIndex);
				}
				if (subpass.ResolveAttachments.size() != colorRefs[i].size())
					WLD_CORE_WARN("[RHI-VK] render pass '{0}' subpass {1}: ResolveAttachments has {2} entries but "
						"there are {3} color attachments; missing entries are treated as VK_ATTACHMENT_UNUSED",
						desc.DebugName, i, subpass.ResolveAttachments.size(), colorRefs[i].size());
				out.pResolveAttachments = resolveRefs[i].empty() ? nullptr : resolveRefs[i].data();
			}
			subpasses.push_back(out);
		}

		VkRenderPassCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
		info.attachmentCount = static_cast<uint32_t>(attachments.size());
		info.pAttachments = attachments.empty() ? nullptr : attachments.data();
		info.subpassCount = static_cast<uint32_t>(subpasses.size());
		info.pSubpasses = subpasses.empty() ? nullptr : subpasses.data();
		vkCreateRenderPass(device.GetNativeDevice(), &info, nullptr, &m_RenderPass);
	}

	VulkanRenderPass::~VulkanRenderPass()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		if (m_RenderPass) vkDestroyRenderPass(m_Device.GetNativeDevice(), m_RenderPass, nullptr);
	}

	// ---- Framebuffer ----
	VulkanFramebuffer::VulkanFramebuffer(VulkanDevice& device, const FramebufferDesc& desc)
		: m_Device(device), m_Desc(desc)
	{
		std::vector<VkImageView> views;
		views.reserve(desc.Attachments.size());
		for (const Handle<Texture>& attachment : desc.Attachments)
			if (const auto texture = std::dynamic_pointer_cast<VulkanTexture>(attachment))
				views.push_back(texture->GetView());
		VkFramebufferCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
		info.renderPass = std::static_pointer_cast<VulkanRenderPass>(desc.RenderPass)->GetRenderPass();
		info.attachmentCount = static_cast<uint32_t>(views.size());
		info.pAttachments = views.empty() ? nullptr : views.data();
		info.width = desc.Extent.Width;
		info.height = desc.Extent.Height;
		info.layers = std::max(1u, desc.Layers);
		vkCreateFramebuffer(device.GetNativeDevice(), &info, nullptr, &m_Framebuffer);
	}

	VulkanFramebuffer::~VulkanFramebuffer()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		if (m_Framebuffer) vkDestroyFramebuffer(m_Device.GetNativeDevice(), m_Framebuffer, nullptr);
	}

	// ---- DescriptorSet ----
	VulkanDescriptorSetLayout::VulkanDescriptorSetLayout(VulkanDevice& device, const DescriptorSetLayoutDesc& desc)
		: m_Device(device), m_Desc(desc)
	{
		std::vector<VkDescriptorSetLayoutBinding> bindings;
		bindings.reserve(desc.Bindings.size());
		for (const DescriptorBinding& binding : desc.Bindings)
		{
			VkDescriptorType type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			switch (binding.Type)
			{
				case DescriptorType::UniformBuffer: type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; break;
				case DescriptorType::StorageBuffer: type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; break;
				case DescriptorType::SampledImage: type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; break;
				case DescriptorType::StorageImage: type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; break;
				case DescriptorType::Sampler: type = VK_DESCRIPTOR_TYPE_SAMPLER; break;
				case DescriptorType::InputAttachment: type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; break;
				default: type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; break;
			}
			bindings.push_back({ binding.Binding, type, binding.Count,
				VK_SHADER_STAGE_ALL, nullptr });
		}
		VkDescriptorSetLayoutCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		info.bindingCount = static_cast<uint32_t>(bindings.size());
		info.pBindings = bindings.empty() ? nullptr : bindings.data();
		std::vector<VkDescriptorBindingFlags> bindingFlags(bindings.size(),
			VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT);
		for (size_t idx = 0; idx < desc.Bindings.size() && idx < bindingFlags.size(); ++idx)
		{
			if (desc.Bindings[idx].Type == DescriptorType::InputAttachment)
				bindingFlags[idx] = 0;
		}
		VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlagsInfo{};
		bindingFlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
		bindingFlagsInfo.bindingCount = static_cast<uint32_t>(bindingFlags.size());
		bindingFlagsInfo.pBindingFlags = bindingFlags.empty() ? nullptr : bindingFlags.data();
		info.pNext = &bindingFlagsInfo;
		info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
		vkCreateDescriptorSetLayout(device.GetNativeDevice(), &info, nullptr, &m_Layout);
	}

	VulkanDescriptorSetLayout::~VulkanDescriptorSetLayout()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		if (m_Layout) vkDestroyDescriptorSetLayout(m_Device.GetNativeDevice(), m_Layout, nullptr);
	}

	VulkanDescriptorSet::VulkanDescriptorSet(VulkanDevice& device, const Handle<VulkanDescriptorSetLayout>& layout)
		: m_Device(device), m_Layout(layout)
	{
		uint32_t combinedImageSamplerCount = 64;
		uint32_t uniformBufferCount = 16;
		uint32_t storageBufferCount = 16;
		uint32_t storageImageCount = 16;
		uint32_t sampledImageCount = 16;
		uint32_t samplerCount = 16;
		uint32_t inputAttachmentCount = 16;
		if (m_Layout)
		{
			uint32_t reqCombined = 0, reqUniform = 0, reqStorageBuf = 0, reqStorageImg = 0;
			uint32_t reqSampledImg = 0, reqSampler = 0, reqInputAtt = 0;
			for (const DescriptorBinding& binding : m_Layout->GetDesc().Bindings)
			{
				const uint32_t count = std::max(1u, binding.Count);
				switch (binding.Type)
				{
					case DescriptorType::CombinedImageSampler: reqCombined += count; break;
					case DescriptorType::UniformBuffer: reqUniform += count; break;
					case DescriptorType::StorageBuffer: reqStorageBuf += count; break;
					case DescriptorType::StorageImage: reqStorageImg += count; break;
					case DescriptorType::SampledImage: reqSampledImg += count; break;
					case DescriptorType::Sampler: reqSampler += count; break;
					case DescriptorType::InputAttachment: reqInputAtt += count; break;
				}
			}
			combinedImageSamplerCount = std::max(combinedImageSamplerCount, reqCombined);
			uniformBufferCount = std::max(uniformBufferCount, reqUniform);
			storageBufferCount = std::max(storageBufferCount, reqStorageBuf);
			storageImageCount = std::max(storageImageCount, reqStorageImg);
			sampledImageCount = std::max(sampledImageCount, reqSampledImg);
			samplerCount = std::max(samplerCount, reqSampler);
			inputAttachmentCount = std::max(inputAttachmentCount, reqInputAtt);
		}

		VkDescriptorPoolSize sizes[] = {
			{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, combinedImageSamplerCount },
			{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, uniformBufferCount },
			{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, storageBufferCount },
			{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, storageImageCount },
			{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sampledImageCount },
			{ VK_DESCRIPTOR_TYPE_SAMPLER, samplerCount },
			{ VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, inputAttachmentCount },
		};
		VkDescriptorPoolCreateInfo poolInfo{};
		poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
		poolInfo.maxSets = 1;
		poolInfo.poolSizeCount = static_cast<uint32_t>(std::size(sizes));
		poolInfo.pPoolSizes = sizes;
		vkCreateDescriptorPool(device.GetNativeDevice(), &poolInfo, nullptr, &m_Pool);

		const VkDescriptorSetLayout nativeLayout = m_Layout->GetLayout();
		VkDescriptorSetAllocateInfo allocInfo{};
		allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
		allocInfo.descriptorPool = m_Pool;
		allocInfo.descriptorSetCount = 1;
		allocInfo.pSetLayouts = &nativeLayout;
		const VkResult allocateResult = vkAllocateDescriptorSets(device.GetNativeDevice(), &allocInfo, &m_Set);
		if (allocateResult != VK_SUCCESS)
		{
			WLD_CORE_ERROR("[RHI-VK] vkAllocateDescriptorSets failed (result={0}); descriptor writes will be skipped",
				static_cast<int>(allocateResult));
			m_Set = VK_NULL_HANDLE;
		}
	}

	VulkanDescriptorSet::~VulkanDescriptorSet()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		if (m_Pool)
			vkDestroyDescriptorPool(m_Device.GetNativeDevice(), m_Pool, nullptr);
	}

	void VulkanDescriptorSet::Update(const std::vector<DescriptorWrite>& writes)
	{
		if (m_Set == VK_NULL_HANDLE)
			return;
		std::vector<VkWriteDescriptorSet> out;
		std::vector<VkDescriptorBufferInfo> buffers;
		std::vector<VkDescriptorImageInfo> images;
		out.reserve(writes.size());
		buffers.reserve(writes.size());
		images.reserve(writes.size());
		for (const DescriptorWrite& write : writes)
		{
			VkWriteDescriptorSet entry{};
			entry.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			entry.dstSet = m_Set;
			entry.dstBinding = write.Binding;
			entry.dstArrayElement = write.ArrayIndex;
			entry.descriptorCount = 1;
			if (write.Type == DescriptorType::UniformBuffer || write.Type == DescriptorType::StorageBuffer)
			{
				const auto buffer = std::dynamic_pointer_cast<VulkanBuffer>(write.Buffer);
				if (!buffer)
					continue;
				VkDescriptorBufferInfo info{ buffer->GetBuffer(), write.BufferOffset,
					write.BufferRange ? write.BufferRange : buffer->GetDesc().Size - write.BufferOffset };
				buffers.push_back(info);
				entry.descriptorType = write.Type == DescriptorType::UniformBuffer
					? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
				entry.pBufferInfo = &buffers.back();
			}
			else if (write.Type == DescriptorType::Sampler)
			{
				const auto sampler = std::dynamic_pointer_cast<VulkanSampler>(write.Sampler);
				if (!sampler)
					continue;
				VkDescriptorImageInfo info{ sampler->GetSampler(), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
				images.push_back(info);
				entry.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
				entry.pImageInfo = &images.back();
			}
			else
			{
				const auto texture = std::dynamic_pointer_cast<VulkanTexture>(write.Texture);
				if (!texture)
					continue;
				const auto sampler = std::dynamic_pointer_cast<VulkanSampler>(write.Sampler);
				const VkImageView imageView = write.Type == DescriptorType::StorageImage
					? texture->GetView()
					: texture->GetSampleView();
				VkDescriptorImageInfo info{ sampler ? sampler->GetSampler() : VK_NULL_HANDLE,
					imageView,
					write.Type == DescriptorType::StorageImage ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
				images.push_back(info);
				entry.descriptorType = write.Type == DescriptorType::SampledImage
					? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
					: write.Type == DescriptorType::StorageImage
						? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				entry.pImageInfo = &images.back();
			}
			out.push_back(entry);
		}
		if (!out.empty())
			vkUpdateDescriptorSets(m_Device.GetNativeDevice(), static_cast<uint32_t>(out.size()), out.data(), 0, nullptr);
	}

	// ---- Sync ----
	VulkanFence::VulkanFence(VulkanDevice& device, bool signaled) : m_Device(device)
	{
		VkFenceCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		info.flags = signaled ? VK_FENCE_CREATE_SIGNALED_BIT : 0;
		vkCreateFence(device.GetNativeDevice(), &info, nullptr, &m_Fence);
	}

	VulkanFence::~VulkanFence()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		if (m_Fence) vkDestroyFence(m_Device.GetNativeDevice(), m_Fence, nullptr);
	}

	void VulkanFence::Wait(uint64_t timeoutNs)
	{
		vkWaitForFences(m_Device.GetNativeDevice(), 1, &m_Fence, VK_TRUE, timeoutNs);
	}

	bool VulkanFence::IsSignaled() const
	{
		return vkGetFenceStatus(m_Device.GetNativeDevice(), m_Fence) == VK_SUCCESS;
	}

	void VulkanFence::Reset()
	{
		vkResetFences(m_Device.GetNativeDevice(), 1, &m_Fence);
	}

	VulkanSemaphore::VulkanSemaphore(VulkanDevice& device, const SemaphoreCreateDesc& desc)
		: m_Device(device), m_Desc(desc)
	{
		VkSemaphoreTypeCreateInfo typeInfo{};
		typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
		typeInfo.semaphoreType = desc.Timeline ? VK_SEMAPHORE_TYPE_TIMELINE : VK_SEMAPHORE_TYPE_BINARY;
		typeInfo.initialValue = desc.InitialValue;
		VkSemaphoreCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		info.pNext = desc.Timeline ? &typeInfo : nullptr;
		vkCreateSemaphore(device.GetNativeDevice(), &info, nullptr, &m_Semaphore);
	}

	VulkanSemaphore::~VulkanSemaphore()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		if (m_Semaphore) vkDestroySemaphore(m_Device.GetNativeDevice(), m_Semaphore, nullptr);
	}

	void VulkanSemaphore::Signal(uint64_t value)
	{
		if (!m_Desc.Timeline)
			return;
		VkSemaphoreSignalInfo info{};
		info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
		info.semaphore = m_Semaphore;
		info.value = value;
		vkSignalSemaphore(m_Device.GetNativeDevice(), &info);
	}

	void VulkanSemaphore::Wait(uint64_t value)
	{
		if (!m_Desc.Timeline)
			return;
		VkSemaphoreWaitInfo info{};
		info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
		info.semaphoreCount = 1;
		info.pSemaphores = &m_Semaphore;
		info.pValues = &value;
		vkWaitSemaphores(m_Device.GetNativeDevice(), &info, UINT64_MAX);
	}

	// ---- QueryPool ----
	VulkanQueryPool::VulkanQueryPool(VulkanDevice& device, QueryType type, uint32_t count)
		: m_Device(device), m_Type(type), m_Count(count)
	{
		VkQueryPoolCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		info.queryType = type == QueryType::Occlusion ? VK_QUERY_TYPE_OCCLUSION : VK_QUERY_TYPE_TIMESTAMP;
		info.queryCount = count;
		vkCreateQueryPool(device.GetNativeDevice(), &info, nullptr, &m_Pool);
	}

	VulkanQueryPool::~VulkanQueryPool()
	{
		if (m_Device.SkipNativeDestroy())
			return;
		if (m_Pool) vkDestroyQueryPool(m_Device.GetNativeDevice(), m_Pool, nullptr);
	}
}
