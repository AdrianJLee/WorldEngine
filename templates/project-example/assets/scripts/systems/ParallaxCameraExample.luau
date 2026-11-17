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

local gridTypeNames = {
    [0] = "Orthogonal",
    [1] = "Isometric (2.5D)",
    [2] = "Hexagonal Pointy",
    [3] = "Hexagonal Flat"
}

ecs:AddSystem("ParallaxCameraDemoSystem", "Update", function(dt: number)
    if inScope == nil then
        inScope = SceneScope and SceneScope.owns("2D Showcase Stage") or false
    end
    if not inScope then
        return
    end
    if not initialized then
        initialized = true
        print("[2D-DEMO] 2D feature demo started")

        local camQuery = ecs:Query({ "PixelPerfectCameraComponent", "CameraComponent" })
        camQuery:Each(function(e, ppc, cam)
            print(string.format("[2D-DEMO] Pixel camera: PPU=%d | reference=(%d, %d) | zoom=%dx",
                ppc.PixelsPerUnit, ppc.ReferenceResolution.x, ppc.ReferenceResolution.y, ppc.CurrentScale))
        end)

        local plxQuery = ecs:Query({ "ParallaxLayerComponent", "TagComponent" })
        plxQuery:Each(function(e, plx, tag)
            print(string.format("[2D-DEMO] Parallax layer '%s': ScrollFactor=(%.2f, %.2f) | RepeatSize=(%.1f, %.1f)",
                tag.Tag, plx.ScrollFactor.x, plx.ScrollFactor.y, plx.RepeatSize.x, plx.RepeatSize.y))
        end)

        local platQuery = ecs:Query({ "PlatformEffector2DComponent", "TagComponent" })
        platQuery:Each(function(e, eff, tag)
            print(string.format("[2D-DEMO] One-way platform '%s': OneWay=%s | surface angle=%.1f deg",
                tag.Tag, tostring(eff.OneWay), eff.SurfaceArc))
        end)

        local polyQuery = ecs:Query({ "PolygonCollider2DComponent", "TagComponent" })
        polyQuery:Each(function(e, poly, tag)
            print(string.format("[2D-DEMO] Polygon collider '%s': points='%s'", tag.Tag, poly.Points))
        end)

        local chainQuery = ecs:Query({ "ChainCollider2DComponent", "TagComponent" })
        chainQuery:Each(function(e, chain, tag)
            print(string.format("[2D-DEMO] Terrain chain '%s': outline='%s' | closed=%s",
                tag.Tag, chain.Points, tostring(chain.Loop)))
        end)

        local tmQuery = ecs:Query({ "TilemapComponent", "TagComponent" })
        tmQuery:Each(function(e, tm, tag)
            local tName = gridTypeNames[tm.GridType] or tostring(tm.GridType)
            print(string.format("[2D-DEMO] Tilemap '%s': topology=%s | asset='%s' | cell size=(%.2f, %.2f)",
                tag.Tag, tName, tm.Tilemap, tm.CellSize.x, tm.CellSize.y))
        end)

        local glQuery = ecs:Query({ "GlobalLight2DComponent", "TagComponent" })
        glQuery:Each(function(e, gl, tag)
            print(string.format("[2D-DEMO] 2D ambient light '%s': intensity=%.2f | bump=%.2f",
                tag.Tag, gl.Intensity, gl.DirectionIntensity))
        end)

        local plQuery = ecs:Query({ "PointLight2DComponent", "TagComponent" })
        plQuery:Each(function(e, pl, tag)
            print(string.format("[2D-DEMO] 2D point light '%s': color=(%.2f, %.2f, %.2f) | intensity=%.2f | radius=%.1f | shadow=%s",
                tag.Tag, pl.Color.x, pl.Color.y, pl.Color.z, pl.Intensity, pl.OuterRadius, tostring(pl.CastShadows)))
        end)

        local casterQuery = ecs:Query({ "ShadowCaster2DComponent", "TagComponent" })
        casterQuery:Each(function(e, caster, tag)
            print(string.format("[2D-DEMO] 2D shadow caster '%s': size=(%.1f, %.1f) | extrusion=%.1f | strength=%.2f",
                tag.Tag, caster.Size.x, caster.Size.y, caster.ExtrusionLength, caster.ShadowIntensity))
        end)

        local distJointQuery = ecs:Query({ "DistanceJoint2DComponent", "TagComponent" })
        distJointQuery:Each(function(e, dist, tag)
            print(string.format("[2D-DEMO] 2D distance joint '%s': target=%s | spring=%s (%.1f Hz) | limit=%s (%.1f~%.1f)",
                tag.Tag, tostring(dist.ConnectedEntity), tostring(dist.EnableSpring), dist.Hertz,
                tostring(dist.EnableLimit), dist.MinDistance, dist.MaxDistance))
        end)

        local revJointQuery = ecs:Query({ "RevoluteJoint2DComponent", "TagComponent" })
        revJointQuery:Each(function(e, rev, tag)
            print(string.format("[2D-DEMO] 2D revolute joint '%s': target=%s | anchor=(%.2f, %.2f) | motor=%s (%.1f deg/s) | limit=%s (%.1f~%.1f deg)",
                tag.Tag, tostring(rev.ConnectedEntity), rev.AnchorSelf.x, rev.AnchorSelf.y,
                tostring(rev.EnableMotor), rev.MotorSpeed, tostring(rev.EnableLimit), rev.LowerAngle, rev.UpperAngle))
        end)

        local prismJointQuery = ecs:Query({ "PrismaticJoint2DComponent", "TagComponent" })
        prismJointQuery:Each(function(e, prism, tag)
            print(string.format("[2D-DEMO] 2D prismatic joint '%s': target=%s | axis=(%.2f, %.2f) | motor=%s (%.1f m/s) | limit=%s (%.1f~%.1f m)",
                tag.Tag, tostring(prism.ConnectedEntity), prism.Axis.x, prism.Axis.y,
                tostring(prism.EnableMotor), prism.MotorSpeed, tostring(prism.EnableLimit), prism.LowerTranslation, prism.UpperTranslation))
        end)

        local wheelJointQuery = ecs:Query({ "WheelJoint2DComponent", "TagComponent" })
        wheelJointQuery:Each(function(e, wheel, tag)
            print(string.format("[2D-DEMO] 2D wheel joint '%s': target=%s | suspension axis=(%.2f, %.2f) | spring=%.1f Hz / %.2f | travel=%s (%.2f~%.2f m)",
                tag.Tag, tostring(wheel.ConnectedEntity), wheel.SuspensionAxis.x, wheel.SuspensionAxis.y,
                wheel.Hertz, wheel.DampingRatio, tostring(wheel.EnableLimit), wheel.LowerTranslation, wheel.UpperTranslation))
        end)

        local areaQuery = ecs:Query({ "AreaEffector2DComponent", "TagComponent" })
        areaQuery:Each(function(e, area, tag)
            print(string.format("[2D-DEMO] 2D area effector '%s': mode=%d | force=%.1f N | direction=(%.2f, %.2f) | damping=%.2f",
                tag.Tag, area.ForceMode, area.ForceMagnitude, area.ForceDirection.x, area.ForceDirection.y, area.LinearDrag))
        end)

        local buoyQuery = ecs:Query({ "BuoyancyEffector2DComponent", "TagComponent" })
        buoyQuery:Each(function(e, buoy, tag)
            print(string.format("[2D-DEMO] 2D buoyancy effector '%s': density=%.2f | surface height=%.2f | flow=(%.2f, %.2f) | damping=%.2f",
                tag.Tag, buoy.Density, buoy.SurfaceLevel, buoy.FlowVelocity.x, buoy.FlowVelocity.y, buoy.LinearDrag))
        end)

        local surfQuery = ecs:Query({ "SurfaceEffector2DComponent", "TagComponent" })
        surfQuery:Each(function(e, surf, tag)
            print(string.format("[2D-DEMO] 2D surface effector '%s': tangent speed=%.2f m/s | friction scale=%.2f | enabled=%s",
                tag.Tag, surf.Speed, surf.ForceScale, tostring(surf.Enabled)))
        end)
    end
end)

