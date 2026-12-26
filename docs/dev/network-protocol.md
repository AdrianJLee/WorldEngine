# 从 C++、Luau 与编辑器生成协议

每条规则只选一种声明来源。编辑器维护项目根目录的 `network.protocol.json`，编译器把 C++ 和 Luau 中的 `@net` 注解写入 `network.generated.json`。引擎启动时合并这两个文件。也可以用 [C++ 或 Luau 接口](network-api.md)在首次握手前直接声明，编号、名称和绑定路径均不能与已有规则重复。

## 在编辑器中设置

停止播放、模拟和联机会话，打开 **运行 → 联机播放 → 协议**。单击 **新建** 或选中已有规则，填写编号、类型、名称和载荷上限。要查看现成的颜色绑定，请在[自动同步示例](network-examples.md)中选择 4180。该示例的请求由脚本声明，修改请求策略请编辑原脚本。

1. 对于 **字段**，在 **自动同步字段** 中搜索 `World::MeshRendererComponent.Color`，选择标有 `vec4` 的结果，载荷上限填 16。让 **仅所有者** 保持关闭，所有满足实体可见性条件的玩家都能收到颜色。选回 **手动发布** 后，游戏代码需要调用 `Publish`。
2. 对于 **请求** 或 **事件**，设置 **消息频率**、**消息带宽** 和 **入队优先级**。勾选 **实时通道** 时允许丢包或乱序。持久字段只能可靠传输。
3. 按 **Ctrl+S** 保存，下次启动时生效。源码声明请在原文件中修改，保存后在面板 **重新扫描**，再到 **发布 → 生成协议**。重新扫描只刷新预览。

## 用源码注解声明

以下是一套独立示例。已有 NetworkCoop 项目使用了相同编号和名称，请勿直接追加。把请求写在项目 `src` 下的 C++ 文件中，下面的三个尾参数分别限制条数和字节数，并设置高优先级。

~~~cpp
// @net 4101 request Vault.Action 16 reliable 12 1024 2
~~~

在 `assets/scripts` 下用 Luau 声明回复事件、两个手动字段和一个自动字段。两种语言共用同一套语法，只需换用各自的单行注释符。

~~~luau
-- @net 4102 event Vault.Result 64 reliable 24 4096 1
-- @net 4103 field Vault.State 32 reliable
-- @net 4104 field Vault.Inventory 16 reliable
-- @net 4180 field Vault.Tint 16 reliable World::MeshRendererComponent.Color vec4 relevant
~~~

五项必填值依次为编号、种类、名称、最大正文字节数和传输方式。编号为 1–65534，项目最多 256 条活动规则。名称为 1–64 个 ASCII 字母、数字、点或下划线。可靠通道 `reliable` 支持 1–60000 字节，实时通道 `realtime` 支持 1–1100 字节。可选的三个尾参数必须成组出现，JSON 中对应的三个键也须一起填写或一起省略。

### 请求和事件

| 按顺序填写 | JSON 键 | 范围和默认值 |
| --- | --- | --- |
| 消息频率 | `rate` | 0–10000 条/秒，默认 0，关闭条数限制 |
| 消息带宽 | `bandwidth` | 默认 0，关闭字节限制。非零时至少为载荷上限加 25，最多 16777216 B/s |
| 入队优先级 | `priority` | 0 低、1 普通（默认）、2 高。队列接近满载时，高优先级消息仍有更多入队空间。已接收的消息不会因此重排 |

条数与字节额度按经过的时间补充，最多积累一秒的额度。本端按规则限制发送，实际入队才扣除额度，广播按一次本地发送计算。每条消息计入实际正文和 25 字节的会话消息头。例如 `take` 占 29 字节，但 4101 最长正文为 16 字节，非零带宽至少要填 41 B/s。

默认组合 `0 0 1` 使用完整的队列上限。采用非默认策略后，本地发送队列按低、普通、高分别在总容量的 50%、75%、93.75% 处限制新消息，保留空间给更高优先级的消息和控制流量。此设置与[每条连接的变换复制预算](network-dynamic.md)相互独立。

