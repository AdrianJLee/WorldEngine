# 3D Model & AAA Animation Pipeline Showcase

A comprehensive, interactive demonstration scene exhibiting the overhaul of WorldEngine's 3D model rendering, GPU skeletal skinning, morph targets (blendshapes), GPU Meshlet indirect drawing, pose-space corrective deformation, XPBD garment cloth, URO throttling, and AAA character shading pipeline.

## Overview & Architecture Highlights

This showcase validates end-to-end integration across the model, material, GPU-driven rendering, and animation systems:

1. **v7 `.wmodel` & GPU Skeletal Skinning**:
   - `engine/models/characters/mannequin.wmodel` (v7 binary format with `EXTV` and `MRPH` chunk streams).
   - 79-bone character rig rendered via GPU SSBO (supporting up to 256 bones and 1024 instances).
   - 8-bone per-vertex influences with MikkTSpace normal/tangents and co-factor normal transformations.
   - Live switching between **LBS (Linear Blend Skinning)** and **DQS (Dual Quaternion Skinning)** with zero candy-wrapper volume collapse under twist.

2. **GPU Morph Targets (Blendshapes) & RBF Pose-Space Deformer (`PoseSpaceDeformerComponent`)**:
   - Evaluated directly on the GPU in the pre-skinning vertex pipeline (`MorphTargetComponent`).
   - `PoseSpaceDeformerComponent` driven by `animation/mannequin_corrective.wpsd` (Gaussian & Thin-Plate RBF kernels) automatically fires shoulder corrective morph slots (`UpperArm.L` / `UpperArm.R`) based on geodesic joint swing angles.

3. **XPBD Character Cloth & Wind Field (`CharacterClothComponent` + `LocalWindComponent`)**:
   - Anisotropic warp/weft/shear + dihedral bending XPBD cloth solver coupled to `Showcase Cape Wind Zone` (`LocalWindComponent`).
   - Continuous swept-capsule anti-penetration against character torso and limb capsules (`CollideWithSkeleton`, `ShowCollisionCapsules`).

4. **Animation Update Rate Optimization (`AnimOptimizationComponent`)**:
   - Distance- and frustum-visibility-driven URO scheduler (`1/1`, `1/2`, `1/4`, offscreen divisor) with pose interpolation on skipped frames and automatic sleep of secondary solvers beyond `DisableSecondaryDist`.

5. **GPU-Driven Meshlet Indirect Rendering (`MeshletComponent`)**:
   - `Showcase GPU Meshlet Statue` subdivides `mannequin.wmodel` into 64-vertex / 126-triangle hardware clusters (`GpuMeshlet`), evaluated by `MeshletCull.slang` (frustum + normal-cone + 5-mip Hi-Z pyramid occlusion) emitting 20B `DrawIndexedIndirectCommand` buffers.

6. **Bone Socket Attachment System (`BoneSocketAttachmentComponent`)**:
   - Real-time weapon/prop socketing to character skeleton joints (attached to `Hand.R`).
   - Transforms update smoothly with bone animation; includes depth-occluded viewport Gizmo (RGB axis orientation).

7. **Hierarchical Aim / Look-At IK (`AimIkComponent`)**:
   - Anatomical spine and neck rotation distribution solving towards a dynamic target orb.
   - Constrained by configurable yaw/pitch limits (`MaxYawDeg: 70°`, `MaxPitchDeg: 45°`).

8. **Secondary Physics & Wind Coupling (`SpringBoneComponent`)**:
   - Verlet-integrated dynamic chain simulating hair/cape secondary motion.
   - Reacts to motion acceleration and scene wind fields with body collision avoidance.

9. **v4 `.wmat` Character BSDF Shading Models & Separable SSSSS**:
   - Dedicated gallery featuring spheres authoring each model:
     - **DefaultLit**: High-detail POM (Parallax Occlusion Mapping) and Masked AlphaCutoff.
     - **SubsurfaceSkin**: Separable screen-space bilateral SSSSS (`SssScatterRadius`) + dynamic wrinkle normal blending (`WrinkleStrength`).
     - **Realistic Eye**: Dual-layer cornea refraction (`IrisRefractionDepth`), limbus darkening (`IrisLimbusDarkening`), and clearcoat gloss.
     - **Hair Strands**: Anisotropic Marschner dual-specular sheen simulation.

10. **Level Sequencer (`.wseq` Cinematic Timeline)**:
    - `sequences/showcase_cinematic.wseq` running in real time.
    - Multi-track timeline concurrently animating look-at target position, facial morph weights, camera FOV, and spotlight color/intensity.

---

## How to Open and Run

