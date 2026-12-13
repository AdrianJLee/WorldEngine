--!strict
-- WorldEngine Behavior Tree Script Action Template (scripts/ai/actions/)
-- Bind this script path on a BehaviorTree ScriptAction node.
-- Lifecycle contract:
--   OnEnter(entity, bt, blackboard)
--   OnTick(entity, bt, blackboard, dt) -> "Running" | "Success" | "Failure"
--   OnExit(entity, bt, blackboard, reason) -- reason: "Completed" | "Failure" | "Aborted"

local AiAction = {}

AiAction.Name = "AiActionTemplate"
AiAction.DefaultConfig = {
    MoveSpeed = 3.5,
    ArrivalTolerance = 0.35,
    Timeout = 8.0,
}

function AiAction.OnEnter(entity: Entity, bt: any, blackboard: any)
    if bt then
        bt.ExecutionTimer = 0.0
    end
    if blackboard then
        blackboard.ActionElapsed = 0.0
    end
end

function AiAction.OnTick(entity: Entity, bt: any, blackboard: any, dt: number): string
    if not entity or not entity:IsValid() or not bt then
        return "Failure"
    end

    local transform = entity:GetComponent(Comp.Transform)
    if not transform then
        return "Failure"
    end

    local elapsed = ((blackboard and blackboard.ActionElapsed) or bt.ExecutionTimer or 0.0) + dt
    bt.ExecutionTimer = elapsed
    if blackboard then
        blackboard.ActionElapsed = elapsed
    end

    local timeout = (blackboard and blackboard.MaxActionDuration) or AiAction.DefaultConfig.Timeout
    if elapsed >= timeout then
        return "Failure"
    end

    local target = (blackboard and blackboard.MoveTargetPos) or bt.BlackboardTargetPos
    if not target then
        return "Failure"
    end

    local currentPos = transform.Location
    local delta = target - currentPos
    local flatDelta = vec3.new(delta.x, 0.0, delta.z)
    local dist = flatDelta:length()

    local tolerance = (blackboard and blackboard.ArrivalTolerance) or AiAction.DefaultConfig.ArrivalTolerance
    if dist <= tolerance then
        return "Success"
    end

    local speed = (blackboard and blackboard.MoveSpeed) or AiAction.DefaultConfig.MoveSpeed
    local step = math.min(dist, speed * dt)
    local dir = flatDelta:normalize()
    transform.Location = currentPos + dir * step

    return "Running"
end

function AiAction.OnExit(entity: Entity, bt: any, blackboard: any, reason: string)
    if bt then
        bt.ExecutionTimer = 0.0
    end
    if blackboard then
        blackboard.ActionElapsed = 0.0
    end
end

return AiAction
