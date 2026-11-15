#pragma once

#include <cstdint>

namespace World
{
	class WorldContext;
}

namespace World::Modules
{
	constexpr uint32_t WE_MODULE_ABI_VERSION = 8;

	struct WeModule
	{
		uint32_t StructSize = sizeof(WeModule);
		uint32_t AbiVersion = WE_MODULE_ABI_VERSION;
		const char* Id = nullptr;
		const char* Name = nullptr;
		uint32_t Version = 0;
		bool (*Register)(WorldContext& context) = nullptr;
		void (*Unregister)(WorldContext& context) = nullptr;
	};
}
