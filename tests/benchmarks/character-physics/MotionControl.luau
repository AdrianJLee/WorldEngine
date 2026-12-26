-- An animation graph still owns the skeleton. Translate both roots together,
-- stop them and observe one indexed point. No direct load or vertex animation.
local pair = ecs:Query({Comp.SkinnedMeshRenderer, Comp.Transform, Comp.AnimGraph})
local point = vec3.new(0.0857787505, 1.41179752, 0.124734409)
local opposite = vec3.new(-0.0857787505, 1.41179752, 0.124734409)
local active, tick, forward, backward = true, 0, 0, 0
ecs:AddSystem("MotionControl_Run", function(dt)
    if not active then return end
    active = false
    tick += 1
    assert(pair:Count() == 2)
    local owners = 0
    for entity, mesh, transform in pair:Iter() do
        if entity:HasComponent(Comp.Deformable) then
            owners += 1
            local c = entity:Get(Comp.Deformable)
            assert(c.Enabled == 1 and c.Pressure == 0 and c.GravityScale == 0)
            if tick >= 6 then
                local s = Physics.LocalVolumeStats(entity, point)
                local other = Physics.LocalVolumeStats(entity, opposite)
                assert(s.Ready and other.Ready and s.Revision == other.Revision)
                assert(vec3.length(other.Offset) == 0 and s.VolumeRatio > 0.90 and s.VolumeRatio < 1.1)
                if tick == 6 then assert(s.PeakDisplacementM < 1e-6) end
                if tick >= 7 and tick <= 11 then
                    backward = math.min(backward, s.Offset.y)
                elseif tick >= 22 and tick <= 26 then
                    forward = math.max(forward, s.Offset.y)
                elseif tick == 76 then
                    print(string.format("[motion-control] moving lag_y_m=%.9g", backward))
                    print(string.format("[motion-control] stop overshoot_y_m=%.9g residual_m=%.9g", forward, s.PeakDisplacementM))
                    assert(backward < -0.0001 and forward > 0.0001)
                    assert(s.PeakDisplacementM < 0.05 * math.min(-backward, forward))
                end
            end
        else
            assert(not Physics.LocalVolumeStats(entity).Ready)
        end
        if tick >= 6 and tick <= 20 then
            transform.Location += vec3.new(0, 0.50 * dt, 0)
        end
    end
    assert(owners == 1)
    if tick == 76 then
        print("[motion-control] PASS")
        return
    end
    active = true
end, "PreFixed")
