# Animation Showcase (AnimGraph Sample)

A playable third-person animation sample built on the engine AnimGraph, Foot IK, Two-Bone IK, and
CharacterController components.

## Open

- In the editor: double-click `scenes/AnimationShowcase.wlevel` in the Levels panel.
- From the command line:
  ```powershell
  Editor.exe --project templates/project-example -scene templates/project-example/assets/scenes/AnimationShowcase.wlevel
  ```
- Standalone runtime (recommended for full HUD/UI path):
  ```powershell
  $env:WLD_START_SCENE="scenes/AnimationShowcase.wlevel"
  .\build\x64-Debug\Runtime\Debug\Runtime.exe --project templates/project-example
  ```

The scene lives under `assets/scenes/` and does not modify the project start scene.

## Controls

| Input | Behavior |
| --- | --- |
| `W` / `S` | Move forward / backward relative to the camera |
| `A` / `D` | Strafe left / right (2D blend space, ±90°) |
| Gamepad left stick X | Strafe (mapped in `assets/input.weinput`) |
| `Shift` | Sprint (1.6 -> 4.5 m/s) |
| `Space` / gamepad A | Jump (5.2 m/s initial velocity, -18 m/s^2 gravity) |
| `F` / gamepad X | Toggle the upper-body aim layer (AimWeight) |
| `G` | Toggle the right-hand Two-Bone IK component |
| `R` | Toggle root motion: script-driven movement vs animation root motion |
| Mouse | Orbit the third-person camera (0.12 deg/px; pointer captured by default) |
| Arrow keys | Camera yaw/pitch without a mouse (pitch clamped -60..70 deg) |
| Mouse wheel | Zoom (2.6..7.0 m, smoothed) |
| `C` | Cycle facing mode: follow camera -> face movement -> fixed +Z |
| `Tab` | Toggle camera follow / free camera |
| `Esc` / `M` | Release / recapture the pointer |

## Scene Contents

- `Mannequin Character` (910000000000000001): skinned mesh, AnimGraph, Foot IK, CharacterController.
- `Showcase Camera` (910000000000000002): FOV 45, near 0.1, far 200.
- `Showcase Sun`, `Showcase Terrain` (48 m, four material layers, collision), reference pillars and
  steps, a safe floor, and `Right Hand IK Target` / `Right Hand IK` proxy entities.

Assets:

- Character: `engine/models/characters/mannequin.wmodel` (22 bones, 9 clips, Y-up, faces +Z).
- Graph: `engine/animation/mannequin_locomotion.wanimgraph`.
- Terrain: `terrains/animation_showcase.wterrain` (65x65, 1 m cells).

## IK Is Generic

- Foot IK samples the terrain each frame and drives two foot targets on the character.
- The hand proxy proves the same system works on any three-bone chain
  (`UpperArm.R -> LowerArm.R -> Hand.R`). `RootBone / MidBone / EndBone` accept arms, legs, tails,
  and other chains.
- State parameters are derived by the engine from CharacterController velocity and grounded state.
- Ground height prefers a physics raycast and falls back to terrain sampling.
- Root motion defaults off; script movement drives the character until `R` enables it.
- The HUD uses immediate-mode `ui.onDraw` because its values are dynamic.

## Verification

1. Play the scene and confirm locomotion, strafing, sprint, jump, and camera orbit.
2. Toggle the aim layer (`F`) and hand IK (`G`); the right hand should track the target.
3. Toggle root motion (`R`) and confirm facing modes with `C`.
4. Check that the character stays inside the terrain bounds (-22..38 on X/Z).
