-- Level script for the stationary mannequin pair. PreFixed reads the previous
-- completed step, then changes the inputs for the step about to run.
-- LOD0 mannequin.wmodel, indexed vertices 4537 and 4501 (bind space, metres).
local inside = vec3.new(0.0857787505, 1.41179752, 0.124734409)
local outside = {x = -0.0857787505, y = 1.41179752, z = 0.124734409}
local pressurePa = 1500
local volumes = ecs:Query({Comp.Deformable})
local stages = {
    [8]="rest", [9]="loading", [40]="loaded", [41]="releasing", [48]="rebound",
    [88]="recovered", [100]="before-off", [104]="restarted", [136]="held",
}
local actor, control, loaded
local tick, lastRevision = 0, 0
local earlyPeak, latePeak = 0, 0
local reboundZ, reboundTick = 0, 0
local stopped = false

local function unavailable(entity, stage, reason)
    local s = Physics.LocalVolumeStats(entity, inside)
    assert(s.Ready == false and s.Error == reason, stage .. " expected " .. reason)
    assert(s.Revision == nil and s.Offset == nil and s.VolumeRatio == nil and s.PeakDisplacementM == nil,
        stage .. " leaked a stale frame")
    print(string.format("[volume-control] tick=%d stage=%s ready=%s error='%s' revision=%s offset=%s",
        tick, stage, tostring(s.Ready), s.Error, tostring(s.Revision), tostring(s.Offset)))
end

local function bind(dt)
    assert(volumes:Count() == 1, "Expected exactly one local volume")
    for entity in volumes:Iter() do actor = entity end
    local model = actor:Get(Comp.SkinnedMeshRenderer).Mesh
    assert(string.match(model, "mannequin%.wmodel$"), "Probe points require the original mannequin")
    for entity, mesh in ecs:Query({Comp.SkinnedMeshRenderer}, {without = {Comp.Deformable}}):Iter() do
        if mesh.Mesh == model then
            assert(not control, "Ambiguous control mannequin")
            control = entity
        end
    end
    assert(control, "Missing unmodified control mannequin")
    local c = actor:Get(Comp.Deformable)
    assert(c.Enabled == 1 and c.Pressure == 0 and c.GravityScale == 0 and c.Damping == 20 and c.AnchorFace == 4,
        "Expected unloaded, stationary -Z anchored calibration volume")
    assert(vec3.distance(c.Center, vec3.new(0.1, 1.4, 0.11)) < 1e-6
        and vec3.distance(c.HalfExtents, vec3.new(0.1, 0.13, 0.1)) < 1e-6, "Unexpected bind region")
    print(string.format("[volume-control] model=%s dt_s=%.9g inside=4537(%.9g,%.9g,%.9g) outside=4501(%.9g,%.9g,%.9g)",
        model, dt, inside.x, inside.y, inside.z, outside.x, outside.y, outside.z))
    unavailable(control, "control", "Missing DeformableComponent")
end

local function sample(c)
    local s = Physics.LocalVolumeStats(actor, inside)
    local other = Physics.LocalVolumeStats(actor, outside)
    assert(s.Ready and s.Error == "", "No volume at tick " .. tick .. ": " .. s.Error)
    assert(other.Ready and other.Revision == s.Revision and s.Revision > lastRevision, "Stale or mixed volume frames")
    lastRevision = s.Revision
    assert(s.VolumeRatio > 0 and s.VolumeRatio < math.huge and s.PeakDisplacementM >= 0
        and s.PeakDisplacementM < math.huge and vec3.length(s.Offset) < math.huge, "Invalid volume state")
    assert(other.Offset.x == 0 and other.Offset.y == 0 and other.Offset.z == 0, "Displacement escaped the bind region")
    local stage = stages[tick]
    if stage then
        local summary = Physics.LocalVolumeStats(actor)
        assert(summary.Ready and summary.Offset == nil and summary.Revision == s.Revision
            and summary.VolumeRatio == s.VolumeRatio and summary.PeakDisplacementM == s.PeakDisplacementM)
        print(string.format("[volume-control] tick=%d stage=%s enabled=%d pressure_pa=%g revision=%d ratio=%.9g peak_m=%.9g inside_m=(%.9g,%.9g,%.9g) outside_m=(%.9g,%.9g,%.9g)",
            tick, stage, c.Enabled, c.Pressure, s.Revision, s.VolumeRatio, s.PeakDisplacementM,
            s.Offset.x, s.Offset.y, s.Offset.z, other.Offset.x, other.Offset.y, other.Offset.z))
    end
    return s
end

local function checkLoad(c, s)
    -- Pressure on the +Z face must push the sampled surface toward the -Z anchor.
    local minDepth = 0.001 * (2 * c.HalfExtents.z)
    assert(c.Pressure == pressurePa and s.Offset.z < -minDepth and s.PeakDisplacementM > minDepth
        and s.VolumeRatio < 1, "Expected inward displacement and compression under load")
end

ecs:AddSystem("VolumeControl_Run", function(dt)
    if stopped then return end
    stopped = true -- An assertion must prevent a later success log even if the host keeps ticking.
    tick += 1
    if tick == 1 then bind(dt) end
    if tick == 101 or tick == 102 then
        local c = actor:Get(Comp.Deformable)
        assert(c.Enabled == 0)
        unavailable(actor, "off", "DeformableComponent disabled")
        if tick == 102 then
            c.Pressure = 0
            c.Enabled = 1
            unavailable(actor, "before-restart-step", "Local volume frame unavailable")
        end
    elseif tick >= 8 then
        local c = actor:Get(Comp.Deformable)
        assert(c.Enabled == 1)
        local s = sample(c)
        if tick == 8 or tick == 104 then
            assert(c.Pressure == 0 and vec3.length(s.Offset) < 1e-6 and s.PeakDisplacementM < 1e-6
                and math.abs(s.VolumeRatio - 1) < 1e-5, "Unloaded volume is not at rest")
            c.Pressure = pressurePa
        elseif tick == 40 then
            checkLoad(c, s)
            loaded = s
            c.Pressure = 0
        elseif tick > 40 and tick <= 88 then
            assert(c.Pressure == 0)
            if s.Offset.z > reboundZ then reboundZ, reboundTick = s.Offset.z, tick end
            if tick <= 48 then earlyPeak = math.max(earlyPeak, s.PeakDisplacementM) end
            if tick > 80 then latePeak = math.max(latePeak, s.PeakDisplacementM) end
            if tick == 88 then
                print(string.format("[volume-control] release rebound_z_m=%.9g rebound_tick=%d early_peak_m=%.9g late_peak_m=%.9g",
                    reboundZ, reboundTick, earlyPeak, latePeak))
                assert(reboundZ > 1e-6 and latePeak < earlyPeak * 0.25, "Missing damped rebound")
                assert(vec3.length(s.Offset) < vec3.length(loaded.Offset) * 0.25
                    and math.abs(s.VolumeRatio - 1) < (1 - loaded.VolumeRatio) * 0.25, "Incomplete recovery")
                c.Pressure = pressurePa
            end
        elseif tick == 100 then
            checkLoad(c, s)
            c.Enabled = 0
            unavailable(actor, "off-immediate", "DeformableComponent disabled")
        elseif tick == 136 then
            checkLoad(c, s)
            unavailable(control, "control-held", "Missing DeformableComponent")
            print("[volume-control] PASS tick=136 held_pa=" .. c.Pressure)
            return -- Keep pressure applied for a later presentation capture.
        end
    end
    stopped = false
end, "PreFixed")
