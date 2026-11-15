-- =============================================================================
-- WorldEngine — Generic 3D Navigation & Multi-Level Architectural Showcase System
-- =============================================================================
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local AGENT_TAG = "Mannequin Agent"
local CAMERA_TAG = "Generic Navigation Camera"
local HALL_TAG = "Ground Floor Hall"
local STAIR_TAG = "Grand Staircase"
local BALCONY_TAG = "Second Floor Balcony"
local MUD_TAG = "Courtyard Mud Puddle"
local LANDING_PAD_TAG = "Jump Drop Landing Pad"

local BEACONS = {
    {
        Name = "2nd Floor Balcony (2F Balcony)",
        Pos = vec3.new(20.0, 3.0, 24.0),
        Floor = "2F",
        Description = "Open 2F balcony overlooking the ground hall, reached by an 8-step west staircase climbing 3 m",
    },
    {
        Name = "Courtyard Gate (Courtyard Gate)",
        Pos = vec3.new(20.0, 0.0, 36.0),
        Floor = "1F",
        Description = "North courtyard gate. The AI trades cost by taking the paved ring (0.5) instead of the mud (3.0).",
    },
    {
		Name = "Jump Landing Pad",
        Pos = vec3.new(20.0, 0.0, 14.0),
        Floor = "1F",
        Description = "Shock-absorbing pad under the 2F balcony; the AI jumps from the balcony edge on the off-mesh link.",
    },
    {
        Name = "Entrance Lobby (Entrance Lobby)",
        Pos = vec3.new(20.0, 0.0, 4.0),
        Floor = "1F",
        Description = "Open south lobby on the ground floor and the AI spawn for patrol and wander.",
    },
}

local OCCLUDERS = {
    { Name = "Pillar SW", Pos = vec3.new(11.0, 2.5, 11.0), Radius = 1.0 },
    { Name = "Pillar SE", Pos = vec3.new(29.0, 2.5, 11.0), Radius = 1.0 },
    { Name = "Pillar NW", Pos = vec3.new(11.0, 2.5, 29.0), Radius = 1.0 },
    { Name = "Pillar NE", Pos = vec3.new(29.0, 2.5, 29.0), Radius = 1.0 },
    { Name = "Partition West", X0 = 8.0, X1 = 18.0, Z = 31.0, HalfThick = 0.6 },
    { Name = "Partition East", X0 = 22.0, X1 = 32.0, Z = 31.0, HalfThick = 0.6 },
}

local initialized = false
local inScope = nil
local agentEntity = nil
local agentId = nil

local currentTargetIndex = 1
local agentStateText = "Initializing"
local lastEventText = "Ready. [1..4] navigate, [3] jump, [W] wander, [R] line-of-sight."
local lastEventTimer = 5.0

local wanderActive = false
local wanderTimer = 0.0
local wanderTarget = vec3.new(20.0, 0.0, 4.0)

local jumpingActive = false
local jumpProgress = 0.0
local jumpStartPos = vec3.new(20.0, 3.0, 17.5)
local jumpEndPos = vec3.new(20.0, 0.0, 14.0)

local losResults = {}
local losLastCheckTime = 0.0

local lastKey1 = false
local lastKey2 = false
local lastKey3 = false
local lastKey4 = false
local lastKeyW = false
local lastKeyR = false

local function DistPointToSegment2D(px, pz, ax, az, bx, bz)
    local abx = bx - ax
    local abz = bz - az
    local lenSq = abx * abx + abz * abz
    if lenSq < 1e-6 then
        local dx = px - ax
        local dz = pz - az
        return math.sqrt(dx * dx + dz * dz)
    end
    local t = math.max(0.0, math.min(1.0, ((px - ax) * abx + (pz - az) * abz) / lenSq))
    local closeX = ax + t * abx
    local closeZ = az + t * abz
    local dx = px - closeX
    local dz = pz - closeZ
    return math.sqrt(dx * dx + dz * dz)
end

local function PerformRaycast(startPos, endPos)
    for _, occ in ipairs(OCCLUDERS) do
        if occ.Radius then
            local dist = DistPointToSegment2D(occ.Pos.x, occ.Pos.z, startPos.x, startPos.z, endPos.x, endPos.z)
            if dist <= occ.Radius then
                return false, occ.Name, vec3.new(occ.Pos.x, 1.5, occ.Pos.z)
            end
        elseif occ.X0 then
            local zLine = occ.Z
            if (startPos.z - zLine) * (endPos.z - zLine) <= 0.0 and math.abs(endPos.z - startPos.z) > 1e-4 then
                local t = (zLine - startPos.z) / (endPos.z - startPos.z)
                local hitX = startPos.x + t * (endPos.x - startPos.x)
                if hitX >= occ.X0 and hitX <= occ.X1 then
                    return false, occ.Name, vec3.new(hitX, 1.5, zLine)
                end
            end
        end
    end
    return true, "CLEAR", endPos
