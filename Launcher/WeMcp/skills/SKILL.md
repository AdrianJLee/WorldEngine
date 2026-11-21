---
name: worldengine-mcp
description: "Control WorldEngine (C++17 native engine) via Model Context Protocol: manage scenes, entities, components, assets, Luau scripts, and playtests with high throughput batch_execute and dynamic tool groups."
---

# WorldEngine MCP Skill

This skill explains how to effectively operate WorldEngine through its Model Context Protocol (MCP) server (`we-mcp.exe`).

## 1. Architecture & Protocol
- **Transport**: Standard IO (JSON-RPC 2.0).
- **Binary**: Native C++ executable at `build/x64-Debug/Launcher/Debug/WeMcp.exe` (accompanied by `WorldRuntime.dll`).
- **Bridge**: Connects to `Editor.exe` on the AI control port (8089) when it is listening; otherwise it spawns a hidden `--headless` editor inside a Windows Job Object.

## 2. High-Throughput Operations (`batch_execute`)
Never issue multiple back-and-forth roundtrips to create and configure an entity. Bundle them into a single `batch_execute` call:

```json
{
  "tool": "batch_execute",
  "arguments": {
    "commands": [
      { "tool": "scene.spawn_whitebox", "params": { "name": "Floor", "shape": "cube", "location": "0,-0.5,0", "scale": "20,1,20", "color": "#333333", "collider": "true" } },
      { "tool": "scene.spawn_whitebox", "params": { "name": "Obstacle", "shape": "cylinder", "location": "4,1,4", "scale": "1,2,1", "color": "#E67E22", "collider": "true" } },
      { "tool": "scene.spawn_light", "params": { "name": "Sun", "type": "directional", "location": "0,10,0", "color": "#FFFFAA", "intensity": "1.5" } },
      { "tool": "scene.spawn_sprite2d", "params": { "name": "Player2D", "texture": "assets/textures/player.png", "location": "0,1,0", "collider": "true" } }
    ],
    "fail_fast": true
  }
}
```

## 3. High-Level Scene Spawning (`scene.spawn_*`)
To streamline level creation and eliminate 3~5 granular tool roundtrips per entity, utilize the high-level spawning commands:
- **`scene.spawn_whitebox`**: Creates an instant 3D whitebox mesh entity with Transform, MeshRenderer, Material, and Jolt Collider.
  - Parameters: `name`, `shape` (`cube`|`sphere`|`cylinder`|`capsule`|`plane`), `location` (`x,y,z`), `scale` (`sx,sy,sz`), `color` (hex string), `collider` (`true`|`false`).
- **`scene.spawn_sprite2d`**: Creates an instant 2D sprite entity with Transform, SpriteComponent, and optional Box2D collider.
  - Parameters: `name`, `texture`, `location` (`x,y,z`), `scale` (`sx,sy,1`), `color` (hex), `sorting_order` (int), `collider` (`true`|`false`).
- **`scene.spawn_tilemap2d`**: Creates an instant 2D tilemap chunk entity with TilemapComponent and auto-synthesized collision.
  - Parameters: `name`, `width`, `height`, `cell_size`, `atlas`, `fill_tile`, `border_tile`.
- **`scene.spawn_light`**: Creates an instant 3D or 2D lighting/environment entity in one step:
  - `type`: `"directional"` (sun light with `direction` & `cast_shadow`), `"point"` (omnidirectional with `radius`), `"spot"` (cone with `angles` "inner,outer" & `radius`), `"area"` (emissive panel with `dimensions` "w,h" & `shape` rect/disk/tube), `"reflection_probe"` (PMREM specular with `extents` "x,y,z" & `blend_distance`), `"gi_probe"` (3D DDGI volume with `extents`, `blend_distance`, `grid` "x,y,z"), `"volumetric_fog"` (3D Froxel fog with `density`, `anisotropy`, `radius`), `"lighting_settings"` (HDR exposure, GTAO, bloom), `"point2d"`, `"global2d"`, or `"ambient"`.
  - Parameters: `name`, `type` (`point`|`directional`|`spot`|`point2d`|`global2d`), `location` (`x,y,z`), `color` (hex), `intensity`, `radius`.

