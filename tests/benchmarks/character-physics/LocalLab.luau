-- Interactive example only. The scored scenes never draw a panel or read player input.
local targets = ecs:Query({Comp.Transform, Comp.SkinnedMeshRenderer, Comp.Deformable})
local hand, pressure, auto, enabled, load = 1, 1500, true, true, false
local history, clock, mark, depth, ratio = {}, 0, nil, 0, 1
local wasLocked, wasVisible, first = false, true, true
local requested, response, keyDown, mirrorDown = 0, false, false, false
local cyan, white, muted = "#62E9CEFF", "#F2F7FAFF", "#AEC2D2FF"
local function mirror()
    hand = -hand
    history = {}
    mark, depth, response = nil, 0, false
    auto, load, clock = false, false, 0
end

ecs:AddStartupSystem("LocalLab_Begin", function()
    wasLocked, wasVisible = Input.CursorLocked(), Input.CursorVisible()
    assert(targets:Count() == 1)
end)
ecs:AddTeardownSystem("LocalLab_End", function()
    Input.SetCursorLocked(wasLocked)
    Input.SetCursorVisible(wasVisible)
end)

-- Only the level changes the component. The HUD requests changes; it never steps physics.
ecs:AddSystem("LocalLab_Apply", function(dt)
    clock = (clock + dt) % 3.5
    local held, flip = Input.IsKeyPressed("P"), Input.IsKeyPressed("M")
    if flip and not mirrorDown then mirror() end
    if held and not keyDown then auto, load, enabled = false, false, true end
    keyDown, mirrorDown = held, flip
    requested = if enabled and (held or load or (auto and clock < 1.65)) then pressure else 0
    for entity, transform, mesh, volume in targets:Iter() do
        volume.Enabled = if enabled then 1 else 0
        volume.Pressure = requested
        if volume.Center.x * hand < 0 then
            volume.Center = vec3.new(-volume.Center.x, volume.Center.y, volume.Center.z)
            return
        end
        local probe = vec3.new(hand * 0.0857787505, 1.41179752, 0.124734409)
        local frame = Physics.LocalVolumeStats(entity, probe)
        mark = nil
        if frame.Ready then
            ratio, depth = frame.VolumeRatio, -frame.Offset.z * 1000
            -- Mesh coordinates use the measured indexed pair from VolumeControl.
            local p, scale = probe + frame.Offset, transform.Scale
            local world = transform.Location + transform.Rotation * vec3.new(p.x*scale.x,p.y*scale.y,p.z*scale.z)
            mark = Camera.WorldToScreen3D(world.x,world.y,world.z)
            local side = if hand == 1 then "left" else "right"
            if not response and requested > 0 and depth > 0.5 then
                response = true
                print(string.format("[local-lab] %s compressed %.3f mm", side, depth))
            elseif response and requested == 0 and math.abs(depth) < 0.05 then
                response = false
                print(string.format("[local-lab] %s released %.3f mm", side, depth))
            end
            table.insert(history, depth)
            if #history > 120 then table.remove(history, 1) end
        else
            ratio, depth, response = 1, 0, false
            history = {}
        end
    end
end, "PreFixed")

ui.onDraw(function()
    if first then
        Input.SetCursorLocked(false)
        Input.SetCursorVisible(true)
        first = false
    end
    local size = Input.UiViewportSize()
    local w = math.min(352, size.x - 32)
    local x, y = size.x-w-24, math.max(12, math.floor((size.y-432)/2))
    if mark and mark.visible then
        local k = Input.UiScale()
        local px, py = mark.x/k, mark.y/k
        ui.circle(px,py,10,"#0E26265A",cyan,1.5)
        ui.circle(px,py,3,cyan)
    end
    ui.rect(x,y,w,432,"#101A25F7",12,"#385162FF",1)
    x += 20
    w -= 40
    ui.text(x,y+18,"局部形变实验",22,white)
    local status = if not enabled then "已关闭" elseif auto then "自动演示" elseif requested > 0 then "施压中" else "已卸载"
    ui.text(x+w-68,y+23,status,14,cyan)
    ui.line(x,y+58,x+w,y+58,"#344655FF",1)
    ui.text(x,y+72,if hand == 1 then "左胸压陷" else "右胸压陷",14,muted)
    ui.text(x+w*.53,y+72,"体积保留率",14,muted)
    local reading = if math.abs(depth) < 0.005 then 0 else depth
    ui.text(x,y+94,if mark then string.format("%.2f mm",reading) else "—",22,white)
    ui.text(x+w*.53,y+94,if mark then string.format("%.2f %%",ratio*100) else "—",22,white)

    local top = y+136
    ui.rect(x,top,w,88,"#09141DFF",6)
    local span, low = 10, 0
    for _,v in history do
        span = math.max(span, v)
        low = math.min(low, v)
    end
    span = math.max(span, -low*2)
    local function chart(i)
        return x+8+(119-#history+i)*(w-16)/119, top+62-history[i]*36/span
    end
    ui.line(x+8,top+62,x+w-8,top+62,"#3D5364FF",1)
    for i=2,#history do
        local a,b = chart(i-1)
        local c,d = chart(i)
        ui.line(a,math.clamp(b,top+4,top+84),c,math.clamp(d,top+4,top+84),cyan,2)
    end
    ui.text(x+10,top+6,"最近 120 个物理步",12,muted)
    ui.text(x+w-78,top+6,string.format("%.1f mm",span),12,muted)
    ui.text(x,y+242,"试压载荷",15,white)
    ui.text(x+w-84,y+242,string.format("%d Pa",pressure),15,cyan)
    local next = math.floor(ui.slider("load",x,y+264,w,24,pressure,100,4500)/50+.5)*50
    if next ~= pressure then pressure, auto, enabled, load = next, false, true, true end
    local half = (w-8)/2
    if ui.button("apply",x,y+300,half,28,if requested>0 then "卸压" else "施压") then
        enabled, load, auto = true, requested==0, false
    end
    if ui.button("mirror",x+half+8,y+300,half,28,"切换左右") then mirror() end
    if ui.button("enable",x,y+336,half,28,if enabled then "关闭模拟" else "开启模拟") then
        enabled, load, auto = not enabled, false, false
    end
    if ui.button("auto",x+half+8,y+336,half,28,if auto then "停止演示" else "自动演示") then
        auto, enabled, load, clock = not auto, true, false, 0
    end
    ui.text(x,y+384,"按住 P 施压，松开回弹。按 M 换侧。",14,muted)
end)
