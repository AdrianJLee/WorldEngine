# 实时布料压力测试

下列命令从 Windows 仓库根目录执行，需要 Python 3.9 或更高版本。容量、同画质和事件报告脚本只使用标准库，画面实录的额外依赖见下文。先构建相同配置的宿主和 Game，再将命令中的构建目录改成实际路径。

## 精度与预算

项目物理设置中的布料模式对关卡和独立运行生效。工作台可以在单个页面中覆盖项目设置。切换角色保留页面选择，回放显示录制时的读数。旧项目默认采用自适应模式。

| 模式 | 运行规则 |
| --- | --- |
| `adaptive` | 默认以每帧 6 ms 为场景布料 CPU 目标，结合交互优先级和实际负载调节精度。 |
| `full` | 按资产设定执行，关闭距离降级、预算降级、自动网格简化和布屑回收。允许已经静止且有支撑的碎片休眠。 |
| `budget` | 使用项目自定义的 0.5～16 ms 目标。抓取、碰撞和稳定性最低要求可能使实际用时超过预算。 |

`Physics.ClothStats(entity)` 返回 `QualityMode`、保存的 `BudgetMs`、当前 `TargetMs`（最高精度为 0）、实际的 `EffectiveSubsteps`、`EffectiveIterations`、`RenderDetail`、`PerformancePressure` 和 `CutMs`。`QualityReasons` 按位记录距离 1、负载 2、交互 4、稳定性下限 8、休眠 16、硬件限制 32。未取得 GPU 样本时 `GpuMs` 为 -1。

```powershell
python -B tests/benchmarks/cloth/verify_controls.py --build build/x64-Release --quality --backend opengl
python -B tests/benchmarks/cloth/pile.py --build build/x64-Release --quality full --cuts 1000
python -B tests/benchmarks/cloth/pile.py --build build/x64-Release --quality budget --budget-ms 5.5 --cuts 1000 --step-timing
```

## 同时活动容量

```powershell
python -B tests/benchmarks/cloth/capacity.py --build build/x64-Release --backend opengl --scene both --max-count 16 --ticks 180 --warmup 120 --require-quality
python -B tests/benchmarks/cloth/capacity.py --build build/x64-Release --backend vulkan --scene dense --counts 4 5 6 --ticks 180 --require-quality
python -B tests/benchmarks/cloth/capacity.py --build build/x64-Release --backend opengl --scene groups --counts 1 2 3 4 --ticks 180 --require-quality
```

分散和密集场景分别计数。各阶使用独立的模板副本，记录实际运动、有效切割、活动规模及跨布面接触。测试旧程序时去掉 `--require-quality`，并保持相机、输入、分辨率和采样时长一致。若最高一档仍通过，只能给出容量下限。只有在同一场景中找到稳定通过和相邻失败的边界后，才可计算实测倍率。

跨版本对照使用 `--ticks 180` 或 180 的正整数倍。每轮按 60 Hz 推进 180 步，整场共享 60 次出刀和三轮拉扯。前景交互优先级为 4。按帧采样的旧模式 `--frames` 只用于复查历史记录。两种模式的负载不同。对照时核对每档实际推进步数、各件的有效切段、撕裂长度、抓点位移和接触持续时间，并用相反顺序复测临界档。

汇总中的 `highest_adaptive_pass`、`highest_foreground_quality_pass`、`highest_same_quality_pass` 分别记录自适应、前景维持请求精度、全部布料维持请求精度的最高通过档。`--require-quality` 要求实际精度遥测完整。旧版缺少这类遥测时，精度相关结论保留为空，不能据此推算前景同画质容量倍率。

`spread` 和 `dense` 按窗帘件数计量，`both` 依次运行这两种场景。`groups` 按角色组计量，每组有一名独立动画角色及其披风、裙摆和一幅场景窗帘。首组保留模板相机和近景距离，其余组位于视锥两侧的后排。比较时分别查看 `verified_groups`、`verified_cloths` 和各档 `cloths.csv` 的投影宽度、距离、骨架锚点位移与抓取位移。每件都必须实际活动、被拉动并出现有效切割。后排物件在屏幕上更小，组数不能直接换算为同等近景精度的容量。

