# 脚本与系统架构（纯 ECS + 声明式脚本组件）

> 本文是“数据、逻辑、脚本、热重载与协程”边界的**唯一**开发者口径。改动脚本层行为时同批更新本文件。
> 用户视角见 `docs/user/scripting/`。

## 1. 四类资产与三层职责

WorldEngine 坚持 **纯 ECS 数据与逻辑分离**，同时允许玩法策划与开发者完全在 Luau 中完成“数据结构 + 关卡演出 + 全局系统 + AI 行为节点”的端到端开发：

| 层次 | 资产位置 | 角色与存储形态 | 生命周期与加载时机 |
| --- | --- | --- | --- |
| **C++ 原生组件** | `Engine/src/World/Scene/Components.h` / 项目 `src/Components/*.h` | `WE_SCHEMA_BODY` 反射的 C++ POD 结构 | 模块加载期注册至 `SchemaRegistry` |
| **声明式脚本数据组件** | `<内容根>/scripts/components/*.luau` | 纯静态注解 `---@component` / `---@field` 声明，由 `ScriptComponentRegistry` 映射为 64 槽位 `<= 64B` 平凡可复制 POD（`Script::<Name>`） | 编辑器启动/文件热刷/运行前自动扫描同步，**不执行游戏逻辑**，自动进入 `Add Component`、Inspector、视口 Gizmo、`.wlevel` 与 `WorldEngineAPI.luau` |
| **关卡专属脚本 (`LevelScript`)** | `<内容根>/scripts/levels/*.luau`（绑定于 `.wlevel` 的 `World.level_script`） | 关卡级事件、机关、触发器与协程编排 | 随当前关卡 `Scene::OnRuntimeStart` 自动加载，切关/停止时自动销毁 |
| **全局系统脚本** | `<内容根>/scripts/systems/**/*.luau`（支持子目录递归） | 全局 ECS 帧系统（`ecs:AddSystem`）、响应式观察者与 HUD | `Scene::OnRuntimeStart` 按路径字典序递归自动加载，停止时统一卸载 |
| **共享脚本库** | `<内容根>/scripts/lib/**/*.luau` | 纯函数、配置表与通用模块 | **不自动加载**；由 `ecs:RequireLib("util/math")` 按路径缓存加载，并纳入反向依赖级联热重载 |
| **行为树脚本节点** | `<内容根>/scripts/ai/{actions,conditions}/*.luau` | `ScriptCondition` (`Evaluate`) / `ScriptAction` (`OnEnter`/`OnTick`/`OnExit`) | 由 `BehaviorTreeAsset` 惰性加载、独立沙箱缓存并按内容指纹热更新 |

**红线原则（依然生效）：**
- **数据组件保持纯数据（无方法/无逻辑闭包）**：不论 C++ 组件还是 `scripts/components/*.luau` 声明式脚本组件，均严禁在组件内挂载单实体脚本回调；旧的 `ScriptableEntity`、`CppScriptComponent`、`LuauScriptComponent` 已彻底删除且严禁回退。
- **沙箱边界不变**：`io` / `os` / `debug` / `package` / `require` / `dofile` / `loadfile` / `loadstring` / `load` / `getfenv` / `setfenv` 等 16 个逃逸全局永久置 `nil`（事实源 `LuauVm::ForbiddenGlobals`）；标准库开放 8 个只读库（`base` / `math` / `string` / `table` / `bit32` / `coroutine` / `utf8` / `vector`，事实源 `LuauVm::AllowedLibraries`）。

## 2. 声明式脚本数据组件（`ScriptComponentRegistry`）

- 源码：`Engine/src/World/Script/Runtime/ScriptComponentRegistry.{h,cpp}`。
- 语法：通过 `---@component <Name> Category("<Path>") Doc("<Desc>")` 与 `---@field <Name> <Type> [Default] [@range(min,max)] [@step(s)] [@unit(u)] [@color] [@readonly] [@group(g)] [@display(d)] [@doc(d)]` 声明。
- 支持字段类型：`number`/`float` (4B)、`integer`/`int`/`int32` (4B)、`boolean`/`bool` (1B)、`string` (4B `StringPool` 驻留 ID)、`Asset<Type>` (4B)、`Entity` (8B 持久化 `uint64_t` UUID，`Meta.AssetType = "EntityUUID"`)、`vec2` (8B)、`vec3`/`vector` (12B)、`vec4` (16B)。
- 硬预算与存储：
  - 静态编译 64 槽位 `ScriptComponentSlot<0..63>`（`alignas(16)`、`sizeof == 64`、`std::is_trivially_copyable_v == true`），单组件最多 16 个字段、总字节占用 `<= 64B`（超预算时输出诊断并拒绝注册）。
  - 热刷 `scripts/components/*.luau` 时按 `QualifiedName` 稳定复用既有槽位号，避免编辑态已有实体的 EnTT 存储失效。
  - `Entity` 引用字段在编辑器 Inspector 渲染场景实体下拉拾取器，在 3D 视口选中时通过 `ViewportOcclusionHelper` 绘制带深度遮挡裁切的 3D 指示连线与方向箭头 Gizmo，并在 `.wlevel` / `Scene::CopyScene` 完整往返持久化；在 Luau 中读写时自动与存活 `Entity` 句柄双向转换（`nil` 对应 `0`）。

