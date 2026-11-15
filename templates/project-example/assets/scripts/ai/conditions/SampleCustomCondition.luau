-- =============================================================================
-- =============================================================================
--
--
--
--
-- =============================================================================

local SampleCustomCondition = {}

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
SampleCustomCondition.Name = "SampleCustomCondition"
SampleCustomCondition.DisplayName = "Target Validity & Distance Condition"
SampleCustomCondition.Description = "Example predicate: verify that the blackboard target is alive and within alert range."
SampleCustomCondition.Category = "Perception / Combat"

SampleCustomCondition.DefaultParams = {
    MaxDistance = 15.0,
    CheckTargetAlive = true,
    HealthThreshold = 100.0,
}

-- -----------------------------------------------------------------------------
-- -----------------------------------------------------------------------------
---
function SampleCustomCondition.Evaluate(entity, btComponent, blackboard)
    if not entity or not entity:IsValid() or not btComponent then
        return false
    end

    if blackboard and blackboard.IsAiDisabled == true then
        return false
    end

    local targetEntityId = btComponent.TargetEntity
    if not targetEntityId or targetEntityId == 0 or targetEntityId == 4294967295 then
        if blackboard and blackboard.TargetEntityId and blackboard.TargetEntityId ~= 0 then
            targetEntityId = blackboard.TargetEntityId
        else
            return false
        end
    end

    local selfTransform = entity:GetComponent("TransformComponent")
    if not selfTransform then
        return false
    end

    local checkAlive = (blackboard and blackboard.CheckTargetAlive)
    if checkAlive == nil then
        checkAlive = SampleCustomCondition.DefaultParams.CheckTargetAlive
    end

    if checkAlive and Health and Health.Get then
        local healthInfo = Health:Get(targetEntityId)
        if healthInfo and healthInfo.IsDead then
            return false
        end
    end

    local maxDist = (blackboard and blackboard.AggroDistance)
        or (blackboard and blackboard.MaxDistance)
        or SampleCustomCondition.DefaultParams.MaxDistance

    local maxDistSq = maxDist * maxDist

    local targetPos = nil
    if SmartObject and SmartObject.GetPosition then
        local soPos = SmartObject:GetPosition(targetEntityId)
        if soPos and soPos.x then
            targetPos = soPos
        end
    end

    if not targetPos and btComponent.BlackboardTargetPos then
        targetPos = btComponent.BlackboardTargetPos
    end

    if targetPos then
        local selfPos = selfTransform.Location
        local dx = selfPos.x - targetPos.x
        local dy = selfPos.y - targetPos.y
        local dz = selfPos.z - targetPos.z

        local distSq = dx * dx + dy * dy + dz * dz
        if distSq > maxDistSq then
            return false
        end
    end

    local selfHealth = entity:GetComponent("HealthComponent")
    if selfHealth and selfHealth.IsDead then
        return false
    end

    if btComponent.BlackboardTag ~= 0 and blackboard and blackboard.StrictTagMatching then
        return false
    end

    return true
end

return SampleCustomCondition
