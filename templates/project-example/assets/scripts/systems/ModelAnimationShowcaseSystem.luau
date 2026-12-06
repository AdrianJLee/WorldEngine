-- =============================================================================
-- WorldEngine — 3D Model & AAA Animation Pipeline Showcase System
-- =============================================================================
-- Demonstrates:
--   - v7 .wmodel & GPU Skinning (256 bones SSBO / 8 influences / LBS & DQS)
--   - MorphTargetComponent (64 morph targets / facial expressions)
--   - PoseSpaceDeformerComponent (Gaussian/ThinPlate RBF corrective deformation)
--   - CharacterClothComponent (anisotropic XPBD cape + LocalWind + capsule anti-penetration)
--   - AnimOptimizationComponent (distance & frustum URO rate throttling)
--   - BoneSocketAttachmentComponent (weapon/prop attachment with depth occluded gizmo)
--   - AimIkComponent (hierarchical spine/head look-at tracking)
--   - SpringBoneComponent (Verlet + wind secondary physical dynamics)
--   - 4 AAA Character BSDF Shading Models & v4 .wmat (SSSSS, Eye Refraction, Wrinkle, Hair)
--   - GPU Meshlet Statue (frustum + normal-cone + 5-mip Hi-Z occlusion + DrawIndexedIndirect)
--   - Level Sequencer (.wseq timeline driving transform, morph, camera, light tracks)
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local inScope: boolean? = nil
local initialized = false
local charEntity = nil
local charSmr = nil
local charMorph = nil
local charAnim = nil
local charAim = nil
local charPsd = nil
local charCloth = nil
local charUro = nil
local statueEntity = nil
local statueMeshlet = nil
local cameraTr = nil
local seqEntity = nil
local seqComp = nil

local warnedQuat = false
local warnedVec3 = false
local warnedVec4 = false

local lastKey1 = false
local lastKey2 = false
local lastKey3 = false
local lastKey4 = false
local lastKeyL = false
local lastKeyD = false
local lastKeyM = false
local lastKeyK = false
local lastKeyP = false
local lastKeyC = false
local lastKeyV = false
local lastKeyU = false
local lastKeyG = false
local lastKeyH = false
local lastKeySpace = false

local morphPreset = 0
local psdMode = 0

local function isKeyDown(keyCode: number): boolean
    if Input == nil or type(Input.IsKeyPressed) ~= "function" then
        return false
    end
    local ok, pressed = pcall(Input.IsKeyPressed, keyCode)
    return ok and pressed == true
end

local function setTransformLocation(transform, x: number, y: number, z: number): boolean
    if transform == nil then
        return false
    end
    if type(vec3) == "nil" or type(vec3.new) ~= "function" then
        if not warnedVec3 then
            warnedVec3 = true
            print("[SHOWCASE] vec3.new unavailable: camera location writes are skipped until the engine binding lands.")
        end
        return false
    end
    local ok, errorText = pcall(function()
        transform.Location = vec3.new(x, y, z)
    end)
    if not ok and not warnedVec3 then
        warnedVec3 = true
        print("[SHOWCASE] Transform.Location write failed: " .. tostring(errorText))
    end
    return ok
end

local function setTransformRotation(transform, xDeg: number, yDeg: number, zDeg: number): boolean
    if transform == nil then
        return false
    end
    if type(quat) == "nil" or type(quat.fromEuler) ~= "function" then
        if not warnedQuat then
            warnedQuat = true
            print("[SHOWCASE] quat.fromEuler unavailable: camera rotation writes are skipped until the engine binding lands.")
        end
        return false
    end
    local ok, errorText = pcall(function()
        transform.Rotation = quat.fromEuler(xDeg, yDeg, zDeg)
    end)
    if not ok and not warnedQuat then
        warnedQuat = true
        print("[SHOWCASE] Transform.Rotation write failed: " .. tostring(errorText))
    end
    return ok
end

local function setMorphWeights0(morphComp, w0: number, w1: number, w2: number, w3: number): boolean
    if morphComp == nil then
        return false
    end
    if type(vec4) == "nil" or type(vec4.new) ~= "function" then
        if not warnedVec4 then
            warnedVec4 = true
            print("[SHOWCASE] vec4.new unavailable: morph target weight writes are skipped until the engine binding lands.")
        end
        return false
    end
    local ok, errorText = pcall(function()
        morphComp.Weights0 = vec4.new(w0, w1, w2, w3)
    end)
    if not ok and not warnedVec4 then
        warnedVec4 = true
        print("[SHOWCASE] MorphTargetComponent.Weights0 write failed: " .. tostring(errorText))
    end
    return ok
