# 实体与系统：从“给实体挂脚本”迁移过来

> 面向**做游戏的人**。纯 ECS 架构下“数据放哪、逻辑放哪、关卡演出放哪”的唯一口径。
> 引擎内部边界见 [`docs/dev/scripting-architecture.md`](../../dev/scripting-architecture.md)。

## 一句话：组件只存数据，逻辑归系统与关卡脚本

| 概念 | 是什么 | 写在哪 |
| --- | --- | --- |
| **实体 (Entity)** | 一个标识 + 挂载在其上的一组组件 | 场景 / `.entity` |
| **组件 (Component)** | 纯数据字段（无逻辑），支持 C++ 与 Luau `---@component` 两种声明方式 | C++ `src/Components/` 或 Luau `scripts/components/*.luau` |
| **系统 (System)** | 跨关卡通用的每帧逻辑与事件响应 | `scripts/systems/**/*.luau` 或 C++ `ISystem` |
| **关卡脚本 (`LevelScript`)** | 绑定到单张 `.wlevel` 关卡的流程与协程演出 | `scripts/levels/*.luau` |

**核心心智**：实体回答“有哪些数据、引用了谁”，系统/关卡脚本回答“数据何时如何变化”。两者通过**查询条件**和组件内的**持久化 `Entity` 引用**连接。

## 常见场景的纯 ECS 写法

### 1) 用组件查询筛选实体

```luau
--!strict
local movers = ecs:Query({ Comp.Transform, Comp.Velocity })

ecs:AddSystem("Move", function(dt: number)
    for _entity, transform, velocity in movers:Iter() do
        transform.Location = transform.Location + velocity.Linear * dt
    end
end, Phase.Update)
```

> **重要**：Luau 原生 `vector`（`vec3`）是不可变值类型，请写成 `transform.Location = transform.Location + velocity.Linear * dt`，**不要**写成 `transform.Location.x = ...`（原地修改分量会被拦截并报错）。

### 2) 用声明式脚本数据组件为每个实体配置参数与引用

不需要写 C++，也能在 `assets/scripts/components/SwitchMechanism.luau` 声明每个机关独有的参数和目标门引用：

```luau
--!strict
---@component SwitchMechanism Category("Gameplay/Mechanisms") Doc("机关踏板")
---@field TargetDoor Entity 关联目标闸门实体
---@field OpenHeight number 4.2 @range(0.5, 12.0) @step(0.1) @unit(m) 抬升高度
---@field IsActivated boolean false 是否激活
return {}
```

系统或关卡脚本直接通过 `mech.TargetDoor` 拿到目标实体，不再需要脆弱的 `FindByTag("Door_1")` 字符串耦合：

```luau
local switches = ecs:Query({ "Script::SwitchMechanism", Comp.Transform })
for entity, mech, _tr in switches:Iter() do
    local door = mech.TargetDoor
    if mech.IsActivated and door and door:IsValid() then
        -- 直接驱动目标门
    end
end
```

### 3) 用 `without` 排除与响应式观察者

```luau
-- 排除带某组件的实体
local active = ecs:Query({ Comp.Health }, { without = { "Script::Stunned" } })

-- 响应式监听组件增删改（归属当前 ScriptScope，热重载自动清理不泄漏）
ecs:OnAdd(Comp.Velocity, function(entity: Entity)
    print("新增速度组件:", entity:GetName())
end)

ecs:OnChange(Comp.Transform, function(entity: Entity)
    -- 监听组件写入变化
end)
```

## 旧写法 → 新写法对照

| 传统单实体脚本写法 | WorldEngine 纯 ECS + Luau 写法 |
| --- | --- |
| 脚本里定义序列化属性字段 | 在 `scripts/components/*.luau` 用 `---@component` + `---@field` 声明 |
| 拖拽场景对象引用到脚本字段 | 声明 `---@field Target Entity`，在 Inspector 拾取并在 3D 视口看连线 Gizmo |
| `OnCreate` / `OnDestroy` | `ecs:AddStartupSystem` / `ecs:OnAdd` / `ecs:OnRemove` |
| `OnUpdate` | `ecs:AddSystem` + `query:Iter()` / `query:Each()` |
| 协程 / 延迟演出 | `task.spawn` / `task.wait` / `task.waitForEvent` / `entity:StartTask` |
| 某关卡专属剧情机关 | 绑定该关卡的 `LevelScript`（`scripts/levels/<Level>.luau`） |

## 物理事件：接触与触发器

```luau
ecs:OnContact(function(event: any)
    -- event: { a, b, phase ("Begin"|"Persist"|"End"), point, normal, depth }
    if event.phase == "Begin" then
        print("碰撞:", event.a:GetName(), event.b:GetName())
    end
end)

ecs:OnTrigger(function(event: any)
    -- event: { sensor, other, phase }
    if event.phase == "Begin" and event.sensor:HasComponent("Script::SwitchMechanism") then
        -- 踩中机关踏板
    end
end)
```

- 物理事件在固定步长产出、每帧可变阶段精确派发一次。
- **热重载零泄漏**：`ecs:OnContact`、`ecs:OnTrigger`、`ecs:OnAdd`、`ecs:OnChange`、`events.on`、`timers.every`、`ui.onDraw` 与 `task.*` 均纳入 `ScriptScope` 账本，保存脚本热重载时会自动撤销旧注册再重跑，绝不重复触发。

## 复用代码与级联热重载

`<内容根>/scripts/lib/**/*.luau` 放纯函数或共享参数表，用 `ecs:RequireLib("util/damage")` 装载：

- `scripts/lib/` 下的模块**不会**自动执行，只在被 `RequireLib` 引用时执行并缓存；
- 引擎会自动追踪依赖关系：**修改共享库文件时，所有依赖它的系统与关卡脚本会自动级联热重载**；
- 需要跨热重载保留计数或阶段状态时，使用 `local state = ecs:HotState("my_key", { count = 0 })`。