end

local function EvaluateSurfaceType(pos)
    if pos.y >= 2.2 then
        if pos.z >= 20.0 and pos.x >= 16.0 and pos.x <= 24.0 then
            return "Balcony Deck (2F)"
        else
            return "Mezzanine Bridge (2F)"
        end
    elseif pos.y > 0.3 then
        if pos.x <= 8.5 and pos.z >= 7.5 and pos.z <= 16.5 then
            return "Grand Staircase"
        elseif pos.x >= 31.5 and pos.z >= 13.5 and pos.z <= 26.5 then
            return "East Descent Ramp"
        else
            return "Elevated Platform"
        end
    else
        -- Ground level (1F)
        if pos.x >= 14.0 and pos.x <= 26.0 and pos.z >= 14.0 and pos.z <= 26.0 then
            return "Mud Puddle (Cost: 3.0)"
        elseif (pos.x >= 4.0 and pos.x <= 8.0) or (pos.x >= 32.0 and pos.x <= 36.0) then
            return "Paved Avenue (Cost: 0.5)"
        elseif pos.x >= 18.0 and pos.x <= 22.0 and pos.z >= 12.0 and pos.z <= 16.0 then
            return "Landing Pad"
        else
            return "Ground Hall Floor (Cost: 1.0)"
        end
    end
end

local function SetTarget(targetIdx: number)
    if targetIdx < 1 or targetIdx > #BEACONS then
        return
    end
    jumpingActive = false
    currentTargetIndex = targetIdx
    local target = BEACONS[currentTargetIndex]

    if agentEntity then
        local q = ecs:Query({ "TagComponent", "NavMeshAgentComponent" })
        q:Each(function(e, tag, agent)
            if tag.Tag == AGENT_TAG then
                agent.Destination = target.Pos
                agent.ReachedDestination = 0
                agent.AutoRepath = 1
            end
        end)
    end

    lastEventText = string.format("[Target] Heading to [%d] %s", currentTargetIndex, target.Name)
    lastEventTimer = 3.5
    print(string.format("[GENERIC-NAV] Target set -> [%d] %s: (%.1f, %.1f, %.1f)",
        currentTargetIndex, target.Name, target.Pos.x, target.Pos.y, target.Pos.z))
end

local function TriggerBalconyJump()
    local agentPos = vec3.new(20.0, 0.0, 4.0)
    local q = ecs:Query({ "TagComponent", "TransformComponent" })
    q:Each(function(e, tag, tr)
        if tag.Tag == AGENT_TAG then
            agentPos = tr.Location
        end
    end)

    if agentPos.y >= 2.0 then
        jumpingActive = true
        jumpProgress = 0.0
        jumpStartPos = vec3.new(agentPos.x, agentPos.y, agentPos.z)
        jumpEndPos = BEACONS[3].Pos
        currentTargetIndex = 3
        lastEventText = "[Balcony Jump] The AI leaps from the 2F balcony onto the landing pad!"
        lastEventTimer = 4.0
        print("[GENERIC-NAV] >>> Balcony jump started: 3.0 m vertical drop!")
    else
        SetTarget(1)
        lastEventText = "[Climb] The AI is climbing to the 2F balcony to prepare the jump..."
        lastEventTimer = 3.5
        print("[GENERIC-NAV] AI is on the ground floor; navigating to the 2F balcony first")
    end
end

local function ResetAgentToBase()
    jumpingActive = false
    wanderActive = false
    local basePos = BEACONS[4].Pos
    local q = ecs:Query({ "TagComponent", "TransformComponent", "NavMeshAgentComponent" })
    q:Each(function(e, tag, tr, agent)
        if tag.Tag == AGENT_TAG then
            tr.Location = basePos
            agent.Destination = BEACONS[1].Pos
            agent.ReachedDestination = 0
        end
    end)
    currentTargetIndex = 1
    lastEventText = "[Reset] AI returned to the lobby (20.0, 0.0, 4.0)"
    lastEventTimer = 3.5
    print("[GENERIC-NAV] AI agent reset to the entrance lobby")
end