权威端按玩家和规则分别限制收到的请求。暂断保留席位期间继续沿用该玩家的额度。可靠请求触发限流时，客户端可从 `Poll()` 收到拒绝通知。处理方式见[网络接口](network-api.md)。

### 自动字段

| 按顺序填写 | JSON 键 | 填法 |
| --- | --- | --- |
| 属性路径 | `bind` | 已注册的完整 Schema 组件名加点和属性名，如 `World::MeshRendererComponent.Color` 或 `Script::CoopKey.Capacity` |
| 值类型 | `valueType` | 与反射类型完全一致，载荷上限至少容纳下面列出的字节数 |
| 可见性 | `visibility` | `relevant` 发给符合实体可见性条件的玩家，`owner` 在此基础上只发给当前所有者 |

| 字节数 | 类型 |
| --- | --- |
| 1 | `bool`、`i8`、`u8` |
| 2 | `i16`、`u16` |
| 4 | `i32`、`u32`、`float` |
| 8 | `i64`、`u64`、`double`、`vec2` |
| 12 | `vec3` |
| 16 | `vec4` |

每个项目最多绑定 64 条不同的属性路径。属性必须有读写访问器，集合、临时字段、只读字段、资产引用、核心组件及网络身份、变换、层级、UUID 和标签均不适用。编译器检查路径格式、类型名和长度。运行时还会对照场景实际加载的 Schema 检查属性和类型。请在所有角色上注册同一组件。可直接查看[颜色绑定的 JSON](../../templates/network/bound/network.protocol.json)。

## 扫描范围

编译器扫描 `src` 下的 .h、.hpp、.hh、.hxx、.cpp、.cc、.cxx 以及 `assets/scripts` 下的 .lua 和 .luau，跳过 intermediate 目录。声明须单独占一行。行尾注释、块注释、长字符串及 C++ 原始字符串里的声明不参与生成。生成过程不执行项目代码，也不解析预处理条件，请勿在不同编译分支中重复同一编号。

## 生成、检查与引用

先保存源文件。使用[联机发布页](network-publishing.md)的协议生成操作，或从引擎根目录执行下列命令。这里假定项目位于 E:/Games/Vault。

~~~powershell
$project = 'E:/Games/Vault'
$outputs = @("--header", "$project/src/Generated/NetRules.h", "--luau", "$project/assets/scripts/lib/NetRules.luau")
python -B tools/network/CompileProtocol.py --project $project @outputs
python -B tools/network/CompileProtocol.py --project $project @outputs --check
~~~

- `network.generated.json` 保存按编号排序的源码规则和退役表，建议随项目提交。删除最后一处源码声明后重新生成，旧编号会退役。迁移到面板时先移除源码声明，再用相同编号在面板保存，最后重新生成。保留上一版成品以便核对协议变化。
- `--header` 和 `--luau` 是可选输出，含面板与注解的合并结果。C++ 可读 `WorldNetRules::Rule_Vault_Action_4101::Id` 和 `MaxBytes`。非默认消息策略额外生成 `Rate`、`Bandwidth`、`Priority`，绑定字段额外生成 `Property`、`ValueType`、`OwnerOnly`。Luau 模块返回冻结的名称到编号映射，如 `rules["Vault.Action"]`，其余信息在注释中。动态执行的 `Define` 不在静态输出中。
- 生成前检查重复编号、重复名称、已退役编号、非法字段和传输限制。发生冲突时保留上一份生成文件。编辑器显示源文件及行号，C++ 字面量和 Luau 字面量可用于定位。条件执行或动态计算的 Define 最终由运行时校验。
- `--check` 仅读取，需要生成的文件缺失或过期会导致非零退出。检查可选输出时也要传入相同的路径。`PackageRole.py` 发布前检查项目协议，不检查自选的头文件和 Luau 模块。
- 握手比较项目、固定频率、初始关卡、内容版本和规则表，包含消息策略与字段绑定。更改编号的编码、方向或含义时应同步更新内容版本，并执行新旧端拒绝测试。

手动字段的编码、值域和收件人由游戏决定。自动字段由引擎读写组件，权限变化时撤回覆盖。发布、订阅与回调示例见[网络接口](network-api.md)。
