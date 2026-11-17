-- =============================================================================
-- =============================================================================
--
--
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local inScope: boolean? = nil
local lastMoveSign = 0
local registered = false
local lastKeyI = false
local lastKeyU = false

local function demo(tag: string, detail: string?)
    if detail then
        print(string.format("[INPUT-DEMO] %-22s %s", tag, detail))
    else
        print(string.format("[INPUT-DEMO] %s", tag))
    end
end

ecs:AddSystem("PlayerInputSystem", "Update", function(dt: number)
    if inScope == nil then
        if SceneScope and type(SceneScope.owns) == "function" then
            inScope = SceneScope.owns("Input Demo Stage")
        else
            local found = false
            local q = ecs:Query({ "TagComponent" })
            q:Each(function(_e, tag)
                if tag.Tag == "Input Demo Stage" then
                    found = true
                end
            end)
            inScope = found
        end
    end
    if not inScope then
        return
    end
    if not registered then
        registered = true
        demo("consume input.weinput", "(7 actions / 1 axis / 2 contexts)")
    end

    local moveAxis = Input.Axis("Move")
    local sign = 0
    if moveAxis > 0.05 then
        sign = 1
    elseif moveAxis < -0.05 then
        sign = -1
    end
    if sign ~= lastMoveSign then
        if sign == 0 then
            demo("Move axis", string.format("%+.2f -> idle", moveAxis))
        else
            demo("Move axis", string.format("%+.2f -> %s", moveAxis,
                sign > 0 and "MoveRight(positive)" or "MoveLeft(negative)"))
        end
        lastMoveSign = sign
    end

    if Input.Pressed("Jump") then
        if Input.HasContext("Vehicle") then
            demo("Jump", "Vehicle context: Space = handbrake (context overrides the same action)")
        else
            demo("Jump", "Walking context: Space = Jump")
        end
    end

    if Input.Pressed("Dodge") then
        demo("Dodge (double_tap)", "Double-tap Space -> tactical roll")
        Input.Rumble(0.3, 0.3, 0.15)
    end

    local isSprinting = Input.Down("Sprint")
    if Input.Pressed("Sprint") then
        demo("Sprint (hold)", "Hold for 0.3s -> sprint starts")
    end
    if Input.Released("Sprint") then
        demo("Sprint (hold)", "Release -> sprint ends")
    end

    if Input.Pressed("Fire") then
        demo("Fire (pulse)", "Pulse fire (interval 0.12s)")
        Input.Rumble(0.1, 0.5, 0.08)
    end

    if Input.Pressed("Interact") then
        if Input.HasContext("Vehicle") then
            Input.PopContext("Vehicle")
            demo("Interact (tap)", "Exit vehicle -> pop Vehicle context (restore walking)")
        else
            Input.PushContext("Vehicle")
            demo("Interact (tap)", "Enter vehicle -> push Vehicle context (Space becomes handbrake)")
            Input.Rumble(0.4, 0.6, 0.25)
        end
        if ui.isOpen() then
            ui.close()
            demo("UI", "Close HUD ('ui/hud.wui')")
        else
            if ui.open("ui/hud.wui") then
                demo("UI", "Open HUD ('ui/hud.wui')")
            else
                demo("UI", "Failed to open HUD (check the document path)")
            end
        end
    end

    local iDown = Input.IsKeyPressed and (Input.IsKeyPressed("I") or Input.IsKeyPressed(73)) or false
    if iDown and not lastKeyI then
        if ui.open("ui/inventory.wui") then
            demo("UI", "Open Inventory ('ui/inventory.wui')")
        end
    end
    lastKeyI = iDown

    local uDown = Input.IsKeyPressed and (Input.IsKeyPressed("U") or Input.IsKeyPressed(85)) or false
    if uDown and not lastKeyU then
        if ui.open("ui/world_hud.wui") then
            demo("UI", "Open World HUD ('ui/world_hud.wui')")
        end
    end
    lastKeyU = uDown

    local query = ecs:Query({ "TagComponent", "TransformComponent" })
    query:Each(function(e, tag, t)
        if tag.Tag == "Input Controlled Entity" or tag.Tag == "Input Demo Character" then
            if math.abs(moveAxis) > 0.05 then
                local speed = isSprinting and 8.0 or 4.0
                t.Location = t.Location + vec3.new(moveAxis * speed * dt, 0.0, 0.0)
            end
        end
    end)
end)

print("[INPUT-DEMO] PlayerInputSystem registered (7 actions / 1 axis / 2 contexts from input.weinput)")

ecs:AddTeardownSystem("EnhancedInputTeardown", function()
    inScope = nil
    registered = false
    lastKeyI = false
    lastKeyU = false
end)
