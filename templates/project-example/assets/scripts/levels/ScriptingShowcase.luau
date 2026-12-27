--!strict
-- Level-scoped orchestration script for ScriptingShowcase.wlevel
-- Demonstrates:
--   1) Declarative Script::SwitchMechanism & Script::EncounterSpawner components (<= 64B POD + Entity refs)
--   2) Native immutable vector (vec3) math (zero in-place .x/.y/.z mutation)
--   3) Frame-synchronized stackful coroutines (task.spawn / task.wait / task.waitForEvent / Entity:StartTask)
--   4) Leak-free hot reload via ScriptScope + ecs:HotState state persistence
--   5) A movable document action (ui.onAction), immediate HUD and guardian patrol/heal loop

local state = ecs:HotState("scripting_showcase", {
    switchesActive = 0,
    gateOpened = false,
    gateLifting = false,
    gateBaseY = 1.5,
    gateCurrentY = 1.5,
    gateOpenHeight = 0,
    gateDelayRemaining = 0,
    gateElapsed = 0,
    phase = "AwaitingSwitches",
    gateOpenEvents = 0,
    bannerText = "Step on both switches [1][2] or press [E]",
    lastKeyE = false,
    lastKey1 = false,
    lastKey2 = false,
    lastKeyH = false,
    lastKeyR = false,
})

local switchQuery = ecs:Query({ "Script::SwitchMechanism", Comp.Transform })
local encounterQuery = ecs:Query({ "Script::EncounterSpawner", Comp.Transform })
local guardianQuery = ecs:Query({ Comp.BehaviorTree, Comp.Health, Comp.Transform })

local IDLE_SWITCH_COLOR = vec4.new(0.88, 0.55, 0.16, 1.0)
local GUARDIAN_LOW_HP_THRESHOLD = 65.0
local PATROL_RADIUS = 3.2
local HEAL_RATE = 35.0

local function SyncSwitchCounter(): (number, number)
    local active = 0
    local total = 0
    for _entity, mech, _tr in switchQuery:Iter() do
        total += 1
        if mech.IsActivated then
            active += 1
        end
    end
    state.switchesActive = active
    return active, total
end

local function ActivateEncounter()
    for _entity, spawner, _tr in encounterQuery:Iter() do
        spawner.EncounterActive = true
        if spawner.BannerText and #spawner.BannerText > 0 then
            state.bannerText = spawner.BannerText
        else
            state.bannerText = "Dual Switches Cleared - Guardians Awake"
        end
    end
end

local function RememberActionButton(page: string, node: string)
    state.actionPage = page
    state.actionNode = node
    state.actionLabel = ui.getPage(page, node, "label") or ""
    state.actionDisabled = ui.getPage(page, node, "disabled") or "false"
end

local function UpdateActionButton(label: string, disabled: boolean)
    if disabled and not state.actionPage then
        -- Keyboard or pressure-plate activation has no source event. Use this document's stable key.
        local page = ui.pageInstance()
        local key = "17d09de3c73c46bdabeb029d338b5d34"
        if page and ui.getPage(page, key, "label") then
            RememberActionButton(page, key)
        end
    end
    -- The source can be closed or replaced while the animation is running.
    if state.actionPage and state.actionNode then
        ui.setPage(state.actionPage, state.actionNode, "label", label)
        ui.setPage(state.actionPage, state.actionNode, "disabled", if disabled then "true" else state.actionDisabled)
    end
end

local function BeginGateLift(door: Entity, triggerDelay: number, liftDuration: number, openHeight: number,
    resume: boolean?)
    if not door or not door:IsValid() then
        return
    end
    if (state.gateLifting and not resume) or state.gateOpened then
        return
    end

    if not resume then
        state.gateBaseY = door:GetPosition().y
        state.gateCurrentY = state.gateBaseY
        state.gateOpenHeight = openHeight
        state.gateDelayRemaining = triggerDelay
        state.gateElapsed = 0
    end
    state.gateLifting = true
    state.phase = "GateLifting"
    state.bannerText = "Both switches armed - lifting Arena Gate..."
    UpdateActionButton("Opening Gate...", true)

    door:StartTask(function(selfDoor: Entity)
        local startPos = selfDoor:GetPosition()
        while state.gateDelayRemaining > 0.0 do
            state.gateDelayRemaining = math.max(0, state.gateDelayRemaining - task.wait())
        end
        if not selfDoor:IsValid() then
            state.gateLifting = false
            return
        end

        local duration = math.max(0.05, liftDuration)
        while state.gateElapsed < duration do
            local stepDt = task.wait()
            if not selfDoor:IsValid() then
                state.gateLifting = false
                return
            end
            state.gateElapsed = math.min(duration, state.gateElapsed + stepDt)
            local t = state.gateElapsed / duration
            local eased = t * t * (3.0 - 2.0 * t)
            local nextY = state.gateBaseY + state.gateOpenHeight * eased
            selfDoor:SetPosition(startPos.x, nextY, startPos.z)
            state.gateCurrentY = nextY
        end

        if selfDoor:IsValid() then
            local finalY = state.gateBaseY + state.gateOpenHeight
            selfDoor:SetPosition(startPos.x, finalY, startPos.z)
            state.gateCurrentY = finalY
            state.gateOpened = true
            state.gateLifting = false
            state.phase = "GateOpened"
            UpdateActionButton("Gate Open", true)
            events.emit("ArenaGateOpened", selfDoor)
        end
    end)
