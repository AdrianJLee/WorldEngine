# src/Systems/ - Adding Your First System

This folder holds project C++ logic (Pure-ECS systems). Luau logic belongs in
`assets/scripts/systems/*.luau`, not here.

## Five steps

1. Write a system (`src/Systems/MySystem.h`):

```cpp
#pragma once

#include "World/Core/Timestep.h"
#include "World/Scene/Components.h"
#include "World/Scene/ISystem.h"
#include "World/Scene/Query.h"
#include "World/Scene/Scene.h"
#include "World/Scene/TransformSystem.h"

#include <string_view>

namespace World::Game
{
	class MySystem : public ISystem
	{
	public:
		std::string_view Name() const override { return "MySystem"; }
		Gameplay::SystemPhase Phase() const override { return Gameplay::SystemPhase::Update; }
		bool ParallelSafe() const override { return false; }

		void Update(Scene& scene, Timestep dt) override
		{
			const float delta = dt.GetSeconds();
			scene.Query<TransformComponent, const VelocityComponent>()
				.Each([delta](TransformComponent& transform, const VelocityComponent& velocity) {
					transform.Location += velocity.Linear * delta;
					TransformSystem::Recalculate(transform);
				});
		}
	};
}
```

2. In `src/GameProject.cpp`, include `"Systems/MySystem.h"` and register it in
   `AttachProjectSystems`:

```cpp
void AttachProjectSystems(Scene& scene) { scene.RegisterSystem<MySystem>(); }
```

3. Remove it in `DetachProjectSystems` (the name must match `Name()` exactly):

```cpp
void DetachProjectSystems(Scene& scene) { scene.UnregisterSystem<MySystem>(); }
```

4. Build from the project root: `build.cmd`
5. In the editor, use File > Reload C++ Modules, then Play. The system attaches at runtime start
   and detaches when runtime stops.

For a complete runnable example (two systems with line-by-line comments), see
`templates/project-example/src/Systems/ExampleSystems.h`. The engine-side reference implementation
is `Engine/src/World/Scene/MovementSystem.{h,cpp}`.
