# Decal and Convex Decomposition Showcase

A ready-to-run level that demonstrates projected 3D decals, grazing-angle fade, QuickHull convex
hulls, and compound convex physics bodies.

## Open

- Editor: double-click `scenes/DecalConvexShowcase.wlevel` in Levels.
- Command line:
  ```powershell
  Editor.exe --project templates/project-example -scene templates/project-example/assets/scenes/DecalConvexShowcase.wlevel
  ```
- Runtime:
  ```powershell
  $env:WLD_START_SCENE="scenes/DecalConvexShowcase.wlevel"
  .\build\x64-Debug\Runtime\Debug\Runtime.exe --project templates/project-example
  ```

## Zones

### Decal zone (left, X < 0)

- `Decal - Bullet Hole`: projected onto a vertical wall to verify inverse box transform and surface
  alignment.
- `Decal - Blood Splatter`: horizontal ground projection with `FadeFactor`.
- `Decal - Dirt Mark (Cutoff Demo)`: 45-degree slope that demonstrates `NormalAngleCutoff` and
  prevents stretched decals at grazing angles.

### Convex physics arena (right, X > 0)

- `Dynamic Concave Rock (Debris Shard)`: automatically decomposed into four closed convex hulls and
  attached to a dynamic RigidBody3D.
- `Dynamic Debris Shard`: irregular concave mesh that exercises QuickHull and concavity splitting.

## Controls (Play / Simulate)

| Key | Behavior |
| --- | --- |
| `1` | Focus the decal exhibition zone |
| `2` | Focus the convex physics arena |
| `Space` | Apply an upward impulse to dynamic hulls |

## Editor Debug Views

- Decal projector gizmo: orange box with a projection-normal arrow and a crosshair.
- Convex collider gizmo: green hull edges and per-hull facet lines matching the physics shell.
