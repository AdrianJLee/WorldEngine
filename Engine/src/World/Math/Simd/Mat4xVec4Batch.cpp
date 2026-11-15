#include "wldpch.h"
#include "World/Math/Simd/Mat4xVec4Batch.h"

#include "World/Math/Simd/SimdConfig.h"

namespace World::Math::Simd
{
	namespace
	{
		void MultiplyMat4ByVec4Batch4_Scalar(const glm::mat4& transform, const glm::vec4* vertices,
			glm::vec3* outPositions)
		{
			for (uint32_t i = 0; i < 4; ++i)
				outPositions[i] = glm::vec3(transform * vertices[i]);
		}
	}

	void MultiplyMat4ByVec4Batch4(const glm::mat4& transform, const glm::vec4* vertices,
		glm::vec3* outPositions)
	{
#if WLD_SIMD_SSE2
		const float* m = reinterpret_cast<const float*>(&transform[0][0]);
		const __m128 col0 = _mm_loadu_ps(m + 0);
		const __m128 col1 = _mm_loadu_ps(m + 4);
		const __m128 col2 = _mm_loadu_ps(m + 8);
		const __m128 col3 = _mm_loadu_ps(m + 12);

		for (uint32_t i = 0; i < 4; ++i)
		{
			const __m128 v = _mm_loadu_ps(reinterpret_cast<const float*>(&vertices[i]));
			const __m128 r = _mm_add_ps(
				_mm_add_ps(_mm_mul_ps(col0, _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 0, 0))),
					_mm_mul_ps(col1, _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1)))),
				_mm_add_ps(_mm_mul_ps(col2, _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2))),
					_mm_mul_ps(col3, _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3)))));
			alignas(16) float tmp[4];
			_mm_store_ps(tmp, r);
			outPositions[i] = glm::vec3(tmp[0], tmp[1], tmp[2]);
		}
#else
		MultiplyMat4ByVec4Batch4_Scalar(transform, vertices, outPositions);
#endif
	}
}
