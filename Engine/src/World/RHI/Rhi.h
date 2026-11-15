#pragma once

#include "World/RHI/RhiDevice.h"

namespace World::Rhi
{
	enum class Backend : uint8_t { OpenGL = 0, Vulkan, Auto };

	WLD_API Handle<Device> CreateDevice(Backend backend, const DeviceDesc& desc, std::string* error);
	WLD_API Backend ResolveBackend(Backend requested, std::string* chosenName);
}
