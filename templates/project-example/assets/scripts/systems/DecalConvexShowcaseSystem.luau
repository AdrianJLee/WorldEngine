-- =============================================================================
-- =============================================================================
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

local inScope: boolean? = nil
local initialized = false
local cameraEntity = nil
local cameraTr = nil

local lastKey1 = false
local lastKey2 = false
local lastSpace = false

ecs:AddSystem("DecalConvexShowcaseSystem", "Update", function(dt: number)
    if inScope == nil then
        inScope = SceneScope and SceneScope.owns("Decal Convex Showcase Stage") or false
    end
    if not inScope then
        return
    end
    if not cameraEntity then
        local q = ecs:Query({ "TagComponent", "TransformComponent" })
        q:Each(function(e, tag, tr)
            if tag.Tag == "Decal Convex Camera" then
                cameraEntity = e
                cameraTr = tr
            end
        end)

        if not cameraEntity then
            return
        end

        if not initialized then
            initialized = true
            print("[SHOWCASE] ================================================================")
            print("[SHOWCASE] Welcome to the Decal and Convex Decomposition Showcase")
            print("[SHOWCASE] Feature 1: projected 3D decals (Decal.slang / DecalRenderer)")
            print("[SHOWCASE]   - Inspect bullet holes and blood splatter with normal-angle cutoff")
            print("[SHOWCASE] Feature 2: real 3D convex physics (QuickHull / Compound Convex)")
            print("[SHOWCASE]   - Watch concave meshes decompose into hulls and collide as Jolt bodies")
            print("[SHOWCASE] Controls:")
            print("[SHOWCASE]   [1] Decal zone    [2] Convex physics arena    [Space] Impulse dynamic bodies")
            print("[SHOWCASE] ================================================================")
        end
    end

    local k1 = Input.IsKeyPressed(49)
    if k1 and not lastKey1 and cameraTr then
        cameraTr.Location = vec3.new(-5.0, 3.2, 5.0)
        cameraTr.Rotation = quat.fromEuler(-10.0, -15.0, 0.0)
        print("[SHOWCASE] Camera moved to: Decal Zone")
    end
    lastKey1 = k1

    local k2 = Input.IsKeyPressed(50)
    if k2 and not lastKey2 and cameraTr then
        cameraTr.Location = vec3.new(8.0, 4.5, 7.5)
        cameraTr.Rotation = quat.fromEuler(-16.0, 0.0, 0.0)
        print("[SHOWCASE] Camera moved to: Convex Physics Arena")
    end
    lastKey2 = k2

    local sp = Input.IsKeyPressed(32)
    if sp and not lastSpace then
        local qPhysics = ecs:Query({ "ConvexCollider3DComponent", "TransformComponent" })
        qPhysics:Each(function(e, col, tr)
            local loc = tr.Location
            tr.Location = vec3.new(loc.x, loc.y + 3.0, loc.z)
            tr.Rotation = quat.fromEuler(25.0, 45.0, 0.0)
        end)
        print("[SHOWCASE] Reset dynamic hull heights; observe free fall and polyhedral bounces!")
    end
    lastSpace = sp
end)

ecs:AddTeardownSystem("DecalConvexShowcaseTeardown", function()
    inScope = nil
    initialized = false
    cameraEntity = nil
    cameraTr = nil
end)
