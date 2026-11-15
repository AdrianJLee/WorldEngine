# src/ - Project C++ Guide

`<ProjectRoot>/src/**` is the game's own C++ and travels with the project. Engine C++ always lives
in the engine repository under `Engine/**`; its headers come from the engine build output. Do not
copy engine sources here.

## Layout

| Path | Purpose |
| --- | --- |
| `Components/*.h` | **Plain-data components** declared with `WE_SCHEMA_BODY(Game, <Type>, Component)`. The build-time schema scan reads only this directory, registers the fields, and generates Inspector controls. This empty template has no components yet. |
| `Systems/*.h` | **Logic**: C++ systems derived from `World::ISystem` (see `Systems/README.md`). |
| `GameProject.cpp` | **Project system attach entry point** (see below). |
| `Generated/` | Build output (`Game.manifest` and registration code). Do not edit by hand. |

## Components: data only

Components describe the data an entity owns; keep logic out of them. For field declaration styles
(scalar, enum, asset, nested struct, Array, Map) and their Inspector/serialization rules, see
`templates/project-example/src/Components/ExampleFeatureComponent.h`.

## Systems and GameProject.cpp: logic and attachment

Write logic as `World::ISystem` in `Systems/*.h`. System instances exist only for one runtime
session. The project attach entry point runs once when entering and once when leaving runtime:

```cpp
// src/GameProject.cpp
void AttachProjectSystems(Scene& scene) { scene.RegisterSystem<MySystem>(); }
void DetachProjectSystems(Scene& scene) { scene.UnregisterSystem<MySystem>(); }  // must match Name()
```

The engine calls Attach at the end of `Scene::OnRuntimeStart` and Detach at the start of
`Scene::OnRuntimeStop` (editor Play/Simulate, standalone Runtime, and Game host share this path).
If `GameProject.cpp` is missing, the engine compiles an empty implementation so the build still
succeeds.

The other option is **Luau system scripts**: `assets/scripts/systems/*.luau` are auto-loaded at
scene start and register systems with `ecs:Query` + `ecs:AddSystem`. C++ systems can access internal
engine types and system APIs; Luau only sees exposed interfaces such as `ecs`, `Entity`, and `ui`.
See `docs/dev/scripting-architecture.md` for the component/system/script-layer boundaries and why
Luau cannot define components.

## Build and load

Projects ship with `CMakeLists.txt` + `build.cmd`. Both modes produce the same layout:

- **Source mode (default)**: the engine is referenced as a subproject and only World plus the
  project Game module are built.
- **Fast path**: when `WE_ENGINE_BUILD_DIR` points to an existing engine build directory, the engine
  is not rebuilt; only this project is compiled.

```bat
build.cmd                      :: Debug (default)
build.cmd <EngineRoot> Release :: explicit engine root / configuration
```

Output: `<ProjectRoot>/build/x64-<Config>/bin/<Config>/Game/<Config>/Game.dll` with
`WorldRuntime.dll` beside it. The empty template has no custom C++ types yet, so this Game.dll is
only the module skeleton. Add `WE_SCHEMA_*` declarations under `src/Components/*.h` (or systems
under `src/Systems/`) and rebuild. Then return to the editor (opened with `--project <ProjectRoot>`)
and use File > Reload C++ Modules to load the new Game.dll. The editor prefers the project-built
copy.

## Luau cannot define components

Luau system scripts provide logic only and cannot declare component types. When you need a new data
structure, add a plain-data C++ component under `src/Components/`, rebuild, and it appears in the
type picker.
