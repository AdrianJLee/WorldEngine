-- Two players guide the amber key into the lock. The host uses the same
-- request, private hand and public board callbacks as a remote player.
local PLAY, RESULT, BOARD, HAND = 4301, 4302, 4303, 4304
assert(Net:Define(PLAY, "Turn.Play", "request", 48))
assert(Net:Define(RESULT, "Turn.Result", "event", 32))
assert(Net:Define(BOARD, "Turn.Board", "field", 96))
assert(Net:Define(HAND, "Turn.Hand", "field", 40))

local KEY = "996000000000000005"
local PAWNS = { "996000000000000006", "996000000000000007" }
local NAMES = { "Cobalt", "Coral" }
local COLOURS = { "#76C4FFFF", "#FF9184FF" }
local SECONDS, CARDS = 15, 2
local TOTAL = CARDS * #PAWNS
local key = assert(ecs:ResolveEntity(KEY))
local config = assert(key:GetComponent("Script::CoopKey"))
local door = assert(config.Door)
local origin, closed = key:GetPosition(), door:GetPosition()
local lock = closed + vector.create(0, 0, (door:GetScale().z + key:GetScale().z) / 2)

local function place(progress)
    -- Absolute positions make a repeated update harmless. Keep the key
    -- flush with the front of the door when it rises.
    local lift = if progress == TOTAL then config.Lift else 0
    local p = origin + (lock - origin) * (progress / TOTAL)
    key:SetPosition(p.x, p.y + lift, p.z)
    door:SetPosition(closed.x, closed.y + lift, closed.z)
end

local function seat(players, id)
    if id == players[1] then return 1 end
    if id == players[2] then return 2 end
end

-- Authority state. Only the two persistent hand fields contain cards.
local match, serial = nil, 0
local function publishBoard()
    local view = NetTurn.View(0)
    local seconds = math.max(0, math.ceil((view.deadline - Net:Tick()) / match.hz))
    if match.version == view.version and match.seconds == seconds then return end
    match.version, match.seconds = view.version, seconds
    Net:Publish(KEY, BOARD, string.format("%d,%d,%d,%d,%d,%d,%d", serial, view.version,
        view.active, seconds, match.players[1], match.players[2], match.moves))
end

local function deal(players, hz)
    serial += 1
    match = { players = players, moves = 0, hz = hz }
    assert(NetTurn.Reset())
    local used = {}
    for _, player in ipairs(players) do
        for _ = 1, CARDS do
            local card
            repeat card = math.random(10000000, 99999999) until not used[card]
            used[card] = true
            assert(NetTurn.Deal(player, card))
        end
    end
    assert(NetTurn.Start(hz * SECONDS))
    -- Reliable delivery and the baseline's object order both put the key
    -- before the two pawn fields, so the receiver already knows its seat.
    publishBoard()
    for slot, player in ipairs(players) do
        NetTurn.PublishHand(player, PAWNS[slot], HAND)
    end
end

local function resolve(m)
    if not match then return "closed" end
    local slot = seat(match.players, m.sender)
    if not slot then return "spectator" end
    local round, command, version, card = string.match(m.data, "^(%d+),(%d+),(%d+),(%d+)$")
    if m.object ~= KEY or not round then return "invalid-action" end
    round, command, version, card = tonumber(round), tonumber(command), tonumber(version), tonumber(card)
    if command > 4294967295 or version > 4294967295 or card > 4294967295 then return "invalid-action" end
    if round ~= serial then return "stale-version" end

    -- Only check the puzzle for a current first choice. Let NetTurn classify
    -- retries, expired turns, unknown cards and incorrect command numbers.
    local view = NetTurn.View(m.sender)
    if view.active == m.sender and view.version == version and Net:Tick() < view.deadline
        and command == 1 and #view.hand == 2 and table.find(view.hand, card) then
        local choose = if version % 2 == 1 then math.min else math.max
        if card ~= choose(view.hand[1], view.hand[2]) then return "wrong-card" end
    end
    local result = NetTurn.Play(m.sender, command, version, card)
    if result == "played" then
        match.moves += 1
        place(match.moves)
        publishBoard()
        NetTurn.PublishHand(m.sender, PAWNS[slot], HAND)
    end
    return result
end

assert(Net:OnRequired(PLAY, function(m)
    if Net:IsAuthority() then Net:Send(RESULT, resolve(m), m.sender) end
end))

-- Local presentation. Never ask the authority VM for another participant's
-- cards, even when running as the listen host.
local board, hand, pending, note = nil, {}, false, ""
local connection, online, readySent, firstFrame = nil, false, false, true
local stats, nextSample = "", 0
local function reset()
    if match and key:IsValid() and door:IsValid() then place(0) end
    match, serial, online, readySent = nil, 0, false, false
    board, hand, pending, note, stats, nextSample = nil, {}, false, "", "", 0
end
ecs:AddTeardownSystem("TurnStop", reset)

