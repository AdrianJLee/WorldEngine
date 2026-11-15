# Mesh LOD Showcase

A production-style level demonstrating zero-config LOD resolution, multi-level decimation, scene
octree culling, and asynchronous LOD generation.

## Open

- Editor: double-click `scenes/MeshLODShowcase.wlevel` in Levels.
- Command line:
  ```powershell
  Editor.exe --project templates/project-example -scene templates/project-example/assets/scenes/MeshLODShowcase.wlevel
  ```
- Runtime:
  ```powershell
  $env:WLD_START_SCENE="scenes/MeshLODShowcase.wlevel"
  .\build\x64-Debug\bin\Runtime.exe --project templates/project-example
  ```

## Zero-Config LOD

All `MeshLODComponent` slots (`LOD1Mesh`, `LOD2Mesh`) are intentionally empty. `SceneRenderer`
looks for `<stem>_LOD1.wmodel` and `<stem>_LOD2.wmodel` next to the base mesh. Adding an empty
`MeshLODComponent` is therefore enough to enable LODs; no manual path binding is required.

## Pavilions

| Zone | Theme | Assets | Focus |
| --- | --- | --- | --- |
| A (Z=18) | Foliage | `scatter_pebble.wmodel`, `bush_cluster.wmodel` | Organic silhouette preservation |
| B (Z=2) | Characters | `mannequin.wmodel` | Smooth transitions on a 16k-triangle mesh |
| C (Z=-16) | Hard surface | `D5Fixture.wmodel`, `debris_shard.wmodel` | Flat surfaces, hard edges, material slots |
| D (Z=-34) | Primitives | `sphere.wmodel`, `cube.wmodel` | Uniform decimation on curved and flat shapes |
| E (Z=-55) | Cull boundary | `Far Boundary Marker`, `Distant Object (Culled)` | Objects beyond 50 m are culled |

## Viewport Debug Modes

Use the Show menu in the viewport:

- **Octree Bounds**: 3D AABB wireframes for octree nodes.
- **LOD Coloration**: green = LOD0, yellow = LOD1, orange = LOD2, red = culled.
- **LOD & Octree HUD**: node count, max depth, culled entities, and LOD distribution.
- Selecting a `MeshLODComponent` entity draws concentric LOD1/LOD2/cull distance rings.
