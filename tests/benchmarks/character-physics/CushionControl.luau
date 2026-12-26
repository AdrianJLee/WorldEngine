-- No skeleton or animation. Load the upper half and measure the material at the pole.
local pads = ecs:Query({Comp.MeshRenderer, Comp.Deformable})
local tick, active, depth = 0, true, 0
local pole = vec3.new(0, 1, 0)
local underside = vec3.new(0, -1, 0)
local function measure(entity, stage, scale)
    local s = Physics.LocalVolumeStats(entity, pole)
    local bottom = Physics.LocalVolumeStats(entity, underside)
    assert(s.Ready and bottom.Ready and s.Revision == bottom.Revision)
    assert(vec3.length(bottom.Offset) == 0 and s.VolumeRatio > 0 and s.VolumeRatio < 1.1)
    local d = -s.Offset.y * scale
    print(string.format("[cushion-control] %s depth_m=%.8f volume_ratio=%.8f", stage, d, s.VolumeRatio))
    return d
end
ecs:AddSystem("CushionControl_Run", function()
    if not active then return end
    active = false
    tick += 1
    assert(pads:Count() == 1)
    for entity, mesh, volume in pads:Iter() do
        local scale = entity:Get(Comp.Transform).Scale.y
        assert(not entity:HasComponent(Comp.SkinnedMeshRenderer))
        if tick == 5 then
            assert(math.abs(measure(entity, "rest", scale)) < 1e-6)
            volume.Pressure = 2400
        elseif tick == 36 then
            depth = measure(entity, "loaded", scale)
            assert(depth > scale * 0.01 and depth < scale)
            volume.Pressure = 0
        elseif tick == 84 then
            assert(math.abs(measure(entity, "recovered", scale)) < depth * 0.05)
            volume.Pressure = 2400
        elseif tick == 115 then
            assert(math.abs(measure(entity, "held", scale) - depth) < depth * 0.05)
            print("[cushion-control] PASS")
            return
        end
    end
    active = true
end, "PreFixed")
