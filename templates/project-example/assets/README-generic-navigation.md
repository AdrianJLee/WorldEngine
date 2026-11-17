# Generic 3D Navigation and Architecture Showcase

A multi-level whitebox building sample that exercises NavMesh navigation, area costs, off-mesh
links, random wander, and line-of-sight checks with a generic mannequin agent.

## Open

- Editor: double-click `scenes/GenericNavigationShowcase.wlevel` in Levels.
- Runtime:
  ```powershell
  $env:WLD_START_SCENE="scenes/GenericNavigationShowcase.wlevel"
  .\build\x64-Debug\Runtime\Debug\Runtime.exe --project templates/project-example
  ```

The scene ships with a pre-baked NavMesh and loads it automatically.

## Controls

| Key | HUD button | Behavior |
| --- | --- | --- |
| `1` | 2F Balcony | Climb the west staircase to the second-floor balcony |
| `2` | Courtyard | Route to the courtyard gate, preferring the 0.5-cost road over the 3.0-cost mud |
| `3` | Jump Link | Cross the 3 m off-mesh link from the balcony to the landing pad |
| `4` | Entrance Lobby | Return to the entrance lobby |
| `W` | Wander | Random roam using `GetRandomPointAround` |
| `R` | Line of Sight | Raycast to landmarks and report blockers in the HUD and console |
| - | Reset Agent | Return the agent to `(20, 0, 4)` |

## Layout and Entities

- `Mannequin Agent`: skinned mesh + AnimGraph + NavMeshAgent.
- `Ground Floor Hall`, `Grand Staircase`, `Second Floor Balcony`, `East Descent Ramp`,
  `Courtyard Mud Puddle`, paved roads, landing pad, beacons, pillars, and partition walls.
- `Generic Navigation Camera` and `Showcase Sun` provide the third-person view and lighting.

## Core Behavior

- Area costs bias A* away from mud and toward paved roads.
- Off-mesh links connect disconnected surfaces with a jump arc.
- Line-of-sight raycasts use the real eye height and report the first blocking collider.
- Wander samples random reachable points on the NavMesh.
