#pragma once

#if defined(WLD_PLATFORM_WINDOWS)
	#if defined(WLD_BUILD_DLL)
		#define WLD_API __declspec(dllexport)
	#else
		#define WLD_API __declspec(dllimport)
	#endif
#else
	#if defined(WLD_BUILD_DLL)
		#define WLD_API __attribute__((visibility("default")))
	#else
		#define WLD_API
	#endif
#endif
