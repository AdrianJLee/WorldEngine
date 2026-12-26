-- Motion example for the authored NetworkCoop level. Positions never travel
-- from client to authority. Each downstream stream has its own ordering key.
local INPUT, DENIED = 4201, 4204
local SPEED = 3 -- metres per second
local REPLAY_STEPS = 256 -- NetMotion history capacity
local ZERO = vector.create(0, 0, 0)
assert(Net:Define(INPUT, "Motion.Input", "request", 48, true))
assert(Net:Define(DENIED, "Motion.Denied", "event", 48))

local floor = assert(ecs:ResolveEntity("996000000000000003"))
local door = assert(ecs:ResolveEntity("996000000000000004"))
local centre, size = floor:GetPosition(), floor:GetScale()
local gate, slab = door:GetPosition(), door:GetScale()

local function pawn(id, uuid, name, colour)
    local entity = assert(ecs:ResolveEntity(uuid))
    local identity = assert(entity:GetComponent("NetworkIdentityComponent"))
    local spawn, scale = entity:GetPosition(), entity:GetScale()
    local s = {
        id = id, uuid = uuid, name = name, colour = colour, entity = entity,
        identity = identity, originalOwner = identity.Owner, sync = identity.SyncTransform,
        spawn = spawn, position = spawn, owner = 0, generation = 0, frame = 0,
        -- Keep the whole mesh in the central half of the floor, in view.
        width = size.x / 4 - scale.x / 2, depth = size.z / 4 - scale.z / 2,
        face = gate.z + (slab.z + scale.z) / 2, side = (slab.x + scale.x) / 2,
    }
    -- This level drives the two visual transforms itself. Other scene objects
    -- continue to use ordinary replication.
    identity.SyncTransform = false
    return s
end

local seats = {
    pawn(1, "996000000000000006", "Cobalt", "#76C4FFFF"),
    pawn(2, "996000000000000007", "Coral", "#FF9184FF"),
}
local byObject = { [seats[1].uuid] = seats[1], [seats[2].uuid] = seats[2] }
local drive, denial = ZERO, ""
local active, readySent, suspended, connection = false, false, false, nil
local hz, delay = 0, 0

local function seatOf(player)
    if player == 0 then return end
    for _, s in ipairs(seats) do
        if s.owner == player then return s end
    end
end

local function move(s, p)
    s.entity:SetPosition(p.x, p.y, p.z)
end

local function assign(s, owner, generation, position)
    if seatOf(Net:LocalId()) == s or owner == Net:LocalId() and owner ~= 0 then
        drive, denial = ZERO, ""
    end
    NetMotion.Close(s.id)
    s.owner, s.generation, s.position = owner, generation, position
    s.identity.Owner = owner
    -- Each endpoint records its own origin for this generation. The first
    -- input will advance on the next fixed step, numbered 1 on the wire.
    s.born, s.received, s.inputTick, s.axes = Net:Tick(), 0, 0, ZERO
    s.sequence, s.staged, s.ack, s.frame = 0, 0, 0, 0
    s.corrections, s.peak, s.gap, s.lag, s.pending = 0, 0, 0, 0, 0
    if owner ~= 0 then
        s.lastOwner = owner
        assert(NetMotion.Open(s.id, position, SPEED))
    end
    move(s, position)
end

local function clear()
    active, readySent, drive, denial = false, false, ZERO, ""
    for _, s in ipairs(seats) do
        assign(s, 0, 0, s.spawn)
        s.lastOwner, s.packet = nil, nil
        s.identity.Owner = s.originalOwner
    end
end

ecs:AddTeardownSystem("MotionStop", function()
    clear()
    for _, s in ipairs(seats) do s.identity.SyncTransform = s.sync end
end)

