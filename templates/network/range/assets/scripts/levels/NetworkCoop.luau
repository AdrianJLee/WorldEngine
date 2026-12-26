-- Cobalt pushes along +X. Coral shoots down -Z from a fixed crouch.
-- Only the authority operates the swept actor, the crate and the eye archive.
local ACTION, DENIED, BOARD, SAMPLE = 4401, 4402, 4403, 4404
assert(Net:Define(ACTION, "Range.Action", "request", 64))
assert(Net:Define(DENIED, "Range.Denied", "event", 64))
assert(Net:Define(BOARD, "Range.Board", "field", 320))
assert(Net:Define(SAMPLE, "Range.Sample", "event", 320, true))

local KEY, PUSHER, SHOOTER = "996000000000000005", "996000000000000006", "996000000000000007"
local CRATE, TARGET = "996000000000000009", "996000000000000010"
local camera = assert(ecs:ResolveEntity("996000000000000001"))
local floor = assert(ecs:ResolveEntity("996000000000000008"))
local key = assert(ecs:ResolveEntity(KEY))
local config = assert(key:GetComponent("Script::CoopKey"))
local door, blue, red = assert(config.Door), assert(config.PlayerOne), assert(config.PlayerTwo)
local box, plate = assert(ecs:ResolveEntity(CRATE)), assert(ecs:ResolveEntity(TARGET))
local blueId = assert(blue:GetComponent("NetworkIdentityComponent"))
local redId = assert(red:GetComponent("NetworkIdentityComponent"))
local blueOwner, redOwner = blueId.Owner, redId.Owner
local blueStart, redStart, redSize = blue:GetPosition(), red:GetPosition(), red:GetScale()
local closed, keyStart = door:GetPosition(), key:GetPosition()
local floorSize, floorPos = floor:GetScale(), floor:GetPosition()
local ground = floorPos.y + floorSize.y * floor:GetComponent("BoxCollider3DComponent").HalfExtents.y
local half = box:GetComponent("BoxCollider3DComponent").HalfExtents * box:GetScale()
local radius = blue:GetScale().x / 2
local speed = 2.2 -- m/s
local eye = vector.create(0, 0.3, 0) -- local offset, scaled by the crouched mesh
local ray = vector.create(0, 0, -1)
local zero = vector.create(0, 0, 0)
local target = plate:GetPosition()
local rest = ground + half.y
local finish = target.x - radius - 0.04 -- stop short of Coral's firing lane
local lockZ = closed.z + (door:GetScale().z + key:GetScale().z) / 2
local lockY = target.y + (plate:GetScale().y + key:GetScale().y) / 2 + 0.12

-- An oblique view keeps the crate visible between the shooter and the plate.
camera:SetPosition(-4.8, 4.7, 7.3)
camera:LookAt(0, 1.1, 0.1)

local function vault(open)
    local lift = if open then config.Lift else 0
    door:SetPosition(closed.x, closed.y + lift, closed.z)
    key:SetPosition(closed.x, lockY + lift, lockZ)
end

local function slot(players, id)
    if players[1] == id then return 1 end
    if players[2] == id then return 2 end
end

-- The board is a reliable baseline. Live readings are replaceable, unlike
-- commands: neither an action nor its acknowledgement uses the lossy lane.
local game, serial = nil, 0
local function publish()
    local g = game
    local o = g.origin
    Net:Publish(KEY, BOARD, table.concat({serial, g.players[1], g.players[2], g.hz,
        g.last[1], g.last[2], g.shots, g.result, g.sampled, g.age, o.x, o.y, o.z, g.distance}, ","))
end

