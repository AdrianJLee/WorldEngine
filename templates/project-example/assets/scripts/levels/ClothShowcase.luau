-- Loaded only by ClothShowcase.wlevel. Pointer units are viewport pixels,
-- all ray distances and cloth positions are world-space metres.
local STUDIO, GARMENTS, CURTAIN, LOAD, TABLE = 1, 2, 4, 8, 16
local SHOWCASE = bit32.bor(STUDIO, GARMENTS, CURTAIN, LOAD, TABLE)
local CUT_RADIUS = 0.012 -- Same 12 mm blade tolerance as the editor.
local cloths = ecs:Query({ Comp.Cloth, Comp.LevelEntity })
local weights = ecs:Query({ Comp.RigidBody3D, Comp.SphereCollider3D, Comp.LevelEntity })
local stroke
local pendingReset
local oldLocked, oldVisible
local firstUpdate = true

local function stopStroke()
    if stroke and stroke.vertex ~= nil then
        local owner = stroke.owner
        if owner:IsValid() and owner:HasComponent(Comp.Cloth) then
            Physics.ClothRelease(owner)
        end
    end
    stroke = nil
end

local function activeIn(layer, mask)
    return layer.DataLayerMask == 0 or bit32.btest(layer.DataLayerMask, mask)
end

local function resetDisplay(mask)
    -- Jolt inserts resumed bodies on the next fixed step. Reset the net and
    -- the load together once the body is live, without driving any hidden body.
    if bit32.btest(mask, LOAD) then
        for entity, body, _, layer in weights:Iter() do
            if body.Type == 2 and bit32.btest(layer.DataLayerMask, LOAD) then
                if not Physics.ResetRigidBody3D(entity) then
                    return false
                end
            end
        end
    end
    for entity, cloth, layer in cloths:Iter() do
        if cloth.Enabled ~= 0 and activeIn(layer, mask) then
            -- Newly activated cloth without a published frame starts at rest.
            Physics.ClothReset(entity)
        end
    end
    return true
end

local function selectDisplay(layers)
    stopStroke()
    local mask = Level.GetActiveDataLayers()
    if layers then
        mask = bit32.bor(bit32.band(mask, bit32.bnot(SHOWCASE)), STUDIO, layers)
        Level.SetActiveDataLayers(mask)
    end
    pendingReset = nil
    if not resetDisplay(mask) then
        pendingReset = { mask = mask, elapsed = 0 }
    end
end

local function point(v)
    return vec3.new(v.x, v.y, v.z)
end

local function rayDirection(ray)
    return vec3.new(ray.dirX, ray.dirY, ray.dirZ)
end

local function trace(x, y, mask, solidsOnly)
    local ray = Camera.ScreenPointToRay(x, y)
    local solid = Physics.Raycast(ray.originX, ray.originY, ray.originZ, ray.dirX, ray.dirY, ray.dirZ)
    local limit = solid.Hit and solid.Distance or 1e30
    if solidsOnly then return nil, nil, ray, limit end
    local owner, nearest
    for entity, cloth, layer in cloths:Iter() do
        if cloth.Enabled ~= 0 and activeIn(layer, mask) then
            local hit = Physics.ClothRaycast(entity, ray.originX, ray.originY, ray.originZ,
                ray.dirX, ray.dirY, ray.dirZ)
            -- An animated limb can occlude a different garment, even if this
            -- ray misses the garment that supplied the skeleton capsules.
            if hit.BodyDistance >= 0 then
                limit = math.min(limit, hit.BodyDistance)
            end
            if hit.Hit and (not nearest or hit.Distance < nearest.Distance) then
                owner, nearest = entity, hit
            end
        end
    end
    -- Check interaction permissions only AFTER picking the closest layer.
    if nearest and nearest.Distance >= limit then
        owner, nearest = nil, nil
    end
    return owner, nearest, ray, limit
end

local function beginGrab(pointer, mask)
    local owner, hit = trace(pointer.x, pointer.y, mask)
    if not owner then return end
    local sample = Physics.ClothStats(owner, hit.Vertex)
    if not sample.Ready or sample.Pin >= 1 then return end
    local p = sample.Position
    if not Physics.ClothGrab(owner, hit.Vertex, p.x, p.y, p.z) then return end

    -- Anchor the cursor on a plane through the hit, parallel to the screen.
    -- The nearest free particle need not lie exactly under the cursor.
    local anchor = point(hit.Point)
    stroke = {
        button = 0, owner = owner, id = owner:GetID(), vertex = hit.Vertex,
        mask = mask, x = pointer.x, y = pointer.y,
        anchor = anchor, offset = point(p) - anchor,
        normal = rayDirection(Camera.ScreenPointToRay(pointer.width / 2, pointer.height / 2)),
    }
end

