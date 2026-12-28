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

### 6.1 独立 UI 行为

UI 设计器的“交互”区将有序步骤写入控件的 `On`，把可选的行为脚本路径写入 `Props.uiScript`。布局读取器只解析数据。`.wui` 与 `.ui.luau` 可以指向同一个 `scripts/ui/**/*.luau` 行为模块。后缀为 `.ui.luau` 的文件只能作布局。下面的例子摘自背包页面的用法，两个片段分别放在分类按钮的节点里。

```yaml
Props:
  uiScript: scripts/ui/Inventory.luau
On:
  Click: 'ui.steps:[["set","slot_1","label","Healing Flask"],["call","selectItem"]]'
```

```luau
Props = { uiScript = "scripts/ui/Inventory.luau" },
On = { Click = 'ui.steps:[["set","slot_1","label","Healing Flask"],["call","selectItem"]]' },
```

行为模块必须返回由具名函数组成的表。加载模块时只能声明函数和局部数据。每次调用会重新创建模块局部变量，持久的交互状态使用 `ui.getState` 和 `ui.setState`。例如在 `scripts/ui/Inventory.luau` 中写入以下代码。

```luau
return {
    selectItem = function(event)
        local title = ui.get("slot_1", "label")
        ui.set("detail_title", "text", title)
        ui.setState("selected", "3")
        ui.request("inventory.pick.3", ui.getState("selected"))
        ui.after(0.2, "ready")
    end,
    ready = function(event)
        ui.set("detail_hint", "text", "Ready")
    end,
}
```

- `Click` 对应按钮等可点击控件，滑动条支持 `Change` 和 `Commit`，文本框提交时触发 `Commit`。只读事件表提供 `node`、`key`、`event`、`value`。旧文档无稳定键时 `key` 使用节点 Id。委托给玩法的旧命令继续通过第 6 节的动作路由。
- 每个事件允许 1 至 32 步。`set` 参数为目标、属性和值，优先按稳定键查找，兼容 Id。`call` 按名称调用本控件关联模块的导出函数。`request` 接受游戏动作名及可选参数，省略参数时传递当前事件值。`open` 使用内容根相对的布局路径。`back` 与 `close` 无参数。导航只能出现在最后一步，目标页加载由宿主单独校验，失败时保留当前页面。
- 脚本可用 `ui.get(target, property)` 和 `ui.set(target, property, value)` 访问当前页面的展示字段，属性检查复用控件注册信息，禁止改写脚本地址、事件、绑定和原生资源句柄。读取缺失值返回 `nil`，数字和布尔值存成字符串。局部状态按页面实例、触发控件稳定键和状态键隔离，跨控件联动时应显式指定目标。
- `ui.request(action, value?)` 提交请求，`ui.open(path)`、`ui.back()`、`ui.close()` 提交本地导航。`ui.after(seconds, functionName)` 在当前交互页面绘制时推进。到期后由下一轮输入路由调用一次，事件名为 `Timer`，值为空。离开模拟页会清除计时器，返回时只在依赖版本匹配后恢复局部状态。
- 同一次触发中，后续步骤可见之前的暂存写入。函数失败、超出预算、提交非法属性或重复请求同一动作时，本次展示、状态、计时器和请求一起丢弃。请求仍由玩法侧判定资格，模拟仅记录动作和来源，整个模拟命令队列禁止进入游戏分发通道。
- 每个页面最多加载 16 个模块。每个模块持有独立 Luau VM，内存上限 8 MiB，松散源码上限 256 KiB。仅开放受限的基础函数、数学、字符串、表和 UTF-8 库及只读 `ui`。不会注入玩法 VM、ECS、系统服务、硬件输入或任意模块加载接口。这里的 `ui` 与玩法侧反射生成的 API 分开维护。
- 设计器使用当前布局、组件和脚本草稿。兼容的布局调整保留本地状态，脚本、组件定义、结构或动作变化提示重新模拟。运行时刷新首先验证页面栈的全部候选，再一起切换。离线包通过项目 VFS 读取布局数据和 `WSL1` 脚本制品，不回退到松散源码。

### 6.2 界面动画和时间轴

每个页面实例有自己的 `UiTimeline`。属性旁的菱形按钮在播放头位置记录当前值，按住 Shift 点击可切换过渡。在“过渡与关键帧”中选择属性、动画片段、关键帧时刻与数值。同名片段的轨道共用时钟、循环及自动播放设置。画布底部时间轴可拖动标尺、选择轨道和关键帧、正反向播放、暂停或停止预览。设计器只对展开组件后的工作副本采样，不执行事件。

两种布局使用相同的 `Props` 元数据。工具应使用 `WriteUiTransition`、`WriteUiTimelineTrack`、`ReadUiTransition` 和 `ReadUiTimelineTrack` 读写，避免自行拼接序列化值。

- `transition.<属性>` 指定控件类型、毫秒时长、曲线和时钟。属性目标改变时，新的过渡从当前显示值开始。低动态模式跳过插值。
- `timeline.<片段>.<属性>` 保存目标类型、曲线、时钟、叠加方式、循环和自动播放标记以及按时间递增的关键帧。数值与颜色沿用控件描述，布局目标包括 `layout.x`、`layout.y`、`layout.width`、`layout.height`、`layout.gap` 和四边内边距。材质轨道可控制 `uiFx.<效果键>.strength` 等参数。一个属性最多有一条绝对轨道，额外的相对轨道对数值做加法，对颜色的 RGBA 分量做乘法。失配轨道会报告控件和属性，其余轨道保留。
- 显示值在布局前计算，因此布局、命中、绘制和辅助功能共享同一帧的几何信息。停止或自然结束时释放轨道对属性的控制，恢复当前生效值。时间轴不产生玩法事件。
- 交互步骤支持 `["play","Bag"]`、`["reverse","Bag"]`、`["stop","Bag"]` 和 `["seek","Bag","120"]`。独立界面脚本使用 `ui.play("Bag")`、`ui.reverse("Bag")`、`ui.stop("Bag")` 和 `ui.seek("Bag", 120)`。定位时间以毫秒计，定位后保持暂停。在播放过程中反向会保留当前时刻。控制命令与同一次触发的其他写入一并提交或撤销。
- 默认 UI 时钟使用宿主单调时钟，游戏时钟按当前场景的缩放后时间推进，场景暂停时保持。设计器与模拟使用独立时间。用 `UiHost::DrawFrame(ctx, input, uiSeconds, gameSeconds)` 可以传入两种时钟的秒数。同一 WUI 帧的重复绘制不会再次推进动画或计时器。

## 7. ABI 与存根漂移门禁

- `WE_MODULE_ABI_VERSION` 当前为 **`10`**。v9 加入 `LevelScript`，v10 在 `Scene::WorldSettings` 加入关卡 UI 入口 `UiEntry`。升级时应同步重编 WorldRuntime、宿主、Game 和所有使用 `Scene` 或 `WorldSettings` 布局的 DLL。旧版模块会被 ABI 门禁拒绝。`UiCommandEvent` 继续使用原有的 352 字节布局。
- 存根生成器 `LuaStubGenerator` 汇总 `LuaReflectionRegistry`、全部注册组件（含 `Script::*`）、服务表（含 `task`）与 UI 表输出 `<内容根>/assets/scripts/intermediate/WorldEngineAPI.luau`；`World.ScriptWorkflow` 强制逐字节比对无漂移。
