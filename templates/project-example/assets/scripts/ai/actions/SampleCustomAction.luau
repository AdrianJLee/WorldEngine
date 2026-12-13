-- =============================================================================
-- =============================================================================
--
--
--      - OnEnter(entity, btComponent, blackboard)
--      - OnTick(entity, btComponent, blackboard, dt) -> NodeStatus ("Running" | "Success" | "Failure")
--      - OnExit(entity, btComponent, blackboard, reason)
--
-- =============================================================================

local SampleCustomAction = {}

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
SampleCustomAction.NodeStatus = {
    Success = "Success",
    Failure = "Failure",
    Running = "Running",
}

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
SampleCustomAction.Name = "SampleCustomAction"
SampleCustomAction.DisplayName = "Move & Heal Action"
SampleCustomAction.Description = "Example action: move smoothly to the blackboard target and regenerate health while moving."
SampleCustomAction.Category = "Combat / Movement"

SampleCustomAction.DefaultConfig = {
    MoveSpeed = 3.5,
    ArrivalTolerance = 0.4,
    HealRate = 15.0,
    Timeout = 10.0,
}

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
---
function SampleCustomAction.OnEnter(entity, btComponent, blackboard)
    if btComponent then
        btComponent.ExecutionTimer = 0.0
        btComponent.StateMachineState = 1
    end

    if not entity or not entity:IsValid() then
        warn(string.format("[%s] OnEnter: invalid Entity handle!", SampleCustomAction.Name))
        return
    end

    local transform = entity:GetComponent("TransformComponent")
    if not transform then
        warn(string.format("[%s] OnEnter: Entity [ID: %s] has no TransformComponent; the action cannot run!",
            SampleCustomAction.Name, tostring(entity:GetID())))
        return
    end

    local targetPos = nil
    if blackboard and blackboard.MoveTargetPos then
        targetPos = blackboard.MoveTargetPos
    elseif btComponent and btComponent.BlackboardTargetPos then
        targetPos = btComponent.BlackboardTargetPos
    end

    if (not blackboard or not blackboard.MoveTargetPos)
        and btComponent and btComponent.TargetEntity and btComponent.TargetEntity ~= 0 then
        if SmartObject and SmartObject.GetPosition then
            local p = SmartObject:GetPosition(btComponent.TargetEntity)
            if p and p.x and (p.x ~= 0.0 or p.y ~= 0.0 or p.z ~= 0.0) then
                local slotVec = vec3.new(p.x, p.y, p.z)
                targetPos = slotVec
                btComponent.BlackboardTargetPos = slotVec
            end
        end
    end

    --     SampleCustomAction.Name, entity:GetID(),
    --     targetPos and targetPos.x or 0.0,
    --     targetPos and targetPos.y or 0.0,
    --     targetPos and targetPos.z or 0.0))
end

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
---
---@return string NodeStatus ("Running" | "Success" | "Failure")
function SampleCustomAction.OnTick(entity, btComponent, blackboard, dt)
    local NodeStatus = SampleCustomAction.NodeStatus

    if not entity or not entity:IsValid() or not btComponent then
        return NodeStatus.Failure
    end

    local transform = entity:GetComponent("TransformComponent")
    if not transform then
        return NodeStatus.Failure
    end

    local currentTimer = btComponent.ExecutionTimer + dt
    btComponent.ExecutionTimer = currentTimer

    local timeoutLimit = (blackboard and blackboard.MaxActionDuration) or SampleCustomAction.DefaultConfig.Timeout
    if currentTimer >= timeoutLimit then
        --     SampleCustomAction.Name, entity:GetID(), currentTimer, timeoutLimit))
        return NodeStatus.Failure
    end

    local target = (blackboard and blackboard.MoveTargetPos) or btComponent.BlackboardTargetPos
    if not target then
        return NodeStatus.Failure
    end

    local currentPos = transform.Location
    local dx = target.x - currentPos.x
    local dz = target.z - currentPos.z
    local distSq = dx * dx + dz * dz

    local tolerance = (blackboard and blackboard.ArrivalTolerance) or SampleCustomAction.DefaultConfig.ArrivalTolerance
    if distSq <= (tolerance * tolerance) then
        btComponent.StateMachineState = 0
        return NodeStatus.Success
    end

    local dist = math.sqrt(distSq)
    local speed = (blackboard and blackboard.MoveSpeed) or SampleCustomAction.DefaultConfig.MoveSpeed
    local step = speed * dt
    if step > dist then
        step = dist
    end

    local dirX = dx / dist
    local dirZ = dz / dist
    local loc = transform.Location
    transform.Location = vec3.new(loc.x + dirX * step, loc.y, loc.z + dirZ * step)

    local yawRad = math.atan2(dirX, dirZ)
    if quat and quat.fromEuler then
        transform.Rotation = quat.fromEuler(0.0, yawRad * (180.0 / math.pi), 0.0)
    end

    local health = entity:GetComponent("HealthComponent")
    if health and health.CurrentHealth and health.MaxHealth then
        if not health.IsDead and health.CurrentHealth < health.MaxHealth then
            local healStep = SampleCustomAction.DefaultConfig.HealRate * dt
            health.CurrentHealth = math.min(health.MaxHealth, health.CurrentHealth + healStep)
            btComponent.BlackboardValue = health.CurrentHealth
        end
    end

    return NodeStatus.Running
end

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
---
function SampleCustomAction.OnExit(entity, btComponent, blackboard, reason)
    if btComponent then
        btComponent.StateMachineState = 0
        btComponent.ExecutionTimer = 0.0
    end

    if blackboard and blackboard.TransientNavPath then
        blackboard.TransientNavPath = nil
    end

    --     SampleCustomAction.Name,
    --     entity and tostring(entity:GetID()) or "Unknown",
    --     tostring(reason)))
end

return SampleCustomAction