-- Match the expanded, axis-aligned door faces on this level. Only the server
-- resolves door contact. A client predicts free travel within the floor pad.
local function constrain(s, p, axes, dt, authority)
    local step = SPEED * dt
    local v = axes * (step / math.max(1, vector.magnitude(axes)))
    local x = math.clamp(p.x + v.x, centre.x - s.width, centre.x + s.width)
    local z = math.clamp(p.z + v.z, centre.z - s.depth, centre.z + s.depth)
    if authority and z < s.face and math.abs(x - gate.x) < s.side then
        if p.z >= s.face - 0.0001 then
            z = s.face
        else
            x = gate.x + (if p.x < gate.x then -s.side else s.side)
        end
    end
    return vector.create((x - p.x) / step, 0, (z - p.z) / step)
end

local function submit(s, axes)
    s.sequence += 1
    assert(NetMotion.SubmitInput(s.id, s.sequence, axes))
end

assert(Net:OnRequired(INPUT, function(m)
    if not Net:IsAuthority() then return end
    local s = byObject[m.object]
    if not s or m.sender ~= s.owner then
        Net:Send(DENIED, "Not your pawn", m.sender)
        return
    end
    local g, tick, x, z = string.match(m.data, "^(%d+),(%d+),(%-?%d),(%-?%d)$")
    local now = Net:Tick()
    g, tick, x, z = tonumber(g), tonumber(tick), tonumber(x), tonumber(z)
    -- Relative clocks start at different times. A client cannot claim steps
    -- beyond its seat age plus the replay window, or buy more integration.
    if g and g ~= s.generation then
        Net:Send(DENIED, "Stale seat", m.sender)
        return
    end
    if not tick or tick <= s.inputTick or tick > now - s.born + REPLAY_STEPS
        or math.abs(x) > 1 or math.abs(z) > 1 then
        Net:Send(DENIED, "Invalid input", m.sender)
        return
    end
    s.received, s.inputTick, s.axes = now, tick, vector.create(x, 0, z)
end))
assert(Net:OnRequired(DENIED, function(m) denial = m.data end))

for _, s in ipairs(seats) do
    s.message = INPUT + s.id
    assert(Net:Define(s.message, "Motion." .. s.name, "event", 112, true))
    assert(Net:OnRequired(s.message, function(m)
        if Net:IsAuthority() or m.object ~= s.uuid then return end
        local t, g, player, ack, x, z = string.match(m.data, "^(%d+),(%d+),(%d+),(%d+),(%-?%d+),(%-?%d+)$")
        if not t then return end
        t, g, player, ack = tonumber(t), tonumber(g), tonumber(player), tonumber(ack)
        x, z = tonumber(x) / 1000, tonumber(z) / 1000
        local latest = s.packet or s
        if t <= latest.frame or t > 9007199254740991 or g < latest.generation or player > 4294967295
            or (g == latest.generation and player ~= latest.owner)
            or math.abs(x - centre.x) > s.width + 0.001 or math.abs(z - centre.z) > s.depth + 0.001 then return end
        -- Delivered before NetMotion.Advance. Consume after it so an ack for
        -- the current local step is already in the replay buffer.
        s.packet = { frame = t, generation = g, owner = player, ack = ack, p = vector.create(x, s.spawn.y, z) }
    end))
end

local function receive(s, me)
    local packet = s.packet
    if not packet then return end
    s.packet = nil
    local fresh = s.generation ~= packet.generation or s.owner ~= packet.owner
    if fresh then assign(s, packet.owner, packet.generation, packet.p) end
    s.frame, s.position = packet.frame, packet.p
    if s.owner == 0 then return end
    if s.owner ~= me then
        NetMotion.Snapshot(s.id, packet.frame, packet.p, fresh)
        return
    end
    local state = NetMotion.State(s.id)
    -- NetMotion.Advance records absolute local ticks even for a newly opened
    -- actor. Translate only at the replay boundary, never using server time.
    local confirmed = s.born + packet.ack
    if packet.ack <= s.ack or confirmed > state.tick then return end
    if NetMotion.Reconcile(s.id, confirmed, packet.p) then
        s.ack = packet.ack
        local error = NetMotion.State(s.id).correction
        if error > 0.001 then s.corrections += 1 end
        s.peak = math.max(s.peak, error)
    elseif state.tick - confirmed >= REPLAY_STEPS then
        -- The confirmed step fell out of history. Only restart prediction:
        -- the authority still expects increasing steps in this generation.
        assert(NetMotion.Open(s.id, packet.p, SPEED))
        s.sequence, s.ack, drive = 0, packet.ack, ZERO
    end
