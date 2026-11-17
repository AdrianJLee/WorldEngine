# 3D NavMesh and AI Navigation Showcase

A playable level where a mannequin agent navigates slopes, cliffs, and a central valley, with a
dynamic barricade that forces millisecond-scale repathing.

## Open

- Editor: double-click `scenes/NavMeshShowcase.wlevel` in Levels.
- Command line:
  ```powershell
  Editor.exe --project templates/project-example -scene templates/project-example/assets/scenes/NavMeshShowcase.wlevel
  ```
- Runtime:
  ```powershell
  $env:WLD_START_SCENE="scenes/NavMeshShowcase.wlevel"
  .\build\x64-Debug\Runtime\Debug\Runtime.exe --project templates/project-example
  ```

The pre-baked `scenes/NavMeshShowcase.wnavmesh` loads automatically; no manual bake is required.

## Controls

| Key | HUD button | Behavior |
| --- | --- | --- |
| `1` | Plateau | Send the agent to Plateau Hilltop (about 25-degree ramp climb) |
| `2` | Valley | Send the agent to Valley Exit (direct path, or a detour when blocked) |
| `3` | Outpost | Send the agent to Rocky Outpost via the east terraces |
| `4` | Base Camp | Return to Base Camp |
| `Space` / `O` | Toggle Barricade | Raise/lower the dynamic barricade (`CarveNavMesh` on/off) and observe immediate repathing |
| `P` | Patrol | Toggle multi-waypoint patrol |
| - | Reset Agent | Return the agent to the Base Camp spawn at `(32, 0, 12)` |

## Terrain Topology

- Base Camp: flat open ground at `(32, 0, 12)`.
- Central Valley: mud path from Z=18 to Z=48 with the dynamic barricade at `(32, 1, 32)`.
- Plateau: 5.5 m high plateau with ~24.6-degree ramps; the east cliff is ~56 degrees and is excluded
  by the 45-degree max-slope rule.
- Rocky Outpost: 2.5 m terrace at `(48, 2.5, 32)` connected by gravel slopes.

## Entities

- `Mannequin Agent`: skinned mesh + AnimGraph + NavMeshAgent (speed 4.5 m/s, stop 0.3 m, radius
  0.5 m, height 1.8 m, auto-repath).
- `Valley Barricade`: NavMeshObstacle with `CarveNavMesh` and a cube renderer.
- `Showcase Terrain`, `NavMesh Showcase Camera`, `Showcase Sun`, beacon/pedestal landmarks, and
  valley gate pillars.

## How It Works

1. Terrain baking samples the height field, computes slope from the bilinear normal, and rejects
   cells steeper than `maxSlopeDeg` (45 degrees).
2. `NavMesh::FindPath` projects endpoints onto convex polygons and runs 3D A* over the polygon
   adjacency graph.
3. The funnel (string-pulling) pass tightens portals into a smooth shortest polyline.
4. `NavMesh::ApplyObstacle` marks overlapped polygons blocked while `CarveNavMesh` is enabled; A*
   treats those edges as infinite cost, so the agent reroutes immediately.
