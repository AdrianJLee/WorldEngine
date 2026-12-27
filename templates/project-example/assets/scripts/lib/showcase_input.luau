-- Register the sample input map and page shortcuts in the caller's script scope.
local function bind(pawn)
    local lastMoveSign = 0
    local registered = false
    local keys = { { "I", "inventory" }, { "U", "world" }, { "M", "menu" } }
    local held = {}

    local function demo(tag: string, detail: string?)
        if detail then
            print(string.format("[INPUT-DEMO] %-22s %s", tag, detail))
        else
            print(string.format("[INPUT-DEMO] %s", tag))
        end
    end

    ecs:AddSystem("PlayerInputSystem", "Update", function(dt: number)
        if not pawn:IsValid() then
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
            events.emit("InputShowcaseNavigate", "toggle")
            demo("UI", "Toggle HUD")
        end

        for _, binding in ipairs(keys) do
            local key, page = binding[1], binding[2]
            local down = Input.IsKeyPressed(key)
            if down and not held[key] then
                events.emit("InputShowcaseNavigate", page)
                demo("UI", "Toggle " .. page)
            end
            held[key] = down
        end

        if math.abs(moveAxis) > 0.05 then
            local speed = isSprinting and 8.0 or 4.0
            pawn:Translate(moveAxis * speed * dt, 0.0, 0.0)
        end
    end)

    print("[INPUT-DEMO] PlayerInputSystem registered (7 actions / 1 axis / 2 contexts from input.weinput)")

    ecs:AddTeardownSystem("EnhancedInputTeardown", function()
        registered = false
        table.clear(held)
    end)
end

return { bind = bind }
