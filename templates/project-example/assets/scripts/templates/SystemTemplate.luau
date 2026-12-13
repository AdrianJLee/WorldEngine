--!strict
-- WorldEngine Global ECS System Template (scripts/systems/)
-- Auto-loaded recursively when entering Play / Simulate; supports leak-free hot reload via ScriptScope.
-- Native Luau vector (vec3) is an immutable value type; assign updated vectors back to properties.

local movers = ecs:Query({ Comp.Transform, Comp.Velocity })

local state = ecs:HotState("SystemTemplate", {
    totalTicks = 0,
})

ecs:AddStartupSystem("SystemTemplate_Startup", function()
    print("[SystemTemplate] Startup complete, active movers:", movers:Count())
end)

ecs:AddSystem("SystemTemplate_Update", function(dt: number)
    state.totalTicks += 1
    for _entity, transform, velocity in movers:Iter() do
        transform.Location = transform.Location + velocity.Linear * dt
    end
end, Phase.Update)

-- Reactive component hooks are scoped to this file and auto-disposed on reload:
ecs:OnAdd(Comp.Velocity, function(entity: Entity)
    if entity:IsValid() then
        print("[SystemTemplate] Velocity added to entity:", entity:GetName())
    end
end)
