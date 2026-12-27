# WorldEngine 示例工程

## GameUiShowcase · 守卫试炼

在关卡面板搜索 GameUiShowcase，双击打开，再点击 Play。也可以直接打开 `assets/scenes/GameUiShowcase.wlevel`。场景的启动设置仍是 3DTest。

1. 点击“攻击”，行者的生命从 100 降至 79，守卫从 120 降至 96。点击“治疗”消耗一瓶药剂。
2. 按 I 打开背包，装备青铜盾。回到战斗后再次攻击，反击伤害从 21 降至 14。换上日光护符可提高攻击伤害。
3. 按 U 查看跟随守卫的生命标牌。按 M 打开菜单，可返回战斗、打开背包或重新挑战。按 F 隐藏或恢复战斗界面。

### 修改示例

在内容浏览器打开 ui 文件夹。hud.wui、inventory.wui、main_menu.wui、world_hud.wui 分别对应战斗、背包、菜单和世界标牌。它们与 InputAndUiShowcase 共用，编辑后两关都会更新。

关卡脚本 scripts/levels/GameUiShowcase.luau 绑定本关的两个实体。可在属性面板调整 Health 组件，在 scripts/lib/game_ui_duel.luau 查看伤害、物品和 UI 事件，在 scripts/lib/showcase_input.luau 查看按键绑定。
