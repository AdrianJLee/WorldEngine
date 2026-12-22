-- pile.py supplies warmup, cutGoal and duration in the isolated project.
-- One level instance, one blade sweep at most per presentation. All positions
-- come from the currently displayed mesh, including fallen and folded pieces.
local query = ecs:Query({Comp.Cloth, Comp.ClothInteraction})
local cloths = {}
local frame, inputs, finish = 0, 0, nil
local started, phase, phaseStart
local up, forward = vec3.new(0,1,0), vec3.new(0,0,1)
local function guarded(callback)
    return function(...)
        local ok,err = pcall(callback,...)
        if not ok then
            print("[pile-error] "..tostring(err))
            App.Quit()
        end
    end
end
local function vector(p)
    return vec3.new(p.x,p.y,p.z)
end
local function stats(g, i)
    local s = Physics.ClothStats(g.entity,i)
    assert(s.Ready and not s.Paused, s.Error)
    assert(s.CutSegments >= g.cuts and s.TornEdges >= g.tears, "Damage counters regressed")
    g.cuts, g.tears = s.CutSegments, s.TornEdges
    return s
end
local function noSurface(s)
    -- Retired dust may still have index storage. A sleeping piece is still
    -- present and may be cut again.
    return s.Triangles == 0 or (s.ActiveVertices == 0 and s.SleepingFragments == 0)
end
local function snapshot(label)
    for _,g in ipairs(cloths) do
        local s = stats(g)
        print("[pile-sample] frame="..frame.." phase="..label.." owner="..g.name.." inputs="..inputs
            .." cuts="..s.CutSegments.." tears="..s.TornEdges.." vertices="..s.Vertices.." faces="..s.Triangles
            .." active="..(s.ActiveFragments or -1).." sleeping="..(s.SleepingFragments or -1)
            .." active_vertices="..(s.ActiveVertices or -1).." constraints="..(s.ContactConstraints or -1)
            .." max_speed="..s.MaxSpeed.." depth_mm="..(s.MaxPenetration*1000)
            .." recycled="..(s.RecycledFragments or -1).." solve_ms="..(s.SolveMs or -1)
            .." collision_ms="..(s.CollisionMs or -1).." topology_ms="..(s.TopologyMs or -1)
            .." publish_ms="..(s.PublishMs or -1).." gpu_ms="..(s.GpuMs or -1)
            .." pressure="..(s.PerformancePressure or -1).." no_surface="..(noSurface(s) and 1 or 0))
    end
end
ecs:AddStartupSystem("Pile_Find",guarded(function()
    local names = {[0]="curtain", [2]="cape", [3]="skirt"}
    for e,c,p in query:Iter() do
        if names[c.Shape] then
            assert(c.Enabled ~= 0 and p.Enabled ~= 0 and p.AllowGrab ~= 0 and p.Cutting ~= 0)
            assert(p.SelfCollision ~= 0 and p.InterCollision ~= 0)
            assert(c.Shape ~= 0 or (p.Tearing ~= 0 and p.CollideWorld ~= 0))
            assert(c.Shape == 0 or p.CollideSkeleton ~= 0)
            local slot = c.Shape == 0 and 1 or c.Shape
            assert(not cloths[slot])
            cloths[slot] = {name=names[c.Shape], entity=e, cols=c.Columns, rows=c.Rows,
                width=c.Width, size=math.min(c.Width/(c.Columns-1),c.Length/(c.Rows-1)), cuts=0, tears=0}
        end
    end
    assert(cloths[1] and cloths[2] and cloths[3])
    print("[cloth-stress] ready persistent pile")
end))

local function ray(p, n)
    local solid = Physics.Raycast(p.x,p.y,p.z,-n.x,-n.y,-n.z)
    return {originX=p.x, originY=p.y, originZ=p.z, dirX=-n.x, dirY=-n.y, dirZ=-n.z,
        limit=solid.Hit and solid.Distance or 1e30}
end