### 1. In the Editor
- In the **Levels / Scenes** panel, double-click `scenes/ModelAnimationShowcase.wlevel`.
- Or launch the Editor directly from PowerShell:
  ```powershell
  .\build\x64-Debug\Editor\Debug\Editor.exe --project templates/project-example -scene templates/project-example/assets/scenes/ModelAnimationShowcase.wlevel
  ```

### 2. In Standalone Runtime
```powershell
$env:WLD_START_SCENE="scenes/ModelAnimationShowcase.wlevel"
.\build\x64-Debug\Runtime\Debug\Runtime.exe --project templates/project-example
```

---

## Interactive Controls

| Key | Action | Description |
|---|---|---|
| `1` | Full-Body View | Positions camera to view the full character stage |
| `2` | Facial Close-Up | Zooms camera to inspect Morph Target facial expressions, SSSSS skin & eye refraction |
| `3` | BSDF Gallery View | Focuses camera on the 4 Character BSDF material spheres |
| `4` | Meshlet Statue View | Focuses camera on `Showcase GPU Meshlet Statue` and reports cluster culling stats |
| `L` | Linear Blend Skinning (LBS) | Standard matrix blending mode |
| `D` | Dual Quaternion Skinning (DQS) | Volume-preserving dual quaternion mode (maintains joint thickness) |
| `M` | Cycle Morph Targets | Cycles through facial expression presets (Neutral -> Smile -> Blink -> Combo) |
| `K` | Toggle Look-At IK | Toggles dynamic head/spine tracking of the floating target orb |
| `P` | Cycle PSD RBF Mode | Cycles `PoseSpaceDeformerComponent` between Gaussian RBF, Thin-Plate RBF, and Disabled |
| `C` | Toggle Character Cloth | Enables/disables XPBD cape cloth simulation and logs speed/penetration telemetry |
| `V` | Toggle Cloth Capsules | Toggles viewport debug wireframe rendering for skeletal collision capsules |
| `U` | Toggle Animation URO | Enables/disables `AnimOptimizationComponent` and prints distance/divisor telemetry |
| `G` | Toggle Meshlet Clusters | Toggles cluster pseudo-color overlay on `Showcase GPU Meshlet Statue` |
| `H` | Toggle Meshlet Hi-Z | Toggles 5-mip Hi-Z occlusion culling on `Showcase GPU Meshlet Statue` |
| `Space` | Play / Pause Sequencer | Starts or pauses cinematic sequence playback |

---

## Scene Entity Hierarchy

- **Architecture & Stage** (Layer Mask 1):
  - `Showcase Stage Floor`: Polished white marble stage platform.
  - `Showcase Backdrop Wall`: Contrast dark architectural background.
  - `Character Center Pedestal`: Center character presentation dais.
  - `Showcase GPU Meshlet Statue`: Mannequin statue with `MeshletComponent` demonstrating GPU frustum, normal-cone, and Hi-Z indirect culling.
- **Character & Rigging** (Layer Mask 2):
  - `AAA Skinned Character`: Core Mannequin model with `SkinnedMeshRendererComponent`, `AnimGraphComponent`, `MorphTargetComponent`, `PoseSpaceDeformerComponent`, `CharacterClothComponent`, `AnimOptimizationComponent`, `AimIkComponent`, `SpringBoneComponent`, and `FootIkComponent`.
  - `Energy Blade Prop`: Weapon prop attached to `Hand.R` via `BoneSocketAttachmentComponent`.
  - `Aim LookAt Target Orb`: Animated floating target tracked by character's gaze.
  - `Showcase Cape Wind Zone`: `LocalWindComponent` driving aerodynamic cape cloth lift and oscillation.
- **AAA Material Gallery** (Layer Mask 4):
  - `BSDF Subsurface Skin Sphere`: v4 `SubsurfaceSkin` material (`SssScatterRadius`, `WrinkleStrength`) demonstration.
  - `BSDF Realistic Eye Sphere`: v4 dual-layer `Eye` corneal refraction (`IrisRefractionDepth`, `IrisLimbusDarkening`) demonstration.
  - `BSDF Hair Strands Sphere`: Anisotropic `Hair` material demonstration.
  - `BSDF Tactical Cloth Sphere`: Steep Parallax Occlusion Mapping (POM) demonstration.
- **Lighting & Atmosphere** (Layer Mask 8):
  - `Showcase Key SpotLight`: 18.0 intensity warm key light with shadow casting.
  - `Showcase Fill AreaLight`: Soft sky-blue rectangular fill light.
  - `Showcase Rim SpotLight`: High-angle cool rim light outlining character silhouettes.
  - `Cinematic Volumetric Fog`: Froxel volumetric scattering and rayleigh atmospheric haze.
  - `Cinematic Showcase Sequencer`: Level Sequencer running `showcase_cinematic.wseq`.
