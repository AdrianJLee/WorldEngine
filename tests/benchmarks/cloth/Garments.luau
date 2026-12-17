-- One hand, two partially severed garments, no reset between pulls.
-- Run the same stroke in physical time even when several ticks share a frame.
local warmup = 240
local garments = ecs:Query({Comp.Cloth, Comp.ClothInteraction})
local cape, skirt
local frame, tick, released = 0, 0, 0
local start, held, vertex
local function stats(g, i)
    return Physics.ClothStats(g.entity, i)
end
local function phase(label)
    print("[cloth-stress] phase="..label.." tick="..tick)
end
ecs:AddStartupSystem("GarmentFold_Find", function()
    for e,c,p in garments:Iter() do
        if c.Shape == 2 or c.Shape == 3 then
            assert(p.Cutting ~= 0 and p.SelfCollision ~= 0 and p.InterCollision ~= 0 and p.CollideSkeleton ~= 0)
            local g = {entity=e, columns=c.Columns, rows=c.Rows}
            if c.Shape == 2 then cape=g else skirt=g end
        end
    end
    assert(cape and skirt)
    print("[cloth-stress] ready damaged garments")
end)
ecs:AddSystem("GarmentFold_Warmup", function()
    frame += 1
end)
local function slash(g, first, last, from, to)
    local path = {}
    for x=first,last do
        local y = from + (to-from)*(x-first)/(last-first)
        local row = math.floor(y)
        local a = stats(g,row*g.columns+x).Position
        local b = stats(g,(row+1)*g.columns+x).Position
        local u = y-row
        table.insert(path, {x=a.x+(b.x-a.x)*u, y=a.y+(b.y-a.y)*u, z=a.z+(b.z-a.z)*u})
    end
    local n = Physics.ClothCutStroke(g.entity,path,.012)
    assert(n > 0 and stats(g).CutSegments > 0)
    print("[garment-fold] cut="..n.." columns="..g.columns)
end
ecs:AddSystem("GarmentFold_Stroke", function()
    if frame < warmup then return end
    tick += 1
    if tick == 1 then
        phase("garment_cut")
        slash(cape, 0,16,21.33,15.64)
    elseif tick == 2 then
        slash(skirt,12,36,9.29,15.6)
    elseif tick >= 14 and tick < 1214 then
        local round = math.floor((tick-14)/60)
        local t = (tick-14)%60
        local outer = round%2 == 0
        if t == 0 then
            held = outer and cape or skirt
            vertex = outer and (22*cape.columns+11) or (16*skirt.columns+19)
            local hit = stats(held,vertex)
            assert(hit.Ready and hit.Pin < 1)
            start = hit.Position
            phase("garment_pull")
        end
        if t < 48 then
            local a = math.pi*(t+1)/48
            local k = outer and 1 or -1
            local ok = Physics.ClothGrab(held.entity,vertex,start.x+k*.59*math.sin(2*a),
                start.y+.40*math.sin(a),start.z-k*.13*math.sin(a))
            if t==0 then assert(ok) end
        elseif t == 48 then
            assert(Physics.ClothRelease(held.entity))
            released += 1
            phase("garment_release")
        end
    elseif tick == 1214 then
        assert(released == 20 and stats(cape).CutSegments > 0 and stats(skirt).CutSegments > 0)
        print("[garment-fold] completed="..released)
        phase("garment_recovery")
    elseif tick == 1514 then
        phase("garment_settled")
    end
end, "PreFixed")