end

local function ActivateSwitch(switchEntity: Entity)
    if not switchEntity or not switchEntity:IsValid() then
        return
    end
    local mech = switchEntity:GetComponent("Script::SwitchMechanism")
    if not mech or mech.IsActivated then
        return
    end

    mech.IsActivated = true
    local mesh = switchEntity:GetComponent(Comp.MeshRenderer)
    if mesh then
        local c = mech.ActiveColor
        mesh.Color = vec4.new(c.x, c.y, c.z, 1.0)
    end
    if Tween and Tween.PunchScale then
        Tween.PunchScale(switchEntity, 0.25, 0.35, 0.25, 0.22)
    end

    local active, total = SyncSwitchCounter()
    if total > 0 and active >= total then
        local door = mech.TargetDoor
        if door and door:IsValid() then
            state.gateSwitchIndex = mech.SwitchIndex
            BeginGateLift(door, mech.TriggerDelay, mech.LiftDuration, mech.OpenHeight)
        end
    else
        state.phase = "SwitchPartial"
        state.bannerText = string.format("Switches active: %d / %d", active, total)
    end
end

local function ActivateSwitchByIndex(targetIndex: number?)
    for entity, mech, _tr in switchQuery:Iter() do
        if targetIndex == nil or targetIndex == 0 or mech.SwitchIndex == targetIndex then
            ActivateSwitch(entity)
        end
    end
end

ui.onAction("ShowcaseActivateSwitch", function(event)
    if event.event ~= "Click" or state.gateOpened or state.gateLifting then
        return
    end
    RememberActionButton(event.pageInstance, event.nodeKey)
    ActivateSwitchByIndex(nil)
end)

local function DamageGuardians()
    for entity, _bt, _health, _tr in guardianQuery:Iter() do
        if Health and Health.Damage then
            Health.Damage(entity:GetID(), 55.0, 0)
        end
    end
end

local function ResetArena()
    local doorToReset: Entity? = nil
    for entity, mech, _tr in switchQuery:Iter() do
        mech.IsActivated = false
        local mesh = entity:GetComponent(Comp.MeshRenderer)
        if mesh then
            mesh.Color = IDLE_SWITCH_COLOR
        end
        if not doorToReset and mech.TargetDoor and mech.TargetDoor:IsValid() then
            doorToReset = mech.TargetDoor
        end
    end

    if doorToReset and doorToReset:IsValid() then
        doorToReset:CancelTasks()
        local pos = doorToReset:GetPosition()
        doorToReset:SetPosition(pos.x, state.gateBaseY, pos.z)
    end

    for _entity, spawner, _tr in encounterQuery:Iter() do
        spawner.EncounterActive = false
        local healStation = spawner.HealStation
        if healStation and healStation:IsValid() and SmartObject and SmartObject.Release then
            SmartObject.Release(healStation:GetID())
        end
    end

    for entity, bt, health, tr in guardianQuery:Iter() do
        health.CurrentHealth = health.MaxHealth
        health.IsDead = false
        bt.StateMachineState = 0
        bt.ExecutionTimer = 0.0
        bt.TargetEntity = 0
        if bt.BlackboardTag == 1 then
            tr.Location = vec3.new(-3.2, 0.9, -8.0)
            bt.BlackboardValue = 0.0
        else
            tr.Location = vec3.new(3.2, 0.9, -8.0)
            bt.BlackboardValue = math.pi
        end
    end

    state.switchesActive = 0
    state.gateOpened = false
    state.gateLifting = false
    state.gateCurrentY = state.gateBaseY
    state.gateElapsed = 0
    state.gateDelayRemaining = 0
    UpdateActionButton(state.actionLabel or "", false)
    state.actionPage = nil
    state.actionNode = nil
    state.actionLabel = nil
    state.actionDisabled = nil
    state.phase = "AwaitingSwitches"
    state.bannerText = "Step on both switches [1][2] or press [E]"
end

-- Level-scoped event watcher coroutine (owned by this ScriptScope; auto-cancelled on hot reload).
task.spawn(function()
    while true do
        local ok = task.waitForEvent("ArenaGateOpened", 30.0)
        if ok then
            state.gateOpenEvents += 1
            state.phase = "GuardiansAwake"
            ActivateEncounter()
        end
    end
end)