三种场景统一按每帧主循环与可用交换返回间隔取较大值，再求 P99。各档 `p99_ms` 分列 `host`、`swap` 和 `combined`，缺少独立交换计时时 `swap` 为空。容量判定要求 `combined` 不超过 16.67 ms，同时满足帧率、物理进度、活动量和破坏验证。两种间隔的慢帧可能落在不同帧号，`separate_p99_pass` 仅供诊断。采样和脚本交互的时间保留在主循环内。

以下命令读取已完成的容量目录，重新校验原始时间窗、帧哈希、动作和超时列表，向标准输出打印 JSON。也可传含 `Evidence` 行的运行日志。复算不会启动宿主、覆盖文件或补测未运行的档位。

```powershell
$capacity = Get-ChildItem build/x64-Release/benchmarks -Directory -Filter 'capacity-opengl-*' | Where-Object { Test-Path (Join-Path $_.FullName 'summary.json') } | Sort-Object Name -Descending | Select-Object -First 1
python -B tests/benchmarks/cloth/capacity.py --rescore $capacity.FullName
```

用 `original_status`、`original_issues` 对照新判定和失败原因。`late_host_frames` 对应原档位的 `over-budget.csv`。若 `misses_below_highest_pass` 非空，较低档位也曾失败，应复测相关档位再判断稳定容量。

## 同画质配对测量

两边都使用 Release Runtime、2560×1440 的原相机和同一组模板文件。脚本同时关闭项目级自适应和实例级自动降级、碎片休眠、简化与回收。旧版通过实例字段锁定，新版另核对实际细分、子步和迭代次数。默认 `--action both` 分开测切割和撕裂。接触高峰用独立的 `contact` 场景。

```powershell
python -B tests/benchmarks/cloth/quality_compare.py --before build/cloth-pacing/baseline --after build/x64-Release --backend opengl --action both --rounds 2
python -B tests/benchmarks/cloth/quality_compare.py --before build/cloth-pacing/baseline --after build/x64-Release --backend vulkan --action contact --ticks 120 --rounds 2
```

