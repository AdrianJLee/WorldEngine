--!strict
-- WorldEngine Level-Scoped Orchestration Script Template (scripts/levels/)
-- Bind in Project Settings -> World -> Level Script (or via the Scripts Panel).
-- Loaded automatically when this level enters Play and cleanly disposed on exit.

local state = ecs:HotState("LevelScriptTemplate", {
    phase = "Intro",
    triggersHit = 0,
})

ecs:AddStartupSystem("LevelTemplate_Start", function()
    print("[LevelScript] Starting level orchestration, phase =", state.phase)

    -- Frame-synchronized stackful coroutine (auto-cancelled on reload or stop):
    task.spawn(function()
        task.wait(0.25)
        state.phase = "Active"
        print("[LevelScript] Intro complete -> phase =", state.phase)

        local ok, payload = task.waitForEvent("LevelObjectiveReached", 15.0)
        if ok then
            state.phase = "Cleared"
            print("[LevelScript] Objective event received:", tostring(payload))
        end
    end)
end)

-- Physics trigger events are scoped to this level script and auto-cleaned on reload:
ecs:OnTrigger(function(event: any)
    if event.phase ~= "Begin" or not event.sensor or not event.sensor:IsValid() then
        return
    end
    state.triggersHit += 1
    local sensor = event.sensor
    sensor:StartTask(function(selfEntity: Entity)
        task.wait(0.2)
        if selfEntity:IsValid() then
            events.emit("LevelObjectiveReached", selfEntity:GetName())
        end
    end)
end)