local resumeGate = state.gateLifting
local unlockCursor = false
ecs:AddStartupSystem("ScriptingShowcase_Start", function()
    SyncSwitchCounter()
    if not ui.isOpen() then
        ui.open("ui/showcase_actions.wui")
    end
    unlockCursor = ui.isOpen()
    for _, mech, _tr in switchQuery:Iter() do
        local door = mech.TargetDoor
        if door and door:IsValid() then
            if resumeGate and mech.SwitchIndex == state.gateSwitchIndex then
                -- Scope disposal cancelled the previous task. Resume its physical trajectory once.
                resumeGate = false
                BeginGateLift(door, mech.TriggerDelay, mech.LiftDuration, mech.OpenHeight, true)
                break
            elseif not state.gateLifting and not state.gateOpened then
                state.gateBaseY = door:GetPosition().y
                state.gateCurrentY = state.gateBaseY
                break
            end
        end
    end
    print("[ScriptingShowcase] Level script ready. Press [1]/[2]/[E] or click HUD buttons to trigger dual switches.")
end)

-- Physics trigger channel: stepping ExplorerPawn onto either pressure plate activates its SwitchMechanism.
ecs:OnTrigger(function(event: any)
    if event.phase ~= "Begin" or not event.sensor or not event.sensor:IsValid() then
        return
    end
    if event.sensor:HasComponent("Script::SwitchMechanism") then
        ActivateSwitch(event.sensor)
    end
end)

-- Dynamic script event channel: lets gameplay systems or headless tests trigger switches deterministically.
events.on("ShowcaseActivateSwitch", function(targetIndex: any)
    if type(targetIndex) == "number" then
        ActivateSwitchByIndex(targetIndex)
    else
        ActivateSwitchByIndex(nil)
    end
end)

events.on("ShowcaseDamageGuardians", function()
    DamageGuardians()
end)

events.on("ShowcaseResetArena", function()
    ResetArena()
end)

