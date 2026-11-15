#pragma once

#include <type_traits>

#include "World/Core/InlineString.h"
#include "World/Scene/Components.h"

namespace World
{
	//
	// (MakeComponentStorage<T>:is_trivially_copyable + sizeof ≤ 64)。
	//
	struct SampleDataComponent
	{
		glm::vec2 Offset { 0.0f, 0.0f };

		float Health = 100.0f;

		float Speed = 1.0f;

		int32_t Count = 3;

		float Opacity = 1.0f;

		InlineText20 DisplayName { "Sample" };

		InlineText16 Tags;

		bool Enabled = true;

		WE_SCHEMA_BODY(Game, SampleDataComponent, Component)
			WE_SCHEMA_META(Category("Project"),
				Doc("Game-module sample component used to exercise schema-driven editing; its eight fields cover bool, integer, float, vector, string and bounded-text kinds."))
			WE_FIELD(Health, Float);
			WE_FIELD(Speed, Float, Range(0.0f, 10.0f));
			WE_FIELD(Enabled, Bool);
			WE_FIELD(Offset, Vec2);
			WE_FIELD(Count, Int32);
			WE_FIELD(Opacity, Float, Range(0.0f, 1.0f));
			WE_FIELD(DisplayName, Text, ReadOnly);
			WE_FIELD(Tags, Text);
		WE_SCHEMA_END
	};
}


static_assert(sizeof(World::SampleDataComponent) == 64,
	"SampleDataComponent must stay exactly one 64B cache line (see docs/dev/performance-and-data-layout.md §4.4)");
static_assert(std::is_trivially_copyable_v<World::SampleDataComponent>,
	"SampleDataComponent must stay trivially copyable: bounded text uses InlineString, never std::string");