--!strict
---@component GameplayMarker Category("Gameplay") Doc("Declarative script data component (<= 64B trivially copyable POD).")
---@field Target Entity Target entity reference (pick in Inspector; renders a 3D link gizmo in Viewport)
---@field Speed number 5.0 @range(0.0, 50.0) @step(0.5) @unit(m/s) Movement or response speed
---@field MaxCharges integer 3 @range(1, 10) Maximum activation charges
---@field Enabled boolean true Toggle component behavior on or off
---@field Label string "Ready" Display label for HUD or debug overlays
---@field Offset vec3 vec3(0, 1.5, 0) @unit(m) Local position offset

-- Place declarative component files under assets/scripts/components/*.luau.
-- Saving edits immediately syncs the schema into Add Component, Properties Inspector,
-- Viewport entity-link Gizmo, .wlevel serialization, and WorldEngineAPI.luau.
local GameplayMarker = {}
return GameplayMarker
