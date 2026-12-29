-- =============================================================================
-- =============================================================================
--      - StateMachineState: 0 = Patrolling, 1 = SeekingSmartObject, 2 = Interacting, 3 = CoolingDown
-- =============================================================================

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
local FsmState = {
    Patrolling = 0,
    SeekingSmartObject = 1,
    Interacting = 2,
    CoolingDown = 3,
}

local FsmStateNames = {
    [0] = "Patrolling",
    [1] = "Seeking Smart Object (medical station)",
    [2] = "Interacting (healing)",
    [3] = "Cooling Down",
}

local PATROL_SPEED = 2.0
local PATROL_LEFT_LIMIT = -3.0
local PATROL_RIGHT_LIMIT = 3.0
local SEEK_SPEED = 3.0
local INTERACT_DURATION = 2.0
local ARRIVAL_DISTANCE = 0.4
local LOW_HEALTH_THRESHOLD = 60.0
local HEAL_AMOUNT = 60.0

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local SampleCustomAction = nil
local SampleCustomCondition = nil
if ecs and type(ecs.RequireLib) == "function" then
    local okAct, actMod = pcall(function() return ecs:RequireLib("ai/actions/SampleCustomAction") end)
    if okAct and type(actMod) == "table" then
        SampleCustomAction = actMod
    end
    local okCond, condMod = pcall(function() return ecs:RequireLib("ai/conditions/SampleCustomCondition") end)
    if okCond and type(condMod) == "table" then
        SampleCustomCondition = condMod
    end
end

