--!strict
---@component CoopKey Category("Network") Doc("Single-use shared key with an authoritative distance check.")
---@field Door Entity Door opened by the player carrying the key.
---@field PlayerOne Entity First player position on the authority.
---@field PlayerTwo Entity Second player position on the authority.
---@field Radius number 2 @range(0.1, 10) @step(0.1) @unit(m) Maximum pickup distance.
---@field Lift number 3.2 @range(0.5, 20) @step(0.1) @unit(m) Distance to lift the door.
---@field Capacity integer 1 @range(0, 4) Inventory slots for each player.
return {}