local function sweep()
    inputs += 1
    local k = (inputs-1)%10
    local g = cloths[k == 1 and 2 or (k == 2 and 3 or 1)]
    local first = inputs == 1
    local repeatZone = k == 7 or k == 8
    -- A low-discrepancy sequence over authored material IDs. These remain
    -- stable across cuts, unlike a row+1 interpolation across an open seam.
    local u,v = (inputs*.754877666)%1, (inputs*.569840296)%1
    if repeatZone or first then u,v = .5,.56 end
    local vertex = math.floor((.12+.86*v)*(g.rows-1))*g.cols + math.floor(u*(g.cols-1))
    local s = stats(g,vertex)
    local n,p = vector(s.Normal),vector(s.Position)
    -- The studio floor's upper surface is y=0. Approach the pile from above,
    -- even when the original face now points through the floor.
    local floor = g == cloths[1] and p.y <= 3*g.size
    if floor then n = up
    elseif first or n:length() < .5 then n = forward
    else n = n:normalize() end
    local right = (math.abs(n.y)<.9 and up or forward):cross(n):normalize()
    local along = n:cross(right)
    local angle = (first or repeatZone) and 0 or (inputs*.381966011%1)*math.pi
    local offset = repeatZone and .19 or .12 + .22*u
    local centre = p + n*(g.size*6) + along*(g.size*offset)
    local half = first and g.width*.65 or g.size*(2.5+v*2.5)
    local delta = (right*math.cos(angle) + along*math.sin(angle))*half
    local rays = {}
    for j=-4,4 do rays[j+5] = ray(centre + delta*(j/4),n) end
    local before = s.CutSegments
    local ncut = Physics.ClothCutSurfaceStroke(g.entity,rays,.012,false)
    local after = stats(g)
    assert(after.CutSegments-before == ncut)
    assert(ncut == 0 or after.TopologyRevision ~= s.TopologyRevision)
    print("[pile-input] frame="..frame.." input="..inputs.." owner="..g.name.." segments="..ncut
        .." delta="..(after.CutSegments-before).." faces="..after.Triangles.." vertex="..vertex
        .." floor="..(floor and 1 or 0).." repeat_zone="..(repeatZone and 1 or 0)
        .." before_faces="..s.Triangles.." no_surface="..(noSurface(s) and 1 or 0)
        .." owner_speed="..after.MaxSpeed.." owner_depth_mm="..(after.MaxPenetration*1000)
        .." quality="..(after.QualityMode or "unknown").." budget_ms="..(after.TargetMs or -1)
        .." substeps="..(after.EffectiveSubsteps or -1).." iterations="..(after.EffectiveIterations or -1)
        .." render_detail="..(after.RenderDetail or -1).." quality_reasons="..(after.QualityReasons or -1)
        .." revision="..after.TopologyRevision.." before_revision="..s.TopologyRevision
        .." stress="..s.Stress.." contact="..s.Contact
        .." active="..(after.ActiveFragments or -1)
        .." sleeping="..(after.SleepingFragments or -1).." recycled="..(after.RecycledFragments or -1))
    if inputs%100 == 0 or inputs == cutGoal then snapshot("milestone") end
end

-- In the long run use the top of the hanging curtain for stress tears.
-- After settling, lift a fallen piece together with the two damaged hems.
-- Prefer a resting vertex on the pile, so the wake check cannot be satisfied
-- by motion on an unrelated part of the same cloth.
local grips = {}
local round = -1
local rounds = math.floor(duration/15)
local period = rounds > 0 and duration/rounds or 0
local cycleFirst, cycleInputs = 0, 0
local function endCycle(elapsed)
    if round < 0 then return end
    print("[pile-cycle] cycle="..(round+1).." first_frame="..cycleFirst.." last_frame="..(frame-1)
        .." elapsed="..elapsed.." attempts="..(inputs-cycleInputs).." total="..inputs
        .." goal="..math.ceil(cutGoal*(round+1)/rounds))
end
local candidates, scan = {}, 0
local function seekSettledPiece(g)
    -- Detached triangles often contain only newly split vertices. Probe a
    -- few IDs per frame during rest rather than scanning the mesh on grab.
    if frame%3 ~= 0 then return end
    local s = stats(g)
    if (s.SleepingFragments or 0) == 0 then
        table.clear(candidates)
        return
    end
    for i=#candidates,1,-1 do
        local v = candidates[i]
        if v >= s.Vertices or not stats(g,v).Resting then table.remove(candidates,i) end
    end
    for _=1,6 do
        if #candidates >= 4 then break end
        local v = s.Vertices-1-scan%s.Vertices
        scan += 1
        local trial = stats(g,v)
        if trial.Resting and trial.Pin < 1 and not table.find(candidates,v) then
            table.insert(candidates,v)
        end
    end
end

