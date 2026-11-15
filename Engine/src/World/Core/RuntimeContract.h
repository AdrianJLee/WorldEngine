#pragma once

#include "World/Core/Export.h"

#include <cstdint>

//
//
//
namespace World

{
	namespace LayoutHash
	{
		constexpr uint64_t kOffsetBasis = 1469598103934665603ull;
		constexpr uint64_t kPrime = 1099511628211ull;

		constexpr uint64_t Mix(uint64_t hash, uint64_t value)
		{
			return (hash ^ value) * kPrime;
		}
	}
	//   (Scene::LayoutFingerprint() / WorldContext::LayoutFingerprint());
	WLD_API bool RuntimeLayoutMatches(uint64_t hostSceneSize, uint64_t hostWorldContextSize,
		uint64_t hostSceneFingerprint, uint64_t hostWorldContextFingerprint,
		uint32_t hostModuleAbiVersion);
}

#define WE_RUNTIME_LAYOUT_MATCHES() \
	::World::RuntimeLayoutMatches(sizeof(::World::Scene), sizeof(::World::WorldContext), \
		::World::Scene::LayoutFingerprint(), ::World::WorldContext::LayoutFingerprint(), \
		::World::Modules::WE_MODULE_ABI_VERSION)
