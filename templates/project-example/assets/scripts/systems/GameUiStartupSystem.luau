--!strict
-- The input tutorial owns these actors. The standalone UI level binds its own pair.
local player = ecs:ResolveEntity("984000000000000006")
local warden = ecs:ResolveEntity("984000000000000007")
if not player or not warden or not player:HasComponent(Comp.Health) or not warden:HasComponent(Comp.Health) then
    return
end

local duel = ecs:RequireLib("game_ui_duel")
duel.bind(player, warden)