end

local function release(s)
    -- Freeze the last confirmed pose. A resumed seat gets a new generation
    -- and no held axes. A different player gets the authored spawn.
    assign(s, 0, s.generation + 1, s.position)
end

local function roster(players)
    local ready = {}
    for _, p in ipairs(players) do ready[p.id] = p.ready end
    for _, s in ipairs(seats) do
        if s.owner ~= 0 and not ready[s.owner] then release(s) end
    end
    for _, p in ipairs(players) do
        if p.ready and not seatOf(p.id) then
            local empty
            for _, s in ipairs(seats) do
                if s.owner == 0 and (not empty or s.lastOwner == p.id) then empty = s end
            end
            if empty then
                local origin = if empty.lastOwner == p.id then empty.position else empty.spawn
                assign(empty, p.id, empty.generation + 1, origin)
            end
        end
    end
end

local function simulate(s, tick, dt)
    if s.owner ~= 0 then
        local state = NetMotion.State(s.id)
        s.position = state.position
        move(s, s.position)
        -- Acknowledge only the local input tick whose axes just advanced.
        if state.sequence == s.sequence then s.ack = s.staged end
        if tick - s.received > math.ceil(hz / 4) then s.axes = ZERO end
        submit(s, constrain(s, s.position, s.axes, dt, true))
        s.staged = s.inputTick
    end
    if tick % math.max(1, math.round(hz / 20)) == 0 then
        local data = string.format("%.0f,%.0f,%.0f,%.0f,%.0f,%.0f",
            tick, s.generation, s.owner, s.ack or 0, s.position.x * 1000, s.position.z * 1000)
        Net:Send(s.message, data, 0, s.uuid)
    end
end

local function direction()
    local x = (Input.IsKeyPressed("D") and 1 or 0) - (Input.IsKeyPressed("A") and 1 or 0)
    local z = (Input.IsKeyPressed("S") and 1 or 0) - (Input.IsKeyPressed("W") and 1 or 0)
    if Input.IsKeyPressed("Space") then drive = ZERO return ZERO end
    if x == 0 and z == 0 then return drive end
    drive = ZERO
    return vector.create(x, 0, z)
end

ecs:AddSystem("MotionFixed", function(dt)
    local me, authority, tick = Net:LocalId(), Net:IsAuthority(), Net:Tick()
    while true do
        local event = Net:Poll()
        if not event then break end
        if authority and event.kind == "disconnected" then
            local old = seatOf(event.sender)
            if old then release(old) end
        end
    end
    if me == 0 and not authority then
        if active then clear() end
        return
    end
    active, suspended = true, false
    hz = math.round(1 / dt)
    delay = math.max(1, math.ceil(hz * 0.1))
    local players = Net:Players()
    if me ~= 0 and not readySent then
        for _, p in ipairs(players) do
            if p.id == me then readySent = p.ready or Net:SetReady(true) end
        end
    end
    if tick == 0 then return end
    if authority then
        roster(players)
        for _, s in ipairs(seats) do simulate(s, tick, dt) end
    else
        for _, s in ipairs(seats) do receive(s, me) end
    end
    local s = seatOf(me)
    if not s then return end
    local axes = direction()
    if not authority then
        local state = NetMotion.State(s.id)
        move(s, state.position)
        s.gap, s.pending = vector.magnitude(state.position - s.position), state.pending
        submit(s, constrain(s, state.position, axes, dt, false))
    end
    -- Held axes and zeroes are retransmitted, so a lost stop is recoverable.
    local data = string.format("%.0f,%.0f,%.0f,%.0f", s.generation, tick - s.born + 1, axes.x, axes.z)
    Net:Send(INPUT, data, 0, s.uuid)
end, "Fixed")

