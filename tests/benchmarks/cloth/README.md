# 实时布料压力测试

下列命令从 Windows 仓库根目录执行，需要 Python 3.9 或更高版本，只使用标准库。先构建相同配置的宿主和 Game，再将命令中的构建目录改成实际路径。

## 独立布料工作台

在隐藏的编辑器和模板副本中验证资源浏览器双击、二维选区、三维拾取、选区内外绘制、开口边缘、填充与渐变、撤销重做、保存重载、另存标识和跨切口的时间轴回放。最后让关卡与两个独立布料窗口同时运行，核对各自的面密度、拓扑和模拟帧。只向测试进程的 WUI 窗口发送输入。使用默认的 2560×1440 客户区以容纳双视图。

```powershell
python -B tests/benchmarks/cloth/verify_controls.py --build build/x64-Release --config Release --studio --backend opengl
python -B tests/benchmarks/cloth/verify_controls.py --build build/x64-Release --config Release --studio --backend vulkan
ctest --test-dir build/x64-Release -C Release -R World.ClothCutRelease -V
```

最后一项在真实模板窗帘上切两道缺口，横向拉动残留的连接后释放。它在三种撕裂模式和两种切口位置下记录实际位移、最大边长比、断开数量与松手后第十秒的位置二阶差分。

## 同一关卡持续破坏

`pile.py` 在构建目录内复制示例项目，隐藏运行 2560×1440 的 ClothShowcase。角色、窗帘、材质、碰撞及项目渲染设置沿用模板。控制脚本根据当前布面、法线和地面位置逐帧投射刀路，同一轮不会重置场景。可以分别选择 `Runtime`、`Editor` 以及 `opengl`、`vulkan`。

```powershell
python -B tests/benchmarks/cloth/pile.py --build build/x64-Release --cuts 1000 --strict
python -B tests/benchmarks/cloth/pile.py --build build/x64-Release --host Editor --backend vulkan --cuts 1000
python -B tests/benchmarks/cloth/pile.py --build build/x64-Release --seconds 600 --cuts 1000
python -B tests/benchmarks/cloth/verify_controls.py --build build/x64-Release --config Release
```

- `--cuts` 指输入次数。`summary.json` 分开统计输入、形成新切口的笔数、切段数和新增独立碎片数。一次划动可以切过多个褶层，也可以只在布面开缝。有效笔数不足时相应里程碑为空。要检查 1000 次有效输入，可增加同轮输入总数。
- `inputs.csv` 保留每个计分帧，`over-budget.csv` 另列所有超时帧。主循环和 Vulkan 呈现分别记录，`--strict` 对本脚本检查两者的 P99 是否均不超过 16.67 ms。场景固定步总耗时见 `fixed_ms`，分项值反映最近物理步或最近发布，不能跨布料重复累加。
- 编辑器使用临时默认布局，隐藏窗口预留停靠面板的尺寸。脚本会检查播放视口实际对应 2560×1440 的场景渲染目标。更改默认布局后，如果尺寸检查失败，请按 `[pile-window]` 实测值更新窗口尺寸。
- 指定 `--seconds 600` 会交替执行 40 轮切割、拉扯、静置及重新抓取。检查每轮输入数、实际位移、休眠占比、活动顶点和 `memory.csv` 的驻留与私有内存。比较历史开销时应匹配活跃负载及交互阶段，并避开编译或其他压测。
- `verify_controls.py` 用临时项目和编辑器内部控制通道验证控件读写、撤销、重做及切口保持。不会使用桌面鼠标。

## 编辑器

要复现编辑器里的帧率，先用平时打开工程的配置测试。下面的命令分别运行 Debug 和 Release 编辑器。

```powershell
python -B tests/benchmarks/cloth/editor.py --build build/x64-Debug --strict
python -B tests/benchmarks/cloth/editor.py --build build/x64-Release --config Release --strict
```

脚本在构建目录创建模板工程副本和独立布局，直接打开 ClothShowcase。两段分别预热 320 帧、计分 3,600 帧。编辑段预览双层服装和布帘，播放段每个渲染帧推进一次交互脚本。可以用 `--frames` 和 `--warmup` 调整每段长度，用 `--backend vulkan` 切换后端。测试保留模板的阴影、垂直同步和完整编辑器界面。2560×1440 是编辑器窗口尺寸，场景视口只占其中一部分。

