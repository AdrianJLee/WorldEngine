-- capacity.py supplies warmup, frames, ticks, protect, count, dense and groups.
-- One pointer rotates across all pieces. The fixed-step mode uses the same
-- three 60-tick pulls and 60 strokes per cycle on both engine versions.
local query = ecs:Query({Comp.Cloth, Comp.ClothInteraction, Comp.ClothDamage, Comp.LevelEntity, Comp.Transform})
local cloths = {}
local frame, tick, attempts = 0, 0, 0
local warmSteps, first, finish, front = 0, nil, nil, 1
local armed, pendingFrame, pendingStep = false, false, false
local function guarded(fn)
    return function(...)
        local ok, err = pcall(fn, ...)
        if not ok then
            print("[capacity-error] "..tostring(err))
            App.Quit()
        end
    end
end

local function stats(g, vertex)
    local s = Physics.ClothStats(g.e, vertex)
    assert(s.Ready and not s.Paused and not s.Sleeping, s.Error)
    assert(s.Vertices >= g.cols*g.rows and s.Triangles > 0 and s.ActiveVertices > 0, "Inactive cloth")
    assert(s.CutSegments >= g.cuts and s.TornEdges >= g.tears, "Damage reset")
    g.cuts, g.tears = s.CutSegments, s.TornEdges
    return s
end

