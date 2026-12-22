-- quality_compare.py supplies warmup, ticks and action. Every input is
-- indexed by a 60 Hz simulation tick, independent of presentation rate.
local query = ecs:Query({Comp.Cloth, Comp.ClothInteraction, Comp.ClothDamage, Comp.LevelEntity})
local cloths = {}
local frame, step, finish = 0, 0, nil
local grip

local function guarded(fn)
    return function(...)
        local ok,err = pcall(fn,...)
        if not ok then
            print("[quality-error] "..tostring(err))
            App.Quit()
        end
    end
end

ecs:AddStartupSystem("EqualQuality_Find", guarded(function()
    local mask = Level.GetActiveDataLayers()
    assert(bit32.band(mask,31) == 7, "Unexpected studio layers")
    for e,c,p,d,layer in query:Iter() do
        if layer.DataLayerMask == 0 or bit32.btest(layer.DataLayerMask,mask) then
            assert(c.Enabled ~= 0 and c.AutoLod == 0 and c.Detail == 5)
            assert(p.Enabled ~= 0 and p.AllowGrab ~= 0 and p.Cutting ~= 0 and p.CollideWorld ~= 0)
            assert(p.SelfCollision ~= 0 and p.InterCollision ~= 0 and p.Substeps == 2 and p.Iterations == 3)
            assert((c.Shape == 0 and p.Tearing ~= 0 and p.TwoWay ~= 0) or
                ((c.Shape == 2 or c.Shape == 3) and p.CollideSkeleton ~= 0))
            assert(d.AutoPerformance == 0 and d.FragmentSleep == 0 and d.SimplifyMesh == 0 and d.RecycleDust == 0)
            local slot = c.Shape == 0 and 1 or c.Shape
            assert(not cloths[slot])
            cloths[slot] = {e=e, cols=c.Columns, rows=c.Rows, detail=c.Detail,
                substeps=p.Substeps, iterations=p.Iterations, shape=c.Shape,
                pitch=math.min(c.Width/(c.Columns-1),c.Length/(c.Rows-1)), cuts=0, tears=0, torn=0}
        end
    end
    assert(cloths[1] and cloths[2] and cloths[3])
    print("[cloth-stress] ready equal quality "..action)
end))

local function stats(g, vertex)
    local s = Physics.ClothStats(g.e,vertex)
    assert(s.Ready and not s.Sleeping and not s.Paused, s.Error)
    assert(s.PerformancePressure == 0 and s.SleepingFragments == 0 and s.RecycledFragments == 0)
    assert(s.CutSegments >= g.cuts and s.TornEdges >= g.tears and s.TornLength >= g.torn, "Damage reset")
    g.cuts,g.tears,g.torn = s.CutSegments,s.TornEdges,s.TornLength
    if s.QualityMode then
        assert(s.QualityMode == "full" and s.TargetMs == 0 and s.RenderDetail == g.detail)
        assert(s.EffectiveSubsteps == 2 and s.EffectiveIterations == 3)
        assert(bit32.band(s.QualityReasons,1+2+16+32) == 0, "Unexpected quality reduction")
    end
    return s
end

local function sample(k, observedFrame)
    for i,g in ipairs(cloths) do
        local s = stats(g)
        print("[pile-sample] tick="..k.." frame="..observedFrame.." owner="..i.." shape="..g.shape
            .." requested_detail="..g.detail.." requested_substeps="..g.substeps
            .." requested_iterations="..g.iterations.." target_ms="..(s.TargetMs or -1)
            .." reasons="..(s.QualityReasons or -1)
            .." quality="..(s.QualityMode or "legacy").." detail="..(s.RenderDetail or -1)
            .." substeps="..(s.EffectiveSubsteps or -1).." iterations="..(s.EffectiveIterations or -1)
            .." pressure="..s.PerformancePressure.." stress_edges="..s.TornEdges.." torn_m="..s.TornLength
            .." cuts="..s.CutSegments.." vertices="..s.Vertices.." faces="..s.Triangles
            .." speed="..s.MaxSpeed.." contacts="..s.Contacts.." layers="..s.LayerContacts)
    end
end

-- Use the showcase camera and its 12 mm blade on the actual displayed
-- cloth. Revisit the same authored material coordinates on both builds.
local function cut(g,k)
    local index = math.floor((k-1)/3)
    local col = 3+(index*11)%(g.cols-6)
    local row = 4+(index*8)%(g.rows-8)
    local vertex = row*g.cols+col
    local s = stats(g,vertex)
    local p = s.Position
    local v = Camera.WorldToScreen3D(p.x,p.y,p.z)
    local n = 0
    if v.visible and v.x >= 56 and v.x < 2504 and v.y >= 28 and v.y < 1412 then
        local rays = {}
        for j=-7,7 do
            local ray = Camera.ScreenPointToRay(v.x+8*j,v.y+(index%2 == 0 and 4 or -4)*j)
            local solid = Physics.Raycast(ray.originX,ray.originY,ray.originZ,ray.dirX,ray.dirY,ray.dirZ)
            ray.limit = solid.Hit and solid.Distance or 1e30
            table.insert(rays,ray)
        end
        n = Physics.ClothCutSurfaceStroke(g.e,rays,.012,false)
    end
    local after = stats(g)
    assert(n == after.CutSegments-s.CutSegments and (n == 0 or s.TopologyRevision ~= after.TopologyRevision))
    print("[pile-input] tick="..k.." frame="..(frame+1).." owner=1 vertex="..vertex.." delta="..n
        .." stress="..s.Stress.." contact="..s.Contact.." x="..v.x.." y="..v.y)