local function CheckLineOfSight()
    local agentPos = vec3.new(20.0, 0.0, 4.0)
    local q = ecs:Query({ "TagComponent", "TransformComponent" })
    q:Each(function(e, tag, tr)
        if tag.Tag == AGENT_TAG then
            agentPos = tr.Location
        end
    end)

    losResults = {}
    print("--------------------------------------------------------------------------------")
    print(string.format("[GENERIC-NAV] Line-of-sight raycast scan: origin (%.1f, %.1f, %.1f)",
        agentPos.x, agentPos.y, agentPos.z))
    for i, beacon in ipairs(BEACONS) do
        local clear, blocker, hitPt = PerformRaycast(agentPos, beacon.Pos)
        losResults[i] = { Clear = clear, Blocker = blocker, HitPt = hitPt }
        local status = clear and "✓ CLEAR" or string.format("✗ BLOCKED by [%s]", blocker)
        print(string.format("  -> Target [%d] %s: %s", i, beacon.Name, status))
    end
    print("--------------------------------------------------------------------------------")
	lastEventText = "[Line of Sight] Console reports raycast results for all four landmarks"
    lastEventTimer = 3.5
end

local function UpdateWander(dt, currentPos)
    wanderTimer = wanderTimer + dt
    if wanderTimer >= 4.0 then
        wanderTimer = 0.0
        local randomChoice = math.random(1, 6)
        local nextWanderPt = vec3.new(20.0, 0.0, 4.0)

        if randomChoice == 1 then
            nextWanderPt = vec3.new(math.random(10, 30), 0.0, math.random(4, 10))
        elseif randomChoice == 2 then
            nextWanderPt = vec3.new(6.0, 0.0, math.random(8, 32))
        elseif randomChoice == 3 then
            nextWanderPt = vec3.new(34.0, 0.0, math.random(8, 32))
        elseif randomChoice == 4 then
            nextWanderPt = vec3.new(math.random(18, 22), 3.0, math.random(21, 25))
        elseif randomChoice == 5 then
            nextWanderPt = vec3.new(math.random(6, 14), 3.0, math.random(17, 19))
        else
            nextWanderPt = vec3.new(20.0, 0.0, 36.0)
        end

        wanderTarget = nextWanderPt
        local q = ecs:Query({ "TagComponent", "NavMeshAgentComponent" })
        q:Each(function(e, tag, agent)
            if tag.Tag == AGENT_TAG then
                agent.Destination = wanderTarget
                agent.ReachedDestination = 0
            end
        end)
        lastEventText = string.format("[Wander] New target sampled (%.1f, %.1f, %.1f)",
            wanderTarget.x, wanderTarget.y, wanderTarget.z)
        lastEventTimer = 2.5
        print(string.format("[GENERIC-NAV] Wander Mode sampled a new waypoint -> (%.1f, %.1f, %.1f)",
            wanderTarget.x, wanderTarget.y, wanderTarget.z))
    end
end