local function begin(players, hz)
    serial += 1
    game = {
        players = players, hz = hz, last = {0, 0}, axis = 0, step = 0,
        shots = 0, result = "Ready", sampled = 0, age = 0, origin = zero, distance = 0,
        stable = 0, fall = 0, contact = nil, impulseSpeed = 0,
    }
    blueId.Owner, redId.Owner = players[1], players[2]
    blue:SetPosition(blueStart)
    -- Feet stay on the authored floor. The eye sits at 80% of crouch height.
    local height = redSize.y * 0.625
    red:SetScale(redSize.x, height, redSize.z)
    red:SetPosition(target.x, ground + height / 2, blueStart.z + half.z + redSize.z)
    vault(false)
    assert(Physics.ResetRigidBody3D(box))
    assert(NetMotion.Open(1, blueStart, speed, radius))
    NetMotion.TrackEye(SHOOTER) -- invalidate any samples from the last pair
    assert(NetMotion.TrackEye(SHOOTER, eye))
    publish()
end

local function finishRound()
    if not game then return end
    NetMotion.Close(1)
    if Net:IsAuthority() then NetMotion.TrackEye(SHOOTER) end
    blueId.Owner, redId.Owner = blueOwner, redOwner
    blue:SetPosition(blueStart)
    red:SetPosition(redStart)
    red:SetScale(redSize)
    door:SetPosition(closed)
    key:SetPosition(keyStart)
    game = nil
end

local function action(m)
    local g = game
    if not g or g.reset then return "Waiting for the next round." end
    local who = slot(g.players, m.sender)
    if not who or m.object ~= (if who == 1 then PUSHER else SHOOTER) then return "Not your pawn." end
    local r, n, verb, t = string.match(m.data, "^(%d+),(%d+),(%a+),(%d+)$")
    if not r then return "Invalid command." end
    if tonumber(r) ~= serial then return "Stale round." end
    n, t = tonumber(n), tonumber(t)
    if n ~= g.last[who] + 1 or n > 4294967295 then return "Out of sequence." end
    if who == 1 and verb == "reset" then
        g.reset = true
        return
    end
    if not g.armed then return "Wait for the crate to land." end
    if g.result == "Hit" then return "Vault open. Reset to play again." end
    if who == 1 and (verb == "push" or verb == "stop" or verb == "back") then
        g.axis = if verb == "push" then 1 elseif verb == "back" then -1 else 0
    elseif who == 2 and verb == "fire" then
        local now = Net:Tick()
        if t < g.armed or t >= now or t <= g.sampled then return "Invalid shot time." end
        -- The player reports the server step they saw, never an origin, hit,
        -- distance or damage. SampleHistory enforces the 250 ms archive limit.
        local hit = NetMotion.SampleHistory(t, SHOOTER, ray, floorSize.z)
        if not hit then return "Shot expired. Fire again." end
        g.shots += 1
        g.sampled, g.age, g.origin, g.distance = t, now - t, hit.origin, hit.distance
        g.result = if hit.hit == TARGET then "Hit" elseif hit.hit == CRATE then "Blocked" else "Miss"
        if g.result == "Hit" then vault(true) end
    else
        return "Wrong role or command."
    end
    g.last[who] = n
    publish()
end

assert(Net:OnRequired(ACTION, function(m)
    if not Net:IsAuthority() then return end
    local denial = action(m)
    if denial then Net:Send(DENIED, denial, m.sender) end
end))

local function simulate(tick, dt)
    local g = game
    local p = NetMotion.State(1).position
    blue:SetPosition(p)
    local b = box:GetPosition()
    local v = Physics.GetLinearVelocity(box:GetID())
    if not g.armed then
        g.fall = math.min(g.fall, v.y)
        if math.abs(b.y - rest) < 0.025 and math.abs(v.y) < 0.05 then
            g.stable += 1
            if g.stable >= math.ceil(g.hz / 6) then g.armed = tick end
        else
            g.stable = 0
        end
    end
    if not g.contact and g.armed and v.x > 0.1 then
        -- Save both the swept centre and the first measured body velocity;
        -- the box may already have integrated one step by the next HUD packet.
        g.contact, g.impulseSpeed = p.x, v.x
    end
    local stride = speed * dt
    local dest = math.clamp(p.x + g.axis * stride, blueStart.x, finish)
    g.step += 1
    assert(NetMotion.SubmitInput(1, g.step, vector.create((dest - p.x) / stride, 0, 0)))
    if tick % math.max(1, math.floor(g.hz / 30)) == 0 then
        Net:Send(SAMPLE, table.concat({serial, tick, g.armed or 0, p.x,
            b.x, b.y, b.z, v.x, v.y, v.z, g.fall, g.contact or 0, g.impulseSpeed}, ","), 0, CRATE)
    end