local function hold(g, row, column, findResting)
    local vertex = row*g.cols+column
    local s = stats(g,vertex)
    local accepted = false
    if findResting then
        for _,v in ipairs(candidates) do
            if v < s.Vertices then
                local trial = stats(g,v)
                local p = trial.Position
                if trial.Resting and Physics.ClothGrab(g.entity,v,p.x,p.y,p.z) then
                    vertex,s,accepted = v,trial,true
                    break
                end
            end
        end
    end
    local p = vector(s.Position)
    if not accepted then accepted = Physics.ClothGrab(g.entity,vertex,p.x,p.y,p.z) end
    local resting = s.Resting == nil and -1 or (s.Resting and 1 or 0)
    local grip = {cloth=g, vertex=vertex, start=p, accepted=accepted, resting=resting,
        pulling=accepted, maxForward=0, woke=false, tears=s.TornEdges}
    table.insert(grips,grip)
    return grip
end

local function beginPull(label)
    local curtain,cape,skirt = cloths[1],cloths[2],cloths[3]
    if label == "rest" then
        table.clear(candidates)
        scan = 0
    elseif label == "tear" then
        local grip = hold(curtain,math.floor(curtain.rows*.22),2+(round*7)%(curtain.cols-4))
        grip.delta = vec3.new(.22,-.25,.51)
    elseif label == "layer" then
        local a = hold(cape,cape.rows-4,2)
        local b = hold(skirt,skirt.rows-4,math.floor(skirt.cols*.75))
        local c = hold(curtain,curtain.rows-3,1,true)
        local target = (a.start+b.start+c.start)/3 + up*.22
        for _,grip in ipairs(grips) do grip.delta = target-grip.start end
    end
end

local function movePull(t, releasing)
    for _,grip in ipairs(grips) do
        local g = grip.cloth
        local s = stats(g,grip.vertex)
        local offset = vector(s.Position)-grip.start
        local projected = offset:dot(grip.delta)/math.max(grip.delta:length(),1e-6)
        grip.maxForward = math.max(grip.maxForward,projected)
        if grip.resting == 1 and s.Resting == false and projected > 0 then grip.woke=true end
        if releasing then
            assert(Physics.ClothRelease(g.entity))
            print("[pile-grip] frame="..frame.." owner="..g.name.." phase="..phase.." vertex="..grip.vertex
                .." accepted="..(grip.accepted and 1 or 0).." resting="..grip.resting.." woke="..(grip.woke and 1 or 0)
                .." slipped="..(s.GripSlipped and 1 or 0).." forward_m="..grip.maxForward
                .." pitch_m="..g.size.." tears="..(s.TornEdges-grip.tears))
        elseif grip.pulling then
            local u = math.min(1,t/(phase=="tear" and .16 or .72))
            local target = grip.start + grip.delta*(u*u*(3-2*u))
            grip.pulling = Physics.ClothGrab(g.entity,grip.vertex,target.x,target.y,target.z)
        end
    end
    if releasing then table.clear(grips) end
end

local function enter(label,elapsed)
    if phase == label then return end
    if #grips > 0 then movePull(0,true) end
    phase,phaseStart = label,elapsed
    print("[cloth-stress] phase="..label.." frame="..frame)
    if label ~= "drain" then snapshot(frame == warmup+1 and "start" or label) end
    beginPull(label)
end

local function drive()
    frame += 1
    if frame <= warmup then return end
    if finish then
        if frame >= finish+9 then App.Quit() end
        return
    end
    if frame == warmup+1 then
        local window,view = App.WindowSize(),App.ViewportSize()
        print("[pile-window] width="..window.x.." height="..window.y.." view_width="..view.x.." view_height="..view.y)
        started = Time.Elapsed()
    end
    local elapsed = Time.Elapsed()-started
    if duration > 0 and elapsed < duration then
        -- A ten-minute run has forty bursts. A late burst can catch up only
        -- during another cut window, still at most once per presentation.
        local nextRound = math.min(rounds-1,math.floor(elapsed/period))
        if nextRound ~= round then
            endCycle(elapsed)
            round,cycleFirst,cycleInputs = nextRound,frame,inputs
        end
        local t = elapsed-round*period
        local goal = math.ceil(cutGoal*(round+1)/rounds)
        if t < 5 and inputs < goal then
            enter("cut",elapsed)
            sweep()
        elseif t < 5 then enter("fall",elapsed)
        elseif t < 5.5 then enter("tear",elapsed)
        elseif t < period-2 then
            enter("rest",elapsed)
            seekSettledPiece(cloths[1])
        elseif t < period-1 then enter("layer",elapsed)
        else enter("release",elapsed) end
        if #grips > 0 then movePull(elapsed-phaseStart,false) end
    elseif duration == 0 and inputs < cutGoal then
        enter("cut",elapsed)
        sweep()
    else
        if duration > 0 then endCycle(elapsed) end
        enter("drain",elapsed)
        snapshot("end")
        finish = frame
    end
end
ecs:AddSystem("Pile_Destroy",guarded(drive))