## 4. Dynamic Tool Groups (`manage_tools`)
To minimize prompt tokens, tools are grouped into domains:
- `core`: session, workflow, changeset, project, manage_tools, batch_execute (always active).
- `scene`: scene.* (including spawn_*), schema.*, state.dump, stats.scene (active by default).
- `asset`: asset.*, material.*, datatable.compile (active by default).
- `playtest`: playtest.run, play.*, capture.* (active by default).
- `vfx`: particle systems and VFX tools.
- `audio`: sound events, combo pitches, audio buffer capture.
- `navmesh`: 3D navigation mesh baking, queries, raycasts.
- `ui`: WUI accessibility tree and virtual inputs.
- `profiling`: memory attribution and frame profiler stats.

Activate a domain group on demand:
```json
{
  "tool": "manage_tools",
  "arguments": { "action": "activate", "group": "vfx" }
}
```

## 5. Native MCP Resources (Zero-Turn Context)
Read capabilities directly without executing tool calls:
- `worldengine://project/info`: Engine version, project root directory, and connection status.
- `worldengine://schemas`: Catalog of registered ECS components and fields.
- `worldengine://api/stubs`: Complete `WorldEngineAPI.luau` stubs for script synthesis.
- `worldengine://tool-groups`: Catalog of active and available tool groups.

## 6. 2D/3D Scripting & Expression Guidelines
When synthesizing Luau gameplay scripts, prioritize the ergonomic high-frequency services over low-level ECS queries:
1. **Direct Entity Transforms**:
   - Positions: `entity:GetPosition()`, `entity:SetPosition(x, y, z)`, `entity:GetPosition2D()`, `entity:SetPosition2D(x, y)`, `entity:Translate(dx, dy, dz)`
   - Scales: `entity:GetScale()`, `entity:SetScale(sx, sy, sz)`
   - Rotations: `entity:GetRotationEuler()`, `entity:SetRotationEuler(pitch, yaw, roll)`, `entity:GetRotation2D()`, `entity:SetRotation2D(angleDeg)`
   - Directions: `entity:LookAt(tx, ty, tz)`, `entity:LookAt2D(tx, ty)`, `entity:GetForward()`, `entity:GetRight()`, `entity:GetUp()`, `entity:DistanceTo(other)`
2. **Universal Tween & Juice (`Tween.*`)**:
   - `Tween.Move(entity, x, y, z, duration, ease?)`, `Tween.Move2D(entity, x, y, duration, ease?)`
   - `Tween.Scale(entity, sx, sy, sz, duration, ease?)`, `Tween.PunchScale(entity, px, py, pz, duration)` (elastic impact response)
   - `Tween.RotateEuler(entity, rx, ry, rz, duration, ease?)`
   - `Tween.Color(entity, r, g, b, a, duration, ease?)`, `Tween.FlashColor(entity, r, g, b, a, duration)` (hit flashes)
   - `Tween.Ui(nodeId, prop, targetVal, duration, ease?)`, `Tween.Cancel(entity)`, `Tween.ClearAll()`