- 动作按 60 Hz 物理步编号。`contact` 每轮 120 步，可按整数轮延长。前 32 步把三件布的下摆拉到同一区域，第 33 至 52 步旋动并保持接触，第 53 步松手。第 61 至 90 步另做三次窗帘撕扯，最后 30 步观察恢复。
- 接触高峰只取旋动窗口内实际推进一个物理步、至少两件承力且层间接触数超过本次预热末段单步 P95 的帧。两侧必须在同一步具有相同承力件数和有效 GPU 读数。每轮至少匹配 10 步，其中至少连续 3 步。合并多步的帧仍计入整轮耗时。
- 两个 `Evidence` 目录各有 `summary.json`，每个动作另存 `timeline.csv` 和 `over-budget.csv`。新版目录的 `comparison.json` 列出两侧实测负载、帧间隔、匹配步号和均值。整轮耗时比见 `speedup_before_over_after`，共同高峰样本的均值比见 `paired_peak_speedup_before_over_after`。两者均按旧版除以新版计算，低于 1 表示新版耗时增加。物理推进、抓取、真实撕边、接触或其他负载未通过一致性检查时，脚本返回非零，倍率留空，原因见 `issues`。使用 `quality_compare.py --compare` 并依次传入旧版和新版的两个证据目录，可离线复算。
- `paired_damage_cpu` 对切割按真实新增切段，对撕裂和接触动作按真实新增撕边配对。两版必须在相同编号的单个物理步都发生破坏。`ticks` 给出配对步号，`paired_means.cpu_ms` 是这些事件帧中布料 CPU 总耗时的均值，`paired_means.fixed_ms` 是其中固定步耗时的均值。两项有重叠，不能相加。该子集的 `speedup_before_over_after` 仍按旧版均值除以新版均值，整轮不可比、无共同事件或配对破坏量差异超限时留空。
- 两版的 `all_event_cpu_mean_ms` 保留各自所有真实破坏帧，包括无法拆开的多步帧。`non_single_step_frames` 和 `unmatched_single_ticks` 分别列出无法归到单一步的宿主帧号和仅一边发生破坏的单步编号。CPU 统计保留 GPU 读数缺失的事件帧。比较整轮时另看 `cloth_cpu_ms_per_frame` 和 `fixed_ms_per_step`，两者的分母分别为全部计分帧数和实际推进物理步数。
- `cloth_cpu_ms_per_step` 将整窗布料 CPU 时间（含显示发布）除以实际推进步数。`equal_damage_cpu` 进一步要求配对步内切段数和撕边数分别相同。有效配对至少需要 10 个共同事件步，且对每一侧都覆盖至少一半事件帧和一半破坏量。未达到时保留原因和原始数据。
- 默认退出码只表示负载能否比较。`after_frames.realtime_pass` 另外核对物理进度、60 FPS 和整帧合并 P99。`events` 分列有效切割、真实撕裂与层间接触，用 `n` 判断样本数量。加 `--strict` 时，任一轮新版整帧不达标或有效切割、真实撕裂事件 P99 超过 16.67 ms 都会返回非零。可对现有证据运行 `--compare` 和 `--strict`。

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
- `inputs.csv` 保留每个计分帧，`over-budget.csv` 另列所有超时帧。每帧取主循环与可用的呈现间隔中较大值，再求 P99，目标为 16.67 ms。另列有效刀、空划、真实撕裂和撕裂后续物理步。
- `tear` 覆盖整个抓取撕扯阶段。`torn_edges` 只统计当帧真正新增撕裂断边的样本，包括松手后继续扩展的裂纹。`summary.json` 的 `realtime.checks` 分别对全部帧、有效切割帧和新增断边帧计算合并 P99。`--strict` 要求三组都有样本且各自不超过 16.67 ms，任何一组缺失或超标都会返回非零。
- `timing_version=2` 的 `fixed_ms` 及场景阶段耗时累计本帧实际执行的固定步，`cut_ms` 也覆盖没有执行固定步的帧。单件布料的 `SolveMs` 和 `CollisionMs` 共享同一批次的时间，不能跨布料求和。`--step-timing` 在 `host.log` 增加每批预测、碰撞、投影、偏转复查及收尾的详细计时，仅在定位问题时启用。
- 编辑器使用临时默认布局，隐藏窗口预留停靠面板的尺寸。脚本会检查播放视口实际对应 2560×1440 的场景渲染目标。更改默认布局后，如果尺寸检查失败，请按 `[pile-window]` 实测值更新窗口尺寸。
- 指定 `--seconds 600` 会交替执行 40 轮切割、拉扯、静置及重新抓取。检查每轮输入数、实际位移、休眠占比、活动顶点和 `memory.csv` 的驻留与私有内存。比较历史开销时应匹配活跃负载及交互阶段，并避开编译或其他压测。
- `verify_controls.py` 用临时项目和编辑器内部控制通道验证控件读写、撤销、重做及切口保持。不会使用桌面鼠标。

### 复现密集碎片上的拖拽

下面两条命令只计时物理求解。第一条只加载窗帘和场景，第二条同时加载披风和裙摆。它们都从模板关卡读取地面高度和布面尺寸，执行 1,000 次刀路输入，随后对落稳的布片做 41 轮抓取、拖动和松手尝试。第二条把其中各 100 次刀路分配给披风和裙摆，按布料分别核对实际切段。

```powershell
& .\build\x64-Release\tests\Release\WorldClothSceneTests.exe --pile-physics
& .\build\x64-Release\tests\Release\WorldClothSceneTests.exe --pile-wardrobe
```

该测试使用自定义预算下限触发高负载路径，统计已唤醒且移动超过原始网格间距的次数、接触数峰值、拖动点最低高度、松手后活动碎片数和求解耗时。端到端帧率仍以默认项目预算下的 `pile.py` 计时为准。

## 持续破坏事件报告

`impact_report.py` 离线读取一份或多份 `pile.py` 证据目录，也能读取包含 `Evidence` 路径的运行日志。以下示例自动选择本仓库 Release 构建中最新一份完成的 Runtime OpenGL 记录。换成实际目录即可复核其他宿主和后端。

```powershell
$run = Get-ChildItem build/x64-Release/benchmarks -Directory -Filter 'pile-Runtime-opengl-*' | Where-Object { Test-Path (Join-Path $_.FullName 'summary.json') } | Sort-Object Name -Descending | Select-Object -First 1
python -B tests/benchmarks/cloth/impact_report.py --stdout $run.FullName
python -B tests/benchmarks/cloth/impact_report.py --out build/cloth-impact $run.FullName
```