ecs:AddSystem("GenericNavigationSystem", "Update", function(dt: number)
    if inScope == nil then
        if SceneScope and type(SceneScope.owns) == "function" then
            inScope = SceneScope.owns(AGENT_TAG) or SceneScope.owns(CAMERA_TAG) or SceneScope.owns(HALL_TAG)
        else
            local found = false
            local q = ecs:Query({ "TagComponent" })
            q:Each(function(_e, tag)
                if tag.Tag == AGENT_TAG or tag.Tag == CAMERA_TAG or tag.Tag == HALL_TAG then
                    found = true
                end
            end)
            inScope = found
        end
    end
    if not inScope then
        return
    end

    if not agentEntity then
        local q = ecs:Query({ "TagComponent", "TransformComponent" })
        q:Each(function(e, tag, _tr)
            if tag.Tag == AGENT_TAG then
                agentEntity = e
                agentId = e:GetID()
            end
        end)

        if not agentEntity then
            return
        end

        if not initialized then
            initialized = true
            print("================================================================================")
            print("  WorldEngine Generic 3D NavMesh and spatial awareness demo started")
            print("  ------------------------------------------------------------------------------")
            print("  Whitebox space: 40x40 m hall + 8-step staircase (0->3 m) + 2F balcony + one-way ramp")
            print("  Shortcuts:")
            print("    [1] -> 2F Balcony (automatic staircase climbing to 3 m)")
            print("    [2] -> Courtyard Gate (cost trade-off: road 0.5 vs mud 3.0)")
            print("    [3] -> Balcony Jump (3 m drop onto the pad)")
            print("    [4] -> Entrance Lobby (return to spawn)")
            print("    [W] -> toggle random wander mode")
            print("    [R] -> run the line-of-sight raycast")
            print("================================================================================")

            SetTarget(1)
            CheckLineOfSight()
        end
    end

    if lastEventTimer > 0.0 then
        lastEventTimer = math.max(0.0, lastEventTimer - dt)
    end

    local k1 = Input.IsKeyPressed and (Input.IsKeyPressed(49) or Input.IsKeyPressed("1")) or false
    if k1 and not lastKey1 then
        wanderActive = false
        SetTarget(1)
    end
    lastKey1 = k1

    local k2 = Input.IsKeyPressed and (Input.IsKeyPressed(50) or Input.IsKeyPressed("2")) or false
    if k2 and not lastKey2 then
        wanderActive = false
        SetTarget(2)
    end
    lastKey2 = k2

    local k3 = Input.IsKeyPressed and (Input.IsKeyPressed(51) or Input.IsKeyPressed("3")) or false
    if k3 and not lastKey3 then
        wanderActive = false
        TriggerBalconyJump()
    end
    lastKey3 = k3

    local k4 = Input.IsKeyPressed and (Input.IsKeyPressed(52) or Input.IsKeyPressed("4")) or false
    if k4 and not lastKey4 then
        wanderActive = false
        SetTarget(4)
    end
    lastKey4 = k4

    local kW = Input.IsKeyPressed and (Input.IsKeyPressed(87) or Input.IsKeyPressed("W") or Input.IsKeyPressed("w")) or false
    if kW and not lastKeyW then
        wanderActive = not wanderActive
        if wanderActive then
            wanderTimer = 3.5
            lastEventText = "[Wander On] The AI starts exploring the building"
            print("[GENERIC-NAV] Wander mode active")
        else
            lastEventText = "[Wander Off] The AI resumes waypoint navigation"
            print("[GENERIC-NAV] Wander mode off")
        end
        lastEventTimer = 3.0
    end
    lastKeyW = kW

    local kR = Input.IsKeyPressed and (Input.IsKeyPressed(82) or Input.IsKeyPressed("R") or Input.IsKeyPressed("r")) or false
    if kR and not lastKeyR then
        CheckLineOfSight()
    end
    lastKeyR = kR

    if jumpingActive then
        jumpProgress = jumpProgress + dt * 1.5
        local t = math.min(1.0, jumpProgress)
        local currentX = jumpStartPos.x + t * (jumpEndPos.x - jumpStartPos.x)
        local currentZ = jumpStartPos.z + t * (jumpEndPos.z - jumpStartPos.z)
        local currentY = jumpStartPos.y * (1.0 - t) + 1.2 * math.sin(t * math.pi) * (1.0 - t)

        local q = ecs:Query({ "TagComponent", "TransformComponent" })
        q:Each(function(e, tag, tr)
            if tag.Tag == AGENT_TAG then
                tr.Location = vec3.new(currentX, currentY, currentZ)
            end
        end)

        agentStateText = "Jumping Off Balcony"
        if t >= 1.0 then
            jumpingActive = false
            lastEventText = "[Landed] The AI landed safely on the pad!"
            lastEventTimer = 3.5
            print("[GENERIC-NAV] Jump complete; landed safely on the pad")
        end
        return
    end

    local qAgent = ecs:Query({ "TagComponent", "TransformComponent", "NavMeshAgentComponent" })
    qAgent:Each(function(e, tag, tr, agent)
        if tag.Tag == AGENT_TAG then
            local currentPos = tr.Location
            local targetPos = wanderActive and wanderTarget or BEACONS[currentTargetIndex].Pos
            local dist = math.sqrt((targetPos.x - currentPos.x)^2 + (targetPos.y - currentPos.y)^2 + (targetPos.z - currentPos.z)^2)

            if wanderActive then
                UpdateWander(dt, currentPos)
                agentStateText = "Wandering"
            else
                if agent.ReachedDestination == 1 or dist <= agent.StoppingDistance then
	agentStateText = "Arrived"
                elseif currentPos.y > 0.3 and currentPos.y < 2.5 and currentPos.x <= 9.0 then
                    agentStateText = "Climbing Stairs (3 m)"
                elseif currentPos.y > 0.3 and currentPos.y < 2.5 and currentPos.x >= 31.0 then
                    agentStateText = "Descending Ramp"
                else
                    agentStateText = "Navigating"
                end
            end
        end
    end)
end)

