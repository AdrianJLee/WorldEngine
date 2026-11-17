-- =============================================================================
-- =============================================================================

local SceneScope = nil
local okScope, scopeLib = pcall(function() return ecs:RequireLib("scene_scope") end)
if okScope and type(scopeLib) == "table" then
    SceneScope = scopeLib
end

ecs:AddStartupSystem("GameUiStartupSystem", function()
    local inScope = false
    if SceneScope and type(SceneScope.owns) == "function" then
        inScope = SceneScope.owns("HUD Demo Stage")
    else
        local q = ecs:Query({ "TagComponent" })
        q:Each(function(_e, tag)
            if tag.Tag == "HUD Demo Stage" then
                inScope = true
            end
        end)
    end
    if not inScope then
        return
    end
    local ok = ui.open("ui/hud.wui")
    if ok then
        print("[GameUI] StartupSystem: game HUD opened ('ui/hud.wui')")
    else
        print("[GameUI] StartupSystem: failed to open HUD; check the document path")
    end
end)

ecs:AddTeardownSystem("GameUiTeardownSystem", function()
    if ui.isOpen() then
        ui.close()
        print("[GameUI] TeardownSystem: HUD closed and cleaned up")
    end
end)

print("[PureECS] GameUiStartupSystem and TeardownSystem registered in the scene lifecycle")