在命令输出的目录查看 `summary.json`。其中 `edit` 和 `play` 分段统计，`enter_play` 单列切换到播放时的首帧开销。`frames.csv` 保留从主循环第一帧到退出前的完整记录。计分结束后会抓取一张 `screen-0.ppm`，再实际点击层级面板中的实体并检查选择结果。OpenGL 和 Vulkan 均要求窗口客户区与截图实测为 2560×1440。窗口在后台完成真实渲染和提交，结果不能直接当作显示器刷新率。

MSVC 的 Visual Studio 生成器默认对部分高频源码启用 Debug 优化，保留调试运行库、断言和符号。如需单步跟踪优化过的源码，可以在 CMake 配置时指定 `-DWORLD_OPTIMIZE_DEBUG_HOT_PATHS=OFF` 并重新构建。比较性能时应记录该选项。

首次编译 OpenGL 的 SPIR-V 1.0 模块时，随引擎提供的 Slang 可能给出 `E50011`。仅当有对应的成功编译记录且诊断内容完全匹配时，测试会保留并报告该警告。其他标准错误输出仍会使编辑器测试失败。测试还要求布料计算管线成功创建、截图有效、模拟和 GPU 绘制都包含三件布料。

## 双层破损后反复拖动

在编辑器和独立运行时加上 `--garment-fold`，可复现披风和裙摆互相卷入后松手的情况。脚本在同一个 ClothShowcase 实例中分别斜切两件衣服，然后用一只手交替抓取两件衣服，往返拖动 48 个物理步、松手 12 步，重复 20 轮。最后再观察 300 个物理步。期间不复原布面，布帘、风、角色动画、自碰撞、层间碰撞和骨骼碰撞保持开启。

```powershell
python -B tests/benchmarks/cloth/run.py --build build/x64-Release --project-defaults --garment-fold --rounds 1 --seconds 26 --frames 5200 --warmup 190 --strict
python -B tests/benchmarks/cloth/editor.py --build build/x64-Release --config Release --garment-fold --frames 5280 --warmup 180 --strict
```

动作在固定物理步开始前执行，不能同时使用 `--every-frame`。独立运行时需要至少 26 秒的计分窗口。编辑器按帧数计分，若没有覆盖最后的静置阶段，请提高 `--frames`。两条命令都支持 `--backend vulkan`。

- `garment_cut`、`garment_pull`、`garment_release` 对应开口、拖动和每轮松手。`loaded_pulls` 只统计拖动中实际推进物理且衣物承受层间接触力的帧。
- `garment_recovery` 覆盖最后一轮之后的 5 秒，之后的静置帧归入 `garment_settled`。对比 `cpu_active`、`layer_contacts`、`max_speed`、`depth_mm` 和完整帧时间可以区分求解开销与渲染等待。每个分位数组依次为 P50、P95、P99 和最大值。
- 几何回归由 `World.ClothScene` 单独验证。它同时覆盖双层刀口和双层徒手撕裂，在末秒检查两件衣服的三角面穿越、悬垂、面积和运动衰减。`World.ClothSolver` 还验证初始重叠消解时的切向滑动与动量。

## 独立运行时

先构建 Release 的 Runtime 和 Game。

```powershell
python -B tests/benchmarks/cloth/run.py --build build/cloth-Release --strict
```

脚本在构建目录的 `benchmarks/` 下新建独立测试项目，复制示例关卡、布料资产和游戏模块。每轮分别启动一次隐藏的游戏窗口，保留完整渲染和呈现。测试不会改写工作项目，也不会向正在运行的编辑器发送输入。

要复现普通工程的渲染设置，使用下面的命令。它保留模板的 2048 像素阴影、垂直同步、呈现等待和自动工作线程数。指定 `--workers` 或 `--present-wait` 时，显式参数优先。

```powershell
python -B tests/benchmarks/cloth/run.py --build build/x64-Release --project-defaults --strict
```

默认按 60 Hz 推进交互脚本。加上 `--every-frame` 后，每个渲染帧都推进一次动作，适合测试高帧率下连续落刀和快速拖动的负载。物理步频保持 60 Hz，动作周期随帧率变化，两种输入模式应分别比较。

