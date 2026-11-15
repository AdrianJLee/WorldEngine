
local query = ecs:Query({ Comp.Transform, Comp.Velocity })

ecs:AddSystem("NewSystem", function(dt: number)
    query:Each(function(entity: Entity, transform: any, velocity: any)
        transform.Location.x = transform.Location.x + velocity.Linear.x * dt
        transform.Location.y = transform.Location.y + velocity.Linear.y * dt
        transform.Location.z = transform.Location.z + velocity.Linear.z * dt
    end)
end, Phase.Update)

-- ecs:OnAdd(Comp.Tag, function(entity: Entity) print("tag added", entity:GetName()) end)
