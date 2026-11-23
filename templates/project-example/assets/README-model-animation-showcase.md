# 3D Model & AAA Animation Pipeline Showcase

A comprehensive, interactive demonstration scene exhibiting the overhaul of WorldEngine's 3D model rendering, GPU skeletal skinning, morph targets (blendshapes), and AAA animation pipeline.

## Overview & Architecture Highlights

This showcase validates end-to-end integration across all 5 phases of the model & animation system overhaul:

1. **v7 `.wmodel` & GPU Skeletal Skinning**:
   - `engine/models/characters/mannequin.wmodel` (v7 binary format with `EXTV` and `MRPH` chunk streams).
   - 22-bone character rig rendered via GPU SSBO (supporting up to 256 bones and 1024 instances).
   - 8-bone per-vertex influences with MikkTSpace normal/tangents and co-factor normal transformations.
   - Live switching between **LBS (Linear Blend Skinning)** and **DQS (Dual Quaternion Skinning)** with zero candy-wrapper volume collapse under twist.

2. **GPU Morph Targets (Blendshapes)**:
   - Evaluated directly on the GPU in the pre-skinning vertex pipeline.
   - `MorphTargetComponent` driving facial expressions (Smile, Blink, Expressive) with smooth interpolation.

3. **Bone Socket Attachment System (`BoneSocketAttachmentComponent`)**:
   - Real-time weapon/prop socketing to character skeleton joints (attached to `Hand.R`).
   - Transforms update smoothly with bone animation; includes depth-occluded viewport Gizmo (RGB axis orientation).

4. **Hierarchical Aim / Look-At IK (`AimIkComponent`)**:
   - Anatomical spine and neck rotation distribution solving towards a dynamic target orb.
   - Constrained by configurable yaw/pitch limits (`MaxYawDeg: 70°`, `MaxPitchDeg: 45°`).

5. **Secondary Physics & Wind Coupling (`SpringBoneComponent`)**:
   - Verlet-integrated dynamic chain simulating hair/cape secondary motion.
   - Reacts to motion acceleration and scene wind fields with body collision avoidance.

6. **4 Character BSDF Shading Models**:
   - Dedicated gallery featuring spheres authoring each model:
     - **DefaultLit**: High-detail POM (Parallax Occlusion Mapping) and Masked AlphaCutoff.
     - **SubsurfaceSkin**: 3-tier subsurface scattering with configurable transmission color & curvature.
     - **Realistic Eye**: Dual-layer cornea refraction, iris depth, and clearcoat gloss.
     - **Hair Strands**: Anisotropic dual-specular sheen simulation.

7. **Level Sequencer (`.wseq` Cinematic Timeline)**:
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
| `2` | Facial Close-Up | Zooms camera to inspect Morph Target facial expressions & eye details |
| `3` | BSDF Gallery View | Focuses camera on the 4 Character BSDF material spheres |
| `L` | Linear Blend Skinning (LBS) | Standard matrix blending mode |
| `D` | Dual Quaternion Skinning (DQS) | Volume-preserving dual quaternion mode (maintains joint thickness) |
| `M` | Cycle Morph Targets | Cycles through facial expression presets (Neutral -> Smile -> Blink -> Combo) |
| `K` | Toggle Look-At IK | Toggles dynamic head/spine tracking of the floating target orb |
| `Space` | Play / Pause Sequencer | Starts or pauses cinematic sequence playback |

---

## Scene Entity Hierarchy

- **Architecture & Stage** (Layer Mask 1):
  - `Showcase Stage Floor`: Polished white marble stage platform.
  - `Showcase Backdrop Wall`: Contrast dark architectural background.
  - `Character Center Pedestal`: Center character presentation dais.
- **Character & Rigging** (Layer Mask 2):
  - `AAA Skinned Character`: Core Mannequin model with SkinnedMesh, AnimGraph, MorphTarget, AimIK, SpringBone, FootIK.
  - `Energy Blade Prop`: Weapon prop attached to `Hand.R` via `BoneSocketAttachmentComponent`.
  - `Aim LookAt Target Orb`: Animated floating target tracked by character's gaze.
- **AAA Material Gallery** (Layer Mask 3):
  - `BSDF Subsurface Skin Sphere`: SubsurfaceSkin material demonstration.
  - `BSDF Realistic Eye Sphere`: Dual-layer eye corneal material demonstration.
  - `BSDF Hair Strands Sphere`: Anisotropic hair material demonstration.
  - `BSDF Tactical Cloth Sphere`: Steep Parallax Occlusion Mapping (POM) demonstration.
- **Lighting & Atmosphere** (Layer Mask 4):
  - `Showcase Key SpotLight`: 18.0 intensity warm key light with shadow casting.
  - `Showcase Fill AreaLight`: Soft sky-blue rectangular fill light.
  - `Showcase Rim SpotLight`: High-angle cool rim light outlining character silhouettes.
  - `Cinematic Volumetric Fog`: Froxel volumetric scattering and rayleigh atmospheric haze.
  - `Cinematic Showcase Sequencer`: Level Sequencer running `showcase_cinematic.wseq`.