ecs:AddStartupSystem("Capacity_Find", guarded(function()
    local mask = Level.GetActiveDataLayers()
    assert(bit32.band(mask,31) == (groups and 7 or 5), "Wrong studio layers")
    for e,c,p,d,layer,tr in query:Iter() do
        if layer.DataLayerMask == 0 or bit32.btest(layer.DataLayerMask, mask) then
            assert(c.Enabled ~= 0 and p.Enabled ~= 0 and p.Cutting ~= 0 and p.AllowGrab ~= 0)
            assert(p.SelfCollision ~= 0 and p.InterCollision ~= 0 and p.CollideWorld ~= 0)
            if c.Shape == 0 then
                assert(p.TwoWay ~= 0 and p.Tearing ~= 0)
            else
                assert(groups and (c.Shape == 2 or c.Shape == 3) and p.CollideSkeleton ~= 0)
            end
            assert(p.CollisionGroup == 1 and c.AutoLod == 0 and d.AutoPerformance ~= 0)
            table.insert(cloths, {e=e, x=tr.Location.x, y=tr.Location.y, z=tr.Location.z, cols=c.Columns, rows=c.Rows,
                shape=c.Shape, priority=d.InteractionPriority, anchorMotion=0, pulls={},
                displays=0, steps=0, measuredFrames=0, measuredSteps=0, detailDrops=0, stepDrops=0, iterDrops=0,
                detailBoosts=0, stepBoosts=0, iterBoosts=0, minDetail=-1, minSteps=-1, minIters=-1,
                touching=0, layers=0, streak=0, longest=0, peakConstraints=0, constraints=0,
                pitch=math.min(c.Width/(c.Columns-1),c.Length/(c.Rows-1)), cuts=0, tears=0,
                detail=c.Detail, substeps=p.Substeps, iterations=p.Iterations, forward=0, accepted=0, peakContact=0})
        end
    end
    -- Do not let entity load order change which panel receives each stroke.
    table.sort(cloths,function(a,b) return a.y < b.y or (a.y == b.y and a.x < b.x) end)
    assert(#cloths == count, "Wrong number of active cloths")
    print("[cloth-stress] ready capacity count="..count)
end))

-- Garment transforms are local to the mannequin. Use the published pinned
-- material point to verify the actual binding after animation has started.
-- This also catches two cloned garments accidentally following one skeleton.
local grouped = false
local function bindGroups()
    if not groups or grouped then return end
    for _,g in ipairs(cloths) do
        local anchor = stats(g,0)
        assert(anchor.Pin >= .999, "Expected a fixed material anchor")
        local p = anchor.Position
        g.anchor = vec3.new(p.x,p.y,p.z)
        for index,origin in ipairs(groups) do
            if math.abs(p.x-origin.x) < 2.1 and math.abs(p.z-origin.z) < 1.55
                    and p.y > origin.y and p.y < origin.y+2.2 then
                assert(not g.group, "Ambiguous stage binding")
                g.group = index
            end
        end
        assert(g.group, "Cloth binding outside all stages")
    end
    table.sort(cloths,function(a,b) return a.group < b.group or (a.group == b.group and a.shape < b.shape) end)
    local shapes = {0,2,3}
    for i,g in ipairs(cloths) do
        assert(g.group == math.ceil(i/3) and g.shape == shapes[(i-1)%3+1], "Incomplete studio group")
    end
    grouped = true
end

local function begin(serial)
    bindGroups()
    first = serial
    for i,g in ipairs(cloths) do
        g.front = (groups and g.group == 1) or (not groups and math.abs(g.x-.61)<1e-5
            and math.abs(g.y-1.78)<1e-5 and math.abs(g.z+.09)<1e-5)
        if g.front and not groups then front = i end
        assert(g.priority == (protect and g.front and 4 or 1), "Wrong interaction priority")
        local s = stats(g)
        g.initialTears,g.initialLength = s.TornEdges,s.TornLength
        assert(s.CutSegments == 0, "Unexpected warmup cut")
    end
    local w,v = App.WindowSize(),App.ViewportSize()
    print("[pile-window] width="..w.x.." height="..w.y.." view_width="..v.x.." view_height="..v.y)
    print("[cloth-stress] phase=capacity frame="..serial)
end

-- Observe each solver result before the next fixed update. The renderer
-- writes RenderDetail after Update, so consume it at the next frame's first
-- callback, including after the final display and on zero-step frames.
local function observe()
    if not pendingFrame and not pendingStep then return end
    for _,g in ipairs(cloths) do
        local s = stats(g)
        if s.QualityMode then
            assert(s.QualityMode == "adaptive" and s.TargetMs == 6 and s.BudgetMs > 0 and s.BudgetMs <= 16)
        end
        if pendingStep then
            g.steps += 1
            local a,b = s.EffectiveSubsteps,s.EffectiveIterations
            if s.QualityMode and a and b and a > 0 and b > 0 then
                g.measuredSteps += 1
                g.minSteps = g.minSteps < 0 and a or math.min(g.minSteps,a)
                g.minIters = g.minIters < 0 and b or math.min(g.minIters,b)
                if a < g.substeps then g.stepDrops += 1 elseif a > g.substeps then g.stepBoosts += 1 end
                if b < g.iterations then g.iterDrops += 1 elseif b > g.iterations then g.iterBoosts += 1 end
            end
            -- Contacts are published once per display. A catch-up step
            -- without publication breaks continuity and has unknown contact.
            if pendingFrame then
                g.layers += s.LayerContacts
                g.constraints += s.ContactConstraints
                g.peakContact = math.max(g.peakContact,s.LayerContacts)
                g.peakConstraints = math.max(g.peakConstraints,s.ContactConstraints)
            end
            if pendingFrame and s.LayerContacts > 0 then
                g.touching += 1
                g.streak += 1
                g.longest = math.max(g.longest,g.streak)
            else
                g.streak = 0
            end
        end
        if pendingFrame then
            g.displays += 1
            g.finalLength = s.TornLength
            local d = s.RenderDetail
            if s.QualityMode and d and d > 0 then
                g.measuredFrames += 1
                g.minDetail = g.minDetail < 0 and d or math.min(g.minDetail,d)
                if d < g.detail then g.detailDrops += 1 elseif d > g.detail then g.detailBoosts += 1 end
            end
        end
    end
    pendingFrame,pendingStep = false,false
end

local function screen(p)
    local v = Camera.WorldToScreen3D(p.x,p.y,p.z)
    return v, v.visible and v.x >= 0 and v.x < 2560 and v.y >= 0 and v.y < 1440
end

local function sample(i,g)
    -- A live material point and both rail ends must actually project into
    -- the 1440p client. A draw count alone cannot establish this.
    local s = stats(g,math.floor(g.rows*.45)*g.cols+math.floor(g.cols*.5))
    local v,inView = screen(s.Position)
    local anchor = stats(g,0)
    local a,left = screen(anchor.Position)
    local b,right = screen(stats(g,g.cols-1).Position)
    local extra = ""
    if groups then
        local p = anchor.Position
        assert(anchor.Pin >= .999 and left, "Missing visible material anchor")
        g.anchorMotion = math.max(g.anchorMotion,(vec3.new(p.x,p.y,p.z)-g.anchor):length())
        if g.shape == 3 then
            -- First and last columns share the skirt seam. Measure a diameter.
            a,left = screen(stats(g,math.floor(g.cols/4)).Position)
            b,right = screen(stats(g,math.floor(3*g.cols/4)).Position)
        end
        local eye = vec3.new(0,1.17,3.09)
        extra = " group="..g.group.." shape="..g.shape.." anchor_motion_m="..g.anchorMotion
            .." distance_m="..(vec3.new(p.x,p.y,p.z)-eye):length().." cuts="..g.cuts.." tears="..g.tears
    end
    assert(left and right and inView and (groups and math.abs(b.x-a.x) >= 1 or b.x > a.x), "Cloth outside camera")
    assert(not s.QualityMode or s.QualityMode == "adaptive", "Expected adaptive project settings")
    -- This is projected geometry, not the count of unoccluded fragments.
    -- Keep the rail and centre coordinates so the offline reader can
    -- reconstruct the footprint without selecting the largest projection.
    print("[pile-sample] frame="..frame.." owner="..i.." active_vertices="..s.ActiveVertices
        .." vertices="..s.Vertices.." speed="..s.MaxSpeed.." contact="..s.LayerContacts.." peak_contact="..g.peakContact
        .." x_px="..v.x.." y_px="..v.y.." span_px="..math.abs(b.x-a.x).." pitch_m="..g.pitch
        .." left_x_px="..a.x.." left_y_px="..a.y.." right_x_px="..b.x.." right_y_px="..b.y
        .." root_x="..g.x.." root_y="..g.y.." root_z="..g.z.." foreground="..(g.front and 1 or 0)
        .." forward_m="..g.forward.." grips="..g.accepted.." requested_detail="..g.detail
        .." requested_substeps="..g.substeps.." requested_iterations="..g.iterations
        .." adaptive="..(s.QualityMode and 1 or -1).." budget_ms="..(s.BudgetMs or -1)
        .." target_ms="..(s.TargetMs or -1)
        .." substeps="..(s.EffectiveSubsteps or -1).." iterations="..(s.EffectiveIterations or -1)
        .." render_detail="..(s.RenderDetail or -1).." reasons="..(s.QualityReasons or -1)
        .." pressure="..s.PerformancePressure..extra
        ..(groups and "" or (" shape="..g.shape.." cuts="..g.cuts.." tears="..g.tears)))
end

-- Pull adjacent hems through one another in depth. The fabric starts on
-- separate rails. Only the actual solver response counts toward capacity.
local function pull()
    local t = tick%60
    local round = math.floor(tick/60)
    for i,g in ipairs(cloths) do
        if t == 0 then
            local tear = g.shape == 0 and round%3 == 1
            local row = math.floor(g.rows*(tear and .23 or .72))
            local col = math.floor(g.cols*.5)+(round*3)%9-4
            g.vertex = row*g.cols+col
            local s = stats(g,g.vertex)
            local p = s.Position
            g.start = vec3.new(p.x,p.y,p.z)
            -- Reverse neighbouring pairs after each tearing phase so odd
            -- stacks also exercise the far end of the contact chain.
            local sign = (i-(ticks and front-1 or 0)+math.floor((round+1)/2))%2 == 1 and 1 or -1
            g.delta = tear and vec3.new(.22,-.25,.51) or vec3.new(.07*sign,.12,.26*sign)
            if g.shape ~= 0 then
                g.delta = vec3.new(.16*sign,.14,.19)
                local anchor = stats(g,0).Position
                g.pullAnchor = vec3.new(anchor.x,anchor.y,anchor.z)
            end
            g.hold = Physics.ClothGrab(g.e,g.vertex,p.x,p.y,p.z)
            if g.hold then g.accepted += 1 end
            table.insert(g.pulls,{tick=tick+1, vertex=g.vertex, grip=g.hold and 1 or 0, accepted=0,
                stress=0, slipped=0, forward=0, release=0, initial=s.TornEdges, tears=0})
        elseif t <= 44 then
            local h = g.pulls[#g.pulls]
            local s = stats(g,g.vertex)
            h.tears = s.TornEdges-h.initial
            if s.GripSlipped then h.slipped = 1 end
            if g.hold and h.slipped == 0 then
                local p = s.Position
                local moved = vec3.new(p.x,p.y,p.z)-g.start
                if g.pullAnchor then
                    -- Subtract the displacement of the animated attachment.
                    local anchor = stats(g,0).Position
                    moved -= vec3.new(anchor.x,anchor.y,anchor.z)-g.pullAnchor
                end
                if h.accepted > 0 then
                    h.forward = math.max(h.forward,(moved-h.before):dot(g.delta)/g.delta:length())
                    h.stress = math.max(h.stress,s.Stress)
                    g.forward = math.max(g.forward,h.forward)
                else
                    h.before = moved
                end
                if t < 44 then
                    local u = math.min(1,t/(round%3 == 1 and 9 or 22))
                    local target = g.start+g.delta*(u*u*(3-2*u))
                    g.hold = Physics.ClothGrab(g.e,g.vertex,target.x,target.y,target.z)
                    if g.hold then h.accepted += 1 end
                end
            end
            if t == 44 then
                assert(Physics.ClothRelease(g.e))
                h.release = tick+1
            end
        end
    end
end

local function foremost(g,v)
    local r = Camera.ScreenPointToRay(v.x,v.y)
    local wall = Physics.Raycast(r.originX,r.originY,r.originZ,r.dirX,r.dirY,r.dirZ)
    local limit = wall.Hit and wall.Distance or 1e30
    local owner
    for _,other in ipairs(cloths) do
        local hit = Physics.ClothRaycast(other.e,r.originX,r.originY,r.originZ,r.dirX,r.dirY,r.dirZ)
        if hit.BodyDistance >= 0 and hit.BodyDistance < limit then
            limit,owner = hit.BodyDistance,nil
        end
        if hit.Hit and hit.Distance < limit then
            limit,owner = hit.Distance,other
        end
    end
    return owner == g
end

local function groupAim(g,pass)
    -- Probe inside a projected face, not exactly on a shared edge. The cape
    -- can cover the skirt, so start at the hem and try several material IDs.
    for k=0,7 do
        local row = g.shape == 3 and g.rows-3-(pass+k)%7 or 4+(pass*8+k*5)%(g.rows-8)
        local col = 2+(pass*11+k*7+math.floor(g.cols*.45))%(g.cols-5)
        local index = row*g.cols+col
        local s = stats(g,index)
        local p,q,r = s.Position,stats(g,index+1).Position,stats(g,index+g.cols).Position
        local v,inside = screen({x=(2*p.x+q.x+r.x)/4,y=(2*p.y+q.y+r.y)/4,z=(2*p.z+q.z+r.z)/4})
        if inside and foremost(g,v) then
            -- Keep the physical stroke size comparable at rear-stage depth.
            local depth = 3.09-p.z
            return s,v,true,math.clamp(2*g.pitch*720/(depth*math.tan(math.rad(20))),1,56)
        end
    end
    return stats(g),nil,false,0
end

local function cut(serial,step)
    local i = (attempts+(ticks and front-1 or 0))%count+1
    local g = cloths[i]
    local pass = math.floor(attempts/count)
    local row = 4+(pass*8)%(g.rows-8) -- cover all 21 usable linen rows before repeating
    -- The staggered left edge of each layer is exposed to the camera.
    local col = dense and 2+pass%2 or 3+(pass*11)%(g.cols-6)
    local s,v,visible,half
    if groups then
        s,v,visible,half = groupAim(g,pass)
    else
        s = stats(g,row*g.cols+col)
        v,visible = screen(s.Position)
        if visible then
            local nextPoint = screen(stats(g,row*g.cols+col+1).Position)
            half = math.clamp(math.abs(nextPoint.x-v.x)*2,14,56)
        end
    end
    local n = 0
    if visible then
        local rays = {}
        for j=-4,4 do
            local ray = Camera.ScreenPointToRay(v.x+j*half/4,v.y+(pass%2==0 and j or -j)*half/9)
            local hit = Physics.Raycast(ray.originX,ray.originY,ray.originZ,ray.dirX,ray.dirY,ray.dirZ)
            ray.limit = hit.Hit and hit.Distance or 1e30
            table.insert(rays,ray)
        end
        n = Physics.ClothCutSurfaceStroke(g.e,rays,.012,false)
    end
    local after = stats(g)
    assert(after.CutSegments-s.CutSegments == n and (n == 0 or after.TopologyRevision ~= s.TopologyRevision))
    attempts += 1
    print("[pile-input] frame="..serial.." tick="..step.." owner="..i.." input="..attempts.." delta="..n
        .." segments="..n.." faces="..after.Triangles.." visible="..(visible and 1 or 0)
        .." vertex="..(s.Vertex or -1).." x="..(v and v.x or -1).." y="..(v and v.y or -1).." half_px="..(half or 0)
        ..(groups and (" group="..g.group.." shape="..g.shape) or ""))
end

ecs:AddSystem("Capacity_Pull", guarded(function(dt)
    observe()
    if not armed then warmSteps += 1 return end
    if finish then return end
    assert(math.abs(dt-1/60) < 1e-6, "Expected a 60 Hz fixed step")
    if not first then begin(frame+1) end
    pendingStep = true
    if ticks and tick >= ticks then return end
    if ticks and tick%3 == 0 then cut(frame+1,tick+1) end
    pull()
    tick += 1
end), "PreFixed")

local function report(i,g)
    print("[pile-owner] owner="..i.." priority="..g.priority.." frames="..g.displays.." steps="..g.steps
        .." measured_frames="..g.measuredFrames.." measured_steps="..g.measuredSteps
        .." min_detail="..g.minDetail.." min_steps="..g.minSteps.." min_iters="..g.minIters
        .." detail_drops="..g.detailDrops.." step_drops="..g.stepDrops.." iter_drops="..g.iterDrops
        .." detail_boosts="..g.detailBoosts.." step_boosts="..g.stepBoosts.." iter_boosts="..g.iterBoosts
        .." touching="..g.touching.." longest="..g.longest.." layers="..g.layers.." peak="..g.peakContact
        .." constraints="..g.constraints.." peak_constraints="..g.peakConstraints
        .." cuts="..g.cuts.." tears="..(g.tears-g.initialTears).." torn_m="..(g.finalLength-g.initialLength))
    for _,h in ipairs(g.pulls) do
        print("[pile-grip] owner="..i.." tick="..h.tick.." vertex="..h.vertex.." grip="..h.grip
            .." accepted="..h.accepted.." forward_m="..h.forward.." stress="..h.stress
            .." slipped="..h.slipped.." release="..h.release.." tears="..h.tears)
    end
end

ecs:AddSystem("Capacity_Drive", guarded(function()
    if pendingFrame then observe() end
    frame += 1
    if not armed then
        -- Start on a display boundary so all catch-up steps are accounted for.
        armed = (ticks and warmSteps >= warmup) or (not ticks and frame >= warmup)
        return
    end
    if not first then begin(frame) end
    if not finish then
        local k = frame-first
        if not ticks and k%5 == 0 then cut(frame,tick) end
        local done = (ticks and tick >= ticks) or (not ticks and k+1 == frames)
        if k%15 == 0 or done then
            for i,g in ipairs(cloths) do sample(i,g) end
        end
        pendingFrame = true
        if done then
            finish = frame
            print("[pile-end] frame="..frame.." first="..first.." ticks="..tick.." warm_steps="..warmSteps)
        end
    elseif frame == finish+1 then
        print("[cloth-stress] phase=drain frame="..frame)
        for i,g in ipairs(cloths) do
            report(i,g)
            assert(Physics.ClothRelease(g.e))
        end
    elseif frame == finish+9 then App.Quit() end
end))
