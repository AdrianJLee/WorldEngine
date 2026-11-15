# Test Fixture: Game Module Schema (Sample Data)

A minimal Game module used by `World.ScriptWorkflow` / `Game.SchemaDrift`:

```
src/Components/SampleDataComponent.h       schema sample (WE_SCHEMA_BODY)
src/Generated/Game.manifest               generated manifest (schema-compiler output)
src/Generated/Game/GameSchemaRegistration.*  generated registration (schema-compiler output)
```

## Why the Game Module Is Duplicated as a Fixture

The repository `Game/src` module is only a module skeleton (`GameAPI` / `GameLayer`). Example C++
gameplay lives in `templates/project-example/src/**` and is built into the project's own
`Game.dll`. This fixture mirrors the example component (`Game::SampleDataComponent`) so
`World.ScriptWorkflow` can compare its generated stubs
(`tests/fixtures/content/scripts/intermediate/WorldEngineAPI.luau`). The output is byte-stable and
never modifies the real `Game/src` module.

## Regenerating the Fixture

Run the schema compiler after changing `WE_SCHEMA_*` declarations:

```powershell
& .\build\x64-Debug\Engine\generators\schema-compiler\Debug\schema-compiler.exe `
    --input tests/fixtures/game-module/src/Components/SampleDataComponent.h `
    --module Game `
    --reg-include "Components/SampleDataComponent.h" `
    --output tests/fixtures/game-module/src/Generated `
    --manifest tests/fixtures/game-module/src/Generated/Game.manifest
```

The `game-schema` build port uses the same rules as `Game/CMakeLists.txt`: it scans
`src/Components/*.h` and writes `src/Generated/**` with `copy_if_different`.

> PURE-ECS: `Category==Script` and `Schema::ScriptBinding` were removed. Use C++
> `World::ISystem` systems or Luau systems in `<ContentRoot>/scripts/systems/*.luau`.
> Project C++ is organized as `src/Components/` (data), `src/Systems/` (logic), and
> `src/GameProject.cpp` (attachment; optional file) per `docs/dev/project-standard.md`.