end

-- Each screen, including the listen host, consumes the same network data.
-- NetworkIdentityComponent applies the final world transforms after physics.
local board, sample, pending, note = nil, nil, nil, ""
local online, readySent, connection, first = false, false, nil, true
local stats, nextStats = "", 0
local function reset()
    finishRound()
    board, sample, pending, note = nil, nil, nil, ""
    online, readySent, nextStats, stats = false, false, 0, ""
end
ecs:AddTeardownSystem("RangeStop", reset)

assert(Net:OnRequired(BOARD, function(m)
    if m.object ~= KEY then return end
    if m.data == "waiting" then
        board, sample, pending, note = nil, nil, nil, ""
        return
    end
    local f = string.split(m.data, ",")
    if #f ~= 14 then return end
    local round = tonumber(f[1])
    if not board or board.round ~= round then sample, pending, note = nil, nil, "" end
    board = {
        round = round, players = {tonumber(f[2]), tonumber(f[3])}, hz = tonumber(f[4]),
        last = {tonumber(f[5]), tonumber(f[6])}, shots = tonumber(f[7]), result = f[8],
        sampled = tonumber(f[9]), age = tonumber(f[10]),
        origin = vector.create(tonumber(f[11]), tonumber(f[12]), tonumber(f[13])), distance = tonumber(f[14]),
    }
    local who = slot(board.players, Net:LocalId())
    if who and pending and board.last[who] >= pending then pending = nil end
end))

assert(Net:OnRequired(SAMPLE, function(m)
    if not board or m.object ~= CRATE then return end
    local f = string.split(m.data, ",")
    if #f ~= 13 or tonumber(f[1]) ~= board.round then return end
    for i = 2, #f do f[i] = tonumber(f[i]) end
    if sample and f[2] <= sample.tick then return end
    sample = {tick = f[2], armed = f[3], x = f[4], pos = vector.create(f[5], f[6], f[7]),
        vel = vector.create(f[8], f[9], f[10]), fall = f[11], contact = f[12], impulseSpeed = f[13]}
end))
assert(Net:OnRequired(DENIED, function(m) pending, note = nil, m.data end))

ecs:AddSystem("RangeFixed", function(dt)
    while Net:Poll() do end
    local me, authority = Net:LocalId(), Net:IsAuthority()
    if me == 0 and not authority then
        if online then reset() end
        return
    end
    online = true
    local members, tick, hz = Net:Players(), Net:Tick(), math.round(1 / dt)
    if me ~= 0 and not readySent then
        for _, member in ipairs(members) do
            if member.id == me then readySent = member.ready or Net:SetReady(true) end
        end
    end
    if tick == 0 then return end
    if me ~= 0 and tick >= nextStats then
        local state = Net:Status()
        local preset = string.match(state, '"emulation":"(%a+)"') or "network"
        local rtt = string.match(state, '"rtt":(%d+)') or "-"
        stats = string.format("%s    RTT %s ms", preset, rtt)
        nextStats = tick + hz
    end
    if not authority then return end
    local pair = #members >= 2 and members[1].ready and members[2].ready
    if game and (not pair or members[1].id ~= game.players[1] or members[2].id ~= game.players[2]) then
        finishRound()
        Net:Publish(KEY, BOARD, "waiting")
    end
    if pair and (not game or game.reset) then begin({members[1].id, members[2].id}, hz) end
    if game then simulate(tick, dt) end
end, "Fixed")

