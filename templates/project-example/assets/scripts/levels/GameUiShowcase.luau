--!strict
-- The two actors belong to this level. Their Health components drive all four screens.
local player = ecs:ResolveEntity("985000000000000006")
local warden = ecs:ResolveEntity("985000000000000007")
assert(player and player:HasComponent(Comp.Health), "GameUiShowcase needs its player with Health")
assert(warden and warden:HasComponent(Comp.Health), "GameUiShowcase needs its warden with Health")

local controls = ecs:RequireLib("showcase_input")
local duel = ecs:RequireLib("game_ui_duel")
controls.bind(player)
duel.bind(player, warden)
