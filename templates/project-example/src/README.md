# src/ - Example Project C++ Guide

`<ProjectRoot>/src/**` contains this game's own C++ and travels with the project. Engine C++ stays
in the engine repository under `Engine/**`; its headers come from the engine build output.

## Layout

| Path | Purpose |
| --- | --- |
| `Components/*.h` | Plain-data components declared with `WE_SCHEMA_BODY(Game, <Type>, Component)`. The build-time schema scan reads only this directory. |
| `Systems/*.h` | C++ systems derived from `World::ISystem`. |
| `GameProject.cpp` | Project system attach/detach entry point. |
| `Generated/` | Build output (`Game.manifest` and registration code); do not edit. |

## Components

Components describe entity data; keep logic out of them. See
`src/Components/ExampleFeatureComponent.h` and `SampleDataComponent.h` for scalar, enum, asset,
and nested struct fields. Each ECS component is trivially copyable and fits in 64 bytes.
The placement and preview components demonstrate vector and matrix fields. The separate
`ExampleCollections` schema struct demonstrates Array and Map declarations for authoring data.

## Systems and GameProject.cpp

```cpp
void AttachProjectSystems(Scene& scene) { scene.RegisterSystem<MySystem>(); }
void DetachProjectSystems(Scene& scene) { scene.UnregisterSystem<MySystem>(); }
```

The engine calls Attach at the end of `Scene::OnRuntimeStart` and Detach at the start of
`Scene::OnRuntimeStop`. Missing `GameProject.cpp` produces an empty implementation automatically.

Luau systems live in `assets/scripts/systems/*.luau` and use `ecs:Query` + `ecs:AddSystem`. Luau
cannot define component types.

## Build and Load

- Source mode (default): the engine is referenced as a subproject.
- Fast path: set `WE_ENGINE_BUILD_DIR` to an existing engine build to skip rebuilding the engine.

```bat
build.cmd
build.cmd <EngineRoot> Release
```

Output: `<ProjectRoot>/build/x64-<Config>/bin/<Config>/Game/<Config>/Game.dll`. Use
File > Reload C++ Modules in the editor to load the new DLL.

## Template Contents

- `src/Components/ExampleFeatureComponent.h`: schema feature tour.
- `src/Components/SampleDataComponent.h`: minimal component sample.
- `src/Systems/ExampleSystems.h`: runnable movement and rotation systems.
- `src/Tools/ProjectRun.cpp`: project launcher used by the generated `*-Edit.cmd` / `*-Play.cmd`.
