-- The host submits requests through the same fixed-step handler as a client.
local key = "996000000000000005"
local action, result, shared, inventory = 4101, 4102, 4103, 4104
assert(Net:Define(action, "Vault.Action", "request", 16))
assert(Net:Define(result, "Vault.Result", "event", 64))
assert(Net:Define(shared, "Vault.State", "field", 32))
assert(Net:Define(inventory, "Vault.Inventory", "field", 16))

local keys = ecs:Query({ "Script::CoopKey", Comp.Transform })
local winner = 0
local open = false
local carrying = false
local hint = "Ready up and take the amber key."
local canHost = Net:CanHost()
local lobbyHint = if canHost then "Create a room or join a friend." else "Enter a code or find a match."
local generation = 0
local seats, initialKey, initialDoor
local function identity(pawn)
    if not pawn or not pawn:IsValid() then return nil end
    return pawn:GetComponent("NetworkIdentityComponent")
end

local function seat(pawn)
    local policy = identity(pawn)
    local owner = if policy then policy.Owner else 0
    return {pawn = pawn, original = owner, player = owner}
end

local function vault()
    local target = ecs:ResolveEntity(key)
    if target then
        for entity, config, _ in keys:Iter() do
            if entity:GetID() == target:GetID() then return entity, config end
        end
    end
    return nil, nil
end

local function refresh()
    local current = Net:SessionGeneration()
    if generation ~= current then
        if seats then
            local entity, config = vault()
            if entity then entity:SetPosition(initialKey.x, initialKey.y, initialKey.z) end
            if config and config.Door and config.Door:IsValid() and initialDoor then
                config.Door:SetPosition(initialDoor.x, initialDoor.y, initialDoor.z)
            end
            for _, slot in ipairs(seats) do
                local policy = identity(slot.pawn)
                if policy then policy.Owner = slot.original end
            end
        end
        generation, seats, initialKey, initialDoor = current, nil, nil, nil
        winner, open, carrying, hint = 0, false, false, "Ready up and take the amber key."
    end
    if not Net:IsAuthority() then return end
    if not seats then
        local entity, config = vault()
        if not entity then return end
        initialKey = entity:GetPosition()
        if config.Door and config.Door:IsValid() then initialDoor = config.Door:GetPosition() end
        seats = {seat(config.PlayerOne), seat(config.PlayerTwo)}
    end
    if winner ~= 0 and not open and not Net:RetainsPlayer(winner) then
        winner = 0
        local entity = vault()
        if entity then entity:SetPosition(initialKey.x, initialKey.y, initialKey.z) end
        Net:Publish(key, shared, "available")
    end
    for _, slot in ipairs(seats) do
        if slot.original == 0 or Net:RetainsPlayer(slot.player) then continue end
        local policy = identity(slot.pawn)
        if not policy or policy.Owner ~= slot.player then continue end
        for _, member in ipairs(Net:Players()) do
            if member.ready and member.id ~= seats[1].player and member.id ~= seats[2].player then
                slot.player, policy.Owner = member.id, member.id
                break
            end
        end
    end
end
ecs:AddSystem("VaultSeats", refresh)
local function reply(player, message)
    Net:Send(result, message, player)
end

