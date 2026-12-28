#pragma once

#include "World/RHI/RhiTexture.h"

namespace World::Rhi
{
	// Internal fast path for initialized 2D RGBA8 textures. Source starts
	// at the first updated row, with no padding. A false result leaves the
	// texture unchanged so the caller can submit its full backing image.
	bool TryUpdateRgba8Rows(Texture& texture, const void* rows, uint64_t bytes,
		uint32_t firstRow, uint32_t rowCount);
}
