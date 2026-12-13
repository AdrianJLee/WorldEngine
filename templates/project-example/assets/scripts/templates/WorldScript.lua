--!strict
-- WorldEngine Luau Script Template (scripts/templates/WorldScript.lua)
-- Copied into scripts/systems/ when creating a new global ECS system script.
-- Native Luau vector (vec3) is an immutable value type: always assign the whole vector back.

local query = ecs:Query({ Comp.Transform, Comp.Velocity })

ecs:AddSystem("NewSystem", function(dt: number)
    for _entity, transform, velocity in query:Iter() do
        transform.Location = transform.Location + velocity.Linear * dt
    end
end, Phase.Update)

-- Reactive observers and subscriptions belong to this script's ScriptScope
-- and are automatically cleaned up on hot reload:
-- ecs:OnAdd(Comp.Tag, function(entity: Entity) print("tag added", entity:GetName()) end)