## 3. 原生不可变向量与零分配 FFI 快路径

- **原生 `LUA_TVECTOR` (`vec3`)**：
  - `LuauVm` 开放 `vector` 标准库并注册 `useratom` 字符串原子化；`ScriptValue` 内联存储 `glm::vec3`，`vec3` 与 Luau 原生 `vector` 同一表示（`typeof(v) == "vector"`，`vec3.new(1,2,3) == vector.create(1,2,3)`），实现 0 次 `lua_ref` / 0 次堆分配。
  - 元表通过 `lua_namecallatom` 以 O(1) 分发 `:length()`、`:normalize()`、`:dot(other)`、`:cross(other)`、`:distance(other)`。
- **不可变值语义强拦截**：
  - `vec3`/`vector`、`vec2`、`vec4`、`quat` 的 `__newindex` 均抛出包含 `immutable` 的可读异常，彻底消除 `transform.Location.x = ...` 写临时副本导致静默失效的历史缺陷。
  - 正确写法为整向量赋值 `transform.Location = transform.Location + velocity.Linear * dt`，或直接调用 `entity:SetPosition(...)` / `entity:Translate(...)`。
- **高频访问优化**：
  - `ComponentProxy` 使用每组件类型的原子索引缓存直访 `Schema::FieldSchema`，并通过栈直读跳过 `ScriptValue` 装箱。
  - `Query:Each(fn)` 复用享元代理并在外层一次性建立沙箱与 traceback；新增 `Query:Iter()` 支持 `for entity, c1, c2 in query:Iter() do ... end` 原生 Luau 迭代。

## 4. `ScriptScope` 确定性归属账本与级联热重载

- 源码：`Engine/src/World/Script/Runtime/ScriptScope.{h,cpp}`、`ScriptFileWatch.{h,cpp}`、`ScriptEngine.cpp`。
- 每份系统脚本与关卡脚本都在独立沙箱 `Environment` 中执行，加载期间通过 `LoadingScopeGuard` 自动登记全部资源归属：
  - `AddSystem`（帧系统）、`AddStartupSystem`、`AddTeardownSystem`；
  - `ecs:OnAdd` / `ecs:OnRemove` / `ecs:OnChange` 组件观察者；
  - `ecs:OnContact` / `ecs:OnTrigger` / `ecs:OnAnimationEvent`、`events.on`、`timers.after` / `timers.every` 外部订阅句柄；
  - `ui.onDraw` 绘制回调与 `ui.onAction` 文档动作；
  - `task.spawn` / `task.defer` / `task.delay` / `Entity:StartTask` 协程任务。
- **零泄漏热重载**：
  - `ScriptEngine::PollSystemScriptReload(scene, dt)` 监视 `scripts/systems/**`、`scripts/lib/**`、`scripts/components/**` 及当前活跃 `LevelScript`（内容哈希优先，150ms 消抖）。
  - 重载前先调用 `ScriptScopeManager::DisposeScope` 逆序撤销旧作用域内所有系统、观察者、事件、定时器、UI 与协程，再在全新独立环境中执行新版本。若新版本编译或运行失败，引擎清理新作用域，旧订阅不会恢复。
  - **共享库级联热重载**：`ecs:RequireLib` 记录传递无环反向依赖图；当 `scripts/lib/` 下任意文件变更时，自动清缓存并级联重载依赖它的全部系统/关卡脚本。
  - **热状态保留**：`ecs:HotState(key, defaultTable?)` 返回跨重载持久化的 Lua 表，供脚本保存运行时阶段或计数器；场景停止调用 `UnloadSystemScripts` 时统一清空。

## 5. 帧同步有栈协程 (`task.*`) 与行为树桥接

- **协程调度器（`ScriptTaskScheduler`）**：
  - 基于 Luau 原生 `lua_newthread` + `luaL_sandboxthread` + `lua_ref` 锚定实现，由 `TickGameplayScriptKits` 每帧驱动。
  - 提供 `task.spawn`、`task.defer`、`task.delay`、`task.wait`、`task.waitForEvent(eventName, timeout?)`、`task.cancel` 以及实体绑定接口 `entity:StartTask(fn)` / `entity:CancelTasks()`。
  - 宿主实体销毁或所属 `ScriptScope` 卸载时自动安全取消协程，零悬垂句柄。
