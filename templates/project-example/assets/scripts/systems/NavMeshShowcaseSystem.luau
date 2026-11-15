-- =============================================================================
-- WorldEngine — 3D NavMesh & AI Navigation Showcase System
-- =============================================================================
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local AGENT_TAG = "Mannequin Agent"
local GOBLIN_TAG = "Goblin Scout (Short: 0.9m)"
local BARRICADE_TAG = "Valley Barricade"
local CAMERA_TAG = "NavMesh Showcase Camera"
local TERRAIN_TAG = "Showcase Terrain"

local selectedAgentTag = AGENT_TAG

local inScope = false
if SceneScope and type(SceneScope.owns) == "function" then
    inScope = SceneScope.owns(AGENT_TAG) or SceneScope.owns(CAMERA_TAG) or SceneScope.owns(BARRICADE_TAG)
else
    local q = ecs:Query({ "TagComponent" })
    if q and type(q.Each) == "function" then
        q:Each(function(_e, tag)
            if tag.Tag == AGENT_TAG or tag.Tag == CAMERA_TAG or tag.Tag == BARRICADE_TAG then
                inScope = true
            end
        end)
    end
end

if not inScope then
    return
end

local BEACONS = {
    {
        Name = "Plateau Hilltop (Plateau Hilltop)",
        Pos = vec3.new(16.0, 5.5, 32.0),
        Description = "West plateau summit, reached by the gentle south ramp",
    },
    {
        Name = "Valley Exit (Valley Exit)",
        Pos = vec3.new(32.0, 0.0, 52.0),
        Description = "North valley exit; direct route when open, detour over the plateau when blocked",
    },
    {
        Name = "Rocky Outpost (Rocky Outpost)",
        Pos = vec3.new(48.0, 2.5, 32.0),
        Description = "East terrace connected to base camp and the valley exit by gravel paths",
    },
    {
        Name = "Base Camp (Base Camp)",
        Pos = vec3.new(32.0, 0.0, 12.0),
        Description = "Flat open ground to the south and the agent spawn",
    },
    {
        Name = "Arch Tunnel (Arch Tunnel (1.3m clearance))",
        Pos = vec3.new(27.8, 0.1, 33.0),
        Description = "Low stone tunnel with 1.3m clearance. Small (0.9m) or crouched (0.9m) characters pass; a standing 1.8m character is blocked",
    },
    {
        Name = "Overhead Viaduct (Overhead Viaduct (4m))",
        Pos = vec3.new(31.0, 4.2, 40.0),
        Description = "3D viaduct 4.0m above the valley, spanning the east and west plateaus and ramps",
    },
    {
        Name = "Underbridge Stream (Underbridge Stream (0m))",
        Pos = vec3.new(32.0, 0.1, 45.5),
        Description = "Stream passage directly beneath the viaduct, layered below the bridge deck without interference",
    },
}

local initialized = false
local inScope = nil

local agentEntity = nil
local agentId = nil
local goblinEntity = nil
local barricadeEntity = nil
local barricadeId = nil
local cameraEntity = nil

local followCamera = false
local lastKeyV = false
local lastKey5 = false
local lastKey6 = false
local lastKey7 = false

local currentTargetIndex = 2
local barricadeClosed = true
local patrolActive = false
local patrolTimer = 0.0

local agentStateText = "Initializing"
local rerouteTimer = 0.0
local lastEventText = "Ready. Press [1..4] to choose a target, or [Space] to toggle the valley barricade."
local lastEventTimer = 5.0

local lastKey1 = false
local lastKey2 = false
local lastKey3 = false
local lastKey4 = false
local lastKeySpace = false
local lastKeyO = false
local lastKeyP = false
local lastKeyC = false

local function setRotation(transform, xDeg, yDeg, zDeg)
    if type(quat) == "nil" or type(quat.fromEuler) ~= "function" then
        return false
    end
    local ok = pcall(function()
        transform.Rotation = quat.fromEuler(xDeg, yDeg, zDeg)
    end)
    return ok
end

