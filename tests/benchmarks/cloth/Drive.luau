-- Isolated benchmark scene only. World units are metres.
local q = ecs:Query({Comp.Cloth,Comp.ClothInteraction})
local fabric, cols, rows
local cape, skirt
local grips = {}
local frame, tick, rate = 0, 0, 0
local driveEveryFrame = false
local origin
local function point(i,j)
    return Physics.ClothStats(fabric, j*cols+i).Position
end
local function stroke(x,y)
    local a = point(x, y)
    local b = point(x+1, y)
    local c = point(x, y+1)
    local d = point(x+1, y+1)
    local r = math.sqrt((c.x-a.x)^2+(c.y-a.y)^2+(c.z-a.z)^2)*.54
    return Physics.ClothCut(fabric,
        (a.x+c.x)*.5,(a.y+c.y)*.5,(a.z+c.z)*.5,
        (b.x+d.x)*.5,(b.y+d.y)*.5,(b.z+d.z)*.5,r)
end
local function phase(label,s)
    print("[cloth-stress] phase="..label.." frame="..frame.." tick="..tick.." vertices="..s.Vertices.." cuts="..s.CutSegments.." tears="..s.TornEdges)
end
ecs:AddStartupSystem("ClothBenchmark_Find",function()
    for e,c,p in q:Iter() do
        if c.Shape == 0 and p.Cutting ~= 0 and p.Tearing ~= 0 then
            fabric,cols,rows = e,c.Columns,c.Rows
            print("[cloth-stress] ready "..cols.."x"..rows)
        elseif c.Shape == 2 or c.Shape == 3 then
            local item = {entity=e, columns=c.Columns, rows=c.Rows}
            if c.Shape == 2 then cape=item else skirt=item end
        end
    end
end)
-- Draw the neighbouring hems through a common point above the skirt. The
-- contact solve, not a teleported transform, determines where they stop.
local function entwine(t, s)
    if t == 0 then
        phase("fold_setup",s)
        Physics.ClothReset(fabric)
        return
    end
    if t < 12 or not cape or not skirt then return end
    local cycle = (t-12)%76
    if cycle == 0 then
        local function hold(e, i)
            local sample = Physics.ClothStats(e,i)
            assert(sample.Ready and sample.Pin < 1)
            return {e=e, i=i, p=sample.Position}
        end
        grips = {
            hold(cape.entity, (cape.rows-4)*cape.columns + 2),
            hold(skirt.entity, (skirt.rows-4)*skirt.columns + math.floor(skirt.columns*.75)),
            hold(fabric, (rows-3)*cols + 1)
        }
        phase("entangle",s)
    elseif cycle == 52 then
        for _,g in ipairs(grips) do Physics.ClothRelease(g.e) end
        phase("untangle",s)
        return
    end
    if cycle >= 52 then return end
    local a,b,c = grips[1].p,grips[2].p,grips[3].p
    local u=math.min(1,(cycle+1)/32)
    local blend=u*u*(3-2*u)
    local spin=math.pi*2*cycle/52
    local x,y,z=(a.x+b.x+c.x)/3,(a.y+b.y+c.y)/3+.22,(a.z+b.z+c.z)/3
    for index,g in ipairs(grips) do
        local angle=spin+index*math.pi*2/3
        Physics.ClothGrab(g.e,g.i,
            g.p.x+(x+.046*math.cos(angle)-g.p.x)*blend,
            g.p.y+(y+.055*math.sin(angle)-g.p.y)*blend,
            g.p.z+(z-.046*math.sin(angle)-g.p.z)*blend)
    end
end
ecs:AddSystem("ClothBenchmark_Stroke",function(dt)
    frame += 1
    if not fabric then return end
    local s=Physics.ClothStats(fabric)
    if not s.Ready then return end
    -- Drive at most once per presentation, at 60 Hz when the render rate allows.
    -- Slow frames stay in the Runtime trace, including recovery and catch-up steps.
    if not driveEveryFrame then
        rate += math.min(dt,1/30)
        if rate < 1/60 then return end
        rate -= 1/60
    end
    tick += 1
    local t=(tick-1)%600
    if t >= 360 then return entwine(t-360,s) end
    local mid=math.floor(cols*.5)
    local row=math.floor(rows*.6)
    if t == 0 then
        phase("settle",s)
        if tick > 1 then Physics.ClothReset(fabric) end
    elseif t == 60 then
        phase("grab",s)
        origin=point(mid,row)
    elseif t >= 61 and t < 90 then
        local d=(t-60)/30
        Physics.ClothGrab(fabric,row*cols+mid,origin.x+.095*d,origin.y+.07*d,origin.z+.14*math.sin(d*math.pi))
    elseif t == 90 then
        Physics.ClothRelease(fabric)
        phase("relax",s)
    elseif t >= 120 and t < 120+(cols-1)*2 then
        if t==120 then phase("cut",s) end
        local j=t-120
        local line=math.floor(j/(cols-1))
        local n=stroke(j%(cols-1),math.floor(rows*(.72-line*.34)))
        if j==0 or j==cols-2 or j==(cols-1)*2-1 then print("[cloth-stress] stroke="..j.." count="..n) end
    elseif t==190 then
        phase("cut_fall",s)
    elseif t==216 then
        phase("restore",s)
        Physics.ClothReset(fabric)
    elseif t==223 then
        phase("fast_cut",s)
        local path={}
        local y=math.floor(rows*.49)
        for i=0,16 do
            local x=math.floor((cols-1)*i/16+.5)
            local a,b=point(x,y),point(x,y+1)
            table.insert(path,{x=(a.x+b.x)*.5,y=(a.y+b.y)*.5,z=(a.z+b.z)*.5})
        end
        local n=Physics.ClothCutStroke(fabric,path,.012)
        print("[cloth-stress] swipe16="..n.." frame="..frame)
    elseif t==224 then
        phase("fast_fall",s)
    elseif t==232 then
        phase("restore",s)
        Physics.ClothReset(fabric)
    elseif t>=240 and t<335 then
        if t==240 then phase("tear",s) end
        local n=(t-240)%10
        local i=math.min(cols-2,2+math.floor((t-240)/10)*math.max(1,math.floor((cols-4)/9)))
        local y=math.floor(rows*.25)
        if n==0 then origin=point(i,y) end
        if n==9 then Physics.ClothRelease(fabric)
        else
            local d=(n+1)/9
            Physics.ClothGrab(fabric,y*cols+i,origin.x+.22*d,origin.y-.25*d,origin.z+.51*d)
        end
    elseif t==335 then
        Physics.ClothRelease(fabric)
        phase("torn_fall",s)
    elseif t==359 then phase("end",s) end
end)
