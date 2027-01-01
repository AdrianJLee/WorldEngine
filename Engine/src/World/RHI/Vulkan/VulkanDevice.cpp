#include "wldpch.h"
#define VK_USE_PLATFORM_WIN32_KHR
#include "World/RHI/Vulkan/VulkanDevice.h"
#include "World/RHI/Vulkan/VulkanCommand.h"
#include "World/RHI/Vulkan/VulkanPipeline.h"
#include "World/RHI/Vulkan/VulkanResources.h"
#include "World/RHI/Vulkan/VulkanSwapchain.h"
#include "World/RHI/Vulkan/VulkanUploadRing.h"
#include "World/Core/Log.h"

#include <cstring>
#include <stdexcept>
#include <vector>

namespace World::Rhi::Vulkan
{
	namespace
	{
		VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
			VkDebugUtilsMessageSeverityFlagBitsEXT severity,
			VkDebugUtilsMessageTypeFlagsEXT /*type*/,
			const VkDebugUtilsMessengerCallbackDataEXT* data,
			void* /*user*/)
		{
			WLD_CORE_WARN("[vk-validation] {0}", data->pMessage ? data->pMessage : "");
			return VK_FALSE;
		}

		bool HasValidationLayer()
		{
			const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
				vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties"));
			if (!enumerate)
				return false;
			uint32_t count = 0;
			enumerate(&count, nullptr);
			std::vector<VkLayerProperties> layers(count);
			if (count)
				enumerate(&count, layers.data());
			for (const auto& layer : layers)
				if (std::strcmp(layer.layerName, "VK_LAYER_KHRONOS_validation") == 0)
					return true;
			return false;
		}

