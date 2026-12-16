#pragma once
#include <cstdint>

namespace World::Vfs::Detail
{
	// Runtime-only cache invalidation. A host can replace a provider without
	// changing the asset root or any of the logical paths it resolves.
	uint64_t MountRevision() noexcept;
}