local inScope: boolean? = nil
local lastHKey = false
local lastRKey = false
local logTimer = 0.0
local printedStartup = false

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
ecs:AddSystem("SmartObjectBehaviorDemoSystem", "Update", function(dt: number)
    if inScope == nil then
        inScope = SceneScope and SceneScope.owns("SmartObject Demo Stage") or false
    end
    if not inScope then
        return
    end
    local agentQuery = ecs:Query({ "BehaviorTreeComponent", "TransformComponent" })
    if agentQuery:Count() == 0 then
        return
    end

    if not printedStartup then
        printedStartup = true
        print("[M3-AI-DEMO] ════════════════════════════════════════════════════════════════")
        print("[M3-AI-DEMO] Smart Object + Behavior Tree + FSM demo started")
        print("[M3-AI-DEMO] Architecture: 100% Pure ECS; state lives in BehaviorTreeComponent, no global closures")
        print("[M3-AI-DEMO] Controls:")
        print("[M3-AI-DEMO]   [H] -> Deal 50 damage to the AI agent and trigger the low-health emergency branch")
        print("[M3-AI-DEMO]   [R] -> Restore the AI agent to 100 health")
        print("[M3-AI-DEMO] ════════════════════════════════════════════════════════════════")
    end

    local hDown = false
    local rDown = false
    if Input and Input.IsKeyPressed then
        hDown = Input.IsKeyPressed(72) or Input.IsKeyPressed("H")
        rDown = Input.IsKeyPressed(82) or Input.IsKeyPressed("R")
    end

    if hDown and not lastHKey then
        agentQuery:Each(function(e, bt, tr)
            local agentId = e:GetID()
            local dealt = Health.Damage(agentId, 50.0, 0)
            local info = Health.Get(agentId)
            print(string.format("[M3-AI-DEMO] >>> [H] dealt %.1f damage! Agent [ID: %d] health: %.1f",
                dealt, agentId, info and info.CurrentHealth or 0.0))
        end)
    end
    lastHKey = hDown

    if rDown and not lastRKey then
        agentQuery:Each(function(e, bt, tr)
            local agentId = e:GetID()
            Health.Heal(agentId, 100.0)
            local info = Health.Get(agentId)
            print(string.format("[M3-AI-DEMO] >>> [R] Agent [ID: %d] health restored: %.1f",
                agentId, info and info.CurrentHealth or 100.0))
        end)
    end
    lastRKey = rDown

    agentQuery:Each(function(e, bt, tr)
        if bt.Enabled == 0 then
            return
        end
        -- The sample FSM augments the demo's built-in tree only. A custom
        -- binding owns movement, timing, and status through its own actions.
        if bt.TreeAssetId ~= 1 and e:HasComponent("BehaviorTreeBindingComponent") then
            return
        end

        local agentId = e:GetID()
        local healthInfo = Health.Get(agentId)
        local currentHealth = healthInfo and healthInfo.CurrentHealth or 100.0

        local state = bt.StateMachineState

        if state == FsmState.Patrolling then
            if currentHealth < LOW_HEALTH_THRESHOLD then
                local bestSoId = nil
                local bestDistSq = 999999.0
                local bestSlotPos = nil

                local soQuery = ecs:Query({ "SmartObjectComponent", "TransformComponent" })
                soQuery:Each(function(soEntity, soComp, soTr)
                    local soId = soEntity:GetID()
                    local tagComp = soEntity:GetComponent("TagComponent")
                    local isHealthStation = (tagComp and tagComp.Tag == "Smart Health Station") 
                    if isHealthStation and soComp.Enabled then
                        local s = SmartObject.GetState(soId)
                        if s == 0 then -- 0 = Available
                            local pos = SmartObject.GetPosition(soId)
                            local dx = pos.x - tr.Location.x
                            local dz = pos.z - tr.Location.z
                            local distSq = dx * dx + dz * dz
                            if distSq < bestDistSq then
                                bestDistSq = distSq
                                bestSoId = soId
                                bestSlotPos = pos
                            end
                        end
                    end
                end)

                if bestSoId ~= nil and bestSlotPos ~= nil then
                    local claimed = SmartObject.Claim(bestSoId, agentId)
                    if claimed or SmartObject.GetState(bestSoId) == 1 then
                        bt.TargetEntity = bestSoId
                        bt.BlackboardTargetPos = vec3.new(bestSlotPos.x, bestSlotPos.y, bestSlotPos.z)
                        bt.StateMachineState = FsmState.SeekingSmartObject
                        bt.ExecutionTimer = 0.0
                        bt.Status = 1 -- Running
                        print(string.format("[AI-BT] >> Decision: low-health emergency! Reserved medical station [ID: %d], slot=(%.2f, %.2f, %.2f)",
                            bestSoId, bestSlotPos.x, bestSlotPos.y, bestSlotPos.z))
                        return
                    end
                end
            end

            bt.StateMachineState = FsmState.Patrolling
            bt.TargetEntity = 0
            local dir = bt.BlackboardValue
            if dir ~= 1.0 and dir ~= -1.0 then
                dir = 1.0
            end

            local loc = tr.Location
            local newX = loc.x + dir * PATROL_SPEED * dt
            if newX > PATROL_RIGHT_LIMIT then
                newX = PATROL_RIGHT_LIMIT
                dir = -1.0
            elseif newX < PATROL_LEFT_LIMIT then
                newX = PATROL_LEFT_LIMIT
                dir = 1.0
            end
            bt.BlackboardValue = dir
            tr.Location = vec3.new(newX, loc.y, loc.z)
            bt.Status = 2 -- Success

        elseif state == FsmState.SeekingSmartObject then
            if bt.TargetEntity == 0 then
                bt.StateMachineState = FsmState.Patrolling
                bt.Status = 3 -- Failure
                return
            end

            local targetPos = bt.BlackboardTargetPos
            local loc = tr.Location
            local dx = targetPos.x - loc.x
            local dz = targetPos.z - loc.z
            local dist = math.sqrt(dx * dx + dz * dz)

            if dist > ARRIVAL_DISTANCE then
                local moveStep = SEEK_SPEED * dt
                local step = math.min(dist, moveStep)
                tr.Location = vec3.new(loc.x + (dx / dist) * step, loc.y, loc.z + (dz / dist) * step)
                bt.Status = 1 -- Running
            else
                local used = SmartObject.Use(bt.TargetEntity, agentId)
                if used or SmartObject.GetState(bt.TargetEntity) == 2 then
                    bt.StateMachineState = FsmState.Interacting
                    bt.ExecutionTimer = 0.0
                    bt.Status = 1 -- Running
                    print("[AI-BT] >> Reached slot! Entering InUse and starting healing...")
                else
                    bt.StateMachineState = FsmState.Patrolling
                    bt.TargetEntity = 0
                    bt.ExecutionTimer = 0.0
                    bt.Status = 3 -- Failure
                end
            end

        elseif state == FsmState.Interacting then
            bt.ExecutionTimer = bt.ExecutionTimer + dt
            if bt.ExecutionTimer < INTERACT_DURATION then
                bt.Status = 1 -- Running
            else
                Health.Heal(agentId, HEAL_AMOUNT)
                if SampleCustomAction and type(SampleCustomAction.OnExit) == "function" then
                    SampleCustomAction.OnExit(e, bt, nil, "Completed")
                end
                if bt.TargetEntity ~= 0 then
                    SmartObject.Release(bt.TargetEntity)
                end

                local curHp = 0.0
                local updatedInfo = Health.Get(agentId)
                if updatedInfo then
                    curHp = updatedInfo.CurrentHealth
                end
                print(string.format("[AI-BT] >> Healing complete! Health restored to %.1f; smart object on cooldown; NPC resumes patrol", curHp))

                bt.TargetEntity = 0
                bt.ExecutionTimer = 0.0
                bt.StateMachineState = FsmState.CoolingDown
                bt.Status = 2 -- Success
            end

        elseif state == FsmState.CoolingDown then
            bt.StateMachineState = FsmState.Patrolling
            bt.ExecutionTimer = 0.0
            bt.TargetEntity = 0
            bt.Status = 2 -- Success
        end
    end)

    logTimer = logTimer + dt
    if logTimer >= 2.5 then
        logTimer = 0.0

        local soStateStr = "N/A"
        local soQuery = ecs:Query({ "SmartObjectComponent", "TagComponent" })
        soQuery:Each(function(soEntity, soComp, tagComp)
            if tagComp.Tag == "Smart Health Station"  then
                local s = SmartObject.GetState(soEntity:GetID())
                if s == 0 then soStateStr = "Available"
                elseif s == 1 then soStateStr = "Claimed"
                elseif s == 2 then soStateStr = "InUse"
                elseif s == 3 then soStateStr = "Cooldown"
                end
            end
        end)

        agentQuery:Each(function(e, bt, tr)
            local agentId = e:GetID()
            local hpStr = "N/A"
            local info = Health.Get(agentId)
            if info then
                hpStr = string.format("%.0f/%.0f", info.CurrentHealth, info.MaxHealth)
            end
            local stateStr = FsmStateNames[bt.StateMachineState] or string.format("Unknown(%d)", bt.StateMachineState)
            print(string.format("[AI-HUD] NPC [ID: %d] state: [%s] | health: [%s] | medical station: [%s]",
                agentId, stateStr, hpStr, soStateStr))
        end)
    end
end)

ecs:AddTeardownSystem("SmartObjectBehaviorDemoTeardown", function()
    inScope = nil
    lastHKey = false
    lastRKey = false
    logTimer = 0.0
    printedStartup = false
end)
