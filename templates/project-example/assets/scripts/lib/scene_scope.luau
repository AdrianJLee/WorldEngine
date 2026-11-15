-- =============================================================================
-- =============================================================================
--
--   local SceneScope = ecs:RequireLib("scene_scope")
--   if not SceneScope.owns("Audio Demo Stage") then return end
--
-- =============================================================================

local SceneScope = {}

function SceneScope.hasTag(tagName: string): boolean
    if type(tagName) ~= "string" or tagName == "" then
        return false
    end

    local found = false
    local query = ecs:Query({ "TagComponent" })
    query:Each(function(_entity, tag)
        if not found and tag.Tag == tagName then
            found = true
        end
    end)
    return found
end

function SceneScope.owns(markerTag: string): boolean
    return SceneScope.hasTag(markerTag)
end

return SceneScope
