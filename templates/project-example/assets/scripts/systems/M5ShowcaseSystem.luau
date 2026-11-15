-- =============================================================================
-- =============================================================================
-- =============================================================================

local initialized = false
local fireEmitterEntity = nil
local fireEmitterId = nil

local sparkEmitterEntity = nil
local sparkEmitterId = nil

local bouncerEntity = nil
local bouncerId = nil

local curveTime = 0.0
local curveDuration = 1.6

local lastSpaceKey = false
local lastKey1 = false
local lastKey2 = false
local lastKey3 = false

local is2DLocked = false
local currentRate = 80.0
local logTimer = 0.0

local function EvaluateBounceEase(t: number): number
    t = math.clamp(t, 0.0, 1.0)
    if t < (1.0 / 2.75) then
        return 7.5625 * t * t
    elseif t < (2.0 / 2.75) then
        t = t - (1.5 / 2.75)
        return 7.5625 * t * t + 0.75
    elseif t < (2.5 / 2.75) then
        t = t - (2.25 / 2.75)
        return 7.5625 * t * t + 0.9375
    else
        t = t - (2.625 / 2.75)
        return 7.5625 * t * t + 0.984375
    end
end

ecs:AddSystem("M5ShowcaseSystem", "Update", function(dt: number)
    if not fireEmitterEntity and not sparkEmitterEntity and not bouncerEntity then
        local q = ecs:Query({ "TagComponent", "TransformComponent" })
        q:Each(function(e, tag, tr)
            if tag.Tag == "Fire Particle Emitter" then
                fireEmitterEntity = e
                fireEmitterId = e:GetID()
            elseif tag.Tag == "Spark Fountain Emitter" then
                sparkEmitterEntity = e
                sparkEmitterId = e:GetID()
            elseif tag.Tag == "Curve Animated Bouncer" then
                bouncerEntity = e
                bouncerId = e:GetID()
            end
        end)

        if not fireEmitterEntity and not sparkEmitterEntity and not bouncerEntity then
            return
        end

        if not initialized then
            initialized = true
            print("[M5-SHOWCASE] ════════════════════════════════════════════════════════════════")
            print("[M5-SHOWCASE] Milestone M5 particle system and editor toolkit demo started")
            if fireEmitterId then print(string.format("[M5-SHOWCASE] Found flame emitter [ID: %d]", fireEmitterId)) end
            if sparkEmitterId then print(string.format("[M5-SHOWCASE] Found spark fountain emitter [ID: %d]", sparkEmitterId)) end
            if bouncerId then print(string.format("[M5-SHOWCASE] Found curve-animated bouncer [ID: %d]", bouncerId)) end
            print("[M5-SHOWCASE] Controls:")
            print("[M5-SHOWCASE]   [Space] -> burst 80 particles")
            print("[M5-SHOWCASE]   [1] -> increase emission rate (+30/s)")
            print("[M5-SHOWCASE]   [2] -> decrease emission rate (-30/s)")
            print("[M5-SHOWCASE]   [3] -> toggle 2D XY lock / 3D free-space simulation")
            print("[M5-SHOWCASE]   [Window menu] -> open Curve Editor and Selection Filter")
            print("[M5-SHOWCASE] ════════════════════════════════════════════════════════════════")
        end
    end

    logTimer = logTimer + dt
    curveTime = curveTime + dt
    if curveTime > curveDuration then
        curveTime = curveTime - curveDuration
    end

    local spaceDown = false
    if Input.IsKeyPressed then
        spaceDown = Input.IsKeyPressed(32) or Input.IsKeyPressed("Space")
    end
    if spaceDown and not lastSpaceKey then
        if sparkEmitterId then
            Particle.Emit(sparkEmitterId, 80)
            print("[M5-SHOWCASE] >>> [Space] spark emitter burst 80 particles!")
        end
    end
    lastSpaceKey = spaceDown

    local key1Down = false
    if Input.IsKeyPressed then
        key1Down = Input.IsKeyPressed(49) or Input.IsKeyPressed("1")
    end
    if key1Down and not lastKey1 then
        currentRate = math.min(currentRate + 30.0, 500.0)
        if fireEmitterId then
            Particle.SetEmissionRate(fireEmitterId, currentRate)
            print(string.format("[M5-SHOWCASE] >>> [1] flame emission rate: %.1f particles/s", currentRate))
        end
    end
    lastKey1 = key1Down

    local key2Down = false
    if Input.IsKeyPressed then
        key2Down = Input.IsKeyPressed(50) or Input.IsKeyPressed("2")
    end
    if key2Down and not lastKey2 then
        currentRate = math.max(currentRate - 30.0, 10.0)
        if fireEmitterId then
            Particle.SetEmissionRate(fireEmitterId, currentRate)
            print(string.format("[M5-SHOWCASE] >>> [2] flame emission rate: %.1f particles/s", currentRate))
        end
    end
    lastKey2 = key2Down

    local key3Down = false
    if Input.IsKeyPressed then
        key3Down = Input.IsKeyPressed(51) or Input.IsKeyPressed("3")
    end
    if key3Down and not lastKey3 then
        is2DLocked = not is2DLocked
        if fireEmitterId then
            Particle.SetLockToXY(fireEmitterId, is2DLocked)
        end
        if sparkEmitterId then
            Particle.SetLockToXY(sparkEmitterId, is2DLocked)
        end
        print(string.format("[M5-SHOWCASE] >>> [3] particle space mode: %s",
            is2DLocked and "2D (XY plane locked, Z=0)" or "3D (free space)"))
    end
    lastKey3 = key3Down

    if bouncerEntity then
        local tr = bouncerEntity:GetComponent("TransformComponent")
        if tr then
            local normT = curveTime / curveDuration
            local bounceVal = EvaluateBounceEase(normT)
            local loc = tr.Location
            loc.y = 0.5 + bounceVal * 2.5
            tr.Location = loc

            local sc = tr.Scale
            if bounceVal < 0.1 then
                sc.x = 1.3
                sc.y = 0.7
                sc.z = 1.3
            else
                sc.x = 0.9
                sc.y = 1.15
                sc.z = 0.9
            end
            tr.Scale = sc
        end
    end

    if logTimer >= 2.5 then
        logTimer = 0.0
        local fireCount = fireEmitterId and Particle.GetActiveCount(fireEmitterId) or 0
        local sparkCount = sparkEmitterId and Particle.GetActiveCount(sparkEmitterId) or 0
        print(string.format("[M5-HUD] live particles: %d (flame: %d, sparks: %d) | rate: %.0f/s | space: %s",
            fireCount + sparkCount, fireCount, sparkCount, currentRate,
            is2DLocked and "2D plane" or "3D space"))
    end
end)

ecs:AddTeardownSystem("M5ShowcaseTeardown", function()
    fireEmitterEntity = nil
    fireEmitterId = nil
    sparkEmitterEntity = nil
    sparkEmitterId = nil
    bouncerEntity = nil
    bouncerId = nil
    initialized = false
end)
