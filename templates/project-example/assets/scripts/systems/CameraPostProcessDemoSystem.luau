-- =============================================================================
-- =============================================================================
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local initialized = false
local inScope: boolean? = nil
local heroId = nil
local timer = 0.0
local logTimer = 0.0
local lastSpace = false
local lastF = false
local lastLmb = false

ecs:AddSystem("CameraPostProcessDemoSystem", "Update", function(dt: number)
    if inScope == nil then
        if SceneScope and type(SceneScope.owns) == "function" then
            inScope = SceneScope.owns("Camera PostProcess Stage")
        else
            local found = false
            local q = ecs:Query({ "TagComponent" })
            q:Each(function(_e, tag)
                if tag.Tag == "Camera PostProcess Stage" then found = true end
            end)
            inScope = found
        end
    end
    if not inScope then
        return
    end
    timer = timer + dt
    logTimer = logTimer + dt

    if not initialized then
        initialized = true
        print("[M2-DEMO] ═══════════════════════════════════════════════════════")
        print("[M2-DEMO] Camera and post-process demo started")

        local heroQuery = ecs:Query({ "TagComponent", "TransformComponent" })
        heroQuery:Each(function(e, tag, tr)
            if tag.Tag == "Hero Character" then
                heroId = e:GetID()
                print(string.format("[M2-DEMO] Found hero entity [ID: %d], initial position=(%.2f, %.2f, %.2f)",
                    heroId, tr.Location.x, tr.Location.y, tr.Location.z))
            end
        end)

        local vcamQuery = ecs:Query({ "TagComponent", "VirtualCameraComponent" })
        vcamQuery:Each(function(e, tag, vcam)
            if tag.Tag == "VirtualFollowCamera" then
                if heroId then
                    Camera.SetTarget(heroId)
                    print(string.format("[M2-DEMO] Virtual camera bound to hero [ID: %d]", heroId))
                end
                print(string.format("[M2-DEMO] Camera params: damping=(%.2f, %.2f, %.2f) | dead zone=(%.2f, %.2f) | look-ahead=%.2fs",
                    vcam.Damping.x, vcam.Damping.y, vcam.Damping.z, vcam.DeadZone.x, vcam.DeadZone.y, vcam.LookaheadTime))
            end
        end)
        print("[M2-DEMO] Controls:")
        print("[M2-DEMO]   [Space] -> heavy camera shake (Trauma 1.0)")
        print("[M2-DEMO]   [F]     -> full-screen hit flash (FlashWhite 1.0)")
        print("[M2-DEMO]   [LMB]   -> light hit shake (Trauma 0.5)")
        print("[M2-DEMO]   [A / D] -> manual hero movement (auto patrol resumes on release)")
        print("[M2-DEMO] ═══════════════════════════════════════════════════════")
    end

    local spaceDown = false
    if Input.IsKeyPressed then
        spaceDown = Input.IsKeyPressed("Space") or Input.IsKeyPressed(32)
    end
    if not spaceDown then
        spaceDown = Input.Down("Jump") or Input.Pressed("Jump") or Input.Pressed("Dodge")
    end

    if spaceDown and not lastSpace then
        Camera.Shake(1.0)
        print("[M2-DEMO] >>> [Space] heavy shake! Trauma 1.0")
    end
    lastSpace = spaceDown

    local fDown = false
    if Input.IsKeyPressed then
        fDown = Input.IsKeyPressed("F") or Input.IsKeyPressed(70)
    end
    if not fDown then
        fDown = Input.Down("Interact") or Input.Pressed("Interact")
    end

    if fDown and not lastF then
        PostProcess.FlashWhite(1.0, 3.5)
        print("[M2-DEMO] >>> [F] full-screen hit flash! (FlashWhite 1.0, decay 3.5/s)")
    end
    lastF = fDown

    local lmbDown = Input.Pressed("Fire")
    if lmbDown and not lastLmb then
        Camera.Shake(0.5)
        print("[M2-DEMO] >>> [LMB] hit shake (Trauma 0.5)")
    end
    lastLmb = lmbDown

    local manualAxis = 0.0
    if Input.IsKeyPressed then
        if Input.IsKeyPressed("A") or Input.IsKeyPressed("Left") then manualAxis = manualAxis - 1.0 end
        if Input.IsKeyPressed("D") or Input.IsKeyPressed("Right") then manualAxis = manualAxis + 1.0 end
    end
    if manualAxis == 0.0 then
        manualAxis = Input.Axis("Move")
    end

    local heroQuery = ecs:Query({ "TagComponent", "TransformComponent" })
    heroQuery:Each(function(e, tag, tr)
        if tag.Tag == "Hero Character" then
            local speed = 6.0
            if math.abs(manualAxis) > 0.05 then
                local velX = manualAxis * speed
                local newX = tr.Location.x + velX * dt
                newX = math.max(-10.0, math.min(10.0, newX))
                tr.Location = vec3.new(newX, tr.Location.y, tr.Location.z)

                if e:HasComponent("CharacterControllerComponent") then
                    local kcc = e:GetComponent("CharacterControllerComponent")
                    kcc.Velocity = vec3.new(velX, 0.0, 0.0)
                end
            else
                local newX = math.sin(timer * 0.8) * 5.0
                local velX = math.cos(timer * 0.8) * 4.0
                local newY = 1.2 + math.abs(math.sin(timer * 3.0)) * 0.4

                tr.Location = vec3.new(newX, newY, tr.Location.z)

                if e:HasComponent("CharacterControllerComponent") then
                    local kcc = e:GetComponent("CharacterControllerComponent")
                    kcc.Velocity = vec3.new(velX, 0.0, 0.0)
                end
            end
        end
    end)

    if logTimer >= 4.0 then
        logTimer = 0.0
        local camPos = Camera.GetPosition()
        print(string.format("[M2-DEMO-TICK] Main camera=(%.2f, %.2f, %.2f) | runtime=%.1fs",
            camPos.x, camPos.y, camPos.z, timer))
    end
end)

ecs:AddTeardownSystem("CameraPostProcessDemoTeardown", function()
    inScope = nil
    initialized = false
    heroId = nil
end)
