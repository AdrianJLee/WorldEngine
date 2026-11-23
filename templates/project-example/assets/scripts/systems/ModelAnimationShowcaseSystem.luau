-- =============================================================================
-- WorldEngine — 3D Model & AAA Animation Pipeline Showcase System
-- =============================================================================
-- Demonstrates:
--   - v7 .wmodel & GPU Skinning (256 bones SSBO / 8 influences / LBS & DQS)
--   - MorphTargetComponent (64 morph targets / facial expressions)
--   - BoneSocketAttachmentComponent (weapon/prop attachment with depth occluded gizmo)
--   - AimIkComponent (hierarchical spine/head look-at tracking)
--   - SpringBoneComponent (Verlet + wind secondary physical dynamics)
--   - 4 AAA Character BSDF Shading Models (DefaultLit, SubsurfaceSkin, Eye, Hair)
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
local cameraTr = nil
local seqEntity = nil
local seqComp = nil

local lastKey1 = false
local lastKey2 = false
local lastKey3 = false
local lastKeyL = false
local lastKeyD = false
local lastKeyM = false
local lastKeyK = false
local lastKeySpace = false

local morphPreset = 0

ecs:AddSystem("ModelAnimationShowcaseSystem", "Update", function(dt: number)
    if inScope == nil then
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
    if not inScope then
        return
    end

    if not initialized then
        local q = ecs:Query({ "TagComponent", "TransformComponent" })
        q:Each(function(e, tag, tr)
            if tag.Tag == "AAA Skinned Character" then
                charEntity = e
                if ecs:HasComponent(e, "SkinnedMeshRendererComponent") then
                    charSmr = ecs:GetComponent(e, "SkinnedMeshRendererComponent")
                end
                if ecs:HasComponent(e, "MorphTargetComponent") then
                    charMorph = ecs:GetComponent(e, "MorphTargetComponent")
                end
                if ecs:HasComponent(e, "AnimGraphComponent") then
                    charAnim = ecs:GetComponent(e, "AnimGraphComponent")
                end
                if ecs:HasComponent(e, "AimIkComponent") then
                    charAim = ecs:GetComponent(e, "AimIkComponent")
                end
            elseif tag.Tag == "Showcase Cinematic Camera" then
                cameraTr = tr
            elseif tag.Tag == "Cinematic Showcase Sequencer" then
                seqEntity = e
                if ecs:HasComponent(e, "SequencerComponent") then
                    seqComp = ecs:GetComponent(e, "SequencerComponent")
                end
            end
        end)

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
        print("[SHOWCASE]   6. 4 Character BSDF Shading Models: SubsurfaceSkin, Realistic Eye, Hair, POM")
        print("[SHOWCASE]   7. Level Sequencer (.wseq): 5-track cinematic timeline driving scene")
        print("[SHOWCASE] ---------------------------------------------------------------------------")
        print("[SHOWCASE] Interactive Controls:")
        print("[SHOWCASE]   [1] Full-Body Camera View       [2] Facial Close-Up View")
        print("[SHOWCASE]   [3] BSDF Gallery Camera View    [L] Switch to LBS (Linear Blend Skinning)")
        print("[SHOWCASE]   [D] Switch to DQS (Volume-Preserving Dual Quaternion Skinning)")
        print("[SHOWCASE]   [M] Cycle Facial Morph Targets  [K] Toggle Look-At Aim IK")
        print("[SHOWCASE]   [Space] Play / Pause Level Sequencer")
        print("[SHOWCASE] ===========================================================================")
    end

    -- Key [1]: Full-Body View
    local k1 = Input.IsKeyPressed(49)
    if k1 and not lastKey1 and cameraTr then
        cameraTr.Location = vec3.new(0.0, 1.7, 4.6)
        cameraTr.Rotation = quat.fromEuler(-5.0, 0.0, 0.0)
        print("[SHOWCASE] View: Character Full-Body Stage")
    end
    lastKey1 = k1

    -- Key [2]: Facial Close-Up View
    local k2 = Input.IsKeyPressed(50)
    if k2 and not lastKey2 and cameraTr then
        cameraTr.Location = vec3.new(0.0, 1.75, 1.4)
        cameraTr.Rotation = quat.fromEuler(-2.0, 0.0, 0.0)
        print("[SHOWCASE] View: Character Facial Morph Close-Up")
    end
    lastKey2 = k2

    -- Key [3]: BSDF Gallery View
    local k3 = Input.IsKeyPressed(51)
    if k3 and not lastKey3 and cameraTr then
        cameraTr.Location = vec3.new(0.0, 2.3, 4.8)
        cameraTr.Rotation = quat.fromEuler(-14.0, 0.0, 0.0)
        print("[SHOWCASE] View: 4-BSDF Character Material Gallery")
    end
    lastKey3 = k3

    -- Key [L]: Linear Blend Skinning
    local kl = Input.IsKeyPressed(76)
    if kl and not lastKeyL and charSmr then
        charSmr.SkinningMode = 0
        print("[SHOWCASE] Skinning Mode changed to: Linear Blend Skinning (LBS)")
    end
    lastKeyL = kl

    -- Key [D]: Dual Quaternion Skinning
    local kd = Input.IsKeyPressed(68)
    if kd and not lastKeyD and charSmr then
        charSmr.SkinningMode = 1
        print("[SHOWCASE] Skinning Mode changed to: Dual Quaternion Skinning (DQS - No candy-wrapper collapse!)")
    end
    lastKeyD = kd

    -- Key [M]: Cycle Morph Target Presets
    local km = Input.IsKeyPressed(77)
    if km and not lastKeyM and charMorph then
        morphPreset = (morphPreset + 1) % 4
        if morphPreset == 0 then
            charMorph.Weights0 = vec4.new(0.0, 0.0, 0.0, 0.0)
            print("[SHOWCASE] Morph Target: Neutral (Zero weights)")
        elseif morphPreset == 1 then
            charMorph.Weights0 = vec4.new(0.85, 0.20, 0.0, 0.0)
            print("[SHOWCASE] Morph Target: Smile / Joy (Slot 0 = 0.85)")
        elseif morphPreset == 2 then
            charMorph.Weights0 = vec4.new(0.10, 0.90, 0.0, 0.0)
            print("[SHOWCASE] Morph Target: Blink / Wink (Slot 1 = 0.90)")
        else
            charMorph.Weights0 = vec4.new(0.60, 0.60, 0.40, 0.0)
            print("[SHOWCASE] Morph Target: Expressive Combo (Slots 0,1,2 active)")
        end
    end
    lastKeyM = km

    -- Key [K]: Toggle Aim IK
    local kk = Input.IsKeyPressed(75)
    if kk and not lastKeyK and charAim then
        charAim.Enabled = (charAim.Enabled == 1) and 0 or 1
        print("[SHOWCASE] Look-At Aim IK: " .. ((charAim.Enabled == 1) and "ENABLED" or "DISABLED"))
    end
    lastKeyK = kk

    -- Key [Space]: Toggle Sequencer
    local kSpace = Input.IsKeyPressed(32)
    if kSpace and not lastKeySpace and seqComp then
        seqComp.Playing = (seqComp.Playing == 1) and 0 or 1
        print("[SHOWCASE] Level Sequencer: " .. ((seqComp.Playing == 1) and "PLAYING" or "PAUSED"))
    end
    lastKeySpace = kSpace
end)