local function moveGrab(pointer)
    local other, hit, ray, limit = trace(pointer.x, pointer.y, stroke.mask)
    local origin = vec3.new(ray.originX, ray.originY, ray.originZ)
    local direction = rayDirection(ray)
    local denominator = direction:dot(stroke.normal)
    if denominator <= 1e-5 then return end
    local distance = (stroke.anchor - origin):dot(stroke.normal) / denominator
    if distance <= 0 or distance >= limit then return end
    if other and other:GetID() ~= stroke.id and hit.Distance < distance then return end
    local target = origin + direction * distance + stroke.offset
    if not Physics.ClothGrab(stroke.owner, stroke.vertex, target.x, target.y, target.z) then
        stopStroke()
    end
end

local function canCut(owner)
    if owner:GetComponent(Comp.Cloth).Enabled == 0 or not owner:HasComponent(Comp.ClothInteraction) then return false end
    local interaction = owner:GetComponent(Comp.ClothInteraction)
    return interaction.Enabled ~= 0 and interaction.Cutting ~= 0
end

local function bladeRay(x, y)
    -- Pick the first visible target once. The swept blade tests every
    -- other garment continuously, including strips between pointer rays.
    local owner, _, ray, limit = trace(x, y, stroke.mask, stroke.owner ~= nil)
    if owner and canCut(owner) then
        stroke.owner, stroke.id = owner, owner:GetID()
    end
    ray.limit = limit
    return ray
end

local function moveBlade(pointer, dx, dy)
    -- Preserve both off-cloth endpoints. These samples bound occlusion,
    -- while the cutter intersects the continuous sweep with the folded mesh.
    local spacing = math.max(1, pointer.height / 180)
    local steps = math.clamp(math.ceil(math.sqrt(dx * dx + dy * dy) / spacing), 1, 64)
    local rays = table.create(steps + 1)
    for i = 0, steps do
        rays[i + 1] = bladeRay(stroke.x + dx * i / steps, stroke.y + dy * i / steps)
    end
    if stroke.owner then
        Physics.ClothCutSurfaceStroke(stroke.owner, rays, CUT_RADIUS, stroke.resume)
        stroke.resume = true
    end
end

ecs:AddStartupSystem("ClothShowcase_Start", function()
    oldLocked, oldVisible = Input.CursorLocked(), Input.CursorVisible()
    Input.SetCursorLocked(false)
    Input.SetCursorVisible(true)
    print("[Cloth Studio] Left drag: grab | Right drag: cut | R: reset | 1: garments | 2: load | 3: table and flag")
end)

ecs:AddTeardownSystem("ClothShowcase_Stop", function()
    stopStroke()
    if oldLocked ~= nil then
        Input.SetCursorLocked(oldLocked)
        Input.SetCursorVisible(oldVisible)
    end
end)

ecs:AddSystem("ClothShowcase_Interact", function(dt)
    -- A synchronous Runtime load can apply its default pointer capture after
    -- scene startup. Only override it on entry, leaving later Esc toggles alone.
    if firstUpdate then
        firstUpdate = false
        if Input.CursorLocked() then Input.SetCursorLocked(false) end
    end
    local pointer = Input.ViewportPointer()
    local active = pointer.active and not Input.CursorLocked()
    if active then
        if Input.IsKeyJustPressed("1") then return selectDisplay(bit32.bor(GARMENTS, CURTAIN)) end
        if Input.IsKeyJustPressed("2") then return selectDisplay(LOAD) end
        if Input.IsKeyJustPressed("3") then return selectDisplay(TABLE) end
        if Input.IsKeyJustPressed("R") then return selectDisplay(nil) end
    end
    if pendingReset then
        pendingReset.elapsed = pendingReset.elapsed + dt
        if Level.GetActiveDataLayers() ~= pendingReset.mask or resetDisplay(pendingReset.mask) then
            pendingReset = nil
        elseif pendingReset.elapsed > 1 then
            print("[Cloth Studio] The load could not be reset. Check the active 3D rigid body.")
            pendingReset = nil
        end
        return
    end
    if not active then return stopStroke() end
    if not stroke then
        if Input.MouseButtonJustPressed(0) then
            beginGrab(pointer, Level.GetActiveDataLayers())
        elseif Input.MouseButtonJustPressed(1) and Input.MouseButton(1) then
            stroke = { button = 1, x = pointer.x, y = pointer.y, mask = Level.GetActiveDataLayers(), resume = false }
            bladeRay(pointer.x, pointer.y)
        end
        return
    end
    local held = Input.MouseButton(stroke.button)
    if (not held and (stroke.button ~= 1 or not Input.MouseButtonJustReleased(1)))
        or Level.GetActiveDataLayers() ~= stroke.mask
        or (stroke.owner and (not stroke.owner:IsValid() or not stroke.owner:HasComponent(Comp.Cloth)))
        or (stroke.button == 1 and stroke.owner and not canCut(stroke.owner)) then
        return stopStroke()
    end
    local dx, dy = pointer.x - stroke.x, pointer.y - stroke.y
    if dx ~= 0 or dy ~= 0 then
        if stroke.button == 0 then
            stroke.x, stroke.y = pointer.x, pointer.y
            moveGrab(pointer)
        else
            moveBlade(pointer, dx, dy)
            stroke.x, stroke.y = pointer.x, pointer.y
        end
    end
    if not held then stopStroke() end
end)
