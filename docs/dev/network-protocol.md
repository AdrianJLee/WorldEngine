# 从 C++、Luau 与编辑器生成协议

每条规则只选择一种声明来源。可在 **运行 → 联机播放 → 协议** 中维护项目根目录的 `network.protocol.json`，或把声明写进 C++ 与 Luau 的独立注释行。引擎启动时合并面板文件和生成文件。直接调用 `Net:Define` 或 `NetSession::Define` 的规则在运行时加入，不能再占用已声明或退役的编号。

## 声明

在项目的 `src` 目录放置 C++ 声明。下例向权威端请求拾取。消息体上限为 16 字节。

~~~cpp
// @net 4101 request Vault.Action 16 reliable
~~~

在 `assets/scripts` 下给 Luau 添加结果事件与持久字段。可以和上面的 C++ 声明共存。

~~~luau
-- @net 4102 event Vault.Result 64 reliable
-- @net 4103 field Vault.State 32 reliable
-- @net 4104 field Vault.Inventory 16 reliable
~~~

声明依次填写编号、种类、名字、最大字节数和传输方式。可选种类为 `request`、`event`、`field`。传输方式为 `reliable` 或 `realtime`，持久字段只允许可靠传输。编号为 1 至 65534。单个项目最多 256 条活动规则。名字最多 64 个 ASCII 字符，可包含点和下划线。可靠正文最多 60000 字节，实时正文最多 1100 字节。注释行单独生效，不解析预处理条件，切勿在不同编译分支中重复同一编号。生成过程不会执行项目代码。

扫描 `src` 下的 .h、.hpp、.hh、.hxx、.cpp、.cc、.cxx 以及 `assets/scripts` 下的 .lua 和 .luau，跳过 intermediate 目录。行尾注释、块注释、长字符串及 C++ 原始字符串里的声明不参与生成。

## 生成、检查与引用

先保存源文件。使用[联机发布页](network-publishing.md)的协议生成操作，或从引擎根目录执行下列命令。这里假定项目位于 E:/Games/Vault。

~~~powershell
$project = 'E:/Games/Vault'
python -B tools/network/CompileProtocol.py --project $project --header "$project/src/Generated/NetRules.h" --luau "$project/assets/scripts/lib/NetRules.luau"
python -B tools/network/CompileProtocol.py --project $project --check
~~~

- `network.generated.json` 保存按编号排序的源码规则和退役表，建议随项目提交。删除最后一处源码声明后重新生成，旧编号会退役。迁移到面板时先移除源码声明，再用相同编号在面板保存，最后重新生成。保留上一版成品以便核对协议变化。
- `--header` 和 `--luau` 是可选输出，含面板与注解的合并结果。C++ 通过 `WorldNetRules::Rule_Vault_Action_4101::Id` 和 `MaxBytes` 读取常量，Luau 模块返回冻结的名字到编号映射，例如 `rules["Vault.Action"]`。动态执行的 Define 不在静态输出中。
- 生成前检查重复编号、重复名称、已退役编号、非法字段和传输限制。发生冲突时保留上一份生成文件。编辑器显示源文件及行号，C++ 字面量和 Luau 字面量可用于定位。条件执行或动态计算的 Define 最终由运行时校验。
- `--check` 仅读取，过期或缺失的生成物会导致非零退出。`PackageRole.py` 发布前执行同样的检查。启动时从两个 JSON 文件注册规则，握手比较项目、固定频率、初始关卡、内容版本和规则表。更改编号的编码、方向或含义时应同步更新内容版本，并执行新旧端拒绝测试。

字段正文为有上限的字节串。调用者负责定义编码、值域、合法操作和哪些身份可以看到数据。发布、订阅、撤销与回调示例见[网络接口](network-api.md)。模板展示的是其他可用声明方式，**不要**把上面的注解直接追加到已有同名规则的 NetworkCoop 项目。