end

local pull = vec3.new(.22,-.25,.51)
local function tear(g,k)
    local t = (k-1)%10
    if t == 0 then
        local col = 2+(math.floor((k-1)/10)*7)%(g.cols-4)
        local vertex = math.floor(g.rows*.25)*g.cols+col
        local p = stats(g,vertex).Position
        grip = {vertex=vertex,start=vec3.new(p.x,p.y,p.z),accepted=0,forward=0,stress=0,contact=0}
    end
    local s = stats(g,grip.vertex)
    local p = s.Position
    local delta = vec3.new(p.x,p.y,p.z)-grip.start
    grip.forward = math.max(grip.forward,delta:dot(pull)/pull:length())
    grip.stress = math.max(grip.stress,s.Stress)
    grip.contact = math.max(grip.contact,s.Contact)
    if t < 9 then
        local target = grip.start+pull*((t+1)/9)
        if Physics.ClothGrab(g.e,grip.vertex,target.x,target.y,target.z) then grip.accepted += 1 end
    else
        assert(Physics.ClothRelease(g.e))
        print("[pile-grip] tick="..k.." frame="..(frame+1).." owner=1 vertex="..grip.vertex
            .." accepted="..grip.accepted.." forward_m="..grip.forward.." pitch_m="..g.pitch
            .." stress="..grip.stress.." contact="..grip.contact.." slipped="..(s.GripSlipped and 1 or 0))
        grip = nil
    end
end

-- One contact cycle spans 120 fixed ticks. Use the same three material
-- points and orbit as Drive.luau. No reset, teleport or collision override.
local gathered, centre
local function contact(k)
    local t = (k-1)%120+1
    if t >= 61 and t <= 90 then
        tear(cloths[1],k)
        return
    end
    if t > 53 then return end
    if t == 1 then
        local curtain,cape,skirt = cloths[1],cloths[2],cloths[3]
        local function hold(g,i)
            local s = stats(g,i)
            assert(s.Pin < 1, "Cannot pull a pinned point")
            local p = s.Position
            return {vertex=i,start=vec3.new(p.x,p.y,p.z),accepted=0,forward=0}
        end
        gathered = {
            hold(curtain,(curtain.rows-3)*curtain.cols+1),
            hold(cape,(cape.rows-4)*cape.cols+2),
            hold(skirt,(skirt.rows-4)*skirt.cols+math.floor(skirt.cols*.75))
        }
        centre = (gathered[1].start+gathered[2].start+gathered[3].start)/3+vec3.new(0,.22,0)
    end
    local u = math.min(1,t/32)
    local blend = u*u*(3-2*u)
    for i,h in ipairs(gathered) do
        local g = cloths[i]
        local p = stats(g,h.vertex).Position
        local actual = vec3.new(p.x,p.y,p.z)
        local delta = centre-h.start
        assert(delta:length() > g.pitch, "No travel to contact target")
        h.forward = math.max(h.forward,(actual-h.start):dot(delta)/delta:length())
        if t == 53 then
            assert(Physics.ClothRelease(g.e))
            print("[pile-gather] tick="..k.." frame="..(frame+1).." owner="..i.." vertex="..h.vertex
                .." accepted="..h.accepted.." forward_m="..h.forward.." pitch_m="..g.pitch
                .." initial_radius_m="..delta:length().." release_radius_m="..(actual-centre):length()
                .." target_x="..centre.x.." target_y="..centre.y.." target_z="..centre.z)
        else
            local angle = 2*math.pi*((t-1)/52+(i-1)/3)
            local orbit = vec3.new(.046*math.cos(angle),.055*math.sin(angle),-.046*math.sin(angle))
            local target = h.start+(delta+orbit)*blend
            if Physics.ClothGrab(g.e,h.vertex,target.x,target.y,target.z) then h.accepted += 1 end
        end
    end
    if t == 53 then gathered = nil end
end

ecs:AddSystem("EqualQuality_Input", guarded(function(dt)
    assert(math.abs(dt-1/60) < 1e-6, "Expected a 60 Hz fixed step")
    step += 1
    local k = step-warmup
    if k < 1 or k > ticks then return end
    if k == 1 then
        local w,v = App.WindowSize(),App.ViewportSize()
        print("[pile-window] width="..w.x.." height="..w.y.." view_width="..v.x.." view_height="..v.y)
        print("[cloth-stress] phase="..action.." frame="..(frame+1))
    end
    if (k-1)%15 == 0 then sample(k,frame+1) end
    if action == "contact" then contact(k)
    elseif action == "tear" then tear(cloths[1],k)
    elseif (k-1)%3 == 0 then cut(cloths[1],k) end
end), "PreFixed")

ecs:AddSystem("EqualQuality_Frame", guarded(function()
    frame += 1
    if step < warmup+ticks then return end
    if not finish then
        finish = frame
        print("[pile-end] frame="..frame.." ticks="..step)
    elseif frame == finish+1 then
        print("[cloth-stress] phase=drain frame="..frame)
        -- Read the final publication, including the last solver tick.
        sample(ticks+1,frame)
    elseif frame >= finish+10 then App.Quit() end
end))