end

ecs:AddSystem("ModelAnimationShowcaseSystem", "Update", function(dt: number)
    if inScope == nil then
        if SceneScope and type(SceneScope.owns) == "function" then
            inScope = SceneScope.owns("Showcase Stage Floor") or SceneScope.owns("AAA Skinned Character")
        else
            inScope = false
            local q = ecs:Query({ "TagComponent" })
            if q and type(q.Each) == "function" then
                q:Each(function(_e, tag)
                    if tag.Tag == "Showcase Stage Floor" or tag.Tag == "AAA Skinned Character" then
                        inScope = true
                    end
                end)
            end
        end
    end
    if not inScope then
        return
    end

    if not initialized then
        local q = ecs:Query({ "TagComponent", "TransformComponent" })
        if q and type(q.Each) == "function" then
            q:Each(function(e, tag, _tr)
                if tag.Tag == "AAA Skinned Character" then
                    if type(ecs.FindByTag) == "function" then
                        charEntity = ecs:FindByTag("AAA Skinned Character")
                    end
                    if e:HasComponent("SkinnedMeshRendererComponent") then
                        charSmr = e:GetComponent("SkinnedMeshRendererComponent")
                    end
                    if e:HasComponent("MorphTargetComponent") then
                        charMorph = e:GetComponent("MorphTargetComponent")
                    end
                    if e:HasComponent("AnimGraphComponent") then
                        charAnim = e:GetComponent("AnimGraphComponent")
                    end
                    if e:HasComponent("AimIkComponent") then
                        charAim = e:GetComponent("AimIkComponent")
                    end
                    if e:HasComponent("PoseSpaceDeformerComponent") then
                        charPsd = e:GetComponent("PoseSpaceDeformerComponent")
                    end
                    if e:HasComponent("CharacterClothComponent") then
                        charCloth = e:GetComponent("CharacterClothComponent")
                    end
                    if e:HasComponent("AnimOptimizationComponent") then
                        charUro = e:GetComponent("AnimOptimizationComponent")
                    end
                elseif tag.Tag == "Showcase GPU Meshlet Statue" then
                    if type(ecs.FindByTag) == "function" then
                        statueEntity = ecs:FindByTag("Showcase GPU Meshlet Statue")
                    end
                    if e:HasComponent("MeshletComponent") then
                        statueMeshlet = e:GetComponent("MeshletComponent")
                    end
                elseif tag.Tag == "Showcase Cinematic Camera" then
                    if e:HasComponent("TransformComponent") then
                        cameraTr = e:GetComponent("TransformComponent")
                    end
                elseif tag.Tag == "Cinematic Showcase Sequencer" then
                    if type(ecs.FindByTag) == "function" then
                        seqEntity = ecs:FindByTag("Cinematic Showcase Sequencer")
                    end
                    if e:HasComponent("SequencerComponent") then
                        seqComp = e:GetComponent("SequencerComponent")
                    end
                end
            end)
        end

        initialized = true
        print("[SHOWCASE] ===========================================================================")
        print("[SHOWCASE] 🌟 3D Model Rendering & AAA Animation Pipeline Showcase Loaded")
        print("[SHOWCASE] ===========================================================================")
        print("[SHOWCASE] Pipeline Features:")
        print("[SHOWCASE]   1. v7 .wmodel with EXTV/MRPH streams, 8-bone skinning & 64 morph targets")
        print("[SHOWCASE]   2. GPU Skinning: 256-bone SSBO with LBS (Linear Blend) and DQS (Dual Quaternion)")
        print("[SHOWCASE]   3. BoneSocketAttachmentComponent: Energy Blade attached to Hand.R")
        print("[SHOWCASE]   4. AimIkComponent: Anatomical look-at solver tracking dynamic target orb")
        print("[SHOWCASE]   5. SpringBoneComponent: Secondary physics with wind coupling on hair tail")
        print("[SHOWCASE]   6. v4 Character BSDF + SSSSS: Bilateral SubsurfaceSkin, Eye Refraction, Wrinkle, Hair")
        print("[SHOWCASE]   7. PoseSpaceDeformerComponent (.wpsd): RBF corrective blendshapes")
        print("[SHOWCASE]   8. CharacterClothComponent: XPBD cape + Showcase Cape Wind Zone + capsule collision")
        print("[SHOWCASE]   9. AnimOptimizationComponent (URO): distance & frustum evaluation throttling")
        print("[SHOWCASE]  10. GPU Meshlet Statue: frustum + normal-cone + 5-mip Hi-Z indirect draw")
        print("[SHOWCASE]  11. Level Sequencer (.wseq): 5-track cinematic timeline driving scene")
        print("[SHOWCASE] ---------------------------------------------------------------------------")
        print("[SHOWCASE] Startup Component Readback:")
        if charPsd then
            local kernelName = (charPsd.KernelType == 1) and "ThinPlate" or "Gaussian"
            print(string.format(
                "[SHOWCASE]   [PSD] Enabled=%d Kernel=%s Sigma=%.1fdeg Weight=%.2f ActivePoses=%d PeakCorrective=%.3f",
                charPsd.Enabled, kernelName, charPsd.KernelSigmaDeg, charPsd.Weight,
                charPsd.ActivePoseCount, charPsd.MaxCorrectiveWeight))
        end
        if charCloth then
            print(string.format(
                "[SHOWCASE]   [Cloth] Enabled=%d Collide=%d ShowCapsules=%d WindInfluence=%.2f SimVerts=%d AvgSpeed=%.3fm/s MaxPen=%.4fm",
                charCloth.Enabled, charCloth.CollideWithSkeleton, charCloth.ShowCollisionCapsules,
                charCloth.WindInfluence, charCloth.SimulatedVertexCount,
                charCloth.LastAvgSpeed, charCloth.LastMaxPenetration))
        end
        if charUro then
            print(string.format(
                "[SHOWCASE]   [URO] Enabled=%d Dist=%.2fm Divisor=1/%d SecondaryActive=%d InFrustum=%d Full=%.1fm Half=%.1fm Quarter=%.1fm",
                charUro.Enabled, charUro.LastCameraDist, charUro.CurrentRateDivisor,
                charUro.SecondaryActive, charUro.InFrustum,
                charUro.FullRateDist, charUro.HalfRateDist, charUro.QuarterRateDist))
        end
        if statueMeshlet then
            print(string.format(
                "[SHOWCASE]   [Meshlet Statue] Enabled=%d GpuCull=%d HiZ=%d ShowClusters=%d Clusters=%d Tris=%d Visible=%d Culled=%d",
                statueMeshlet.Enabled, statueMeshlet.UseGpuCulling, statueMeshlet.UseHiZOcclusion,
                statueMeshlet.ShowClusters, statueMeshlet.ClusterCount, statueMeshlet.TriangleCount,
                statueMeshlet.VisibleClusterCount, statueMeshlet.CulledClusterCount))
        end
        print("[SHOWCASE] ---------------------------------------------------------------------------")
        print("[SHOWCASE] Interactive Controls:")
        print("[SHOWCASE]   [1] Full-Body Camera View       [2] Facial Close-Up View")
        print("[SHOWCASE]   [3] BSDF Gallery Camera View    [4] GPU Meshlet Statue View")
        print("[SHOWCASE]   [L] Switch to LBS Skinning      [D] Switch to DQS Skinning")
        print("[SHOWCASE]   [M] Cycle Facial Morph Targets  [K] Toggle Look-At Aim IK")
        print("[SHOWCASE]   [P] Cycle PSD RBF Kernel/State  [C] Toggle XPBD Character Cloth")
        print("[SHOWCASE]   [V] Toggle Cloth Capsules       [U] Toggle Animation URO Throttling")
        print("[SHOWCASE]   [G] Toggle Meshlet Clusters     [H] Toggle Meshlet Hi-Z Occlusion")
        print("[SHOWCASE]   [Space] Play / Pause Level Sequencer")
        print("[SHOWCASE] ===========================================================================")
    end

    -- Key [1]: Full-Body View
    local k1 = isKeyDown(49)
    if k1 and not lastKey1 and cameraTr then
        setTransformLocation(cameraTr, 0.0, 1.7, 4.6)
        setTransformRotation(cameraTr, -5.0, 0.0, 0.0)
        print("[SHOWCASE] View: Character Full-Body Stage")
    end
    lastKey1 = k1

    -- Key [2]: Facial Close-Up View
    local k2 = isKeyDown(50)
    if k2 and not lastKey2 and cameraTr then
        setTransformLocation(cameraTr, 0.0, 1.75, 1.4)
        setTransformRotation(cameraTr, -2.0, 0.0, 0.0)
        print("[SHOWCASE] View: Character Facial Morph Close-Up")
    end
    lastKey2 = k2

    -- Key [3]: BSDF Gallery View
    local k3 = isKeyDown(51)
    if k3 and not lastKey3 and cameraTr then
        setTransformLocation(cameraTr, 0.0, 2.3, 4.8)
        setTransformRotation(cameraTr, -14.0, 0.0, 0.0)
        print("[SHOWCASE] View: 4-BSDF Character Material Gallery")
    end
    lastKey3 = k3

    -- Key [4]: GPU Meshlet Statue View
    local k4 = isKeyDown(52)
    if k4 and not lastKey4 and cameraTr then
        setTransformLocation(cameraTr, 2.8, 1.75, 1.8)
        setTransformRotation(cameraTr, -8.0, 0.0, 0.0)
        if statueMeshlet then
            print(string.format(
                "[SHOWCASE] View: GPU Meshlet Statue (Clusters=%d Visible=%d Culled=%d HiZ=%d)",
                statueMeshlet.ClusterCount, statueMeshlet.VisibleClusterCount,
                statueMeshlet.CulledClusterCount, statueMeshlet.UseHiZOcclusion))
        else
            print("[SHOWCASE] View: GPU Meshlet Statue")
        end
    end
    lastKey4 = k4

    -- Key [L]: Linear Blend Skinning
    local kl = isKeyDown(76)
    if kl and not lastKeyL and charSmr then
        charSmr.SkinningMode = 0
        print("[SHOWCASE] Skinning Mode changed to: Linear Blend Skinning (LBS)")
    end
    lastKeyL = kl

    -- Key [D]: Dual Quaternion Skinning
    local kd = isKeyDown(68)
    if kd and not lastKeyD and charSmr then
        charSmr.SkinningMode = 1
        print("[SHOWCASE] Skinning Mode changed to: Dual Quaternion Skinning (DQS - No candy-wrapper collapse!)")
    end
    lastKeyD = kd

    -- Key [M]: Cycle Morph Target Presets
    local km = isKeyDown(77)
    if km and not lastKeyM and charMorph then
        morphPreset = (morphPreset + 1) % 4
        if morphPreset == 0 then
            setMorphWeights0(charMorph, 0.0, 0.0, 0.0, 0.0)
            print("[SHOWCASE] Morph Target: Neutral (Zero weights)")
        elseif morphPreset == 1 then
            setMorphWeights0(charMorph, 0.85, 0.20, 0.0, 0.0)
            print("[SHOWCASE] Morph Target: Smile / Joy (Slot 0 = 0.85)")
        elseif morphPreset == 2 then
            setMorphWeights0(charMorph, 0.10, 0.90, 0.0, 0.0)
            print("[SHOWCASE] Morph Target: Blink / Wink (Slot 1 = 0.90)")
        else
            setMorphWeights0(charMorph, 0.60, 0.60, 0.40, 0.0)
            print("[SHOWCASE] Morph Target: Expressive Combo (Slots 0,1,2 active)")
        end
    end
    lastKeyM = km

    -- Key [K]: Toggle Aim IK
    local kk = isKeyDown(75)
    if kk and not lastKeyK and charAim then
        charAim.Enabled = (charAim.Enabled == 1) and 0 or 1
        print("[SHOWCASE] Look-At Aim IK: " .. ((charAim.Enabled == 1) and "ENABLED" or "DISABLED"))
    end
    lastKeyK = kk

    -- Key [P]: Cycle PoseSpaceDeformer RBF Mode (Gaussian -> ThinPlate -> Disabled)
    local kp = isKeyDown(80)
    if kp and not lastKeyP and charPsd then
        psdMode = (psdMode + 1) % 3
        if psdMode == 0 then
            charPsd.Enabled = 1
            charPsd.KernelType = 0
            print(string.format("[SHOWCASE] PoseSpaceDeformer: Gaussian RBF (Poses=%d Peak=%.3f)",
                charPsd.ActivePoseCount, charPsd.MaxCorrectiveWeight))
        elseif psdMode == 1 then
            charPsd.Enabled = 1
            charPsd.KernelType = 1
            print(string.format("[SHOWCASE] PoseSpaceDeformer: Thin-Plate RBF (Poses=%d Peak=%.3f)",
                charPsd.ActivePoseCount, charPsd.MaxCorrectiveWeight))
        else
            charPsd.Enabled = 0
            print("[SHOWCASE] PoseSpaceDeformer: DISABLED")
        end
    end
    lastKeyP = kp

    -- Key [C]: Toggle CharacterClothComponent
    local kc = isKeyDown(67)
    if kc and not lastKeyC and charCloth then
        charCloth.Enabled = (charCloth.Enabled == 1) and 0 or 1
        print(string.format("[SHOWCASE] Character Cloth XPBD: %s (SimVerts=%d AvgSpeed=%.3fm/s MaxPen=%.4fm)",
            (charCloth.Enabled == 1) and "ENABLED" or "DISABLED",
            charCloth.SimulatedVertexCount, charCloth.LastAvgSpeed, charCloth.LastMaxPenetration))
    end
    lastKeyC = kc

    -- Key [V]: Toggle Cloth Skeletal Collision Capsule Gizmos
    local kv = isKeyDown(86)
    if kv and not lastKeyV and charCloth then
        charCloth.ShowCollisionCapsules = (charCloth.ShowCollisionCapsules == 1) and 0 or 1
        print(string.format("[SHOWCASE] Cloth Collision Capsules Overlay: %s (CollideWithSkeleton=%d)",
            (charCloth.ShowCollisionCapsules == 1) and "VISIBLE" or "HIDDEN",
            charCloth.CollideWithSkeleton))
    end
    lastKeyV = kv

    -- Key [U]: Toggle AnimOptimizationComponent (URO)
    local ku = isKeyDown(85)
    if ku and not lastKeyU and charUro then
        charUro.Enabled = (charUro.Enabled == 1) and 0 or 1
        print(string.format(
            "[SHOWCASE] Animation URO: %s (Dist=%.2fm Rate=1/%d Secondary=%d Eval=%d Skipped=%d)",
            (charUro.Enabled == 1) and "ENABLED" or "DISABLED",
            charUro.LastCameraDist, charUro.CurrentRateDivisor, charUro.SecondaryActive,
            charUro.TotalEvaluations, charUro.SkippedEvaluations))
    end
    lastKeyU = ku

    -- Key [G]: Toggle Meshlet Cluster Visualization on Statue
    local kg = isKeyDown(71)
    if kg and not lastKeyG and statueMeshlet then
        statueMeshlet.ShowClusters = (statueMeshlet.ShowClusters == 1) and 0 or 1
        print(string.format(
            "[SHOWCASE] Meshlet Statue Clusters Overlay: %s (Clusters=%d Visible=%d Culled=%d)",
            (statueMeshlet.ShowClusters == 1) and "VISIBLE" or "HIDDEN",
            statueMeshlet.ClusterCount, statueMeshlet.VisibleClusterCount, statueMeshlet.CulledClusterCount))
    end
    lastKeyG = kg

    -- Key [H]: Toggle Meshlet 5-Mip Hi-Z Occlusion Culling on Statue
    local kh = isKeyDown(72)
    if kh and not lastKeyH and statueMeshlet then
        statueMeshlet.UseHiZOcclusion = (statueMeshlet.UseHiZOcclusion == 1) and 0 or 1
        print(string.format(
            "[SHOWCASE] Meshlet Statue Hi-Z Occlusion: %s (GpuCull=%d Visible=%d Culled=%d)",
            (statueMeshlet.UseHiZOcclusion == 1) and "ENABLED" or "DISABLED",
            statueMeshlet.UseGpuCulling, statueMeshlet.VisibleClusterCount, statueMeshlet.CulledClusterCount))
    end
    lastKeyH = kh

    -- Key [Space]: Toggle Sequencer
    local kSpace = isKeyDown(32)
    if kSpace and not lastKeySpace and seqComp then
        seqComp.Playing = (seqComp.Playing == 1) and 0 or 1
        print("[SHOWCASE] Level Sequencer: " .. ((seqComp.Playing == 1) and "PLAYING" or "PAUSED"))
    end
    lastKeySpace = kSpace
end)

ecs:AddTeardownSystem("ModelAnimationShowcaseTeardown", function()
    inScope = nil
    initialized = false
    charEntity = nil
    charSmr = nil
    charMorph = nil
    charAnim = nil
    charAim = nil
    charPsd = nil
    charCloth = nil
    charUro = nil
    statueEntity = nil
    statueMeshlet = nil
    cameraTr = nil
    seqEntity = nil
    seqComp = nil
    warnedQuat = false
    warnedVec3 = false
    warnedVec4 = false
    lastKey1 = false
    lastKey2 = false
    lastKey3 = false
    lastKey4 = false
    lastKeyL = false
    lastKeyD = false
    lastKeyM = false
    lastKeyK = false
    lastKeyP = false
    lastKeyC = false
    lastKeyV = false
    lastKeyU = false
    lastKeyG = false
    lastKeyH = false
    lastKeySpace = false
    morphPreset = 0
    psdMode = 0
end)
