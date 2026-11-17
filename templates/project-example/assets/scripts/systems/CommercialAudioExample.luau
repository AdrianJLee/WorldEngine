-- =============================================================================
-- =============================================================================
--
--
--
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end
local inScope: boolean? = nil
local initialized = false
local comboTimer = 0.0
local simulatedEnemyPos = { x = -8.0, y = 2.0, z = 5.0 }
local simulatedEnemyVel = { vx = 15.0, vy = 0.0, vz = -5.0 }
local activeSfxVoice = 0
local footstepTimer = 0.0

ecs:AddSystem("CommercialAudioDemoSystem", "Update", function(dt: number)
    if inScope == nil then
        if SceneScope and type(SceneScope.owns) == "function" then
            inScope = SceneScope.owns("Audio Demo Stage")
        else
            local found = false
            local q = ecs:Query({ "TagComponent" })
            q:Each(function(_e, tag)
                if tag.Tag == "Audio Demo Stage" then found = true end
            end)
            inScope = found
        end
    end
    if not inScope then
        return
    end
    if not initialized then
        initialized = true
        print("==================================================================")
        print("[AUDIO-DEMO] Commercial audio demo started (M1 + M2 + M3)")
        print("==================================================================")

        -- -------------------------------------------------------------
        -- -------------------------------------------------------------
        local kBusMaster = 0
        local kBusMusic = 1
        local kBusSfx = 2

        Audio:SetBusVolume(kBusMaster, 0.9)
        Audio:SetBusVolume(kBusMusic, 0.75)
        Audio:SetBusVolume(kBusSfx, 1.0)
        print("[AUDIO-DEMO] M1: bus gains initialized (Master 90% | Music 75% | SFX 100%)")

        local uiVoice = Audio:PostEvent("ui_click", 0, 0, 0, 1.0, 1.0, false)
        print(string.format("[AUDIO-DEMO] M1: UI click event, VoiceHandle = %d", uiVoice))

        if type(Music.RegisterTrack) == "function" then
            Music:RegisterTrack("theme_explore", "footstep_player", 120, 4)
        end
        Music:Play("theme_explore", 1.0)
        print("[AUDIO-DEMO] M1: interactive music -> 'theme_explore', sample clock started")

        -- -------------------------------------------------------------
        -- -------------------------------------------------------------
        local explVoice = Audio:PostEvent2D("footstep_player", -6.5, 0.0, 1.0, 0.8, false)
        print(string.format("[AUDIO-DEMO] M2: 2D screen source (ScreenX=-6.5m) -> equal-power left pan, VoiceHandle = %d", explVoice))

        for i = 1, 4 do
            local coinVoice = Audio:PostCombo("ui_click", "coin_chain", -2.0 + i * 1.0, 1.0, 1.0)
            print(string.format("[AUDIO-DEMO] M2: coin combo [%d/4] -> pitch +%.1f semitones, Voice = %d", i, (i - 1) * 1.0, coinVoice))
        end

        -- -------------------------------------------------------------
        -- -------------------------------------------------------------
        activeSfxVoice = Audio:PostEvent("footstep_player", simulatedEnemyPos.x, simulatedEnemyPos.y, simulatedEnemyPos.z, 1.0, 1.0, false)
        if activeSfxVoice > 0 then
            Audio:SetVoiceVolumetricRadius(activeSfxVoice, 6.0)

            Audio:SetVoiceVelocity(activeSfxVoice, simulatedEnemyVel.vx, simulatedEnemyVel.vy, simulatedEnemyVel.vz)

            Audio:SetVoiceOcclusion(activeSfxVoice, 0.4)

            print(string.format("[AUDIO-DEMO] M3: 3D source ready (Voice=%d): extent=6m | Doppler=(%.1f, %.1f) | occlusion=40%%",
                activeSfxVoice, simulatedEnemyVel.vx, simulatedEnemyVel.vz))
        end

        local dspSeconds = Audio:GetDspTime()
        print(string.format("[AUDIO-DEMO] M3: hardware DSP timestamp = %.4f s (sample-counter driven, no frame drift)", dspSeconds))
    end

    comboTimer = comboTimer + dt
    footstepTimer = footstepTimer - dt
    if footstepTimer <= 0.0 then
        footstepTimer = 0.55
        simulatedEnemyPos.x = simulatedEnemyPos.x + simulatedEnemyVel.vx * 0.55
        simulatedEnemyPos.z = simulatedEnemyPos.z + simulatedEnemyVel.vz * 0.55
        if math.abs(simulatedEnemyPos.x) > 14.0 then
            simulatedEnemyPos.x = -simulatedEnemyPos.x * 0.5
        end
        activeSfxVoice = Audio:PostEvent("footstep_player", simulatedEnemyPos.x, simulatedEnemyPos.y, simulatedEnemyPos.z, 1.0, 1.0, false)
        if activeSfxVoice > 0 then
            Audio:SetVoiceVolumetricRadius(activeSfxVoice, 6.0)
            Audio:SetVoiceVelocity(activeSfxVoice, simulatedEnemyVel.vx, simulatedEnemyVel.vy, simulatedEnemyVel.vz)
            Audio:SetVoiceOcclusion(activeSfxVoice, 0.4)
        end
    end
    if comboTimer > 3.0 and activeSfxVoice > 0 then
        comboTimer = 0.0
        simulatedEnemyVel.vx = -10.0
        Audio:SetVoiceVelocity(activeSfxVoice, simulatedEnemyVel.vx, simulatedEnemyVel.vy, simulatedEnemyVel.vz)
        Audio:TriggerSnapshot("Snapshot_CaveReverb", 0.8)
    end
end)

ecs:AddTeardownSystem("CommercialAudioDemoTeardown", function()
    if activeSfxVoice > 0 then
        Audio:Stop(activeSfxVoice, 0.15)
        activeSfxVoice = 0
    end
    Music:Stop(0.2)
    inScope = nil
    initialized = false
    footstepTimer = 0.0
    comboTimer = 0.0
end)
