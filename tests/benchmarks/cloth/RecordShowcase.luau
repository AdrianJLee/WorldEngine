-- record_showcase.py supplies action, warmup and duration in fixed ticks.
-- Each shot starts from the studio's original camera and intact linen.
local query = ecs:Query({Comp.Cloth, Comp.ClothInteraction})
local cloth, cols, rows, pitch
local tick, frame, valid, moved = -warmup, 0, 0, 0
local first, last, height, grip
local function guarded(fn)
    return function(...)
        local ok,err = pcall(fn,...)
        if not ok then
            print("[record-error] "..tostring(err))
            App.Quit()
        end
    end
end

ecs:AddStartupSystem("Record_Find", guarded(function()
    for e,c,p in query:Iter() do
        if c.Shape == 0 then
            assert(not cloth and c.Enabled ~= 0 and p.Enabled ~= 0)
            assert(p.SelfCollision ~= 0 and p.InterCollision ~= 0 and p.CollideWorld ~= 0)
            assert(p.Tearing ~= 0 and p.Cutting ~= 0 and p.AllowGrab ~= 0)
            cloth,cols,rows = e,c.Columns,c.Rows
            pitch = math.min(c.Width/(cols-1),c.Length/(rows-1))
        end
    end
    assert(cloth)
    print("[record-ready] "..action)
end))

local function stats(v)
    local s = Physics.ClothStats(cloth,v)
    assert(s.Ready and not s.Sleeping and not s.Paused, s.Error)
    return s
end

local function project(v)
    local p = stats(v).Position
    local q = Camera.WorldToScreen3D(p.x,p.y,p.z)
    assert(q.visible and q.x >= 1024 and q.x < 2304 and q.y > 112 and q.y < 1440)
    return q
end

-- Two crossing cuts followed by a full stroke across the remaining strip.
-- Coordinates are fractions of the projected rail span and hanging length.
local lines = {
    {26, 68, -.04, .39, .88, .78},
    {86, 128, 1.04, .38, .13, .79},
    {147, 184, -.04, .25, 1.04, .25},
}
local function blade()
    for i,line in ipairs(lines) do
        local a,b,x,y,u,v = table.unpack(line)
        if tick >= a and tick <= b then
            local path = {}
            for j=0,4 do
                local t = (tick-a+j/4)/(b-a+1)
                local ray = Camera.ScreenPointToRay(first.x+(last.x-first.x)*(x+(u-x)*t),
                    first.y+height*(y+(v-y)*t))
                local solid = Physics.Raycast(ray.originX,ray.originY,ray.originZ,ray.dirX,ray.dirY,ray.dirZ)
                ray.limit = solid.Hit and solid.Distance or 1e30
                table.insert(path,ray)
            end
            local before = stats()
            local n = Physics.ClothCutSurfaceStroke(cloth,path,.012,tick > a)
            local after = stats()
            assert(after.CutSegments-before.CutSegments == n)
            if n > 0 then
                assert(after.TopologyRevision ~= before.TopologyRevision)
                valid += 1
            end
            print("[record-blade] tick="..tick.." line="..i.." segments="..n)
        end
    end
end

local function pull()
    local k = tick-24
    if k < 0 or k >= 7*28 then return end
    local t,round = k%28,math.floor(k/28)
    if t == 0 then
        local col = math.floor((cols-1)*(.20+.10*round))
        local vertex = math.floor(rows*.25)*cols+col
        local p = stats(vertex).Position
        grip = {vertex=vertex,start=vec3.new(p.x,p.y,p.z),forward=0,
            delta=vec3.new(round%2 == 0 and .22 or -.22,-.25,.51),accepted=false}
    end
    if t > 17 then return end
    local p = stats(grip.vertex).Position
    local d = vec3.new(p.x,p.y,p.z)-grip.start
    grip.forward = math.max(grip.forward,d:dot(grip.delta)/grip.delta:length())
    if t == 17 then
        assert(Physics.ClothRelease(cloth))
        if grip.accepted and grip.forward > pitch then moved += 1 end
        print("[record-pull] tick="..tick.." vertex="..grip.vertex.." forward="..grip.forward)
    else
        local goal = grip.start+grip.delta*math.min(1,(t+1)/9)
        if Physics.ClothGrab(cloth,grip.vertex,goal.x,goal.y,goal.z) then grip.accepted = true end
    end
end

ecs:AddSystem("Record_Action", guarded(function()
    tick += 1
    if tick == 0 then
        local view = App.ViewportSize()
        assert(view.x == 2560 and view.y == 1440)
        first,last = project(0),project(cols-1)
        height = project((rows-1)*cols+math.floor(cols/2)).y-first.y
        assert(height > 500 and last.x-first.x > 800, "Unexpected projected curtain")
    end
    if tick < 0 or tick >= duration then return end
    if action == "cut" then blade() else pull() end
end), "PreFixed")

ecs:AddSystem("Record_Frame", guarded(function()
    frame += 1
    print("[record-frame] frame="..frame.." tick="..tick)
    if tick >= duration+12 then
        local s = stats()
        assert((action == "cut" and valid > 0 and s.CutSegments > 0)
            or (action == "tear" and moved >= 3 and s.TornEdges > 0))
        print("[record-end] effective="..valid.." moved="..moved.." cuts="..s.CutSegments.." tears="..s.TornEdges)
        App.Quit()
    end
end))
