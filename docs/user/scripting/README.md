# 脚本（Luau）

WorldEngine 内嵌 **Luau**（严格类型注解 + 高性能沙箱 VM）。在纯 ECS 架构下，游戏逻辑不以单实体脚本形式挂在实体上，而是清晰地分为三层，既保持数据与逻辑解耦，又支持零 C++ 编译完成完整玩法开发：

1. **声明式脚本数据组件（`assets/scripts/components/*.luau`）**：用 `---@component` / `---@field` 定义纯数据组件（`<= 64B` POD），保存即刻出现在编辑器 `添加组件`、属性检查器（Inspector）、3D 视口实体连线 Gizmo、`.wlevel` 存档与 `WorldEngineAPI.luau` 补全中。
2. **关卡专属脚本（`assets/scripts/levels/*.luau`）**：通过 `项目设置 ▸ 世界 ▸ 脚本`（或 `Scripts` 面板）绑定到某个 `.wlevel` 关卡，只在进入该关卡时自动加载，适合机关联动、剧情演出与协程流程编排。
3. **全局系统脚本（`assets/scripts/systems/**/*.luau`）**：进入 Play / Simulate 时递归自动加载，用于跨关卡通用的移动、战斗、AI、HUD 与事件系统。

> 更多专题指南：
> - [实体与系统：从“给实体挂脚本”迁移过来](entities-and-systems.md)
> - [写一个系统并让它跑起来](first-system.md)
> - 实战参考：在示例项目中打开 `scenes/ScriptingShowcase.wlevel`（配套组件 `SwitchMechanism.luau`、`EncounterSpawner.luau` 与关卡脚本 `scripts/levels/ScriptingShowcase.luau`）。

## 快速开始：新建标准脚本

在编辑器菜单 `文件 ▸ 新建 Lua 脚本…` 或 `Scripts` 面板工具栏中可直接从 4 套标准模板创建：
- **全局系统（`scripts/systems/`）**：`SystemTemplate.luau`
- **声明式脚本数据组件（`scripts/components/`）**：`ComponentTemplate.luau`
- **关卡专属脚本（`scripts/levels/`）**：`LevelScriptTemplate.luau`
- **AI 行为树节点（`scripts/ai/actions/`）**：`AiActionTemplate.luau`

```luau
--!strict
-- <内容根>/scripts/systems/player_movement.luau
local movement = ecs:Query({ Comp.Transform, Comp.Velocity })

ecs:AddSystem("PlayerMovementSystem", function(dt: number)
    for _entity, transform, velocity in movement:Iter() do
        -- 原生不可变 vector：计算新向量后整体赋回，严禁写 transform.Location.x = ...
        transform.Location = transform.Location + velocity.Linear * dt
    end
end, Phase.Update)
```

## 原生不可变向量（`vec3` / `vector`）

- `vec3` 直接映射到 Luau 原生栈值类型 `vector`（`typeof(v) == "vector"`，`vec3.new(1,2,3) == vector.create(1,2,3)`），零 GC 分配，内置 `:length()`、`:normalize()`、`:dot(b)`、`:cross(b)`、`:distance(b)`。
- **`vec2` / `vec3` / `vec4` / `quat` 均为不可变值类型**：原地修改分量（例如 `transform.Location.x = 5`）会立即抛出清晰的 `immutable` 错误，防止“修改临时副本却未写回组件”的隐蔽 Bug。请始终整体赋值或使用 `entity:SetPosition(x, y, z)` / `entity:Translate(dx, dy, dz)`。

## 声明式脚本数据组件

在 `<内容根>/scripts/components/SwitchMechanism.luau` 中声明纯数据字段：

```luau
--!strict
---@component SwitchMechanism Category("Gameplay/Mechanisms") Doc("机关踏板组件")
---@field TargetDoor Entity 关联的目标闸门实体（Inspector 下拉拾取 + 3D 视口连线 Gizmo）
---@field OpenHeight number 4.2 @range(0.5, 12.0) @step(0.1) @unit(m) 闸门抬升高度
---@field TriggerDelay number 0.25 @range(0.0, 5.0) @step(0.05) @unit(s) 延迟启动时间
---@field IsActivated boolean false 是否已激活
---@field ActiveColor vec3 vec3(0.15, 0.92, 0.55) @color 激活发光色

local SwitchMechanism = {}
return SwitchMechanism
```

