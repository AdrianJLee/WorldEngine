#pragma once

#include "World/Math/Simd/SimdConfig.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>

namespace World::Math::Simd
{
	// ---------------------------------------------------------------------------
	//
	//
	//
	// ---------------------------------------------------------------------------

	inline bool AabbInFrustumScalar(const glm::vec4* planes, const glm::vec3& min, const glm::vec3& max)
	{
		for (int p = 0; p < 6; ++p)
		{
			const glm::vec4& plane = planes[p];
			const glm::vec3 positive {
				plane.x >= 0.0f ? max.x : min.x,
				plane.y >= 0.0f ? max.y : min.y,
				plane.z >= 0.0f ? max.z : min.z };
			if (glm::dot(glm::vec3(plane), positive) + plane.w < 0.0f)
				return false;
		}
		return true;
	}

	inline void AabbInFrustumBatch(const glm::vec4* planes, const glm::vec3* mins, const glm::vec3* maxs,
		std::size_t count, std::uint8_t* outVisible)
	{
		std::size_t i = 0;
#if WLD_SIMD_SSE2
		for (; i + 4 <= count; i += 4)
		{
			const __m128 mnx = _mm_set_ps(mins[i + 3].x, mins[i + 2].x, mins[i + 1].x, mins[i + 0].x);
			const __m128 mny = _mm_set_ps(mins[i + 3].y, mins[i + 2].y, mins[i + 1].y, mins[i + 0].y);
			const __m128 mnz = _mm_set_ps(mins[i + 3].z, mins[i + 2].z, mins[i + 1].z, mins[i + 0].z);
			const __m128 mxx = _mm_set_ps(maxs[i + 3].x, maxs[i + 2].x, maxs[i + 1].x, maxs[i + 0].x);
			const __m128 mxy = _mm_set_ps(maxs[i + 3].y, maxs[i + 2].y, maxs[i + 1].y, maxs[i + 0].y);
			const __m128 mxz = _mm_set_ps(maxs[i + 3].z, maxs[i + 2].z, maxs[i + 1].z, maxs[i + 0].z);

			__m128 visible = _mm_castsi128_ps(_mm_set1_epi32(-1));

			for (int p = 0; p < 6; ++p)
			{
				const glm::vec4& plane = planes[p];
				const __m128 px = (plane.x >= 0.0f) ? mxx : mnx;
				const __m128 py = (plane.y >= 0.0f) ? mxy : mny;
				const __m128 pz = (plane.z >= 0.0f) ? mxz : mnz;

				const __m128 d = _mm_add_ps(
					_mm_add_ps(_mm_mul_ps(_mm_set1_ps(plane.x), px), _mm_mul_ps(_mm_set1_ps(plane.y), py)),
					_mm_mul_ps(_mm_set1_ps(plane.z), pz));
				const __m128 dist = _mm_add_ps(d, _mm_set1_ps(plane.w));
				visible = _mm_and_ps(visible, _mm_cmpge_ps(dist, _mm_setzero_ps()));
			}

			alignas(16) float lanes[4];
			_mm_store_ps(lanes, visible);
			for (int k = 0; k < 4; ++k)
				outVisible[i + static_cast<std::size_t>(k)] = (lanes[k] != 0.0f) ? std::uint8_t { 1 } : std::uint8_t { 0 };
		}
#endif
		for (; i < count; ++i)
			outVisible[i] = AabbInFrustumScalar(planes, mins[i], maxs[i]) ? std::uint8_t { 1 } : std::uint8_t { 0 };
	}


	inline constexpr std::size_t kAabbCullTileSize = 16;

	inline std::size_t AabbCullTileCount(std::size_t count) noexcept
	{
		return (count + kAabbCullTileSize - 1) / kAabbCullTileSize;
	}

	template <typename GetAabb>
	void AabbInFrustumTile(const glm::vec4* planes, std::size_t count, std::size_t tileIndex,
		GetAabb&& getAabb, std::uint8_t* outVisible)
	{
		const std::size_t begin = tileIndex * kAabbCullTileSize;
		if (begin >= count)
			return;
		const std::size_t end = (begin + kAabbCullTileSize < count) ? begin + kAabbCullTileSize : count;
		const std::size_t tileSize = end - begin;

		glm::vec3 tileMin[kAabbCullTileSize];
		glm::vec3 tileMax[kAabbCullTileSize];
		for (std::size_t k = 0; k < tileSize; ++k)
			getAabb(begin + k, tileMin[k], tileMax[k]);

		AabbInFrustumBatch(planes, tileMin, tileMax, tileSize, outVisible + begin);
	}

	template <typename GetAabb>
	void AabbInFrustumTiled(const glm::vec4* planes, std::size_t count, GetAabb&& getAabb,
		std::uint8_t* outVisible)
	{
		const std::size_t tileCount = AabbCullTileCount(count);
		for (std::size_t tile = 0; tile < tileCount; ++tile)
			AabbInFrustumTile(planes, count, tile, getAabb, outVisible);
	}

}
