# WorldEngine Next-Gen AAA Lighting & Global Illumination Showcase

Open `assets/scenes/GlobalIlluminationShowcase.wlevel` in WorldEngine Editor to explore all 5 next-generation real-time lighting milestones in one live scene:

1. **HDR Cinematic Lighting & Post-Process (`LightingSettingsComponent`)**:
   - True Linear HDR (`RGBA16F`) pipeline with **AgX Punchy / ACES Filmic / Khronos PBR Neutral / Reinhard** tonemappers.
   - Physically-based **GTAO**, **Screen-Space Contact Shadows**, and **5-Mip Dual-Kawase Karis-Average HDR Bloom**.
   - Switch **Viewport Buffer View (`DebugView`)** live between `Final Lit`, `GTAO`, `Contact Shadows`, `World Normals`, `Roughness`, `HDR Bloom`, `Indirect GI (SSGI)`, and `Reflections (SSR)`.
2. **Real-Time Indirect GI & Reflections (SSGI + SSR + Karis BRDF LUT + `ReflectionProbeComponent`)**:
   - Crimson and emerald Cornell walls naturally bleed color onto the white ceramic sphere, back wall, and floor in real time.
   - Mirror gold and brushed chrome spheres reflect the actual room walls, neighboring spheres, and terracotta floor via binary-refined SSR + Split-Sum BRDF LUT.
3. **256 Dynamic Lights SSBO + PCSS Soft Shadows + SpotLight Shadow Atlas + `AreaLightComponent`**:
   - 16-tap rotated Vogel-disk contact-hardening PCSS shadows with smooth CSM cascade blending.
   - Real-time shadow-casting `SpotLight3DComponent` and overhead rectangular `AreaLightComponent` studio softbox.
4. **World-Space 2-Bounce Raytraced 3D GI Probe Grid (`GIProbeVolumeComponent` + `GIProbeSolver`)**:
   - Auto-cached 64-ray 2-bounce 6-face Ambient Cube probes with indoor sky occlusion under the colonnade roof, plus a live **Rebuild GI Probes Now** button in the Inspector.
5. **Volumetric Fog & Sun/Spot God Rays (`VolumetricFogComponent`) + Advanced PBR BSDF**:
   - Raymarched exponential height fog with Henyey-Greenstein forward scattering carved by CSM & SpotLight shadows, plus Dual-Lobe Clearcoat on glossy dielectrics and Backlit Foliage SSS.
