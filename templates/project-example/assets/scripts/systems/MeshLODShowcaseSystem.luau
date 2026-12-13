-- =============================================================================
-- =============================================================================
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local inScope: boolean? = nil
local initialized = false
local cameraEntity = nil
local cameraTr = nil

local autoPatrol = false
local patrolTime = 0.0
local patrolSpeed = 0.35
local patrolMinZ = -50.0
local patrolMaxZ = 28.0

local lastSpace = false
local lastKey1 = false
local lastKey2 = false
local lastKey3 = false
local lastKey4 = false
local lastKey5 = false
local logTimer = 0.0

ecs:AddSystem("MeshLODShowcaseSystem", "Update", function(dt: number)
    if inScope == nil then
        inScope = SceneScope and SceneScope.owns("MeshLOD Showcase Stage") or false
    end
    if not inScope then
        return
    end
    if not cameraEntity then
        local q = ecs:Query({ "TagComponent", "TransformComponent" })
        q:Each(function(e, tag, tr)
            if tag.Tag == "Showcase Camera" then
                cameraEntity = e
                cameraTr = tr
            end
        end)

        if not cameraEntity then
            return
        end

        if not initialized then
            initialized = true
            print("[LOD-SHOWCASE] ════════════════════════════════════════════════════════════════")
            print("[LOD-SHOWCASE] Welcome to the Mesh LOD Showcase")
            print("[LOD-SHOWCASE] Core feature: zero-config auto LOD resolution")
            print("[LOD-SHOWCASE]   All MeshLODComponent slots in the scene are intentionally empty;")
            print("[LOD-SHOWCASE]   the renderer resolves and binds matching _LOD1 / _LOD2 assets automatically!")
            print("[LOD-SHOWCASE] Pavilion navigation:")
            print("[LOD-SHOWCASE]   [1] -> Pavilion A (foliage: pebbles and bush clusters, Z=26)")
            print("[LOD-SHOWCASE]   [2] -> Pavilion B (character: mannequin, Z=10)")
            print("[LOD-SHOWCASE]   [3] -> Pavilion C (hard surface: debris shard and hard-surface LODs, Z=-8)")
            print("[LOD-SHOWCASE]   [4] -> Pavilion D (primitives: sphere and cube, Z=-26)")
            print("[LOD-SHOWCASE]   [5] -> Pavilion E (cull boundary, Z=-46)")
            print("[LOD-SHOWCASE]   [Space] -> toggle automatic LOD fly-through")
            print("[LOD-SHOWCASE]   [W / S] -> manual camera zoom")
            print("[LOD-SHOWCASE] Viewport debug modes (Viewport > Show):")
            print("[LOD-SHOWCASE]   - Octree Bounds: octree 3D AABB wireframes")
            print("[LOD-SHOWCASE]   - LOD Coloration: green (LOD0) / yellow (LOD1) / orange (LOD2) / red (culled)")
            print("[LOD-SHOWCASE]   - LOD & Octree HUD: live performance card in the viewport")
            print("[LOD-SHOWCASE] ════════════════════════════════════════════════════════════════")
        end
    end

    logTimer = logTimer + dt

    if Input.IsKeyPressed and cameraTr then
        local k1 = Input.IsKeyPressed(49) or Input.IsKeyPressed("1")
        if k1 and not lastKey1 then
            autoPatrol = false
            cameraTr.Location = vec3.new(0.0, 3.5, 26.0)
            print("[LOD-SHOWCASE] >>> Teleported to [Pavilion A - Foliage (pebbles and bushes)]")
        end
        lastKey1 = k1

        local k2 = Input.IsKeyPressed(50) or Input.IsKeyPressed("2")
        if k2 and not lastKey2 then
            autoPatrol = false
            cameraTr.Location = vec3.new(0.0, 3.0, 10.0)
            print("[LOD-SHOWCASE] >>> Teleported to [Pavilion B - Character (mannequin)]")
        end
        lastKey2 = k2

        local k3 = Input.IsKeyPressed(51) or Input.IsKeyPressed("3")
        if k3 and not lastKey3 then
            autoPatrol = false
            cameraTr.Location = vec3.new(0.0, 3.2, -8.0)
            print("[LOD-SHOWCASE] >>> Teleported to [Pavilion C - Hard Surface (Hard Surface Debris Shard)]")
        end
        lastKey3 = k3

        local k4 = Input.IsKeyPressed(52) or Input.IsKeyPressed("4")
        if k4 and not lastKey4 then
            autoPatrol = false
            cameraTr.Location = vec3.new(0.0, 3.2, -26.0)
            print("[LOD-SHOWCASE] >>> Teleported to [Pavilion D - Primitives (sphere and cube)]")
        end
        lastKey4 = k4

        local k5 = Input.IsKeyPressed(53) or Input.IsKeyPressed("5")
        if k5 and not lastKey5 then
            autoPatrol = false
            cameraTr.Location = vec3.new(0.0, 3.0, -46.0)
            print("[LOD-SHOWCASE] >>> Teleported to [Pavilion E - Cull Boundary]")
        end
        lastKey5 = k5
    end

    local spaceDown = false
    if Input.IsKeyPressed then
        spaceDown = Input.IsKeyPressed(32) or Input.IsKeyPressed("Space")
    end
    if spaceDown and not lastSpace then
        autoPatrol = not autoPatrol
        print(string.format("[LOD-SHOWCASE] >>> Automatic fly-through: %s", autoPatrol and "on (smooth dolly)" or "paused"))
    end
    lastSpace = spaceDown

    local manualZ = 0.0
    if Input.IsKeyPressed then
        if Input.IsKeyPressed(87) or Input.IsKeyPressed("W") or Input.IsKeyPressed("Up") then
            manualZ = manualZ - 14.0 * dt
        end
        if Input.IsKeyPressed(83) or Input.IsKeyPressed("S") or Input.IsKeyPressed("Down") then
            manualZ = manualZ + 14.0 * dt
        end
    end

    if cameraTr then
        local loc = cameraTr.Location
        if autoPatrol then
            patrolTime = patrolTime + dt * patrolSpeed
            local wave = (math.sin(patrolTime) + 1.0) * 0.5 -- 0.0 ~ 1.0
            local newZ = patrolMinZ + wave * (patrolMaxZ - patrolMinZ)
            cameraTr.Location = vec3.new(loc.x, loc.y, newZ)
        elseif math.abs(manualZ) > 0.001 then
            local newZ = math.clamp(loc.z + manualZ, patrolMinZ - 10.0, patrolMaxZ + 10.0)
            cameraTr.Location = vec3.new(loc.x, loc.y, newZ)
        end
    end

    if logTimer >= 3.0 then
        logTimer = 0.0
        if cameraTr then
            local camZ = cameraTr.Location.z
            local zoneName = "Pavilion A (Foliage)"
            local focalZ = 18.0
            if camZ < -42.0 then
                zoneName = "Pavilion E (Cull Boundary)"
                focalZ = -55.0
            elseif camZ < -24.0 then
                zoneName = "Pavilion D (Primitives)"
                focalZ = -34.0
            elseif camZ < -6.0 then
                zoneName = "Pavilion C (Hard Surface)"
                focalZ = -16.0
            elseif camZ < 10.0 then
                zoneName = "Pavilion B (Character)"
                focalZ = 2.0
            end

            local dist = math.abs(camZ - focalZ)
            local currentStage = "LOD 0 (100%)"
            if dist > 65.0 then
                currentStage = "Culled"
            elseif dist > 35.0 then
                currentStage = "LOD 2 (25%)"
            elseif dist > 15.0 then
                currentStage = "LOD 1 (50%)"
            end

            print(string.format("[LOD-HUD] Camera Z=%.1f | Focus: %s | Distance=%.1fm | Stage: %s | Auto: %s",
                camZ, zoneName, dist, currentStage, autoPatrol and "on" or "off"))
        end
    end
end)

ecs:AddTeardownSystem("MeshLODShowcaseTeardown", function()
    inScope = nil
    cameraEntity = nil
    cameraTr = nil
    initialized = false
    autoPatrol = false
end)
