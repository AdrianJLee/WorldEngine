#pragma once

//

#if defined(_M_X64) || defined(__x86_64__)
#	define WLD_SIMD_X86_64 1
#else
#	define WLD_SIMD_X86_64 0
#endif

#if WLD_SIMD_X86_64
#	define WLD_SIMD_SSE2 1
#	define WLD_SIMD_LANES 4
#	include <immintrin.h>
#else
#	define WLD_SIMD_SSE2 0
#	define WLD_SIMD_LANES 1
#endif

namespace World::Math::Simd
{
	inline const char* BackendName()
	{
#if WLD_SIMD_SSE2
		return "sse2";
#else
		return "scalar";
#endif
	}
}