-- Main per-frame update: handles interactive keys, ExplorerPawn movement, and dual Guardian AI loop.
ecs:AddSystem("ScriptingShowcase_Update", function(dt: number)
    if unlockCursor then
        -- Runtime applies its default cursor capture after loading the level.
        Input.SetCursorLocked(false)
        unlockCursor = false
    end
    if Input and Input.IsKeyPressed then
        local keyE = Input.IsKeyPressed(69) or Input.IsKeyPressed("E")
        if keyE and not state.lastKeyE then
            ActivateSwitchByIndex(nil)
        end
        state.lastKeyE = keyE

        local key1 = Input.IsKeyPressed(49) or Input.IsKeyPressed("1")
        if key1 and not state.lastKey1 then
            ActivateSwitchByIndex(1)
        end
        state.lastKey1 = key1

        local key2 = Input.IsKeyPressed(50) or Input.IsKeyPressed("2")
        if key2 and not state.lastKey2 then
            ActivateSwitchByIndex(2)
        end
        state.lastKey2 = key2

        local keyH = Input.IsKeyPressed(72) or Input.IsKeyPressed("H")
        if keyH and not state.lastKeyH then
            DamageGuardians()
        end
        state.lastKeyH = keyH

        local keyR = Input.IsKeyPressed(82) or Input.IsKeyPressed("R")
        if keyR and not state.lastKeyR then
            ResetArena()
        end
        state.lastKeyR = keyR

        -- Optional WASD probe movement for ExplorerPawn
        local moveX = 0.0
        local moveZ = 0.0
        if Input.IsKeyPressed(65) or Input.IsKeyPressed("A") then moveX -= 1.0 end
        if Input.IsKeyPressed(68) or Input.IsKeyPressed("D") then moveX += 1.0 end
        if Input.IsKeyPressed(87) or Input.IsKeyPressed("W") then moveZ -= 1.0 end
        if Input.IsKeyPressed(83) or Input.IsKeyPressed("S") then moveZ += 1.0 end
        if moveX ~= 0.0 or moveZ ~= 0.0 then
            local pawn = ecs:FindByTag("ExplorerPawn")
            if pawn and pawn:IsValid() then
                local moveDir = vec3.new(moveX, 0.0, moveZ):normalize()
                local nextPos = pawn:GetPosition() + moveDir * (5.5 * dt)
                pawn:SetPosition(nextPos)
            end
        end
    end

    -- Read EncounterSpawner via persistent Entity references (no FindByTag).
    local encounterActive = false
    local patrolCenter = vec3.new(0.0, 0.9, -8.0)
    local patrolSpeed = 3.5
    local healStation: Entity? = nil

    for _entity, spawner, _tr in encounterQuery:Iter() do
        encounterActive = spawner.EncounterActive
        patrolSpeed = math.max(0.5, spawner.PatrolSpeed)
        local anchor = spawner.PatrolAnchor
        if anchor and anchor:IsValid() then
            patrolCenter = anchor:GetPosition()
        end
        if spawner.HealStation and spawner.HealStation:IsValid() then
            healStation = spawner.HealStation
        end
        break
    end

    if not encounterActive then
        return
    end

    for entity, bt, health, tr in guardianQuery:Iter() do
        if bt.Enabled == 0 or health.IsDead then
            continue
        end

        local curPos = tr.Location
        local needsHeal = health.CurrentHealth < GUARDIAN_LOW_HP_THRESHOLD
        if needsHeal and healStation and healStation:IsValid() then
            local targetPos = healStation:GetPosition()
            if SmartObject and SmartObject.GetPosition then
                local slot = SmartObject.GetPosition(healStation:GetID())
                if slot and slot.x then
                    targetPos = vec3.new(slot.x, curPos.y, slot.z)
                end
            end

            local flatDelta = vec3.new(targetPos.x - curPos.x, 0.0, targetPos.z - curPos.z)
            local dist = flatDelta:length()
            if dist > 0.45 then
                bt.StateMachineState = 1 -- Seeking heal station
                local step = math.min(dist, patrolSpeed * dt)
                local dir = flatDelta:normalize()
                tr.Location = curPos + dir * step
            else
                bt.StateMachineState = 2 -- Healing at SmartObject
                if SmartObject and SmartObject.Claim and SmartObject.Use then
                    local soId = healStation:GetID()
                    local st = SmartObject.GetState(soId)
                    if st == 0 then
                        SmartObject.Claim(soId, entity:GetID())
                        SmartObject.Use(soId, entity:GetID())
                    end
                end
                health.CurrentHealth = math.min(health.MaxHealth, health.CurrentHealth + HEAL_RATE * dt)
                if health.CurrentHealth >= health.MaxHealth - 0.01 then
                    if SmartObject and SmartObject.Release then
                        SmartObject.Release(healStation:GetID())
                    end
                    bt.StateMachineState = 0
                end
            end
        else
            -- Orbit around PatrolAnchor using native immutable vector arithmetic
            bt.StateMachineState = 0
            local angularSpeed = patrolSpeed / PATROL_RADIUS
            local angle = bt.BlackboardValue + angularSpeed * dt
            bt.BlackboardValue = angle
            local orbitPos = vec3.new(
                patrolCenter.x + math.cos(angle) * PATROL_RADIUS,
                curPos.y,
                patrolCenter.z + math.sin(angle) * PATROL_RADIUS
            )
            tr.Location = orbitPos
        end
    end
end, Phase.Update)

-- Immediate-mode HUD overlay for interactive verification & creator showcase
ui.onDraw(function()
    local panelX = 16
    local panelY = 16
    local panelW = 340
    local panelH = 212

    ui.panel(panelX, panelY, panelW, panelH, "Scripting Showcase HUD")
    ui.text(panelX + 12, panelY + 32, "Phase: " .. tostring(state.phase), 14, "#E2E8F0FF")
    ui.text(panelX + 12, panelY + 52,
        string.format("Switches: %d / 2   |   Gate Y: %.2fm", state.switchesActive, state.gateCurrentY),
        13, "#93C5FDFF")

    local gateProgress = math.clamp((state.gateCurrentY - state.gateBaseY) / math.max(0.01, state.gateOpenHeight), 0.0, 1.0)
    ui.progressBar(panelX + 12, panelY + 74, panelW - 24, 10, gateProgress, "#22C55EFF", "#1E293BFF", 4)

    local hpSummary = ""
    for entity, _bt, health, _tr in guardianQuery:Iter() do
        if #hpSummary > 0 then
            hpSummary ..= "  |  "
        end
        hpSummary ..= string.format("%s: %.0f/%.0f", entity:GetName(), health.CurrentHealth, health.MaxHealth)
    end
    if #hpSummary == 0 then
        hpSummary = "Guardians: Idle"
    end
    ui.text(panelX + 12, panelY + 92, hpSummary, 13, "#CBD5E1FF")
    ui.text(panelX + 12, panelY + 112, tostring(state.bannerText), 12, "#FDE68AFF")

    local btnY = panelY + 138
    ui.text(panelX + 12, btnY + 6, "[E] Activate switches", 13, "#93C5FDFF")
    if ui.button("showcase_damage", panelX + 172, btnY, 156, 28, "Damage Guardians") then
        DamageGuardians()
    end
    if ui.button("showcase_reset", panelX + 12, btnY + 36, panelW - 24, 28, "Reset Arena") then
        ResetArena()
    end
end)
