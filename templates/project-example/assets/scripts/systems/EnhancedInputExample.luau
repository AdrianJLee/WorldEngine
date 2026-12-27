-- InputAndUiShowcase binds its authored pawn by persistent ID, so renaming it is safe.
local pawn = ecs:ResolveEntity("984000000000000006")
if not pawn then return end

local controls = ecs:RequireLib("showcase_input")
controls.bind(pawn)