ecs:AddSystem("MotionPresentation", function()
    local me = Net:LocalId()
    if me == 0 or Net:IsAuthority() then return end
    for _, s in ipairs(seats) do
        if s.owner ~= 0 and s.owner ~= me then
            local p = NetMotion.SampleRemote(s.id, delay)
            if p then
                local shown = vector.create(math.clamp(p.x, centre.x - s.width, centre.x + s.width), p.y,
                    math.clamp(p.z, centre.z - s.depth, centre.z + s.depth))
                move(s, shown)
                s.lag = math.max(s.lag, vector.magnitude(shown - s.position))
            end
        end
    end
end)

local function button(label, x, y, w)
    return ui.button("motion_" .. label, x, y, w, 28, label)
end

local first = true
ui.onDraw(function()
    if first then
        Input.SetCursorLocked(false)
        Input.SetCursorVisible(true)
        first = false
    end
    local me = Net:LocalId()
    local s = seatOf(me)
    if not s then
        ui.panel(16, 16, 400, 128, "Motion lab")
        local pending = connection and connection:State() == "pending"
        local status = if pending or me ~= 0 then "Waiting for a seat..."
            elseif Net:Error() ~= "" then "Connection failed. Try again."
            elseif suspended then "Paused. Resume within 15 seconds."
            elseif Net:CanHost() then "Host or join a local two-player game." else "Join a local two-player game."
        ui.text(32, 56, status, 14)
        if pending or me ~= 0 or suspended then
            if suspended and not pending and (button("Resume", 32, 92, 176) or Input.IsKeyJustPressed("R")) then
                connection = Net:Resume()
            end
            if button("Leave", 216, 92, 184) or Input.IsKeyJustPressed("L") then
                Net:Leave()
                clear()
                connection, suspended = nil, false
            end
        else
            if not Net:CanHost() then ui.text(32, 100, "Client build", 14)
            elseif button("Host [H]", 32, 92, 176) or Input.IsKeyJustPressed("H") then connection = Net:Host(27777, 2) end
            if button("Join [J]", 216, 92, 184) or Input.IsKeyJustPressed("J") then connection = Net:Join("127.0.0.1") end
        end
        return
    end
    local other = seats[3 - s.id]
    local role = if Net:IsAuthority() then "Authority" else "Prediction"
    ui.panel(16, 16, 480, 216, "Motion lab    |    Hold WASD or click a direction")
    ui.text(32, 52, string.format("%s    Player %d    %s    %d Hz    Seat %d", s.name, me, role, hz, s.generation), 15, s.colour)
    ui.text(32, 76, string.format("Server %.3f, %.3f m    Gap %.3f m    Ack %d    Pending %d",
        s.position.x, s.position.z, s.gap, s.ack, s.pending), 13)
    ui.text(32, 100, string.format("Corrections %d    Peak %.3f m    Remote peak lag %.3f m",
        s.corrections, s.peak, other.lag or 0), 13)
    if button("Left", 32, 128, 80) then drive = vector.create(-1, 0, 0) end
    if button("Right", 120, 128, 80) then drive = vector.create(1, 0, 0) end
    if button("Forward", 208, 128, 88) then drive = vector.create(0, 0, -1) end
    if button("Back", 304, 128, 80) then drive = vector.create(0, 0, 1) end
    if button("Stop", 392, 128, 88) then drive = ZERO end
    ui.text(32, 184, if denial ~= "" then denial else "Space to stop", 14, "#F5C75EFF")
    if not Net:IsAuthority() and (button("Pause link", 216, 176, 136) or Input.IsKeyJustPressed("P")) then
        if Net:Suspend() then
            clear()
            suspended, connection = true, nil
        end
    end
    if button("Leave", 360, 176, 120) or Input.IsKeyJustPressed("L") then
        Net:Leave()
        clear()
        connection, suspended = nil, false
    end
end)
