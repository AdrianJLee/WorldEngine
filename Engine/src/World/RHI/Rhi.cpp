#include "wldpch.h"
#include "World/RHI/Rhi.h"

#include "World/RHI/OpenGL/OpenGLDevice.h"
#include "World/RHI/OpenGL/OpenGLTexture.h"
#include "World/RHI/RhiTextureUpload.h"
#include "World/RHI/Vulkan/VulkanDevice.h"
#include "World/RHI/Vulkan/VulkanResources.h"

#include "World/Core/Log.h"

namespace World::Rhi
{
	bool TryUpdateRgba8Rows(Texture& texture, const void* rows, uint64_t bytes,
		uint32_t firstRow, uint32_t rowCount)
	{
		const auto& desc = texture.GetDesc();
		const auto size = desc.Extent;
		if (!rows || !rowCount || !size.Width || size.Width > INT32_MAX || size.Height > INT32_MAX ||
			firstRow >= size.Height || rowCount > size.Height - firstRow ||
			bytes != uint64_t(size.Width) * 4 * rowCount ||
			desc.Type != TextureType::Texture2D || desc.Format != Format::R8G8B8A8_UNORM ||
			desc.Samples != SampleCount::Count1 || desc.MipLevels != 1 || desc.ArrayLayers != 1 ||
			size.Depth != 1 || !(desc.Usage & TextureUsageSampled))
			return false;
		if (auto* gl = dynamic_cast<OpenGL::OpenGLTexture*>(&texture))
			return gl->UpdateRgba8Rows(rows, firstRow, rowCount);
		if (auto* vk = dynamic_cast<Vulkan::VulkanTexture*>(&texture))
			return vk->UpdateRgba8Rows(rows, bytes, firstRow, rowCount);
		return false;
	}

	Backend ResolveBackend(Backend requested, std::string* chosenName)
	{
		switch (requested)
		{
			case Backend::Vulkan:
				if (chosenName) *chosenName = "vulkan";
				return Backend::Vulkan;
			case Backend::Auto:
			case Backend::OpenGL:
			default:
				if (chosenName) *chosenName = "opengl";
				return Backend::OpenGL;
		}
	}

	Handle<Device> CreateDevice(Backend backend, const DeviceDesc& desc, std::string* error)
	{
		if (error)
			error->clear();
		if (backend == Backend::Vulkan)
			return Vulkan::VulkanDevice::Create(desc, error);
		const Backend chosen = ResolveBackend(backend, nullptr);
		if (chosen == Backend::OpenGL)
		{
			try
			{
				return CreateRef<OpenGL::OpenGLDevice>(desc);
			}
			catch (const std::exception& exception)
			{
				if (error) *error = exception.what();
				return nullptr;
			}
		}

		if (error) *error = "No RHI backend available for the requested API";
		return nullptr;
	}
}