3. **2D Gameplay Suite (`Sprite`, `Physics`, `Camera`, `ecs`)**:
   - Sprite: `Sprite.SetColor(e, r, g, b, a)`, `Sprite.SetFlip(e, fx, fy?)`, `Sprite.SetSheetFrame(e, cols, rows, idx)`, `Sprite.PlayGrid(e, cols, rows, startF, endF, fps, loop?)`, `Sprite.Play(e, animPath, fps?, loop?)`, `Sprite.Stop(e)`, `Sprite.SetSortingOrder(e, order)`
   - Physics: `Physics.MoveAndSlide2D(e, vx, vy, dt)` (returns `{x, y, vx, vy, collided, onFloor, onWall, onCeiling, normalX, normalY}`)
   - Platformer: `Physics.MovePlatformer2D(e, inputX, jumpPressed, moveSpeed, jumpSpeed, gravity, dt)` (handles coyote time, jump buffers, slopes)
   - Queries: `Physics.OverlapCircleByTag(x, y, radius, tag)`
   - Camera: `Camera.SetBounds2D(minX, minY, maxX, maxY)`, `Camera.ClearBounds2D()`, `Camera.SetZoom2D(zoom)`, `Camera.Follow2D(target, smoothSpeed, dt, offX?, offY?)`
   - Prefab: `ecs.CreateCharacter2D(name, texPath, x, y, w, h)`
4. **3D Gameplay Suite (`Nav`, `Spline`, `Camera`, `Physics`, `ecs`)**:
   - Navigation: `Nav.Bake(voxelSize?, radius?, height?)`, `Nav.FindPath(sx, sy, sz, ex, ey, ez)`, `Nav.MoveTo(e, tx, ty, tz, speed, dt, stopDist?)`, `Nav.SamplePosition(x, y, z)`
   - Splines: `Spline.AddPoint(e, x, y, z)`, `Spline.ClearPoints(e)`, `Spline.SetClosed(e, closed)`, `Spline.GetLength(e)`, `Spline.SampleAtDistance(e, dist)`, `Spline.MoveAlong(e, splineE, dist, alignRot?)`
   - Camera: `Camera.WorldToScreen3D(x, y, z)`, `Camera.ScreenPointToRay(sx, sy)`, `Camera.GetMouseRay3D()`, `Camera.GetMouseHit3D(maxDist?, mask?)`, `Camera.OrbitFollow3D(target, yaw, pitch, dist, heightOff, dt, checkCollision?)`
   - Queries: `Physics.OverlapSphereByTag(x, y, z, radius, tag)`
   - Scaffolding: `ecs.CreateWhitebox(name, shape, x, y, z, sx, sy, sz, colorHex?, addCollider?)`, `ecs.CreateSpline(name, closed?, roadWidth?)`, `ecs.CreateCharacter3D(name, x, y, z, radius?, height?, colorHex?)`
5. **Impact Feel & Floating Combat Text (`Time`, `ui`)**:
   - HitStop: `Time.HitStop(durationSeconds, slowScale?)`, `Time.SetTimeScale(scale)`
   - World Text: `ui.floatingText(x, y, z, text, colorHex?, duration?, fontSize?)`, `ui.floatingText2D(x, y, text, colorHex?, duration?, fontSize?)`, `ui.trail2D(pointsTable, width, colorHex)`
6. **Input (Held vs Single-Shot Edge)**:
   - Continuous held movement/aiming: `Input.IsKeyPressed(key)`, `Input.MouseButton(btn)` / `Input.IsMouseButtonPressed(btn)`, `Input.Down(action)`
   - Single-shot edge actions (jump, attack, cast, click, toggle): `Input.IsKeyJustPressed(key)`, `Input.IsKeyJustReleased(key)`, `Input.MouseButtonJustPressed(btn)` / `Input.IsMouseButtonJustPressed(btn)`, `Input.MouseButtonJustReleased(btn)` / `Input.IsMouseButtonJustReleased(btn)`, `Input.Pressed(action)` / `Input.Released(action)`

## 7. Authoring Pipeline & Quality Gates
1. **Explore**: Read `worldengine://project/info` and `worldengine://schemas`.
2. **Batch Author**: Use `batch_execute` with high-level `scene.spawn_*` commands to scaffold levels in a single turn. Save with `scene.save`.
3. **Audited Scripts**: Always write Luau scripts via `changeset.begin` -> `changeset.stage_write` -> `changeset.apply`.
4. **Deterministic Playtest**: Validate with `playtest.run` specifying frame step count and invariants (`no_void_fall`, `no_nan`, `entity:<Name> exists`).