print("[2D-DEMO] ParallaxCameraDemoSystem registered in ECS")
-- =========================================================================
-- =========================================================================
local animEventHandle = ecs:OnAnimationEvent(function(event)
    if not inScope then
        return
    end
    local entityName = "Unknown"
    if event.entity and event.entity:IsValid() then
        if event.entity:HasComponent("TagComponent") then
            local ok, name = pcall(function() return event.entity:GetName() end)
            if ok and name and #name > 0 then
                entityName = name
            else
                local tagComp = event.entity:Get("TagComponent")
                if tagComp and tagComp.Tag then
                    entityName = tagComp.Tag
                end
            end
        else
            entityName = "Entity#" .. tostring(event.entity:GetID())
        end
    end
    print(string.format("[ANIM-EVENT] Entity '%s' animation event: Tag='%s' | Frame=%d",
        entityName, event.tag, event.frame))

    if event.tag == "step_left" or event.tag == "step_right" then
        print(string.format("  -> Footstep audio: audio/sfx/footstep_grass.waudio (Tag: %s)", event.tag))
    elseif event.tag == "attack_hit" then
        print(string.format("  -> Attack hitbox opened"))
    end
end)

print("[2D-DEMO] Animation event listener registered (Handle=" .. tostring(animEventHandle) .. ")")

ecs:AddTeardownSystem("ParallaxCameraDemoTeardown", function()
    inScope = nil
    initialized = false
end)
