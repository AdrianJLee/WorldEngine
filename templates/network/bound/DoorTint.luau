-- Appended to the Vault level script by CreateExample.py --bound-fields.
-- Only the authority changes the material color. The receiver reads the
-- replicated component in its notification instead of decoding bytes.
local originalTint, displayedPhase
local amber = vec4.new(1, 0.58, 0.08, 1)
local emerald = vec4.new(0.10, 0.96, 0.38, 1)
assert(Net:SetMessagePolicy(action, 12, 1024, 2))
assert(Net:OnRequired(4180, function(message)
    if message.kind ~= "field" then return end
    local _, config = vault()
    local target = ecs:ResolveEntity(message.object)
    if not config or not config.Door or not config.Door:IsValid()
        or not target or target:GetID() ~= config.Door:GetID() then return end
    local mesh = target:GetComponent("MeshRendererComponent")
    if not mesh then return end
    local color = mesh.Color
    print("[Vault] replica door RGB " .. color.x .. "," .. color.y .. "," .. color.z)
end))
ecs:AddSystem("DoorTint", function()
    if not Net:IsAuthority() and not originalTint then return end
    local _, config = vault()
    if not config or not config.Door or not config.Door:IsValid() then return end
    local mesh = config.Door:GetComponent("MeshRendererComponent")
    if not mesh then return end
    if not Net:IsAuthority() then
        mesh.Color = originalTint
        originalTint, displayedPhase = nil, nil
        return
    end
    if not originalTint then originalTint = mesh.Color end
    local phase = if open then "open" elseif winner ~= 0 then "held" else "locked"
    if displayedPhase == phase then return end
    displayedPhase = phase
    mesh.Color = if open then emerald elseif winner ~= 0 then amber else originalTint
end)