local function SetBarricade(closed: boolean)
    barricadeClosed = closed
    if not barricadeEntity then
        return
    end

    local q = ecs:Query({ "TagComponent", "TransformComponent", "NavMeshObstacleComponent" })
    q:Each(function(e, tag, tr, obs)
        if tag.Tag == BARRICADE_TAG then
            if barricadeClosed then
                obs.CarveNavMesh = 1
                tr.Location = vec3.new(32.6, 1.0, 28.0)
            else
                obs.CarveNavMesh = 0
                tr.Location = vec3.new(32.6, -5.0, 28.0)
            end
        end
    end)

    local qMesh = ecs:Query({ "TagComponent", "MeshRendererComponent" })
    qMesh:Each(function(e, tag, mr)
        if tag.Tag == BARRICADE_TAG then
            if barricadeClosed then
                mr.Color = vec4.new(0.85, 0.22, 0.15, 1.0)
            else
                mr.Color = vec4.new(0.2, 0.85, 0.35, 1.0)
            end
        end
    end)

    rerouteTimer = 2.0
    lastEventTimer = 4.0
    if barricadeClosed then
        lastEventText = "[Barricade Raised - BLOCKED] Central valley closed; the AI immediately replans over the plateau!"
        print("[NAVMESH-SHOWCASE] >>> Barricade raised (CLOSED): NavMeshObstacle carving starts dynamic repathing")
    else
        lastEventText = "[Barricade Lowered - OPEN] Central valley clear; the AI takes the shortest direct route!"
        print("[NAVMESH-SHOWCASE] >>> Barricade lowered (OPEN): carving removed; direct route restored")
    end
end

local function SetTarget(targetIdx: number)
    if targetIdx < 1 or targetIdx > #BEACONS then
        return
    end
    currentTargetIndex = targetIdx
    local target = BEACONS[currentTargetIndex]

    local q = ecs:Query({ "TagComponent", "NavMeshAgentComponent" })
    q:Each(function(e, tag, agent)
        if tag.Tag == selectedAgentTag then
            agent.Destination = target.Pos
            agent.ReachedDestination = 0
            agent.AutoRepath = 1
        end
    end)

    lastEventText = string.format("[Target] Heading to [%d] %s", currentTargetIndex, target.Name)
    lastEventTimer = 3.5
    print(string.format("[NAVMESH-SHOWCASE] Target updated -> [%d] %s: (%.1f, %.1f, %.1f)",
        currentTargetIndex, target.Name, target.Pos.x, target.Pos.y, target.Pos.z))
end

local function ResetAgentToBaseCamp()
    local campPos = BEACONS[4].Pos
    local q = ecs:Query({ "TagComponent", "TransformComponent", "NavMeshAgentComponent" })
    q:Each(function(e, tag, tr, agent)
        if tag.Tag == selectedAgentTag then
            tr.Location = campPos
            agent.Destination = BEACONS[2].Pos
            agent.ReachedDestination = 0
        end
    end)
    currentTargetIndex = 2
    lastEventText = string.format("[Reset] [%s] returned to base camp; target reset to [2] Valley Exit", selectedAgentTag)
    lastEventTimer = 3.5
    print(string.format("[NAVMESH-SHOWCASE] %s position reset to base camp", selectedAgentTag))
end

