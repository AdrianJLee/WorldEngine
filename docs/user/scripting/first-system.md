# 写一个系统并让它跑起来

> 5 分钟跑通一套完整 Luau 玩法（包含声明式组件、系统迭代、原生 `vector` 与协程），附带 C++ 系统对照。

## Luau 版本（免编译、热重载即时生效）

### 1. 创建系统脚本

在编辑器菜单点击 `文件 ▸ 新建 Lua 脚本…`（或在 `Scripts` 面板点击 **新建系统脚本**）：
- 类型选择 **系统脚本（`scripts/systems/`）**
- 名称填 `Mover` → 自动生成 `<内容根>/scripts/systems/Mover.luau`

### 2. 编写系统逻辑

```luau
--!strict
-- <内容根>/scripts/systems/Mover.luau
local movers = ecs:Query({ Comp.Transform, Comp.Velocity })
local state = ecs:HotState("mover_demo", { frames = 0 })

ecs:AddSystem("MoverSystem", function(dt: number)
    state.frames += 1
    for _entity, transform, velocity in movers:Iter() do
        -- Luau 原生 vector 为不可变值类型，必须将新向量整体赋回 Location
        transform.Location = transform.Location + velocity.Linear * dt
    end
end, Phase.Update)
```

> 提示：你也可以在同一项目的 `scripts/components/` 下创建声明式组件（如 `SwitchMechanism.luau`），保存后直接在属性面板中点击 `添加组件` 挂到实体上并在系统里查询它；如果逻辑只属于某一张关卡，建议选择 **关卡专属脚本（`scripts/levels/`）** 并绑定到当前 `.wlevel`。

### 3. 给实体挂上查询所需的组件

查询决定系统的作用范围。上面脚本查询 `{ Comp.Transform, Comp.Velocity }`：
1. 在 Hierarchy 选中一个立方体实体；
2. 在属性面板（Inspector）点击 `添加组件` → 添加 `VelocityComponent`；
3. 将 `Linear` 设为 `(1, 0, 0)`。

### 4. 点击 Play 并体验无泄漏热重载

点击工具栏 `播放`：
- 日志输出 `[Luau System Loader] 'scripts/systems/Mover.luau' -> 1 system(s)`；
- 立方体沿 `+X` 方向匀速移动；
- **运行中修改速度倍率并保存文件**：150ms 内自动热重载，旧系统与旧事件/定时器会被 `ScriptScope` 自动清理，`state.frames` 会通过 `ecs:HotState` 保持连续递增；
- 停止 Play 后，场景资产保持 Play 前初始状态不被污染。

## 进阶：体验内置实战示例关卡

在示例项目模板中打开 **`scenes/ScriptingShowcase.wlevel`** 并点击 Play，可以一站式查看完整新架构实战：
- `Switch_Alpha` / `Switch_Beta` 挂载声明式组件 `Script::SwitchMechanism`，选中即可在 Inspector 拾取 `TargetDoor` 并在 3D 视口看到深度遮挡方向连线 Gizmo；
- `EncounterDirector` 挂载 `Script::EncounterSpawner`，关联 `PatrolAnchor` 与 `Smart Health Station`；
- 关卡脚本 `scripts/levels/ScriptingShowcase.luau` 用 `door:StartTask` + `task.wait` + `task.waitForEvent` 编排双开关抬升闸门、唤醒双守护者巡逻/回血与即时模式 HUD。

## C++ 版本（需要编译 `Game.dll`）

### 1. 创建系统头文件

`文件 ▸ 新建 C++ …` → 类型选 **系统** → 名字 `PushForwardSystem`。向导会生成 `<项目根>/src/Systems/PushForwardSystem.h` 并自动在 `<项目根>/src/GameProject.cpp` 登记挂载与卸载。

```cpp
// <项目根>/src/Systems/PushForwardSystem.h
#pragma once
#include "World/Core/Timestep.h"
#include "World/Scene/Components.h"
#include "World/Scene/ISystem.h"
#include "World/Scene/Query.h"
#include "World/Scene/Scene.h"
#include <string_view>

namespace World::Game
{
	class PushForwardSystem : public ISystem
	{
	public:
		std::string_view Name() const override { return "PushForwardSystem"; }
		Gameplay::SystemPhase Phase() const override { return Gameplay::SystemPhase::Update; }
		bool ParallelSafe() const override { return false; }

		void Update(Scene& scene, Timestep dt) override
		{
			const float delta = dt.GetSeconds();
			scene.Query<TransformComponent, const VelocityComponent>()
				.Each([delta](TransformComponent& transform, const VelocityComponent& velocity) {
					transform.Location += velocity.Linear * delta;
					transform.RecalculateTransform();
				});
		}
	};
}
```

### 2. 编译并重载

运行 `build.cmd` 或点击编辑器 `文件 ▸ 构建并重载 C++ 模块(Game.dll)`，然后点击 Play。

## 排查清单：常见 4 个问题

1. **写了 `transform.Location.x = ...` 报错**：原生 `vector`/`vec3` 是不可变值类型，必须写成 `transform.Location = transform.Location + delta` 或 `entity:SetPosition(...)`。
2. **系统跑了但场景没动静**：检查实体是否挂载了 `ecs:Query(...)` 列出的**全部**组件。
3. **脚本放错目录**：全局系统放 `scripts/systems/`（支持子目录）；声明式组件放 `scripts/components/`；关卡脚本放 `scripts/levels/` 并绑定到关卡的 `Level Script`；共享库放 `scripts/lib/` 并用 `ecs:RequireLib` 加载。
4. **确认系统是否正在调度**：打开 `窗口 ▸ Systems Pipeline` 查看已注册系统列表与每帧耗时。