local function resolve(message)
    if not Net:IsAuthority() then return end
    local player = message.sender
    local ready = false
    for _, member in ipairs(Net:Players()) do
        if member.id == player then ready = member.ready end
    end
    if not ready then return end
    if message.object ~= key then return reply(player, "Unknown object.") end
    refresh()
    local entity, config = vault()
    if not entity or not seats then return reply(player, "Missing key configuration.") end
    do
        local pawn = if player == seats[1].player then seats[1].pawn elseif player == seats[2].player then seats[2].pawn else nil
        local policy = identity(pawn)
        if not policy or policy.Owner ~= player or not pawn:GetComponent("TransformComponent") then
            reply(player, "Spectators cannot interact.")
            return
        end
        if message.data == "take" then
            if winner ~= 0 then
                reply(player, "The key was already taken.")
                return
            end
            local delta = pawn:GetWorldPosition() - entity:GetWorldPosition()
            if not (config.Radius >= 0.1 and config.Radius <= 10 and
                delta.x * delta.x + delta.y * delta.y + delta.z * delta.z <= config.Radius * config.Radius) then
                reply(player, "Move closer to the key.")
                return
            end
            if config.Capacity < 1 then
                reply(player, "Inventory full.")
                return
            end
            winner = player
            entity:SetPosition(initialKey.x, -10, initialKey.z)
            Net:Publish(key, inventory, "key", player)
            Net:Publish(key, shared, "taken:" .. tostring(player))
            reply(player, "You have the key. Open the door.")
            print("[Vault] granted once to " .. tostring(player))
        elseif message.data == "open" then
            if player ~= winner or open then
                reply(player, "You need the key.")
                return
            end
            local door = config.Door
            if not identity(door) or door:GetID() == entity:GetID() or not door:GetComponent("TransformComponent")
                or not (config.Lift >= 0.5 and config.Lift <= 20) then
                reply(player, "Check the door configuration.")
                return
            end
            local p = door:GetPosition()
            door:SetPosition(p.x, p.y + config.Lift, p.z)
            open = true
            Net:Publish(key, inventory, "empty", player)
            Net:Publish(key, shared, "open")
            print("[Vault] opened once")
        else
            reply(player, "Unknown action.")
        end
        return
    end
end
assert(Net:OnRequired(action, resolve))
assert(Net:OnRequired(result, function(m) refresh() hint = m.data end))
assert(Net:OnRequired(shared, function(m)
    if m.object ~= key then return end
    refresh()
    if m.data == "open" then
        open = true
        hint = "Vault open!"
    elseif m.data == "available" then
        winner, carrying, hint = 0, false, "The key is available again."
    elseif string.sub(m.data, 1, 6) == "taken:" then
        winner = tonumber(string.sub(m.data, 7)) or 0
        hint = "Player " .. tostring(winner) .. " took the key."
    end
end))
assert(Net:OnRequired(inventory, function(m)
    if m.object ~= key then return end
    refresh()
    carrying = m.data == "key"
    print("[Vault] private inventory " .. m.data)
end))

local connection = nil

-- The lobby owns its guest session only. Command-line and local sessions
-- continue to use the original controls and never issue an Online request.
local alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
local page, code, note = "offline", "", ""
local guest, room, intent, busy = nil, nil, nil, nil
local pollIn, connectingFor = 0, 0
local play, readySent, teammateId
local reconnectFor = 0
local exitNote = ""

local function validId(id)
    return type(id) == "string" and #id == 24 and string.match(id, "^[0-9a-f]+$")
end

local function credential(value)
    return type(value) == "string" and #value == 43 and string.match(value, "^[%w_%-]+$")
end

local function members()
    local me, other
    for _, member in ipairs(room.members) do
        if member.playerId == guest.playerId then me = member else other = member end
    end
    return me, other
end

local function validRoom(value)
    if type(value) ~= "table" or value.capacity ~= 2 or value.version ~= "1"
        or type(value.code) ~= "string" or #value.code ~= 8 or not string.match(value.code, "^[" .. alphabet .. "]+$")
        or type(value.members) ~= "table" or #value.members < 1 or #value.members > 2
        or value.hostId ~= value.leaderId then return false end
    local seen = {}
    for _, member in ipairs(value.members) do
        if type(member) ~= "table" or not validId(member.playerId) or seen[member.playerId]
            or type(member.ready) ~= "boolean" then return false end
        seen[member.playerId] = true
    end
    return seen[guest.playerId] and seen[value.hostId]
end

local function stopPlay()
    if not play then return end
    Net:Leave()
    refresh()
    play, teammateId, reconnectFor = nil, nil, 0
end

local function leave(message)
    exitNote, page, intent = message, "leaving", "Leave"
end

local function connect(match)
    if match then
        if type(match) ~= "table" or type(match.endpoint) ~= "string" or not credential(match.ticket) then
            return leave("Invalid reservation. Try again.")
        end
        local address, port = string.match(match.endpoint, "^(%d+%.%d+%.%d+%.%d+):(%d+)$")
        port = tonumber(port)
        if not address or not port or port < 1 or port > 65535 then
            return leave("The server needs an IPv4 address.")
        end
        play = Net:JoinTicket(address, port, match.ticket)
    elseif room.hostId == guest.playerId then
        play = Net:HostRoom(room.code, guest.token, 2)
    else
        play = Net:JoinRoom(room.code, guest.token)
    end
    if not play then return leave("Cannot start a network session.") end
    -- From here RoomSignaling is the sole consumer of the Poll mailbox.
    page, intent, readySent, connectingFor = "connecting", nil, false, 0
    note = if match then "Joining a dedicated server..." else "Connecting the two players..."