ecs:AddSystem("NavMeshShowcaseSystem", "Update", function(dt: number)
    if inScope == nil then
        if SceneScope and type(SceneScope.owns) == "function" then
            inScope = SceneScope.owns(AGENT_TAG) or SceneScope.owns(CAMERA_TAG) or SceneScope.owns(BARRICADE_TAG)
        else
            local found = false
            local q = ecs:Query({ "TagComponent" })
            q:Each(function(_e, tag)
                if tag.Tag == AGENT_TAG or tag.Tag == CAMERA_TAG or tag.Tag == BARRICADE_TAG then
                    found = true
                end
            end)
            inScope = found
        end
    end
    if not inScope then
        return
    end

    if not agentEntity or not barricadeEntity then
        local q = ecs:Query({ "TagComponent", "TransformComponent" })
        q:Each(function(e, tag, _tr)
            if tag.Tag == AGENT_TAG then
                agentEntity = e
                agentId = e:GetID()
            elseif tag.Tag == GOBLIN_TAG then
                goblinEntity = e
            elseif tag.Tag == BARRICADE_TAG then
                barricadeEntity = e
                barricadeId = e:GetID()
            elseif tag.Tag == CAMERA_TAG then
                cameraEntity = e
            end
        end)

        if not agentEntity then
            return
        end

        if not initialized then
            initialized = true
            print("================================================================================")
            print("  WorldEngine 3D NavMesh and AI Navigation showcase started")
            print("  ------------------------------------------------------------------------------")
            print("  Shortcuts:")
            print("    [1] -> Plateau Hilltop (25-degree ramp climb and elevation pathfinding)")
            print("    [2] -> Valley Exit (direct valley route and barricade detour)")
            print("    [3] -> Rocky Outpost (east terrace patrol)")
            print("    [4] -> Base Camp (return to the plains)")
            print("    [5] -> Arch Tunnel (1.3m clearance posture test)")
            print("    [6] -> Overhead Viaduct (4m, upper deck)")
            print("    [7] -> Underbridge Stream (lower passage)")
            print("    [Space] or [O] -> toggle the valley barricade (raise/block, lower/clear)")
    print("    [P] -> toggle multi-waypoint patrol mode")
            print("================================================================================")

            SetBarricade(true)
            SetTarget(2)

            if Input and type(Input.SetCursorVisible) == "function" then
                Input.SetCursorVisible(true)
            end
            if Input and type(Input.SetCursorLocked) == "function" then
                Input.SetCursorLocked(false)
            end
        end
    end

    if rerouteTimer > 0.0 then
        rerouteTimer = math.max(0.0, rerouteTimer - dt)
    end
    if lastEventTimer > 0.0 then
        lastEventTimer = math.max(0.0, lastEventTimer - dt)
    end

    local k1 = Input.IsKeyPressed and (Input.IsKeyPressed(49) or Input.IsKeyPressed("1")) or false
    if k1 and not lastKey1 then
        patrolActive = false
        SetTarget(1)
    end
    lastKey1 = k1

    local k2 = Input.IsKeyPressed and (Input.IsKeyPressed(50) or Input.IsKeyPressed("2")) or false
    if k2 and not lastKey2 then
        patrolActive = false
        SetTarget(2)
    end
    lastKey2 = k2

    local k3 = Input.IsKeyPressed and (Input.IsKeyPressed(51) or Input.IsKeyPressed("3")) or false
    if k3 and not lastKey3 then
        patrolActive = false
        SetTarget(3)
    end
    lastKey3 = k3

    local k4 = Input.IsKeyPressed and (Input.IsKeyPressed(52) or Input.IsKeyPressed("4")) or false
    if k4 and not lastKey4 then
        patrolActive = false
        SetTarget(4)
    end
    lastKey4 = k4

    local k5 = Input.IsKeyPressed and (Input.IsKeyPressed(53) or Input.IsKeyPressed("5")) or false
    if k5 and not lastKey5 then
        patrolActive = false
        SetTarget(5)
    end
    lastKey5 = k5

    local k6 = Input.IsKeyPressed and (Input.IsKeyPressed(54) or Input.IsKeyPressed("6")) or false
    if k6 and not lastKey6 then
        patrolActive = false
        SetTarget(6)
    end
    lastKey6 = k6

    local k7 = Input.IsKeyPressed and (Input.IsKeyPressed(55) or Input.IsKeyPressed("7")) or false
    if k7 and not lastKey7 then
        patrolActive = false
        SetTarget(7)
    end
    lastKey7 = k7

    local kV = Input.IsKeyPressed and (Input.IsKeyPressed(86) or Input.IsKeyPressed("V")) or false
    if kV and not lastKeyV then
        followCamera = not followCamera
        lastEventText = followCamera and "[Camera] Third-person follow view" or "[Camera] Panoramic overhead view"
        lastEventTimer = 3.5
    end
    lastKeyV = kV

    local kSpace = Input.IsKeyPressed and (Input.IsKeyPressed(32) or Input.IsKeyPressed("Space")) or false
    local kO = Input.IsKeyPressed and (Input.IsKeyPressed(79) or Input.IsKeyPressed("O")) or false
    local barPressed = kSpace or kO
    if barPressed and not (lastKeySpace or lastKeyO) then
        SetBarricade(not barricadeClosed)
    end
    lastKeySpace = kSpace
    lastKeyO = kO

    local kP = Input.IsKeyPressed and (Input.IsKeyPressed(80) or Input.IsKeyPressed("P")) or false
    if kP and not lastKeyP then
        patrolActive = not patrolActive
        if patrolActive then
            lastEventText = "[Patrol On] The AI cycles [Base Camp -> Plateau -> Valley Exit -> Rocky Outpost]"
            print("[NAVMESH-SHOWCASE] Patrol mode enabled")
        else
            lastEventText = "[Patrol Off] Holding the current target"
            print("[NAVMESH-SHOWCASE] Patrol mode disabled")
        end
        lastEventTimer = 3.5
    end
    lastKeyP = kP

    local kC = Input.IsKeyPressed and (Input.IsKeyPressed(67) or Input.IsKeyPressed("C")) or false
    if kC and not lastKeyC then
        local q = ecs:Query({ "TagComponent", "NavMeshAgentComponent" })
        q:Each(function(e, tag, agent)
            if tag.Tag == selectedAgentTag then
                agent.Crouching = (agent.Crouching == 0) and 1 or 0
                local effH = (agent.Crouching == 1) and (agent.CrouchHeight or 0.9) or (agent.AgentHeight or 1.8)
                if agent.Crouching == 1 then
                    lastEventText = string.format("[%s crouched] effective height %.2fm <= 1.3m clearance; can pass the arch tunnel!", tag.Tag, effH)
                else
                    lastEventText = string.format("[%s standing] effective height %.2fm > 1.3m clearance; blocked!", tag.Tag, effH)
                end
                lastEventTimer = 4.0
            end
        end)
    end
    lastKeyC = kC

    local qAgent = ecs:Query({ "TagComponent", "TransformComponent", "NavMeshAgentComponent" })
    qAgent:Each(function(e, tag, tr, agent)
        if tag.Tag == AGENT_TAG or tag.Tag == GOBLIN_TAG then
            local targetPos = BEACONS[currentTargetIndex].Pos
            local dx = targetPos.x - tr.Location.x
            local dz = targetPos.z - tr.Location.z
            local dist = math.sqrt(dx * dx + dz * dz)

            if dist > 0.35 then
                local targetYawDeg = math.deg(math.atan2(dx, dz))
                setRotation(tr, 0.0, targetYawDeg, 0.0)
            end

            if tag.Tag == selectedAgentTag then
                local arrived = (agent.ReachedDestination == 1) or (dist <= agent.StoppingDistance + 0.15)
                if arrived then
                    agentStateText = "Arrived"
                    if patrolActive then
                        patrolTimer = patrolTimer + dt
                        if patrolTimer >= 1.2 then
                            patrolTimer = 0.0
                            local nextIdx = (currentTargetIndex % #BEACONS) + 1
                            SetTarget(nextIdx)
                        end
                    end
                elseif rerouteTimer > 0.0 then
                    agentStateText = "Dynamic Rerouting"
                else
                    agentStateText = "Navigating"
                end
            end
        end
    end)

    if cameraEntity then
        local qCam = ecs:Query({ "TagComponent", "TransformComponent", "CameraComponent" })
        qCam:Each(function(e, tag, tr, cam)
            if tag.Tag == CAMERA_TAG then
                cam.Primary = true
                if followCamera then
                    local curPos = vec3.new(32.0, 0.0, 12.0)
                    local qAg = ecs:Query({ "TagComponent", "TransformComponent" })
                    qAg:Each(function(ae, atag, atr)
                        if atag.Tag == selectedAgentTag then
                            curPos = atr.Location
                        end
                    end)
                    tr.Location = curPos + vec3.new(0.0, 4.0, -7.0)
                    setRotation(tr, -22.0, 180.0, 0.0)
                else
                    tr.Location = vec3.new(32.0, 22.0, -6.0)
                    setRotation(tr, -25.35, 180.0, 0.0)
                end
            end
        end)
    end
end)

ui.onDraw(function()
    if not inScope or not initialized then
        return
    end

    local currentPos = vec3.new(32.0, 0.0, 12.0)
    local targetPos = BEACONS[currentTargetIndex].Pos
    local distRemaining = 0.0
    local speed = 4.5

    local qAgent = ecs:Query({ "TagComponent", "TransformComponent", "NavMeshAgentComponent" })
    qAgent:Each(function(e, tag, tr, agent)
        if tag.Tag == selectedAgentTag then
            currentPos = tr.Location
            speed = agent.Speed
            local dx = targetPos.x - currentPos.x
            local dy = targetPos.y - currentPos.y
            local dz = targetPos.z - currentPos.z
            distRemaining = math.sqrt(dx * dx + dy * dy + dz * dz)
        end
    end)

    ui.panel(24, 24, 400, 612, "3D NavMesh & AI Navigation Showcase")

    ui.text(40, 56, "State       " .. agentStateText, 14)
    local curAgentH = 1.8
    local curCrouch = 0
    local qAgentInfo = ecs:Query({ "TagComponent", "NavMeshAgentComponent" })
    qAgentInfo:Each(function(e, tag, agent)
        if tag.Tag == selectedAgentTag then
            curCrouch = agent.Crouching
            curAgentH = (curCrouch == 1) and (agent.CrouchHeight or 0.9) or (agent.AgentHeight or 1.8)
        end
    end)
    ui.text(40, 76, string.format("Agent   [%s] effective height: %.2fm", (selectedAgentTag == AGENT_TAG and "Mannequin 1.8m" or "Gnome 0.9m"), curAgentH), 12)
    ui.text(40, 94, string.format("Current target   [%d] %s", currentTargetIndex, BEACONS[currentTargetIndex].Name), 12)
    ui.text(40, 112, string.format("Remaining   %.2f m    Speed: %.1f m/s", distRemaining, speed), 12)

    local multiLayerNote = ""
    if currentPos.y >= 3.5 then
	multiLayerNote = "[3D Multi-Layer] On the viaduct (Y=4.2m); the stream below (Y=0.1m) runs independently; Leap of Faith drops between layers!"
    elseif currentTargetIndex == 6 then
	multiLayerNote = "[3D Multi-Layer] Pathing up to the 4m viaduct; the stream below remains independent"
    elseif currentTargetIndex == 7 then
        multiLayerNote = "[3D Multi-Layer] Heading to the stream passage (Y=0.1m) beneath the viaduct"
    end
    if multiLayerNote ~= "" then
        ui.text(40, 130, multiLayerNote, 11)
    else
        local barricadeStatusStr = barricadeClosed and "[CLOSED] Agent detours over the plateau" or "[OPEN] Direct valley shortcut"
        ui.text(40, 130, "Barricade   " .. barricadeStatusStr, 12)
    end

    local patrolStr = patrolActive and string.format("[On] (target %d)", currentTargetIndex) or "[Off]"
    ui.text(40, 148, "Patrol   " .. patrolStr, 12)

    ui.text(40, 168, "Keys: [1..7] target   [C] crouch   [V] view   [Space] barricade   [P] patrol", 11)

    local camBtnText = followCamera
        and "View: [Third-person] -> click to switch to [Panoramic] (V)"
        or "View: [Panoramic] -> click to switch to [Third-person] (V)"
    if ui.button("btn_toggle_cam", 40, 186, 355, 24, camBtnText) then
        followCamera = not followCamera
        lastEventText = followCamera and "[Camera] Third-person follow view" or "[Camera] Panoramic overhead view"
        lastEventTimer = 3.0
    end

    if ui.button("btn_target_1", 40, 214, 84, 24, "[1] Plateau") then
        patrolActive = false
        SetTarget(1)
    end
    if ui.button("btn_target_2", 130, 214, 84, 24, "[2] Valley") then
        patrolActive = false
        SetTarget(2)
    end
    if ui.button("btn_target_3", 220, 214, 84, 24, "[3] Outpost") then
        patrolActive = false
        SetTarget(3)
    end
    if ui.button("btn_target_4", 310, 214, 85, 24, "[4] Camp") then
        patrolActive = false
        SetTarget(4)
    end

    if ui.button("btn_target_5", 40, 242, 112, 24, "[5] Arch (1.3m)") then
        patrolActive = false
        SetTarget(5)
    end
    if ui.button("btn_target_6", 158, 242, 118, 24, "[6] Viaduct") then
        patrolActive = false
        SetTarget(6)
    end
    if ui.button("btn_target_7", 282, 242, 113, 24, "[7] Stream") then
        patrolActive = false
        SetTarget(7)
    end

    if ui.button("btn_leap_of_faith", 40, 270, 355, 26, "[Test Leap of Faith]") then
        patrolActive = false
        local qAg = ecs:Query({ "TagComponent", "TransformComponent", "NavMeshAgentComponent" })
        qAg:Each(function(e, tag, tr, agent)
            if tag.Tag == selectedAgentTag then
                tr.Location = vec3.new(31.5, 4.2, 40.8)
                agent.Destination = vec3.new(31.5, 0.1, 44.5)
                agent.ReachedDestination = 0
                agent.AutoRepath = 1
            end
        end)
        currentTargetIndex = 7
        lastEventText = "[3D Multi-Layer] Agent on the viaduct (Y=4.2m); initiating a one-way Leap of Faith into the stream (Y=0.1m)!"
        lastEventTimer = 5.0
        print("[NAVMESH-SHOWCASE] >>> Leap of Faith from the viaduct (-> Y=0.1m)")
    end

    local toggleAgentBtnText = (selectedAgentTag == AGENT_TAG)
        and "Switch agent: [current: mannequin 1.8m] -> click for gnome 0.9m"
        or "Switch agent: [current: gnome 0.9m] -> click for mannequin 1.8m"
    if ui.button("btn_toggle_agent", 40, 300, 355, 24, toggleAgentBtnText) then
        selectedAgentTag = (selectedAgentTag == AGENT_TAG) and GOBLIN_TAG or AGENT_TAG
        lastEventText = string.format("[Agent] Current: %s", selectedAgentTag)
        lastEventTimer = 3.5
    end

    local crouchBtnText = (curCrouch == 1)
        and "Restore standing (C) -> 1.8m effective height (blocked by clearance)"
        or "Enter crouch (C) -> 0.9m effective height (fits the arch)"
    if ui.button("btn_toggle_crouch", 40, 328, 355, 24, crouchBtnText) then
        local q = ecs:Query({ "TagComponent", "NavMeshAgentComponent" })
        q:Each(function(e, tag, agent)
            if tag.Tag == selectedAgentTag then
                agent.Crouching = (agent.Crouching == 0) and 1 or 0
                local effH = (agent.Crouching == 1) and (agent.CrouchHeight or 0.9) or (agent.AgentHeight or 1.8)
                lastEventText = string.format("[Posture] %s effective height: %.2fm", tag.Tag, effH)
                lastEventTimer = 3.5
            end
        end)
    end

    local barBtnText = barricadeClosed and "Lower Barricade (OPEN)" or "Raise Barricade (CLOSED)"
    if ui.button("btn_toggle_barricade", 40, 356, 355, 24, barBtnText) then
        SetBarricade(not barricadeClosed)
    end

	local patrolBtnText = patrolActive and "Stop Patrol (hold one target)" or "Start Patrol (automatic cycle)"
    if ui.button("btn_toggle_patrol", 40, 384, 355, 24, patrolBtnText) then
        patrolActive = not patrolActive
        lastEventText = patrolActive and "[Patrol On]" or "[Patrol Off]"
        lastEventTimer = 3.0
    end

    if ui.button("btn_reset_agent", 40, 412, 355, 24, "Reset AI Position (return to base camp)") then
        patrolActive = false
        ResetAgentToBaseCamp()
    end

    ui.text(40, 444, "Last action: " .. lastEventText, 11)

    ui.text(40, 466, "3D pathfinding and multi-layer navigation:", 12)
    ui.text(40, 484, "- Layered spaces: the 4m viaduct and 0m stream voxelize independently", 10)
    ui.text(40, 500, "- Off-mesh link: NavMeshOffMeshLinkComponent connects layers with a one-way jump", 10)
    ui.text(40, 516, "- Clearance: NavMeshAreaModifierComponent filters by ClearanceHeight", 10)
    ui.text(40, 532, "- Body sizes: a 0.9m gnome passes the 1.3m arch; a 1.8m mannequin must crouch", 10)
    ui.text(40, 548, "- Dynamic carving: sub-millisecond blocking detection and repathing", 10)

ecs:AddTeardownSystem("NavMeshShowcaseTeardown", function()
    initialized = false
    inScope = nil
    agentEntity = nil
    agentId = nil
    barricadeEntity = nil
    barricadeId = nil
    cameraEntity = nil
    followCamera = false
    patrolActive = false
    print("[NAVMESH-SHOWCASE] Demo teardown completed safely")
end)

print("[PureECS] NavMeshShowcaseSystem and TeardownSystem registered in the scene lifecycle")