local function send(who, verb)
    if pending then return end
    local n = board.last[who] + 1
    local data = table.concat({board.round, n, verb, sample.tick}, ",")
    if Net:Send(ACTION, data, 0, if who == 1 then PUSHER else SHOOTER) then
        pending, note = n, ""
    else
        note = "Check your connection and ready state."
    end
end

local function button(label, x, y, w, shortcut)
    return ui.button("range_" .. label, x, y, w, 28, label) or Input.IsKeyJustPressed(shortcut)
end

ui.onDraw(function()
    if first then
        Input.SetCursorLocked(false)
        Input.SetCursorVisible(true)
        first = false
    end
    local me = Net:LocalId()
    local who = board and slot(board.players, me)
    if not who or not sample or me == 0 then
        ui.panel(16, 16, 416, 128, "Vault range    |    Two players")
        if me == 0 and not (connection and connection:State() == "pending") then
            ui.text(32, 56, if Net:Error() ~= "" then "Connection failed. Try again." else "Push the crate and shoot the gold target.", 14)
            if not Net:CanHost() then ui.text(32, 100, "Client build", 14)
            elseif button("Host [H]", 32, 92, 184, "H") then connection = Net:Host(27777, 2) end
            if button("Join [J]", 224, 92, 192, "J") then connection = Net:Join("127.0.0.1") end
        else
            ui.text(32, 56, if me == 0 then "Connecting..." else "Waiting for two ready players.", 14)
            if button("Leave [L]", 32, 92, 184, "L") then Net:Leave() reset() connection = nil end
        end
        return
    end
    local p, v, o = sample.pos, sample.vel, board.origin
    local name = if who == 1 then "Cobalt" else "Coral"
    local colour = if who == 1 then "#76C4FFFF" else "#FF9184FF"
    ui.panel(16, 16, 472, 256, "Vault range    |    Push clear, then fire")
    ui.text(32, 48, string.format("%s    Player %d    Round %d    %d Hz", name, me, board.round, board.hz), 14, colour)
    ui.text(320, 48, stats, 13)
    ui.text(32, 72, string.format("Step %d    Cobalt X %.3f m    Crate %.3f, %.3f, %.3f m", sample.tick, sample.x, p.x, p.y, p.z), 13)
    ui.text(32, 92, string.format("Velocity %.3f, %.3f, %.3f m/s    Fall %.3f m/s", v.x, v.y, v.z, sample.fall), 13)
    ui.text(32, 112, string.format("Contact X %.3f m    Crate speed %.3f m/s", sample.contact, sample.impulseSpeed), 13)
    ui.text(32, 136, string.format("Shot %d    %s    %.3f m    Step %d    Age %d", board.shots, board.result,
        board.distance, board.sampled, board.age), 14, "#FFD475FF")
    ui.text(32, 156, string.format("Eye %.3f, %.3f, %.3f m", o.x, o.y, o.z), 13)
    local hint = if pending then "Waiting for confirmation..." elseif note ~= "" then note
        elseif sample.armed == 0 then "Wait for the crate to land."
        elseif board.result == "Hit" then "Vault open! Cobalt can reset the range."
        elseif who == 1 then "Push right to clear the lane. Stop or reverse at any time."
        else "Fire down the lane. The crate blocks low shots."
    ui.text(32, 180, hint, 14)
    if sample.armed > 0 and board.result ~= "Hit" then
        if who == 1 then
            if button("Push [D]", 32, 216, 80, "D") then send(who, "push") end
            if button("Stop", 120, 216, 64, "Space") then send(who, "stop") end
            if button("Back [A]", 192, 216, 80, "A") then send(who, "back") end
        elseif button("Fire [F]", 32, 216, 152, "F") then send(who, "fire") end
    end
    if who == 1 and button("Reset [R]", 280, 216, 88, "R") then send(who, "reset") end
    if button("Leave [L]", 376, 216, 96, "L") then Net:Leave() reset() connection = nil end
end)
