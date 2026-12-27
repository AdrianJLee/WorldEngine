--!strict
-- Bind one duel per active scene. Keep mutable state and callbacks in the caller's scope.
local function bind(player, warden)
    ecs:AddTeardownSystem("GameUiTeardownSystem", function()
        if ui.isOpen() then ui.close() end
    end)

    local pages = {
        hud = "ui/hud.wui",
        menu = "ui/main_menu.wui",
        inventory = "ui/inventory.wui",
        world = "ui/world_hud.wui",
    }
    local items = {
        { name = "@inventory.shield.name|Bronze Shield", sprite = "shield", group = "weapon",
          desc = "@inventory.shield.desc|Adds 50 armor against the warden's counterattacks." },
        { name = "@inventory.charm.name|Sun Charm", sprite = "star", group = "weapon",
          desc = "@inventory.charm.desc|Adds 12 damage to every strike." },
        { name = "@inventory.potion.name|Healing Flask", sprite = "heart", group = "material",
          desc = "@inventory.potion.desc|Restores up to 35 health. Each use consumes one flask." },
    }

    -- Inventory and navigation survive script reloads. Health always comes from the live components.
    local state = ecs:HotState("input_showcase.duel", {
        page = "hud", returnTo = "hud", selected = 1, filter = "all",
        counts = { 1, 1, 3 }, equipped = 0, initialArmor = player:GetComponent(Comp.Health).Armor,
    })
    local function healthText(health)
        return string.format("%.0f / %.0f", health.CurrentHealth, health.MaxHealth)
    end

    local function updateHealth(health, valueNode, barNode)
        ui.set(valueNode, "text", healthText(health))
        local ratio = math.clamp(health.CurrentHealth / math.max(health.MaxHealth, 1), 0, 1)
        ui.set(barNode, "value", tostring(ratio))
    end

    local function canHeal(hero)
        return state.counts[3] > 0 and not hero.IsDead and hero.CurrentHealth < hero.MaxHealth
    end

    local function filteredItems()
        local list = {}
        for index, item in ipairs(items) do
            if state.counts[index] > 0 and (state.filter == "all" or state.filter == item.group) then
                table.insert(list, index)
            end
        end
        return list
    end

    local function inventory(hero)
        local list = filteredItems()
        if not table.find(list, state.selected) then state.selected = list[1] or 0 end
        for _, group in ipairs({ "all", "weapon", "material" }) do
            ui.set("tab_" .. group, "disabled", tostring(state.filter == group))
        end
        for index = 1, #items do
            local itemId = list[index]
            local slot = "slot_" .. tostring(index)
            ui.set(slot, "label", if itemId then items[itemId].name else "@inventory.empty|Empty slot")
            ui.set(slot, "disabled", tostring(not itemId))
        end
        local count = state.counts[1] + state.counts[2] + state.counts[3]
        ui.set("capacity_value", "text", string.format("%d / 5", count))
        ui.set("capacity_bar", "value", tostring(count / 5))
        ui.set("stat_hp_value", "text", healthText(hero))
        ui.set("stat_def_value", "text", string.format("%.0f", hero.Armor))

        local selected = state.selected
        local item = items[selected]
        local equipped = selected > 0 and state.equipped == selected
        local potion = selected == 3
        local title = if item then item.name else "@inventory.noItems|No items"
        ui.set("detail_icon", "sprite", if item then item.sprite else "bag")
        ui.set("detail_icon", "label", title)
        ui.set("detail_title", "text", title)
        ui.set("detail_desc", "text", if item then item.desc else "@inventory.restock|Restart the duel to restock.")
        ui.set("rarity_label", "text", if not item then "" elseif potion then "x " .. tostring(state.counts[3])
            elseif equipped then "@inventory.equipped|Equipped" else "@inventory.gear|Gear")
        ui.set("equip_button", "label", if potion then "@inventory.use|Use"
            elseif equipped then "@inventory.remove|Unequip" else "@inventory.equip|Equip")
        ui.set("equip_button", "disabled", tostring(not item or (potion and not canHeal(hero))))
        ui.set("drop_button", "disabled", tostring(not item))
        ui.set("detail_hint", "text", if potion and not canHeal(hero) then "@inventory.unavailable|Healing unavailable"
            elseif equipped then "@inventory.equipped|Equipped" else "@inventory.select|Select an item")
    end

    local lastHealth = nil
    local function refresh(force: boolean)
        if not player:IsValid() or not warden:IsValid() or not state.instance or state.instance ~= ui.pageInstance() then
            return
        end
        local hero = player:GetComponent(Comp.Health)
        local enemy = warden:GetComponent(Comp.Health)
        if not hero or not enemy then return end
        if not force and lastHealth and lastHealth.hp == hero.CurrentHealth and lastHealth.max == hero.MaxHealth
            and lastHealth.armor == hero.Armor and lastHealth.dead == hero.IsDead
            and lastHealth.enemy == enemy.CurrentHealth and lastHealth.enemyMax == enemy.MaxHealth
            and lastHealth.enemyDead == enemy.IsDead then
            return
        end
        lastHealth = { hp = hero.CurrentHealth, max = hero.MaxHealth, armor = hero.Armor, dead = hero.IsDead,
            enemy = enemy.CurrentHealth, enemyMax = enemy.MaxHealth, enemyDead = enemy.IsDead }
        if state.page == "inventory" then
            inventory(hero)
        elseif state.page == "hud" or state.page == "world" then
            updateHealth(hero, "hp_value", "hp_bar")
            local finished = hero.IsDead or enemy.IsDead
            local status = if hero.IsDead then "@player.defeat|Defeated" elseif enemy.IsDead then "@player.win|Victory"
                else "@world.boss.name|Stone Warden"
            ui.set("attack_button", "label", if finished then "@player.restart|Restart duel" else "@player.attack|Strike")
            ui.set("heal_button", "disabled", tostring(finished or not canHeal(hero)))
            if state.page == "world" then
                updateHealth(enemy, "bossValue", "bossHp")
                ui.set("bossName", "text", status)
            else
                ui.set("hint", "text", status)
                ui.set("enemy_value", "text", healthText(enemy))
                ui.set("heal_count", "text", "x " .. tostring(state.counts[3]))
            end
        end
    end

    local function show(page: string)
        if not pages[page] or not ui.open(pages[page]) then
            print("[GameUI] Failed to open", page)
            return
        end
        if page == "inventory" or page == "world" then
            state.returnTo = if state.page == "menu" then "menu" else "hud"
        end
        state.page = page
        state.instance = ui.pageInstance()
        refresh(true)
    end

    local function navigate(page: string)
        if page == "hide" or (page == "toggle" and ui.isOpen()) then
            ui.close()
            state.page = "hidden"
            state.instance = nil
        elseif page == "back" then
            show(state.returnTo)
        elseif page == "toggle" then
            show("hud")
        elseif page == state.page and ui.isOpen() then
            show(if page == "menu" then "hud" else state.returnTo)
        else
            show(page)
        end
    end

    local function equip(index: number)
        local hero = player:GetComponent(Comp.Health)
        hero.Armor = state.initialArmor + (if index == 1 then 50 else 0)
        state.equipped = index
    end

    local function restart()
        for _, actor in ipairs({ player, warden }) do
            local health = actor:GetComponent(Comp.Health)
            health.IsDead = false
            health.CurrentHealth = health.MaxHealth
        end
        equip(0)
        state.counts = { 1, 1, 3 }
        state.selected = 1
        state.filter = "all"
        show("hud")
    end

    local function strike()
        if player:GetComponent(Comp.Health).IsDead or warden:GetComponent(Comp.Health).IsDead then
            restart()
            return
        end
        local damage = if state.equipped == 2 then 36 else 24
        local dealt = Health.Damage(warden:GetID(), damage, 0)
        if dealt > 0 and not warden:GetComponent(Comp.Health).IsDead then
            Health.Damage(player:GetID(), 21, 0)
        end
    end

    local function heal()
        if canHeal(player:GetComponent(Comp.Health)) and Health.Heal(player:GetID(), 35) > 0 then
            state.counts[3] -= 1
        end
    end

    local function click(action: string, handler)
        ui.onAction(action, function(event)
            if event.event ~= "Click" or event.pageInstance ~= state.instance then return end
            if not player:IsValid() or not warden:IsValid() or not player:HasComponent(Comp.Health)
                or not warden:HasComponent(Comp.Health) then return end
            handler()
            if event.pageInstance == state.instance then refresh(true) end
        end)
    end

    for _, page in ipairs({ "hud", "menu", "inventory", "world", "back", "hide" }) do
        click("duel." .. page, function() navigate(page) end)
    end
    click("duel.attack", strike)
    click("duel.heal", heal)
    click("duel.restart", restart)
    for _, group in ipairs({ "all", "weapon", "material" }) do
        click("inventory.tab." .. group, function()
            state.filter = group
        end)
    end
    for index = 1, #items do
        click("inventory.pick." .. tostring(index), function()
            state.selected = filteredItems()[index] or 0
        end)
    end
    click("inventory.equip", function()
        if state.selected == 3 then
            heal()
        elseif state.selected > 0 then
            equip(if state.equipped == state.selected then 0 else state.selected)
        end
    end)
    click("inventory.drop", function()
        local selected = state.selected
        if selected == 0 then return end
        if state.equipped == selected then equip(0) end
        state.counts[selected] = math.max(0, state.counts[selected] - 1)
    end)

    events.on("InputShowcaseNavigate", navigate)
    local unlockCursor = true
    ecs:AddStartupSystem("GameUiStartupSystem", function()
        -- Preserve a page selected explicitly by the host or retained through script reload.
        if state.instance == ui.pageInstance() and state.instance then
            refresh(true)
        elseif not ui.isOpen() and state.page ~= "hidden" then
            show("hud")
        elseif ui.isOpen() then
            if ui.get("capacity_bar", "label") then state.page = "inventory"
            elseif ui.get("bossHp", "label") then state.page = "world"
            elseif ui.get("hp_bar", "label") then state.page = "hud"
            elseif ui.get("continue_button", "label") then state.page = "menu"
            else return end
            state.instance = ui.pageInstance()
            refresh(true)
        end
        print("[GameUI] M menu, I inventory, U target, F toggle HUD. Strike to trade hits with the warden.")
    end)
    ecs:AddSystem("GameUiHealth", "Late", function()
        if unlockCursor and ui.isOpen() then
            Input.SetCursorLocked(false)
            unlockCursor = false
        end
        refresh(false)
    end)
end

return { bind = bind }