- 支持类型：`number`、`integer`、`boolean`、`string`、`Asset<Type>`、`Entity`、`vec2`、`vec3`、`vec4`。
- 每个组件最多 16 个字段、紧凑对齐后占用 `<= 64` 字节。
- 在脚本中可通过短名或全名访问：`entity:GetComponent("SwitchMechanism")` 或 `ecs:Query({ "Script::SwitchMechanism", Comp.Transform })`；读取 `Entity` 字段直接得到存活的 `Entity` 对象（未绑定为 `nil`）。

## 帧同步协程（`task.*` 与 `Entity:StartTask`）

用同步可读的代码编写延迟、等待事件与平滑动画，无需手写碎片化计时器：

```luau
door:StartTask(function(selfDoor: Entity)
    task.wait(0.25)
    local startPos = selfDoor:GetPosition()
    local elapsed = 0.0
    while elapsed < 0.6 do
        local stepDt = task.wait() -- 等待下一帧并返回本帧 dt
        elapsed = math.min(0.6, elapsed + stepDt)
        selfDoor:SetPosition(startPos.x, startPos.y + 4.2 * (elapsed / 0.6), startPos.z)
    end
    events.emit("ArenaGateOpened", selfDoor)
end)

task.spawn(function()
    local ok = task.waitForEvent("ArenaGateOpened", 10.0)
    if ok then
        print("闸门已开启！")
    end
end)
```

- `task.spawn`、`task.defer`、`task.delay`、`task.wait`、`task.waitForEvent`、`task.cancel` 全部归属当前脚本作用域，热重载或停止时自动清理。
- `entity:StartTask(fn)` 绑定宿主实体生命周期：当实体被 `DestroyEntity` 销毁时，其协程会在下一帧自动安全取消。

## `ecs` 常用 API 速查

| 调用 | 作用 |
| --- | --- |
| `ecs:Query({ Comp.A, Comp.B }, { without = { ... } })` | 构建查询；提供 `:Iter()`、`:Each(fn)`、`:Count()` |
| `ecs:AddSystem(name, fn [, phase 或 { phase, after }])` | 注册具名帧系统（阶段：`PreFixed`/`Fixed`/`Update`/`Late`/`PreRender`） |
| `ecs:AddStartupSystem(name, fn)` / `ecs:AddTeardownSystem(name, fn)` | 注册场景启动/停止回调 |
| `ecs:RemoveSystem(name)` | 撤销具名系统 |
| `ecs:CreateEntity([name])` / `ecs:DestroyEntity(entity)` | 创建与延迟销毁实体 |
| `ecs:FindByTag(tag)` / `ecs:ResolveEntity(uuid)` | 按标签或持久化 UUID 解析实体 |
| `ecs:OnAdd(comp, fn)` / `ecs:OnRemove(comp, fn)` / `ecs:OnChange(comp, fn)` | 响应式组件观察者（返回句柄，可用 `ecs:Off` 提前取消） |
| `ecs:OnContact(fn)` / `ecs:OnTrigger(fn)` | 物理接触与传感器触发事件 |
| `ecs:HotState(key, defaultTable?)` | 获取跨热重载保留的状态表（停止 Play 后自动清空） |
| `ecs:RequireLib("util/math")` | 加载 `scripts/lib/` 共享库（修改库文件会自动级联热更依赖它的脚本） |

## 无泄漏级联热重载与脚本 UI

- 保存 `scripts/systems/**/*.luau`、`scripts/levels/*.luau` 或 `scripts/lib/**/*.luau` 后，编辑器约 150ms 内自动完成热重载：旧作用域注册的所有系统、观察者、事件、定时器、`ui.onDraw` 与协程会先被完整清理，**绝不叠加重复回调**；通过 `ecs:HotState(...)` 保存的状态则会无缝延续。
- 保存 `scripts/components/*.luau` 立即同步 Schema、Inspector 与 `WorldEngineAPI.luau`。
- 在系统或关卡脚本中调用 `ui.onDraw(function() ... end)` 可绘制即时模式游戏 HUD（`ui.panel`、`ui.text`、`ui.button`、`ui.progressBar` 等）。
