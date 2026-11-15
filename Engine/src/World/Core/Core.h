#pragma once

#include <memory>
#include <filesystem>
#include "World/Core/Export.h"

#ifdef WLD_DEBUG
#if defined(WLD_PLATFORM_WINDOWS)
#define WLD_DEBUGBREAK() __debugbreak()
#elif defined(WLD_PLATFORM_LINUX)
#include <signal.h>
#define WLD_DEBUGBREAK() raise(SIGTRAP)
#else
#error "Platform doesn't support debugbreak yet!"
#endif
#define WLD_ENABLE_ASSERTS
#else
#define WLD_DEBUGBREAK()
#endif

#define WLD_EXPAND_MACRO(x) x
#define WLD_STRINGIFY_MACRO(x) #x


#ifdef WLD_ENABLE_ASSERTS
#define WLD_INTERNAL_ASSERT_IMPL(type, check, ...) \
	{ if (!(check)) { WLD##type##ERROR(__VA_ARGS__); WLD_DEBUGBREAK(); } }

#define WLD_ASSERT(...) WLD_EXPAND_MACRO( WLD_INTERNAL_ASSERT_IMPL(_, __VA_ARGS__) )
#define WLD_CORE_ASSERT(...) WLD_EXPAND_MACRO( WLD_INTERNAL_ASSERT_IMPL(_CORE_, __VA_ARGS__) )
#else
#define WLD_ASSERT(...)
#define WLD_CORE_ASSERT(...)
#endif // WLD_ENABLE_ASSERTS


#define BIT(x) (1 << x)

#define WLD_BIND_EVENT_FN(fn) [this] ( auto&&... args ) -> decltype(auto) { return this->fn( std::forward<decltype(args)>(args)... ); }

namespace World
{
	// ---------------------------------------------------------------------------
	//
	//
	//
	// ---------------------------------------------------------------------------
	template<typename T>
	using Ref = std::shared_ptr<T>;

	template<typename T, typename... Args>
	constexpr Ref<T> CreateRef(Args&&... args)
	{
		return std::make_shared<T>(std::forward<Args>(args)...);
	}
}