- 默认使用 OpenGL、2560×1440、渲染比例 1、单采样、1024 像素阴影、关闭垂直同步、4 ms 呈现等待上限和 8 个任务工作线程。使用 `--present-wait 0` 可以比较关闭等待的结果。
- 测试机的 CPU 亲和性默认由操作系统分配。跨次比较时，可给启动的游戏进程指定相同的 `--mask`。例如，已确认性能核心对应逻辑处理器 0 至 15 的机器可加 `--mask 0xffff`。请根据实际拓扑选择。
- 另一后端可用 `--backend vulkan --rounds 1` 单独复核。Vulkan 的帧等待上限默认为 6 ms。命令行的 `--present-wait` 只修改当前测试后端的选项。
- 默认每轮预热 800 帧，再连续统计 120 秒，共 3 轮。脚本在第 22000 帧启动截图并结束进程。若显卡速度很快，采样窗口不足时应增大 `--frames`，上限为 65535。窗口不足、缺少关键阶段、主循环和布料帧号不一致或 GPU 计时覆盖率低于 99% 时会判为无效。缺失的 GPU 时间不按零计，整帧时间始终保留。
- OpenGL 单独保留六帧计时查询，异步读取较晚返回的时间戳。几何缓冲和呈现深度不变。计分结束后还要留足六帧用于读取查询和抓图。
- `rolling_fps_min` 表示任意完整一秒内最少完成的帧数，`longest_over_budget` 表示连续超过 1/60 秒的最长帧数。两项分别按轮计算，合并报告取各轮最差值。
- 每轮动作包含 600 次输入。前 360 次抓取布帘、分段裁切、一次快速横划并反复拉扯撕裂。每次横划从当前变形网格采集 17 个三维点。后 240 次把披风、裙摆和布帘拉向同一区域，缠绕并松手三次。动作通过物理接口施力，角色动画、风场、碰撞和裁后掉落实时计算。
- `entangle` 和 `untangle` 分别统计缠绕和松手阶段的全部帧。`three_way_contact` 仅收录这两个阶段内实际推进了物理、且三块布均承受层间接触力的帧。没有三方接触的测试判为无效。每个子步按接触对去重，`layer_contacts` 统计最近一个固定步的承力接触总数，`touching_cloths` 统计参与接触的布料数。
- `consecutive_cut_inputs` 要求相邻两次连续笔划输入均切出新边。高刷新率下，相邻的破坏动作中间可能夹着没有物理更新或没有新输入的显示帧，报告会单独注明没有相邻显示帧样本的情况。
- 各轮保留原始 `frames.csv`、运行日志、呈现截图、项目配置与文件哈希。`summary.json` 包括每一轮和合并后的帧时间、布料 CPU/GPU 开销、接触法向残差和最慢的三个样本。时间分位数依次为 P50、P95、P99 和最大值，单位为毫秒。
- 两个脚本都可以用 `--frame-timing` 额外记录渲染提交、呈现和等待耗时。对比性能时请保持开关一致。日志中渲染帧号从 0 起算，CSV 从 1 起算。脚本先对齐帧号，再检查每个新增破口且具有 GPU 计时的帧都实际重建了布料拓扑。
- 发生破坏的帧按求解器真实计数增长划分。`consecutive_cuts` 和 `consecutive_tears` 要求相邻两个显示帧都新增了破口。`consecutive_tear_steps` 另外统计相邻两个物理步都撕裂的情况，忽略中间无物理步的显示帧，遇到复位或合并多个物理步的帧则重新计数。快速横划只统计直接调用的那一帧。多个阶段可以重叠。接触法向残差不能替代完整曲面的几何穿透检查。
- 完整帧间隔包含输入、更新、绘制、呈现和窗口事件。所有超时帧都保留。`--strict` 在任意一帧超过 1/60 秒时返回非零，仍写入完整报告。比较时请避免同步编译或抓帧，并记录驱动、硬件和其他工作负载。
- `stream_growths` 统计已有布料绘制缓冲因容量或计算模式变化而重新分配的次数。不包括首次分配，也不包括直接复用缓冲上传新切口的操作。
- Vulkan 另行记录主窗口连续两次 `vkQueuePresentKHR` 返回的间隔 `swap_interval_ms` 和单次调用耗时 `swap_wait_ms`。单窗口遇到持续阻塞时，上一帧的呈现可以与下一帧的 CPU 准备工作交错，`present_ms` 只代表主循环末尾耗时。脚本逐帧核对呈现编号和退出前最后一次提交。主循环或呈现返回任一间隔超时，严格检查都会失败。`over_budget_frames` 按两者的帧号并集计数，同一次等待可能影响相邻两个帧号。这些数据不能衡量显示器上实际像素刷新的时间。
