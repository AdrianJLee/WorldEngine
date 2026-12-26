-- The project protocol is loaded before this level. Vault.Action belongs to
-- the C++ authority in Game.dll. A dedicated server has no local player.
if Net:IsAuthority() and Net:LocalId() == 0 then return end

local key = "996000000000000005" -- Keep 64-bit object IDs as decimal strings.
local action, result, shared, inventory = 4101, 4102, 4103, 4104
local carrying = false
local hint = if Net:CanHost() then "Host or join a local room, then press Ready." else "Join a local room, then press Ready."
local generation = Net:SessionGeneration()
local function checkSession()
    local current = Net:SessionGeneration()
    if generation == current then return end
    generation, carrying, hint = current, false, "Ready up and take the amber key."
end

assert(Net:OnRequired(result, function(message)
    checkSession()
    hint = message.data
end))
assert(Net:OnRequired(shared, function(message)
    checkSession()
    if message.object ~= key then return end
    if message.data == "open" then
        hint = "Vault open!"
    elseif message.data == "available" then
        hint = "The key is available again."
    elseif string.sub(message.data, 1, 6) == "taken:" then
        hint = "Player " .. string.sub(message.data, 7) .. " took the key."
    end
end))
assert(Net:OnRequired(inventory, function(message)
    checkSession()
    if message.object ~= key then return end
    carrying = message.kind == "field" and message.data == "key"
    if message.kind == "field" then
        print("[Vault] private inventory " .. message.data)
    end
end))

local function request(verb)
    if not Net:Send(action, verb, 0, key) then
        hint = "Join a room and press Ready."
    end
end

local connection = nil
local firstFrame = true
ui.onDraw(function()
    checkSession()
    if firstFrame then
        Input.SetCursorLocked(false)
        firstFrame = false
    end
    local player = Net:LocalId()
    local ready = false
    local members = Net:Players()
    for _, member in ipairs(members) do
        if member.id == player then ready = member.ready end
    end
    local status = "Offline"
    if player ~= 0 then
        status = "Player " .. tostring(player) .. (if ready then "   Ready" else "   Not ready")
            .. "   Members " .. tostring(#members)
    else
        carrying = false
        if connection and connection:State() == "pending" then status = "Connecting..." end
        if Net:Error() ~= "" then hint = Net:Error() end
    end

    ui.panel(16, 16, 368, 196, "Shared vault")
    ui.text(32, 56, status .. "   Inventory: " .. (if carrying then "key" else "empty"), 14, "#FFCE66FF")
    ui.text(32, 84, hint, 14, "#E1ECF8FF")
    if not Net:CanHost() then ui.text(32, 128, "Client build", 14, "#E1ECF8FF") end
    local host = Net:CanHost() and ui.button("vault_host", 32, 120, 104, 32, "Host local")
    local join = ui.button("vault_join", 144, 120, 112, 32, "Join local")
    if player == 0 and (host or join) and (not connection or connection:State() ~= "pending") then
        connection = if host then Net:Host() else Net:Join("127.0.0.1")
        hint = "Press Ready once connected."
    end
    if ui.button("vault_ready", 264, 120, 104, 32, "Ready") then
        hint = if Net:SetReady(true) then "Take the amber key." else "Connect to a room first."
    end
    if ui.button("vault_take", 32, 164, 164, 32, "Take key") then request("take") end
    if ui.button("vault_open", 204, 164, 164, 32, "Open door") then request("open") end
end)
