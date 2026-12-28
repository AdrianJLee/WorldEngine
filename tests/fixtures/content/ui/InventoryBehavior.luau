-- Shared by inventory.wui and the two equivalent showcase layout sources.
assert(ecs == nil and Input == nil and game == nil and Game == nil and task == nil)
assert(require == nil and io == nil and os == nil and debug == nil and print == nil)
assert(getfenv == nil and loadstring == nil and coroutine == nil and pcall == nil)

local function selectItem(event)
    assert(event.event == "Click" and event.node == "tab_material")
    assert(ui.get("slot_1", "label") == "Healing Flask")
    local count = tonumber(ui.getState("selections") or "0") + 1
    ui.setState("selections", count)
    ui.set("stock_label", "text", "Supplies " .. ui.getState("selections"))
    ui.set(event.key, "label", "Consumables")
    ui.request("inventory.pick.3", count)
    ui.after(0.05, "ready")
end

return {
    selectItem = selectItem,
    ready = function(event)
        assert(event.event == "Timer" and event.value == "")
        ui.set("detail_hint", "text", "Ready")
        ui.request("inventory.ready")
    end,
    fail = function(event)
        if ui.getState("selections") ~= nil then
            ui.request("inventory.drop")
            return
        end
        ui.set(event.node, "label", "Discard")
        ui.setState("selections", 99)
        ui.after(0, "ready")
        ui.request("inventory.drop")
        error("sensitive-input-must-not-escape")
    end,
    activate = function(event)
        assert(event.event == "Click" and event.node == "showcase_activate")
        assert(ui.get(event.key, "label") == "Prepare")
        ui.set(event.key, "label", "Activated")
        ui.request("ShowcaseActivateSwitch")
    end,
}