end

local errors = {
    Denied = "Check the online service configuration.",
    Connect = "Cannot reach WorldOnline. Try again.",
    Timeout = "WorldOnline timed out. Try again.",
    RoomNotFound = "Room not found. Check the code.",
    RoomFull = "Room full. Try a different room.",
    InvalidInvite = "Private room. An invitation is required.",
    VersionMismatch = "This room needs another game version.",
    NotReady = "Both players must be ready.",
    MatchInProgress = "The party is already matchmaking.",
    ServiceFull = "WorldOnline is full. Try again later.",
    AlreadyAdmitted = "Match already started. Leave to exit.",
}

local function rejected(operation, reason)
    note = errors[reason] or "Request failed. Try again."
    if reason == "Unauthorized" then
        guest, room, intent, page, note = nil, nil, nil, "welcome", "Guest expired. Sign in again."
    elseif operation == "Leave" then
        page, note = "release", "Leave failed. Retry or go offline."
    elseif operation == "Poll" then
        pollIn = 2
    elseif reason == "AlreadyGrouped" or operation == "FindMatch" then
        -- The response may have been lost after the service committed.
        intent = "Poll"
    end
end

local function received(operation, data)
    if operation == "Guest" then
        if not validId(data.playerId) or not credential(data.token) then
            note = "Invalid guest response. Try again."
            return
        end
        guest, page, note = data, "home", lobbyHint
        return
    elseif operation == "Leave" then
        room, page, note = nil, "home", exitNote
        return
    elseif operation == "Signal" then
        if data.sent then connect(nil) else note = "Start failed. Try again." end
        return
    end
    if operation == "Poll" and (intent == "Leave" or intent == "Cancel") then return end
    if data.room and not validRoom(data.room) then
        return leave("Room closed or incompatible.")
    end
    room = data.room
    if data.state == "reserved" then
        if not data.match then return leave("Missing reservation. Try again.") end
        return connect(data.match)
    elseif data.state == "queued" then
        page, note = "queue", "Waiting for a compatible server..."
    elseif data.state == "admitted" then
        return leave("Reservation already used. Try again.")
    elseif room then
        page, note = "room", "Both players must be ready to start."
        local me, other = members()
        if me.ready and other and other.ready then
            local host = room.hostId == guest.playerId
            note = if host then "Everyone is ready." else "Waiting for the host to start."
            if not host then
                for _, signal in ipairs(data.signals or {}) do
                    if signal.from == room.hostId and signal.data == "Vault.Start:" .. room.code then
                        return connect(nil)
                    end
                end
            end
        end
    else
        page, note = "home", lobbyHint
    end
    if data.state == "expired" then note = "Match expired. Try again." end
    if operation == "Cancel" then note = "Match cancelled." end
end

local function request(operation)
    -- Only fixed fields and validated WorldOnline identifiers enter JSON.
    local body = "{}"
    if operation ~= "Guest" then
        local extra = ""
        if operation == "CreateRoom" then
            if not canHost then return end
            extra = ',"capacity":2,"name":"Shared vault"'
        elseif operation == "JoinRoom" then
            extra = ',"code":"' .. code .. '"'
        elseif operation == "SetReady" or operation == "Signal" then
            if not room or page ~= "room" then return end
            local me, other = members()
            if operation == "SetReady" then
                extra = ',"ready":' .. tostring(not me.ready)
            else
                if not canHost or room.hostId ~= guest.playerId or not me.ready or not other or not other.ready then return end
                extra = ',"to":"' .. other.playerId .. '","data":"Vault.Start:' .. room.code .. '"'
            end
        elseif operation == "FindMatch" then
            extra = ',"capacity":2'
        end
        body = '{"token":"' .. guest.token .. '"' .. extra .. '}'
    end
    busy = operation
    local id = Online[operation](body, function(event)
        if not event.done then return end
        busy, pollIn = nil, 0.5
        local data = event.json
        if event.ok and data and data.ok then
            received(operation, data)
        else
            rejected(operation, (data and data.error) or event.error)
        end
    end)
    if id == 0 then
        busy = nil
        rejected(operation, Online.LastError())
    end
