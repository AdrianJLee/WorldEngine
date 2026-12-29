#pragma once
#include "World.h"

#include <map>
#include <string>
#include <vector>

namespace World
{
	// ============================================================================
	//
	//
	//
	// ============================================================================

	enum class ExampleMode : int32_t
	{
		None = 0,
		Patrol = 1,
		Chase = 2,
	};
	WE_ENUM_SCHEMA(Game, ExampleMode, Int32)
		WE_ENUM_VALUE(None);
		WE_ENUM_VALUE(Patrol);
		WE_ENUM_VALUE(Chase);
	WE_ENUM_END

	struct ExampleStats
	{
		float Health = 5.0f;
		int32_t Count = 1;

		WE_SCHEMA_BODY(Game, ExampleStats, Struct)
			WE_FIELD(Health, Float, Range(0.0f, 9999.0f),
				Doc("Nested struct sample field: hit points of one entry (declared default 5)."));
			WE_FIELD(Count, Int32,
				Doc("Nested struct sample field: how many units this entry stands for (declared default 1)."));
		WE_SCHEMA_END
	};

	struct ExampleFeatureComponent
	{
		AssetRef Icon;
		float Health = 100.0f;
		float Speed = 1.0f;
		ExampleMode Mode = ExampleMode::Patrol;
		ExampleStats Stats {};
		InlineString<20> Label = "WorldEngine Example";
		bool Enabled = true;

		WE_SCHEMA_BODY(Game, ExampleFeatureComponent, Component)
			WE_SCHEMA_META(Category("Examples"),
				Doc("Compact game component with a texture reference, bounded label, enum and nested statistics."))
			WE_FIELD(Health, Float, Default(100.0f), Range(0.0f, 1000.0f), Unit("hp"), Step(1.0f),
				Doc("Scalar sample: declared default 100; the inspector edits it with a 0..1000 range slider and shows the 'hp' unit."));
			WE_FIELD(Speed, Float, Default(1.0f), Range(0.0f, 100.0f), Unit("m/s"), Step(0.1f),
				Doc("Scalar sample: declared default 1; Step(0.1) sets the drag/keyboard increment."));
			WE_FIELD(Enabled, Bool, Default(true),
				Doc("Bool sample: a checkbox row; the declared default is true."));
			WE_FIELD(Label, Text,
				Doc("Text sample: free text row backed by an inline, heap-free POD string (InlineString<N>); without Default(...) it starts unset and the member initializer stays in effect. Use String instead for unbounded user input."));
			WE_FIELD(Mode, Enum, Of(ExampleMode),
				Doc("Enum sample: WE_ENUM_SCHEMA(Game, ExampleMode, Int32) turns this into a dropdown; the scene stores the integer value."));
			WE_FIELD(Icon, Asset, Of("Texture2D"),
				Doc("Choose a texture from the catalog. AssetRef keeps its logical path and stable asset identity."));
			WE_FIELD(Stats, Object, Of(ExampleStats),
				Doc("Nested struct sample: expandable child rows defined once by Game::ExampleStats (Health/Count with declared defaults)."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ExampleFeatureComponent) <= 64 && std::is_trivially_copyable_v<ExampleFeatureComponent>);

	struct ExamplePlacementComponent
	{
		glm::vec3 SpawnPoint { 0.0f, 1.0f, 0.0f };
		glm::ivec3 GridCell { 0, 0, 0 };

		WE_SCHEMA_BODY(Game, ExamplePlacementComponent, Component)
			WE_SCHEMA_META(Category("Examples"), Doc("Spawn and grid coordinates."))
			WE_FIELD(SpawnPoint, Vec3,
				Doc("Editable vec3 sample: three numeric components edited together."));
			WE_FIELD(GridCell, IVec3,
				Doc("Read-only summary sample (IVec3): the inspector shows a non-editable summary row and the value never enters the scene file."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ExamplePlacementComponent) <= 64 && std::is_trivially_copyable_v<ExamplePlacementComponent>);

	struct ExamplePreviewComponent
	{
		glm::mat4 PreviewMatrix = glm::mat4(1.0f);

		WE_SCHEMA_BODY(Game, ExamplePreviewComponent, Component)
			WE_SCHEMA_META(Category("Examples"), Doc("A read-only preview transform."))
			WE_FIELD(PreviewMatrix, Mat4,
				Doc("Read-only summary sample (Mat4): same rule as GridCell — keep matrices as runtime state, not scene data."));
		WE_SCHEMA_END
	};
	static_assert(sizeof(ExamplePreviewComponent) <= 64 && std::is_trivially_copyable_v<ExamplePreviewComponent>);

	// Dynamic collections belong to authoring data outside the ECS component pool.
	struct ExampleCollections
	{
		std::vector<float> Scores { 1.5f, 2.5f, 3.5f };
		std::vector<glm::vec3> Path { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 1.0f } };
		std::vector<ExampleStats> Squad { { 5.0f, 2 }, { 7.0f, 3 } };
		std::vector<ExampleMode> Modes { ExampleMode::Patrol, ExampleMode::Chase };
		std::map<std::string, float> Costs { { "gold", 3.0f }, { "wood", 5.0f } };
		std::map<std::string, ExampleStats> Units { { "boss", { 9.0f, 4 } } };

		WE_SCHEMA_BODY(Game, ExampleCollections, Struct)
			WE_FIELD(Scores, Array, Of(Float),
				Range(0.0f, 100.0f), Unit("pts"), Step(1.0f),
				Doc("Array<Float> sample: one row per element (row label = index), '-' removes and '+' appends."));
			WE_FIELD(Path, Array, Of(Vec3),
				Doc("Array<Vec3> sample: waypoints; each element is an editable vector row."));
			WE_FIELD(Squad, Array, Of(ExampleStats),
				Doc("Array<Struct> sample: elements are Game::ExampleStats, so each row expands into the struct's own child fields."));
			WE_FIELD(Modes, Array, Of(ExampleMode),
				Doc("Array<Enum> sample: every element is an ExampleMode dropdown; the scene stores integers."));
			WE_FIELD(Costs, Map, Of(Float),
				Range(0.0f, 500.0f), Unit("coins"),
				Doc("Map<Float> sample: one row per key (key = string, value = number); '+' asks for a new key name first."));
			WE_FIELD(Units, Map, Of(ExampleStats),
				Doc("Map<Struct> sample: string key -> Game::ExampleStats; expand an entry to edit the nested fields."));
		WE_SCHEMA_END
	};
}
