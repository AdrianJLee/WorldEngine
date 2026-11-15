#pragma once

//
//
//

#include "World/Scene/Components.h"

#include <cstddef>
#include <type_traits>

namespace World
{
	constexpr std::size_t kComponentCacheLineBytes = 64;

	template <typename T>
	struct ComponentLayoutExempt : std::false_type {};

	//
	template <>
	struct ComponentLayoutExempt<CameraViewComponent> : std::true_type {};


	template <>
	struct ComponentLayoutExempt<HierarchyChildrenComponent> : std::true_type {};

	static_assert(sizeof(WorldTransformComponent) == 64, "WorldTransformComponent must stay exactly one cache line");
	static_assert(std::is_trivially_copyable_v<WorldTransformComponent>, "WorldTransformComponent must stay trivially copyable");

	static_assert(sizeof(CameraViewComponent) <= 128, "CameraViewComponent grew past its registered exemption (112B); re-review the budget");
}