ui.onDraw(function()
    if not inScope or not initialized then
        return
    end

    local currentPos = vec3.new(20.0, 0.0, 4.0)
    local targetPos = wanderActive and wanderTarget or BEACONS[currentTargetIndex].Pos
    local distRemaining = 0.0
    local speed = 4.5

    local qAgent = ecs:Query({ "TagComponent", "TransformComponent", "NavMeshAgentComponent" })
    qAgent:Each(function(e, tag, tr, agent)
        if tag.Tag == AGENT_TAG then
            currentPos = tr.Location
            speed = agent.Speed
            local dx = targetPos.x - currentPos.x
            local dy = targetPos.y - currentPos.y
            local dz = targetPos.z - currentPos.z
            distRemaining = math.sqrt(dx * dx + dy * dy + dz * dz)
        end
    end)

    local floorStr = currentPos.y >= 2.0 and "[2F Balcony/Bridge (3.0m)]" or "[1F Hall Floor (0.0m)]"
    local surfaceStr = EvaluateSurfaceType(currentPos)

    ui.panel(24, 24, 430, 520, "Generic 3D Navigation & Perception Showcase")

    ui.text(40, 56, "Floor   " .. floorStr, 14)
    ui.text(40, 76, "Surface   " .. surfaceStr, 13)
    ui.text(40, 96, "Navigation state   " .. agentStateText, 13)
    ui.text(40, 116, string.format("Agent position   (%.1f, %.1f, %.1f)", currentPos.x, currentPos.y, currentPos.z), 13)

    local targetNameStr = wanderActive and string.format("Wander waypoint (%.1f, %.1f, %.1f)", wanderTarget.x, wanderTarget.y, wanderTarget.z)
        or string.format("[%d] %s", currentTargetIndex, BEACONS[currentTargetIndex].Name)
    ui.text(40, 136, "Current target   " .. targetNameStr, 13)
    ui.text(40, 156, string.format("Remaining   %.2f m    Speed: %.1f m/s", distRemaining, speed), 13)

    local wanderStatusStr = wanderActive and "[ON] (free roam in the building)" or "[OFF] (waypoint navigation)"
    ui.text(40, 178, "Wander   " .. wanderStatusStr, 13)

    local losSummary = losResults[currentTargetIndex] and (losResults[currentTargetIndex].Clear and "CLEAR" or ("BLOCKED (" .. losResults[currentTargetIndex].Blocker .. ")")) or "pending"
    ui.text(40, 198, "Line of sight to target: " .. losSummary, 13)

    ui.text(40, 222, "Shortcuts: [1..4] targets   [3] balcony jump   [W] wander   [R] line of sight", 12)

    if ui.button("btn_target_1", 40, 244, 90, 26, "[1] 2F Balcony") then
        wanderActive = false
        SetTarget(1)
    end
    if ui.button("btn_target_2", 135, 244, 90, 26, "[2] Courtyard") then
        wanderActive = false
        SetTarget(2)
    end
    if ui.button("btn_target_3", 230, 244, 90, 26, "[3] Jump Link") then
        wanderActive = false
        TriggerBalconyJump()
    end
    if ui.button("btn_target_4", 325, 244, 90, 26, "[4] Entrance Lobby") then
        wanderActive = false
        SetTarget(4)
    end

    local wanderBtnText = wanderActive and "Stop Wander (switch to waypoint)" or "Enable Wander Mode"
    if ui.button("btn_toggle_wander", 40, 276, 375, 28, wanderBtnText) then
        wanderActive = not wanderActive
        wanderTimer = 3.5
        lastEventText = wanderActive and "[Wander On]" or "[Wander Off]"
        lastEventTimer = 3.0
    end

    if ui.button("btn_check_los", 40, 310, 375, 28, "Run Line-of-Sight Test") then
        CheckLineOfSight()
    end

    if ui.button("btn_reset_agent", 40, 344, 375, 28, "Reset AI Position (return to spawn)") then
        ResetAgentToBase()
    end

    ui.text(40, 382, "Last action: " .. lastEventText, 11)

    ui.text(40, 408, "Generic 3D NavMesh feature breakdown:", 12)
    ui.text(40, 426, "- Pure whitebox geometry: bakes arbitrary multi-level spaces", 10)
    ui.text(40, 442, "- Stair stepping: 8-step staircase climbs smoothly to 3.0 m", 10)
    ui.text(40, 458, "- Cost-weighted routing: avoids mud (3.0) via paved road (0.5)", 10)
    ui.text(40, 474, "- Off-mesh links: balcony drop and traversal shortcuts", 10)
    ui.text(40, 490, "- Spatial queries: line-of-sight raycast and random-point wander", 10)
end)

ecs:AddTeardownSystem("GenericNavigationTeardown", function()
    initialized = false
    inScope = nil
    agentEntity = nil
    agentId = nil
    wanderActive = false
    jumpingActive = false
    print("[GENERIC-NAV] Demo teardown completed safely")
end)

print("[PureECS] GenericNavigationSystem and TeardownSystem registered in the scene lifecycle")