`--stdout` 只打印 JSON。`--out` 需要尚未创建、位于仓库内且在输入目录以外的路径。把更多证据路径依次追加在命令末尾可生成跨轮对照。各轮分别计分，`report.json` 列出有效刀、空划、撕边和后续实际接触帧的 P99、峰值、连续超时，以及全程超时帧号、物理时钟差、首尾相近负载的配对数。逐帧 `frames.csv` 中的 `host_frame` 对应原始宿主帧，`script_frame` 对应脚本帧，`*_line` 从 `stdout.log` 首行开始计数。Editor 进入播放后脚本帧号重新开始。

带时间戳的新记录按实体、拓扑版本和累计切段数追踪施切、CPU 发布与对应网格写入完成。GPU Surface 只证明同帧场景绘制。Vulkan 可记录主交换返回，OpenGL 用主窗口更新结束给出交换返回的时间上界。首次可见的断口像素和显示器刷新时间无法从这些记录推出。旧记录缺少的时间保持空值。

长测请保留完整的 `stdout.log`、`memory.csv`、原始帧与输入表、摘要和暂存项目。`host.log` 会轮转。以下字段均为离线诊断，不改变原有跑分判定。

- `timed.cycles` 按脚本的实际循环边界列出各阶段帧数、有效刀、全部新增撕边、撕扯阶段新增撕边、承力抓取帧、松手时长和物理时钟差。`--seconds 600` 对应 40 轮，`--cuts` 是全程尝试总数。比较不同测量时还应核对每轮尝试数。动作阶段称为撕扯时，布面也可能没有新增断边。
- `clock` 用上一帧起点到本帧起点的时间对齐固定步，分别记录全程末差、最大绝对偏差所在帧和累计偏差超过一个物理步的帧数。单看末差可能遗漏中途欠时。脚本经过时间与完整计分墙钟的差另见 `timed.script_minus_wall_ms`。
- `history` 按本帧之前的有效刀数比较历史负载。只取实际推进一个物理步的帧，要求动作、对象、命中状态、当帧撕边数、承力件数和已知精度字段一致。活动点、约束、层间接触和当帧切段数分别按 1.10 倍宽度分桶，零单列。每桶从两端向内做不重复配对，要求后帧经历过更多有效刀。`also_matching_active_fragments` 额外匹配活动碎片数，独立重配。两种配对可通过 CSV 的 `history_pair_host_frame` 和 `fragment_pair_host_frame` 复核。
- `by_phase` 和 `by_extra_effective` 分别按动作、历史有效刀数差分层。`ms_per_100_effective` 是各对耗时差对刀数差的过原点拟合斜率，按每百次有效刀换算。检查配对数、历史差跨度和渲染点数，勿将样本不足或渲染负载不同的结果当作历史切割导致的性能退化。
- `timed.memory` 分别给出私有提交量和工作集的全程、后半程、静置阶段与逐分钟走势。容量单位为字节，`mib_per_min` 按进程启动后采样时间拟合。采样关联的是当时能读到的最后一个日志帧，只能近似定位阶段。先查看采样个数、最大间隔、首尾覆盖和 `matches_original`，短时上升或工作集回落均不足以断言泄漏或稳定。

## 录制切割与撕裂对照

需要 Python 的 Pillow、支持 libx264 的 FFmpeg、ffprobe 和 Windows 微软雅黑字体。将 `ffmpeg` 与 `ffprobe` 加入 PATH。

```powershell
python -B tests/benchmarks/cloth/record_showcase.py --before build/cloth-pacing/baseline --after build/x64-Release --backend opengl
```

工具通过两个版本各自启动的隐藏 Runtime 采集实际画面，按 60 Hz 物理步对齐，于 30 FPS 并排展示切割和撕扯。新版构建的 `benchmarks/record-*-after/` 内生成 `ClothShowcase.mp4` 和 `recording.json`，原始选帧映射见各动作目录的 `capture.json`。使用 `--keep-frames` 可保留约 10 GB 原始 PPM。抓帧、读回和编码会影响耗时，性能判断请使用独立的计时记录。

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