		bool HasDeviceExtension(VkPhysicalDevice device, const char* name)
		{
			uint32_t count = 0;
			vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);
			if (count == 0)
				return false;
			std::vector<VkExtensionProperties> properties(count);
			vkEnumerateDeviceExtensionProperties(device, nullptr, &count, properties.data());
			for (const VkExtensionProperties& property : properties)
				if (std::strcmp(property.extensionName, name) == 0)
					return true;
			return false;
		}

		int GraphicsQueueFamily(VkPhysicalDevice device)
		{
			uint32_t count = 0;
			vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
			std::vector<VkQueueFamilyProperties> families(count);
			vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());
			for (uint32_t i = 0; i < count; ++i)
				if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
					return static_cast<int>(i);
			return -1;
		}
	}

	VulkanDevice::VulkanDevice(const DeviceDesc& desc) : m_Desc(desc)
	{
		std::string error;
		if (!Initialize(desc, &error))
			throw std::runtime_error(error);
	}

	VulkanDevice::~VulkanDevice()
	{
		if (m_Device)
		{
			if (!m_DeviceLost) vkDeviceWaitIdle(m_Device);
			m_UploadRing.reset();
			for (OneShotSlot& slot : m_OneShotSlots)
				if (slot.Fence)
					vkDestroyFence(m_Device, slot.Fence, nullptr);
			m_OneShotSlots.clear();
			if (m_TransientPool)
				vkDestroyCommandPool(m_Device, m_TransientPool, nullptr);
			for (const auto& threadPool : m_ThreadPools)
				if (threadPool.second)
					vkDestroyCommandPool(m_Device, threadPool.second, nullptr);
			m_ThreadPools.clear();
			if (m_CommandPool)
				vkDestroyCommandPool(m_Device, m_CommandPool, nullptr);
			vkDestroyDevice(m_Device, nullptr);
		}
		if (m_Instance)
		{
			if (m_DebugMessenger)
				vkDestroyDebugUtilsMessengerEXT(m_Instance, m_DebugMessenger, nullptr);
			vkDestroyInstance(m_Instance, nullptr);
			m_Instance = VK_NULL_HANDLE;
		}
	}

	bool VulkanDevice::Initialize(const DeviceDesc& desc, std::string* error)
	{
		if (volkInitialize() != VK_SUCCESS)
		{
			if (error) *error = "volkInitialize failed: no Vulkan driver (vulkan-1.dll)";
			return false;
		}

		VkApplicationInfo app{};
		app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
		app.pApplicationName = "WorldEngine";
		app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
		app.pEngineName = "WorldEngine";
		app.engineVersion = VK_MAKE_VERSION(1, 0, 0);
		app.apiVersion = VK_API_VERSION_1_3;

		const bool enableValidation = desc.EnableValidation && HasValidationLayer();
		if (desc.EnableValidation && !enableValidation)
			WLD_CORE_WARN("[vk-validation] Validation layers unavailable (VK_LAYER_KHRONOS_validation not installed?)");
		else if (enableValidation)
			WLD_CORE_INFO("[vk-validation] Validation layers enabled (VK_LAYER_KHRONOS_validation)");
		VkInstanceCreateInfo createInfo{};
		createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
		createInfo.pApplicationInfo = &app;
		static const char* instanceExtensions[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME };
		createInfo.enabledExtensionCount = 2;
		createInfo.ppEnabledExtensionNames = instanceExtensions;
		if (enableValidation)
		{
			static const char* layer = "VK_LAYER_KHRONOS_validation";
			createInfo.enabledLayerCount = 1;
			createInfo.ppEnabledLayerNames = &layer;
		}
		const auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(
			vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
		if (!createInstance || createInstance(&createInfo, nullptr, &m_Instance) != VK_SUCCESS)
		{
			if (error) *error = "vkCreateInstance failed";
			return false;
		}
		volkLoadInstance(m_Instance);
		if (enableValidation)
		{
			VkDebugUtilsMessengerCreateInfoEXT messengerInfo {};
			messengerInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
			messengerInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
				VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
			messengerInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
				VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
			messengerInfo.pfnUserCallback = DebugCallback;
			if (vkCreateDebugUtilsMessengerEXT)
			{
				VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
				if (vkCreateDebugUtilsMessengerEXT(m_Instance, &messengerInfo, nullptr, &messenger) == VK_SUCCESS)
					m_DebugMessenger = messenger;
			}
		}

		uint32_t deviceCount = 0;
		vkEnumeratePhysicalDevices(m_Instance, &deviceCount, nullptr);
		if (deviceCount == 0)
		{
			if (error) *error = "no Vulkan physical device";
			return false;
		}
		std::vector<VkPhysicalDevice> devices(deviceCount);
		vkEnumeratePhysicalDevices(m_Instance, &deviceCount, devices.data());
		if (desc.AdapterIndex < deviceCount)
			m_PhysicalDevice = devices[desc.AdapterIndex];
		else
			m_PhysicalDevice = devices[0];

		const int graphicsFamily = GraphicsQueueFamily(m_PhysicalDevice);
		if (graphicsFamily < 0)
		{
			if (error) *error = "physical device has no graphics queue family";
			return false;
		}
		m_GraphicsFamily = static_cast<uint32_t>(graphicsFamily);

		const float priority = 1.0f;
		VkDeviceQueueCreateInfo queueInfo{};
		queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		queueInfo.queueFamilyIndex = m_GraphicsFamily;
		queueInfo.queueCount = 1;
		queueInfo.pQueuePriorities = &priority;

		VkDeviceCreateInfo deviceInfo{};
		deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
		deviceInfo.queueCreateInfoCount = 1;
		deviceInfo.pQueueCreateInfos = &queueInfo;
		VkPhysicalDeviceFeatures supportedFeatures{};
		vkGetPhysicalDeviceFeatures(m_PhysicalDevice, &supportedFeatures);
		VkPhysicalDeviceFeatures enabledFeatures{};
		if (supportedFeatures.wideLines)
			enabledFeatures.wideLines = VK_TRUE;
		if (supportedFeatures.independentBlend)
			enabledFeatures.independentBlend = VK_TRUE;
		if (supportedFeatures.samplerAnisotropy)
			enabledFeatures.samplerAnisotropy = VK_TRUE;
		if (supportedFeatures.multiDrawIndirect)
			enabledFeatures.multiDrawIndirect = VK_TRUE;
		if (supportedFeatures.drawIndirectFirstInstance)
			enabledFeatures.drawIndirectFirstInstance = VK_TRUE;
		deviceInfo.pEnabledFeatures = &enabledFeatures;
		VkPhysicalDeviceShaderDrawParametersFeatures supportedDrawParams{};
		supportedDrawParams.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES;
		VkPhysicalDeviceDescriptorIndexingFeatures supportedIndexing{};
		supportedIndexing.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
		supportedIndexing.pNext = &supportedDrawParams;
		VkPhysicalDeviceFeatures2 supportedFeatures2{};
		supportedFeatures2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		supportedFeatures2.pNext = &supportedIndexing;
		vkGetPhysicalDeviceFeatures2(m_PhysicalDevice, &supportedFeatures2);
		VkPhysicalDeviceShaderDrawParametersFeatures enabledDrawParams{};
		enabledDrawParams.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES;
		enabledDrawParams.shaderDrawParameters = supportedDrawParams.shaderDrawParameters;
		VkPhysicalDeviceDescriptorIndexingFeatures enabledIndexing{};
		enabledIndexing.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
		enabledIndexing.pNext = &enabledDrawParams;
		enabledIndexing.descriptorBindingUniformBufferUpdateAfterBind =
			supportedIndexing.descriptorBindingUniformBufferUpdateAfterBind;
		enabledIndexing.descriptorBindingSampledImageUpdateAfterBind =
			supportedIndexing.descriptorBindingSampledImageUpdateAfterBind;
		enabledIndexing.descriptorBindingStorageBufferUpdateAfterBind =
			supportedIndexing.descriptorBindingStorageBufferUpdateAfterBind;
		enabledIndexing.descriptorBindingStorageImageUpdateAfterBind =
			supportedIndexing.descriptorBindingStorageImageUpdateAfterBind;
		deviceInfo.pNext = &enabledIndexing;
		std::vector<const char*> extensions { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
		m_DeviceFaultSupported = HasDeviceExtension(m_PhysicalDevice, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
		if (m_DeviceFaultSupported)
			extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
		deviceInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
		deviceInfo.ppEnabledExtensionNames = extensions.data();
		if (vkCreateDevice(m_PhysicalDevice, &deviceInfo, nullptr, &m_Device) != VK_SUCCESS)
		{
			if (error) *error = "vkCreateDevice failed";
			return false;
		}
		volkLoadDevice(m_Device);
		vkGetDeviceQueue(m_Device, m_GraphicsFamily, 0, &m_GraphicsQueue);

		VkCommandPoolCreateInfo poolInfo{};
		poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
		poolInfo.queueFamilyIndex = m_GraphicsFamily;
		poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		vkCreateCommandPool(m_Device, &poolInfo, nullptr, &m_CommandPool);

		VkPhysicalDeviceProperties properties{};
		vkGetPhysicalDeviceProperties(m_PhysicalDevice, &properties);
		VkPhysicalDeviceFeatures features{};
		vkGetPhysicalDeviceFeatures(m_PhysicalDevice, &features);
		VkPhysicalDeviceVulkan12Features v12{};
		v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
		VkPhysicalDeviceFeatures2 features2{};
		features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		features2.pNext = &v12;
		vkGetPhysicalDeviceFeatures2(m_PhysicalDevice, &features2);

		m_Capabilities.BackendName = "Vulkan";
		m_Capabilities.RendererName = properties.deviceName;
		m_Capabilities.ApiMajor = VK_API_VERSION_MAJOR(properties.apiVersion);
		m_Capabilities.ApiMinor = VK_API_VERSION_MINOR(properties.apiVersion);
		m_Capabilities.Compute = true;
		m_Capabilities.DrawIndirect = true;
		m_Capabilities.ParallelRecording = true;
		m_Capabilities.MaxFramesInFlight = 2;
		m_Capabilities.MultiDrawIndirect = (enabledFeatures.multiDrawIndirect == VK_TRUE);
		m_Capabilities.PushConstants = true;
		m_Capabilities.TimelineSemaphores = v12.timelineSemaphore == VK_TRUE;
		m_Capabilities.AnisotropicFiltering = features.samplerAnisotropy == VK_TRUE;
		m_Capabilities.MaxSamplerAnisotropy = m_Capabilities.AnisotropicFiltering
			? properties.limits.maxSamplerAnisotropy : 1.0f;
		m_Capabilities.DepthBiasClamp = features.depthBiasClamp == VK_TRUE;
		m_Capabilities.TimestampQueries = properties.limits.timestampComputeAndGraphics == VK_TRUE;
		m_TimestampPeriodNs = properties.limits.timestampPeriod > 0.0f
			? static_cast<double>(properties.limits.timestampPeriod) : 1.0;
		m_Capabilities.DescriptorIndexing = v12.descriptorIndexing == VK_TRUE;
		m_Capabilities.BindlessTextures = v12.descriptorIndexing == VK_TRUE;
		m_Capabilities.TextureCompressionBC = features.textureCompressionBC == VK_TRUE;
		m_Capabilities.MaxColorAttachments = properties.limits.maxColorAttachments;
		const auto foldSampleCounts = [](VkSampleCountFlags samples)
		{
			for (uint32_t candidate : { 8u, 4u, 2u })
				if (samples & candidate)
					return candidate;
			return 1u;
		};
		m_Capabilities.MaxSampleCount = foldSampleCounts(properties.limits.framebufferColorSampleCounts);
		m_Capabilities.MaxIntegerSampleCount =
			foldSampleCounts(properties.limits.framebufferColorSampleCounts);
		m_Capabilities.MaxTextureSize = properties.limits.maxImageDimension2D;
		m_Capabilities.MaxImageArrayLayers = properties.limits.maxImageArrayLayers;
		m_Capabilities.MaxUniformBufferSize = properties.limits.maxUniformBufferRange;
		m_Capabilities.MaxStorageBufferSize = properties.limits.maxStorageBufferRange;
		m_Capabilities.MaxPushConstantSize = properties.limits.maxPushConstantsSize;

		m_Limits.MinUniformBufferOffsetAlignment = properties.limits.minUniformBufferOffsetAlignment;
		m_Limits.NonCoherentAtomSize = properties.limits.nonCoherentAtomSize;
		m_Limits.TimestampPeriod = properties.limits.timestampPeriod;
		if (Log::GetCoreLogger())
			WLD_CORE_INFO("Vulkan device created: {0} ({1}.{2})", properties.deviceName,
				m_Capabilities.ApiMajor, m_Capabilities.ApiMinor);
		if (Log::GetCoreLogger())
			WLD_CORE_INFO("[RHI-VK] VK_EXT_device_fault {0}",
				m_DeviceFaultSupported ? "enabled (fault address and vendor data captured on device lost)"
					: "unavailable (device lost only indicates 'GPU work stopped')");

		m_UploadRing = std::make_unique<VulkanUploadRing>(*this);
		return true;
	}

	void VulkanDevice::WaitIdle()
	{
		if (m_DeviceLost)
		{
			if (std::getenv("WLD_VK_PRESENT_TRACE"))
				WLD_CORE_WARN("[RHI-VK] WaitIdle skipped: device is lost");
			return;
		}
		if (m_Device && vkDeviceWaitIdle(m_Device) == VK_ERROR_DEVICE_LOST)
			NotifyDeviceLost("vkDeviceWaitIdle");
	}

	void VulkanDevice::NotifyDeviceLost(const char* source, bool simulated)
	{
		if (m_DeviceLost)
			return;
		m_DeviceLost = true;
		m_SimulatedLoss = simulated;
		WLD_CORE_ERROR("[RHI-VK] device lost in {0}; GPU work stopped", source ? source : "unknown");
		// The simulated device was drained before injection. It is still
		// valid, so release its children normally and do not query a fault.
		if (!simulated) LogDeviceFault(source ? source : "device-lost");
	}

	namespace
	{
		VkResult SafeDeviceFaultInfo(PFN_vkGetDeviceFaultInfoEXT query, VkDevice device,
			VkDeviceFaultCountsEXT* counts, VkDeviceFaultInfoEXT* info, bool* crashed)
		{
			*crashed = false;
			__try
			{
				return query(device, counts, info);
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
				*crashed = true;
				return VK_ERROR_UNKNOWN;
			}
		}
	}

	void VulkanDevice::LogDeviceFault(const char* where)
	{
		if (!m_Device || !m_DeviceFaultSupported || !vkGetDeviceFaultInfoEXT)
		{
			WLD_CORE_ERROR("[RHI-VK] Device fault at '{0}': VK_EXT_device_fault unavailable, no details available",
				where ? where : "?");
			return;
		}
		VkDeviceFaultCountsEXT counts{};
		counts.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT;
		VkDeviceFaultInfoEXT info{};
		info.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT;
		bool countsCrashed = false;
		if (SafeDeviceFaultInfo(vkGetDeviceFaultInfoEXT, m_Device, &counts, &info, &countsCrashed) != VK_SUCCESS)
		{
			WLD_CORE_ERROR("[RHI-VK] Device fault at '{0}': vkGetDeviceFaultInfoEXT failed {1}",
				where ? where : "?", countsCrashed ? "(driver access conflict, details unavailable)" : "");
			return;
		}
		std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
		std::vector<VkDeviceFaultVendorInfoEXT> vendors(counts.vendorInfoCount);
		std::vector<uint8_t> vendorBinary(counts.vendorBinarySize);
		info.pAddressInfos = addresses.empty() ? nullptr : addresses.data();
		info.pVendorInfos = vendors.empty() ? nullptr : vendors.data();
		info.pVendorBinaryData = vendorBinary.empty() ? nullptr : vendorBinary.data();
		bool detailsCrashed = false;
		SafeDeviceFaultInfo(vkGetDeviceFaultInfoEXT, m_Device, &counts, &info, &detailsCrashed);
		WLD_CORE_ERROR("[RHI-VK] device fault details: where='{0}' desc='{1}' addressInfos={2} vendorInfos={3} vendorBinary={4}B",
			where ? where : "?", info.description, counts.addressInfoCount, counts.vendorInfoCount,
			static_cast<uint32_t>(vendorBinary.size()));
		for (size_t i = 0; i < addresses.size(); ++i)
			WLD_CORE_ERROR("[RHI-VK]   fault address[{0}]: type={1} address=0x{2:x} precision=0x{3:x}",
				i, static_cast<int>(addresses[i].addressType),
				static_cast<uint64_t>(addresses[i].reportedAddress),
				static_cast<uint64_t>(addresses[i].addressPrecision));
		for (size_t i = 0; i < vendors.size(); ++i)
			WLD_CORE_ERROR("[RHI-VK]   vendor fault[{0}]: '{1}' code={2} data=0x{3:x}",
				i, vendors[i].description, vendors[i].vendorFaultCode,
				static_cast<uint64_t>(vendors[i].vendorFaultData));
		if (!vendorBinary.empty())
		{
			const std::filesystem::path path =
				std::filesystem::path(WLD_OUTPUT_DIR) / "device-fault-vendor.bin";
			std::ofstream file(path, std::ios::binary | std::ios::trunc);
			if (file)
			{
				file.write(reinterpret_cast<const char*>(vendorBinary.data()),
					static_cast<std::streamsize>(vendorBinary.size()));
				WLD_CORE_ERROR("[RHI-VK]   vendor binary dumped to {0}", path.string());
			}
		}
	}

	bool VulkanDevice::SubmitOneShot(const std::function<void(VkCommandBuffer)>& record, bool wait,
		VkSemaphore waitSemaphore, VkSemaphore signalSemaphore, const char* label)
	{
		if (!m_Device || !record || m_DeviceLost)
			return false;
		std::lock_guard<std::mutex> lock(m_OneShotMutex);
		const auto check = [&](VkResult result, const char* source) {
			if (result == VK_SUCCESS) return true;
			if (result == VK_ERROR_DEVICE_LOST) NotifyDeviceLost(source);
			else WLD_CORE_ERROR("[RHI-VK] {0} failed ({1})", source, static_cast<int>(result));
			return false;
		};

		if (m_OneShotSlots.empty())
		{
			VkCommandPoolCreateInfo poolInfo{};
			poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
			poolInfo.queueFamilyIndex = m_GraphicsFamily;
			poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
			if (!check(vkCreateCommandPool(m_Device, &poolInfo, nullptr, &m_TransientPool), "one-shot pool creation"))
				return false;

			m_OneShotSlots.resize(4);
			std::vector<VkCommandBuffer> buffers(m_OneShotSlots.size(), VK_NULL_HANDLE);
			VkCommandBufferAllocateInfo allocInfo{};
			allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			allocInfo.commandPool = m_TransientPool;
			allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			allocInfo.commandBufferCount = static_cast<uint32_t>(buffers.size());
			if (!check(vkAllocateCommandBuffers(m_Device, &allocInfo, buffers.data()), "one-shot allocation"))
			{
				m_OneShotSlots.clear();
				vkDestroyCommandPool(m_Device, m_TransientPool, nullptr);
				m_TransientPool = VK_NULL_HANDLE;
				return false;
			}
			for (size_t i = 0; i < m_OneShotSlots.size(); i++)
				m_OneShotSlots[i].CommandBuffer = buffers[i];
		}

		OneShotSlot* slot = nullptr;
		const size_t count = m_OneShotSlots.size();
		for (size_t i = 0; i < count; i++)
		{
			OneShotSlot& candidate = m_OneShotSlots[(m_NextOneShot + i) % count];
			const auto status = candidate.Fence ? vkGetFenceStatus(m_Device, candidate.Fence) : VK_SUCCESS;
			if (status == VK_NOT_READY) continue;
			if (!check(status, "one-shot fence status")) return false;
			slot = &candidate;
			m_NextOneShot = (m_NextOneShot + i + 1) % count;
			break;
		}
		if (!slot)
		{
			slot = &m_OneShotSlots[m_NextOneShot];
			if (!check(vkWaitForFences(m_Device, 1, &slot->Fence, VK_TRUE, UINT64_MAX), "one-shot slot wait"))
				return false;
			m_NextOneShot = (m_NextOneShot + 1) % count;
		}

		// Keep the previous fence signalled if recording fails. A null
		// fence denotes a slot to which no submission is outstanding.
		if (!check(vkResetCommandBuffer(slot->CommandBuffer, 0), "one-shot reset")) return false;
		VkCommandBufferBeginInfo beginInfo{};
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		if (!check(vkBeginCommandBuffer(slot->CommandBuffer, &beginInfo), "one-shot begin"))
			return false;
		record(slot->CommandBuffer);
		if (!check(vkEndCommandBuffer(slot->CommandBuffer), "one-shot end"))
			return false;

		VkSubmitInfo submitInfo{};
		submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submitInfo.commandBufferCount = 1;
		submitInfo.pCommandBuffers = &slot->CommandBuffer;
		const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		if (waitSemaphore != VK_NULL_HANDLE)
		{
			submitInfo.waitSemaphoreCount = 1;
			submitInfo.pWaitSemaphores = &waitSemaphore;
			submitInfo.pWaitDstStageMask = &waitStage;
		}
		if (signalSemaphore != VK_NULL_HANDLE)
		{
			submitInfo.signalSemaphoreCount = 1;
			submitInfo.pSignalSemaphores = &signalSemaphore;
		}
		if (!slot->Fence)
		{
			VkFenceCreateInfo info {};
			info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
			if (!check(vkCreateFence(m_Device, &info, nullptr, &slot->Fence), "one-shot fence creation"))
			{
				slot->Fence = VK_NULL_HANDLE;
				return false;
			}
		}
		else if (!check(vkResetFences(m_Device, 1, &slot->Fence), "one-shot fence reset"))
			return false;
		const VkResult submitResult = vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, slot->Fence);
		if (submitResult != VK_SUCCESS)
		{
			if (submitResult == VK_ERROR_DEVICE_LOST && !m_DeviceLost)
			{
				std::string source = "one-shot submit '";
				source += label ? label : "unlabelled";
				source += "'";
				NotifyDeviceLost(source.c_str());
			}
			else if (!m_DeviceLost)
			{
				// The driver did not take ownership of this fence. Leaving it
				// unsignalled would deadlock the next wrap of the slot ring.
				vkDestroyFence(m_Device, slot->Fence, nullptr);
				slot->Fence = VK_NULL_HANDLE;
				WLD_CORE_ERROR("[RHI-VK] SubmitOneShot vkQueueSubmit failed result={0}", static_cast<int>(submitResult));
			}
			return false;
		}

		return !wait || check(vkWaitForFences(m_Device, 1, &slot->Fence, VK_TRUE, UINT64_MAX), "one-shot completion");
	}

#define NOT_IMPLEMENTED() do { if (Log::GetCoreLogger()) WLD_CORE_WARN("[RHI-VK] {0} not implemented yet", __func__); } while (0)

	Handle<CommandQueue> VulkanDevice::CreateQueue(const std::string&) { return CreateRef<VulkanCommandQueue>(*this); }

	VkCommandPool VulkanDevice::GetThreadCommandPool()
	{
		const std::thread::id threadId = std::this_thread::get_id();
		std::lock_guard<std::mutex> lock(m_PoolMutex);
		if (const auto found = m_ThreadPools.find(threadId); found != m_ThreadPools.end())
			return found->second;

		VkCommandPoolCreateInfo poolInfo {};
		poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
		poolInfo.queueFamilyIndex = m_GraphicsFamily;
		poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		VkCommandPool pool = VK_NULL_HANDLE;
		if (vkCreateCommandPool(m_Device, &poolInfo, nullptr, &pool) != VK_SUCCESS)
			return m_CommandPool;
		m_ThreadPools.emplace(threadId, pool);
		return pool;
	}
	Handle<CommandBuffer> VulkanDevice::CreateCommandBuffer(const std::string& name)
	{
		return CreateRef<VulkanCommandBuffer>(*this, name);
	}
	Handle<Swapchain> VulkanDevice::CreateSwapchain(const SwapchainDesc& desc) { return CreateRef<VulkanSwapchain>(*this, desc); }
	Handle<RenderPass> VulkanDevice::CreateRenderPass(const RenderPassDesc& desc) { return CreateRef<VulkanRenderPass>(*this, desc); }
	Handle<Framebuffer> VulkanDevice::CreateFramebuffer(const FramebufferDesc& desc) { return CreateRef<VulkanFramebuffer>(*this, desc); }
	Handle<Pipeline> VulkanDevice::CreatePipeline(const PipelineDesc& desc) { return CreateRef<VulkanPipeline>(*this, desc); }
	Handle<Shader> VulkanDevice::CreateShader(const ShaderDesc& desc) { return CreateRef<VulkanShader>(*this, desc); }
	Handle<Buffer> VulkanDevice::CreateBuffer(const BufferDesc& desc) { return CreateRef<VulkanBuffer>(*this, desc); }
	Handle<Texture> VulkanDevice::CreateTexture(const TextureDesc& desc) { return CreateRef<VulkanTexture>(*this, desc); }
	Handle<Sampler> VulkanDevice::CreateSampler(const SamplerDesc& desc) { return CreateRef<VulkanSampler>(*this, desc); }
	Handle<DescriptorSetLayout> VulkanDevice::CreateDescriptorSetLayout(const DescriptorSetLayoutDesc& desc) { return CreateRef<VulkanDescriptorSetLayout>(*this, desc); }
	Handle<DescriptorSet> VulkanDevice::CreateDescriptorSet(const Handle<DescriptorSetLayout>& layout)
	{
		return CreateRef<VulkanDescriptorSet>(*this, std::static_pointer_cast<VulkanDescriptorSetLayout>(layout));
	}
	Handle<Fence> VulkanDevice::CreateFence(bool signaled) { return CreateRef<VulkanFence>(*this, signaled); }
	Handle<Semaphore> VulkanDevice::CreateSemaphore(const SemaphoreCreateDesc& desc) { return CreateRef<VulkanSemaphore>(*this, desc); }
	Handle<QueryPool> VulkanDevice::CreateQueryPool(QueryType type, uint32_t count) { return CreateRef<VulkanQueryPool>(*this, type, count); }

	Handle<VulkanDevice> VulkanDevice::Create(const DeviceDesc& desc, std::string* error)
	{
		if (error) error->clear();
		try
		{
			return CreateRef<VulkanDevice>(desc);
		}
		catch (const std::exception& exception)
		{
			if (error) *error = exception.what();
			return nullptr;
		}
	}
}
