--!strict
local query = ecs:Query({ Comp.Transform, Comp.Velocity })

ecs:AddSystem("NewSystem", function(dt: number)
    for _entity, transform, velocity in query:Iter() do
        transform.Location = transform.Location + velocity.Linear * dt
    end
end, Phase.Update)

-- ecs:OnAdd(Comp.Tag, function(entity: Entity) print("tag added", entity:GetName()) end)
