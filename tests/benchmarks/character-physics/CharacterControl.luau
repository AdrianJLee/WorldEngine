-- Measures the *existing* animated garment path. Never score this as tissue.
-- Sample a real vertex on every layer, pull one layer, then release.
local clothes = ecs:Query({Comp.Cloth, Comp.ClothInteraction})
local actors = ecs:Query({Comp.SkinnedMeshRenderer, Comp.AnimGraph})
local garments = {}
local tick, observed, actorCount = 0, 0, 0
local held, origin
local function sample(g)
    return Physics.ClothStats(g.entity, g.index)
end

ecs:AddStartupSystem("CharacterControl_Bind", function()
    for _ in actors:Iter() do actorCount += 1 end
    for entity, cloth, interaction in clothes:Iter() do
        assert(interaction.InterCollision ~= 0 and interaction.CollideSkeleton ~= 0)
        local g = {entity=entity, index=math.floor(cloth.Rows*.7)*cloth.Columns+math.floor(cloth.Columns/2),
            group=interaction.CollisionGroup, peak=0, contacts=0}
        table.insert(garments, g)
        if g.group == 1 and g.entity:IsValid() and not held then held = g end
    end
    assert(#garments == 4 and held, "Each actor needs two garment layers")
    print("[character-control] actors="..actorCount.." garments="..#garments)
end)

ecs:AddSystem("CharacterControl_Run", function()
    if observed == 1 then return end
    for _,g in ipairs(garments) do
        local s = sample(g)
        if not s.Ready then return end
        assert(s.Vertices > 0 and s.Triangles > 0 and s.Pin < 1, "Invalid garment probe")
        local p = s.Position
        if not g.first then g.first = p end
        local dx,dy,dz = p.x-g.first.x,p.y-g.first.y,p.z-g.first.z
        local distance = math.sqrt(dx*dx+dy*dy+dz*dz)
        assert(distance == distance and distance < math.huge, "Non-finite mesh position")
        g.peak = math.max(g.peak, distance)
        g.contacts = math.max(g.contacts, s.LayerContacts)
    end
    tick += 1
    if tick == 18 then origin = sample(held).Position end
    if tick >= 18 and tick < 42 then
        local u = (tick-17)/24
        local grip = Physics.ClothGrab(held.entity,held.index,origin.x+.10*u,origin.y+.12*u,origin.z+.13*u)
        if tick == 18 then assert(grip, "Could not grab live cloth") end
    elseif tick == 42 then
        assert(Physics.ClothRelease(held.entity), "Could not release")
    elseif tick == 68 then
        local live, contacts = 0, 0
        for _,g in ipairs(garments) do
            print("[character-layer] group="..g.group.." peak_m="..g.peak.." contacts="..g.contacts)
            if g.peak > .001 then live += 1 end
            contacts += g.contacts
        end
        assert(live == #garments, "Inactive layer")
        print("[character-control] released live="..live.." layer_contacts="..contacts)
        observed = 1
    end
end, "PreFixed")