- **行为树脚本节点（`BehaviorTreeAsset.cpp`）**：
  - `ScriptCondition` 调用 `Evaluate(entity, btComponent, blackboard)`（或 `Check`）；
  - `ScriptAction` 完整执行 `OnEnter(entity, btComponent, blackboard)` → `OnTick(entity, btComponent, blackboard, dt)`（返回 `"Running"|"Success"|"Failure"`）→ `OnExit(entity, btComponent, blackboard, reason)`（`"Completed"|"Failure"|"Aborted"`）。
  - 按 `(Scene*, Entity)` 复合键隔离多实体并发执行状态，并与 `Blackboard` 双向同步（原生支持 `LUA_TVECTOR`）。

## 6. `ecs` 全局表与 UI 回调生命周期

- `ecs`（别名 `world`）除 `Query` / `AddSystem` / `RemoveSystem` / `AddStartupSystem` / `AddTeardownSystem` / `CreateEntity` / `DestroyEntity` / `FindByTag` / `OnAdd` / `OnRemove` / `OnChange` / `OnContact` / `OnTrigger` / `OnAnimationEvent` / `Off` / `RequireLib` 之外，新增：
  - `ecs:HotState(key, defaultTable?)`：跨热重载保留的命名状态表；
  - `ecs:ResolveEntity(uuid)`：按持久 64 位 UUID（整数或十进制字符串）解析活跃场景中的 `Entity`。
- `Comp` / `Components` 与 `Entity:GetComponent` / `HasComponent` / `AddComponent` 均支持省略 `"World::"` 与 `"Script::"` 前缀（例如 `"SwitchMechanism"` 等价 `"Script::SwitchMechanism"`）。
- `ui.onDraw(fn)` 已完整启用：在系统/关卡脚本加载作用域内注册，每帧由 `ScriptEngine::DrawScriptUi` 在带脚本路径前缀的 `ScriptUiScope` 内执行，单回调异常隔离，随 `ScriptScope` 热重载自动清理重建。

### 文档动作

在设计器里给按钮的 `On.Click` 填写动作名，然后在系统或关卡脚本顶层注册回调。以下示例只更新发出动作的页面实例。

```luau
ui.onAction("Inventory.Equip", function(event)
    if event.event == "Click" then
        ui.setPage(event.pageInstance, event.nodeKey, "label", "Equipped")
        ui.setPage(event.pageInstance, event.nodeKey, "disabled", "true")
    end
end)
```

同一场景的每个完整动作名只有一个所有者。重复注册、空名称、回调内注册以及占用内建的 `ui.close`、`ui.back`、`app.quit`、`game.quit` 都会报错。宿主把输入命令交给 `UiCommandRouter::Dispatch`。已订阅的动作在 VM 所在线程同步调用一次，回调抛错会记录脚本路径和动作名。只有未接管的命令进入原有的延迟 `UiCommandEvent` 通道，保留 Game DLL 所用的 352 字节布局。动作回调内创建的协程归注册脚本的作用域管理。

| `UiActionEvent` 字段 | 含义 |
| --- | --- |
| `version` | 数值 `1`，独立于文档格式版本 |
| `activationId`、`pageInstance` | 本次激活和来源实例的十进制字符串，保留完整 64 位精度 |
| `documentKey`、`nodeKey` | 文档及节点的稳定键，旧文档无键时分别回退到 `Screen` 和 `Id` |
| `nodeId` | 脚本别名，显示名可以独立修改 |
| `action`、`event`、`value` | 完整动作名、输入事件名（如 `Click`、`Change`、`Commit`）和未截断的字符串值 |

`ui.pageInstance()` 返回主文档的实例字符串，未打开时返回 `nil`。主文档仍支持 `ui.get(id, prop)` 和 `ui.set(id, prop, value)`。重复打开同一文档或使用模态页时，调用 `ui.getPage(pageInstance, nodeKey, prop)` 与 `ui.setPage(pageInstance, nodeKey, prop, value)`。关闭后保留的旧实例号不能写入新页。读取缺失目标或属性返回 `nil`，有效空文本返回空字符串。写入仅接受已注册属性及有效的文档格式字符串，成功返回 `true`，错误类型、越界数值和失效目标返回 `false`。运行时覆盖留在实例内。

示例关卡 `scenes/ScriptingShowcase.wlevel` 用 `ui/showcase_actions.wui` 中的 `ShowcaseActivateSwitch` 动作触发两个真实踏板。关卡脚本用 `ecs:HotState` 保存当前延迟、升闸进度及按钮来源，重载后从原高度继续。左侧伤害与重置控件仍由 `ui.onDraw` 绘制。编辑文本时，脚本按键轮询和映射动作同时受焦点限制。

## 7. ABI 与存根漂移门禁

- `WE_MODULE_ABI_VERSION` 当前为 **`9`**（`Scene::WorldSettings` 新增 `LevelScript`）。
- 存根生成器 `LuaStubGenerator` 汇总 `LuaReflectionRegistry`、全部注册组件（含 `Script::*`）、服务表（含 `task`）与 UI 表输出 `<内容根>/assets/scripts/intermediate/WorldEngineAPI.luau`；`World.ScriptWorkflow` 强制逐字节比对无漂移。