assert(Net:OnRequired(BOARD, function(m)
    if m.object ~= KEY then return end
    if m.data == "waiting" then
        board, hand, pending, note = nil, {}, false, ""
        return
    end
    local r, v, a, s, p1, p2, n = string.match(m.data, "^(%d+),(%d+),(%d+),(%d+),(%d+),(%d+),(%d+)$")
    if not r then return end
    local b = { round = tonumber(r), version = tonumber(v), active = tonumber(a), seconds = tonumber(s),
        players = { tonumber(p1), tonumber(p2) }, moves = tonumber(n) }
    if not board or b.round ~= board.round then
        hand, pending, note = {}, false, ""
    elseif b.version ~= board.version then
        pending = false
        note = if b.moves == board.moves then "Time expired. Turn passed." else ""
    end
    board = b
end))
assert(Net:OnRequired(HAND, function(m)
    if m.kind ~= "field" or not board then return end
    local slot = seat(board.players, Net:LocalId())
    if not slot or m.object ~= PAWNS[slot] then
        -- Fail closed and make a routing fault observable without printing the field.
        error("Private hand delivered to the wrong seat")
    end
    local values = string.split(m.data, ",")
    local version = tonumber(values[1])
    -- A teammate's action or a timeout can advance the public version
    -- without changing this particular hand.
    if not version or version > board.version or #values > CARDS + 1 then return end
    hand = {}
    for i = 2, #values do hand[i - 1] = tonumber(values[i]) end
end))

local feedback = {
    played = "Card accepted.", duplicate = "Already played.", spectator = "Spectators cannot play.",
    ["stale-version"] = "Turn expired.", ["out-of-turn"] = "Wait for your turn.",
    ["invalid-sequence"] = "Action out of sequence.", ["missing-card"] = "Card not in your hand.",
    ["wrong-card"] = "Check the higher / lower clue.", ["invalid-action"] = "Invalid action.",
    closed = "Deal closed.",
}
assert(Net:OnRequired(RESULT, function(m)
    pending, note = false, feedback[m.data] or "Request declined."
end))

ecs:AddSystem("TurnFixed", function(dt)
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
    if me ~= 0 and tick >= nextSample then
        local state = Net:Status()
        local preset = string.match(state, '"emulation":"(%a+)"') or "network"
        local rtt = string.match(state, '"rtt":(%d+)') or "-"
        stats = string.format("%s    RTT %s ms", preset, rtt)
        nextSample = tick + hz
    end
    if not authority then return end
    local pair = #members >= 2 and members[1].ready and members[2].ready
    if match and (not pair or match.players[1] ~= members[1].id or match.players[2] ~= members[2].id) then
        match = nil
        NetTurn.Reset()
        place(0)
        Net:Publish(KEY, BOARD, "waiting")
    end
    if pair and not match then deal({ members[1].id, members[2].id }, hz) end
    if match and match.moves < TOTAL then publishBoard() end
end, "Fixed")

local function play(card)
    local action = string.format("%d,%d,%d,%d", board.round, CARDS - #hand + 1, board.version, card)
    pending = Net:Send(PLAY, action, 0, KEY)
    note = if pending then "Waiting for confirmation..." else "Check your connection and ready state."
end

ui.onDraw(function()
    if firstFrame then
        Input.SetCursorLocked(false)
        Input.SetCursorVisible(true)
        firstFrame = false
    end
    local me = Net:LocalId()
    if not board or me == 0 then
        ui.panel(16, 16, 392, 128, "Amber vault    |    Two-player card puzzle")
        if me == 0 and not (connection and connection:State() == "pending") then
            ui.text(32, 56, if Net:Error() ~= "" then "Connection failed. Try again." else "Two players take turns to open the vault.", 14)
            if not Net:CanHost() then ui.text(32, 100, "Client build", 14)
            elseif ui.button("turn_host", 32, 92, 176, 28, "Host local") then connection = Net:Host() end
            if ui.button("turn_join", 216, 92, 176, 28, "Join local") then connection = Net:Join("127.0.0.1") end
        else
            ui.text(32, 56, if me == 0 then "Connecting..." else "Waiting for two ready players.", 14)
            if me ~= 0 then ui.text(32, 92, "Each player gets two private cards.", 14) end
        end
        return
    end

    local slot, active = seat(board.players, me), seat(board.players, board.active)
    local mine = board.active == me
    local role = if slot then NAMES[slot] else "Spectator"
    local title = if active then NAMES[active] else "Complete"
    ui.panel(16, 16, 392, 236, "Amber vault    |    Guide the key to the door")
    ui.text(32, 52, string.format("%s    Player %d", role, me), 15, COLOURS[slot] or "#E1ECF8FF")
    ui.text(224, 52, stats, 13)
    ui.text(32, 80, string.format("Deal %d    Turn %d    %s    %d s", board.round, board.version, title, board.seconds), 15)
    local clue = if not active then "Vault open!" elseif mine then "Your turn" else title .. " to play"
    ui.text(32, 108, string.format("Locks %d / %d    %s", board.moves, TOTAL, clue), 15, "#F5C75EFF")
    if not slot then
        ui.text(32, 140, "Watching the puzzle. Both hands are private.", 14)
    elseif #hand == 0 then
        ui.text(32, 140, if active then "No cards in hand." else "All cards played.", 14)
    else
        local instruction = if not mine then "Your hand" elseif #hand == 1 then "Play your last card."
            elseif board.version % 2 == 1 then "Play the lower card." else "Play the higher card."
        ui.text(32, 140, instruction, 14)
        for i, card in ipairs(hand) do
            local x = 32 + (i - 1) * 184
            if mine and not pending then
                if ui.button("turn_card_" .. i, x, 168, 176, 28, "Play " .. card) then play(card) end
            else
                ui.text(x, 172, "Card " .. card, 15, "#BAC9D9FF")
            end
        end
    end
    if note ~= "" then ui.text(32, 212, note, 14) end
end)