end

-- UI callbacks record intent. Start requests from the level-owned update
-- callback so unload and hot reload also dispose pending service callbacks.
ecs:AddSystem("VaultLobby", function(dt)
    if page == "offline" or busy then return end
    if intent then
        local operation = intent
        intent = nil
        if operation == "Leave" then stopPlay() end
        request(operation)
    elseif play then
        local state = play:State()
        if page == "recover" then
            reconnectFor += dt
            if reconnectFor >= 15 then return leave("Reconnection window ended.") end
        elseif Net:CanResume() then
            note = if Net:Error() == "" then "Connection interrupted." else "Disconnected. Try to reconnect."
            page = "recover"
        elseif state == "failed" or state == "cancelled" or (state == "succeeded" and Net:LocalId() == 0) then
            leave("Connection ended. Try again.")
        elseif page == "connecting" then
            connectingFor += dt
            if connectingFor > 30 then return leave("Connection timed out. Try again.") end
            if state ~= "succeeded" then return end
            if not readySent then readySent = Net:SetReady(true) end
            local players = Net:Players()
            if not readySent or (room and #players < 2) then return end
            for _, player in ipairs(players) do
                if not player.ready then return end
                if player.id ~= Net:LocalId() then teammateId = player.id end
            end
            page, reconnectFor = "playing", 0
            hint = if carrying then "You have the key. Open the door." else "Take the amber key."
        elseif room and #Net:Players() < 2 then
            if Net:IsAuthority() and teammateId and Net:RetainsPlayer(teammateId) then
                hint = "Waiting for your teammate to reconnect."
            elseif Net:IsAuthority() then
                leave("Your teammate left the game.")
            end
        elseif hint == "Waiting for your teammate to reconnect." then
            hint = "Your teammate is back."
        end
    elseif page == "room" or page == "queue" then
        pollIn -= dt
        if pollIn <= 0 then request("Poll") end
    end
end)

local function button(id, x, y, width, label)
    local clicked = ui.button("vault_" .. id, x, y, width, 28, label)
    return clicked and not intent and (not busy or busy == "Poll")
end

local function drawLobby()
    local title = if page == "code" then "Code: " .. code .. string.rep("_", 8 - #code)
        elseif page == "room" then "Room: " .. room.code
        elseif page == "queue" then "Matchmaking"
        elseif page == "connecting" then "Entering game"
        elseif page == "home" then "Signed in as guest" else "Shared vault"
    ui.panel(16, 16, 368, if page == "code" then 292 else 248, "Online lobby")
    ui.text(32, 56, title, 16, "#F5C75EFF")
    ui.text(32, 84, if busy and busy ~= "Poll" then "Contacting WorldOnline..." else note, 14, "#E1ECF8FF")
    if page == "welcome" then
        if button("guest", 32, 116, 336, "Play as guest") then intent = "Guest" end
    elseif page == "home" then
        if canHost then
            if button("create", 32, 116, 164, "Create room") then intent = "CreateRoom" end
        else
            ui.text(32, 124, "Client build", 14, "#E1ECF8FF")
        end
        if button("code", 204, 116, 164, "Enter code") then
            page, code, note = "code", "", "Select the eight characters below."
        end
        if button("match", 32, 152, 336, "Find match") then intent = "FindMatch" end
    elseif page == "code" then
        for i = 1, #alphabet do
            local ch = string.sub(alphabet, i, i)
            if button("char_" .. ch, 32 + ((i - 1) % 8) * 44, 116 + math.floor((i - 1) / 8) * 36, 32, ch)
                and #code < 8 then
                code, note = code .. ch, "Select the eight characters below."
            end
        end
        if button("erase", 32, 264, 100, "Delete") then code = string.sub(code, 1, -2) end
        if button("joinRoom", 140, 264, 120, "Join room") then
            if #code == 8 then intent = "JoinRoom" else note = "Enter all eight characters." end
        end
        if button("back", 268, 264, 100, "Back") then page, note = "home", lobbyHint end
    elseif page == "room" then
        for i, member in ipairs(room.members) do
            local role = if member.playerId == room.hostId then "Host" else "Guest"
            if member.playerId == guest.playerId then role ..= " (you)" end
            ui.text(32, 112 + (i - 1) * 28, role .. (member.ready and " - Ready" or " - Not ready"), 14, "#E1ECF8FF")
        end
        if #room.members == 1 then ui.text(32, 140, "Waiting for a teammate...", 14, "#E1ECF8FF") end
        local me, other = members()
        if button("toggleReady", 32, 176, 164, if me.ready then "Unready" else "Ready") then intent = "SetReady" end
        if canHost and room.hostId == guest.playerId and me.ready and other and other.ready then
            if button("start", 204, 176, 164, "Start game") then intent = "Signal" end
        end
        if button("leave", 32, 216, 336, "Leave room") then leave("Left the room.") end
    elseif page == "queue" then
        if button("cancel", 32, 116, 336, "Cancel match") then intent = "Cancel" end
        if button("leave", 32, 152, 336, "Leave queue") then leave("Left the queue.") end
    elseif page == "connecting" then
        if button("leave", 32, 116, 336, "Leave game") then leave("Left the game.") end
    elseif page == "recover" then
        if button("resume", 32, 116, 336, "Reconnect") then
            local attempt = Net:Resume()
            if attempt then
                play, page, readySent, connectingFor = attempt, "connecting", false, 0
                note = "Recovering your seat..."
            end
        end
        if button("leave", 32, 152, 336, "Leave game") then leave("Left the game.") end
    elseif page == "release" then
        if button("retry", 32, 116, 336, "Retry leave") then intent = "Leave" end
    end
    if page == "welcome" or page == "home" or page == "release" then
        if button("offline", 32, 212, 336, "Back to local") then
            guest, room, page = nil, nil, "offline"
        end
    end
end

local firstFrame = true
ui.onDraw(function()
    if firstFrame then
        Input.SetCursorLocked(false)
        firstFrame = false
    end
    if page ~= "offline" and page ~= "playing" then
        drawLobby()
        return
    end
    local player = Net:LocalId()
    local pending = connection and connection:State() == "pending"
    local offerLobby = page == "offline" and player == 0 and not pending
        and string.find(Net:Status(), '"state":"offline"', 1, true)
    local status = if player ~= 0 then "Player " .. tostring(player) .. "    Members " .. tostring(#Net:Players())
        elseif pending then "Connecting..." else "Offline"
    if Net:Error() ~= "" then hint = Net:Error() end
    ui.panel(16, 16, 368, if offerLobby or play then 236 else 196, "Shared vault")
    ui.text(32, 56, status .. "    Inventory: " .. (carrying and "key" or "empty"), 14, "#F5C75EFF")
    ui.text(32, 84, hint, 14, "#E1ECF8FF")
    if not play and not canHost then ui.text(32, 128, "Client build", 14, "#E1ECF8FF") end
    local host = not play and canHost and ui.button("vault_host", 32, 120, 104, 32, "Host local")
    local join = not play and ui.button("vault_join", 144, 120, 112, 32, "Join local")
    if player == 0 and (host or join) and not pending then
        connection = if host then Net:Host() else Net:Join("127.0.0.1")
        hint = "Press Ready after connecting."
    end
    if ui.button("vault_ready", 264, 120, 104, 32, "Ready") then
        hint = if Net:SetReady(true) then "Take the amber key." else "Join the room first."
    end
    if ui.button("vault_take", 32, 164, 164, 32, "Take key") then
        if not Net:Send(action, "take", 0, key) then hint = "Join the session and press Ready." end
    end
    if ui.button("vault_open", 204, 164, 164, 32, "Open door") then
        if not Net:Send(action, "open", 0, key) then hint = "Join the session and press Ready." end
    end
    if offerLobby and button("lobby", 32, 208, 336, "Online lobby") then
        page, note = "welcome", "Sign in to connect to WorldOnline."
    elseif play and button("exit", 32, 208, 336, "Leave game") then
        leave("Left the game.")
    end
end)
