# 角色物理整帧判分

在仓库根目录用 Python 3 标准库执行。工具只读采集目录，每次向标准输出写一个 JSON 对象。调用者保存原始记录和结果。

```powershell
$score = 'tests/benchmarks/character-physics/score.py'
python -B $score baseline $runDir --backend vulkan
python -B $score baseline $runDir --backend opengl --first-frame $first --last-frame $last
python -B $score formal @runDirs
python -B tests/benchmarks/character-physics/test_score.py
```

- 采集器将 `WLD_FRAME_TIMING_CSV` 指向该轮的 `frames.csv`，将宿主完整 stdout 重定向到同目录 `stdout.log`。Vulkan 还要设置 `WLD_VK_PRESENT_TIMING=1`。等进程成功退出、最后的呈现排空后再计分。保留退出码 `exit.txt`。滚动的 `host.log` 可能丢失开头。
- `baseline` 可以直接读 `cloth/run.py` 或 `cloth/pile.py` 的这对原始文件。可用 `--backend` 指定请求后端，区间是从 1 起算、两端都包含的宿主帧号，默认全段含启动。先校验整份记录再取区间。**基线成功只表示拿到了帧时间**，退出码为 0，`formal_passed` 始终为 false。
- `formal` 接收多个独立采集目录，每轮另有 `evidence.json`。OpenGL 和 Vulkan 各跑 1920×1080、2560×1440，每种配置分别传入正常战斗、首次按需换装、已预载换装、极端破坏四轮。只传部分目录也能看诊断，缺组不能通过。自动验收同时检查退出码为 0、`mode == "formal"` 和 `formal_passed == true`。

| 退出码 | 含义 |
| --- | --- |
| 0 | 基线解析成功，或整套正式组通过。见 `mode`。 |
| 1 | 正式组缺失、输入无效或超限。检查 `missing` 中的后端、尺寸、场景三元组，以及 `runs` 中每轮的 `error`、`passed` 和各项指标。 |
| 2 | 命令行或基线数据错误。检查 `error`。 |

同目录 Python 驱动也可调用 `score.baseline(out, backend=args.backend)` 或 `score.formal(run_dirs)`。前者在无效输入时抛出异常。命令行负责把异常转换为 JSON。工具自测仅检查解析、数据约束和判分算术。

## 时间来源与分组

- `Application::SaveFrameTimings` 输出主循环开始到下一次开始的完整间隔。要求 CSV 从帧 1 连续递增，`start_ms` 连续，`begin_ms + update_ms + ui_ms + present_ms + window_ms` 与 `interval_ms` 相符。以实际 `RHI backend initialized` 为准。请求后端不一致、回退、缺帧和日志异常会使输入无效。
- Vulkan 的 `[present-timing] frame=k` 属于 CSV 帧 `k+1`。首帧没有前次呈现，之后每帧必须恰有一个间隔。延迟呈现仍按原图像的帧号匹配。OpenGL 沿用主循环间隔，窗口泵的返回戳包含事件处理，不能当成独立呈现计时。
- `all.fps` 是完整帧数除以主循环总时长（秒）。每帧取主循环和可用相邻呈现返回间隔的较大值，排序后取第 `ceil(0.99 × n)` 项作为 `p99_ms`。单列 `host_p99_ms`、`swap_p99_ms`、`max_ms`、超出 16.67 ms 的次数及最长连续帧数。这里测的是整帧节奏，不能推算显示器点亮时间。
- 正常战斗和两种换装独立要求平均 ≥60 FPS、全程 P99 ≤16.67 ms、最慢帧 ≤33.33 ms。`groups` 中的 `effective_cut` 取正常攻击真正提交新切口的帧，`new_tear` 取新增断边的帧（包括松手后），`four_reacting` 取同一步至少四名不同近处 NPC 有受撞反应的帧。三组各须有样本且各自 P99 ≤16.67 ms。允许交叉归组，同帧在同组只计一次。空划仅消耗全程时间。

## 正式采集契约 v1

每轮从独立 Release Runtime 进程采集并保留完整 `frames.csv`、`stdout.log`、`exit.txt`（须为 0）。`evidence.json` 是采集器根据该轮实际遥测生成的 UTF-8 JSON 对象。下列各表给出字段及来源，不提供可冒充实测的示例结果。现有服装基线缺少正式遥测，不能通过文件改名或补默认值升级。若存在 `settings.json`，还核对其中的后端、尺寸、构建配置及 `control` 标志。

所有标识使用跨轮稳定的非空字符串。计数、帧号、步号、版本号和 `*_us` 均为整数。时间戳与 CSV 的 `window_return_us` 共用宿主单调时钟（微秒），不使用墙上时间、模拟时间或日志行时间。事件落在前一次窗口返回后至本次返回的区间内，含右端点。各帧的窗口戳与主循环时间轴必须能用同一个时钟偏移对齐。所有测量值须有限。

| 顶层字段 | 采集要求 |
| --- | --- |
| `version`、`mode`、`config` | 分别为整数 1、字符串 `formal`、`Release`。stdout 须记录 Runtime、实际设备、RHI 后端和 GameApp 固定步频率。 |
| `backend`、`size`、`scenario` | 请求的 `opengl` 或 `vulkan`，原生 `1920x1080` 或 `2560x1440`，以及 `normal`、`cold`、`preloaded`、`extreme` 之一。每种组合恰好一份。多轮复测各自组成完整矩阵。 |
| `render_scale`、`samples`、`shadow_size` | 实际渲染比例 1、采样数 1、启用的方形阴影贴图边长 2048。保留测量时的配置。 |
| `frames_sha256`、`stdout_sha256` | 上述 CSV 和 stdout 原始字节的 SHA-256 小写十六进制摘要。关流后计算，跨轮禁止重复使用同一份帧记录。 |
| `workload_id`、`input_id` | 由采集器在重放前冻结。前者标识相同引擎、设备、场景、资产、镜头和物理配置，后者标识定时输入、刀路、目标层、几何规模与预期分离结果。全矩阵共享负载。同一场景共享输入，冷与预载也共享输入及换装目标。 |
| `first_frame`、`last_frame`、`previous_step` | 包含两端的完整计分区间，开始帧 ≥2，保留其前一帧作时间锚。记录开始前最后完成的物理步。预先固定采集范围，连续覆盖输入、等待、切换、回收和恢复。 |
| `dropped_inputs`、`dropped_steps`、`hidden_fragments` | 实际丢弃的输入、物理步和被隐藏以减负的碎片数，均须为 0。 |
| `cores`、`frames`、`attacks` | 两个核心角色 ID、逐宿主帧记录、逐次攻击记录，均为数组。下文列出嵌套字段。 |

### 固定步负载

| 记录 | 每项字段 |
| --- | --- |
| `frames[]` | `frame` 为 CSV 宿主帧号。`render_size` 逐帧取实际场景内部目标尺寸，与 `size` 同格式，不能从窗口大小或请求值推定。若 stdout 有 `[capture] runtime renderer=… target=…` 也会核对。`active_npcs` 为 50 名实际活动 NPC 的 ID 数组，排除核心角色。`near` 是其中可近身交互的 8 名 ID。 |
| 同一帧 | `due_step` 为按未截断的实时时钟至该帧应推进到的步号，须单调且与主循环经过的时间相符（允许一固定步的相位差）。`pending` 为帧末所有未完成输入、求解、切口、碰撞和资源请求数。`steps` 按实际执行顺序列出该帧所有固定步，零步时传空数组。末帧必须无积压且物理跟上。 |
| `steps[]` | `step` 自 `previous_step + 1` 起连续递增。`new_tears` 是本步新增的撕裂断边数，不能传累计值或撕扯动作次数。`cores` 和 `reactions` 是本步实际参与的记录数组。 |
| `steps[].cores[]` | 每步两名 `id` 各一项。`layers` 是正在求解的贴身衣与外衣 ID 数组。`high` 是实际高精度区域数组，至少包括 `chest`、`abdomen`、`hips`、`thighs`。`interlayer_ns` 与 `body_ns` 为层间、衣物对身体的冲量大小（N·s），每人两项在观察期都要有正值。 |
| `steps[].reactions[]` | 每名处于反应期的近处 `npc` 每步至多一项。`other` 为撞击对方角色 ID，`impact_step` 为本次反应的起因步，`impulse_ns` 为该次实际正冲量。记录当前步 `full_body` 实际全身求解布尔值、`pose_delta` 非负姿态变化量和 `support_changed` 支撑变化布尔值。须执行全身求解且有姿态或支撑变化。允许四人先后受撞，反应须在同一步重叠。 |

### 攻击与极端破坏

- `attacks[]` 按输入时间排序，包含所有尝试。每笔有唯一挥刀 `id`、核心角色 `actor`、目标 `target`、进入引擎的 `input_us`、计划切开的 `layers` 数组和实际 `hits` 数组。空划的 `hits` 为空。一次跨层攻击只建一笔，两个角色同帧攻击分别建两笔。
- `hits[]` 按本刀实际新增切口的目标层汇总。每层记录 `layer`、正整数 `new_segments`、原拓扑版本 `before`、新版本 `revision`、生效的 `collision_revision`，以及按时间顺序的 `cut_us`、`collision_us`、`visible_us`。拒绝重复版本、碰撞未同步和只完成部分目标层。每笔按最后一层碰撞生效时刻计完成。
- `extreme` 另传顶层 `burst_start_us`（预定首刀时间）。从该时刻起的半开区间 `[t, t + 1,000,000 µs)` 内合计至少 10 笔不同挥刀完成。窗口固定，恢复期不能补刀。两名角色的分配不限。
- 从第一笔实际输入所在帧到恢复并确认稳定，逐帧最大值须 ≤33.33 ms。最后输入（包括空划）进入引擎后，所有切口与碰撞已提交、积压清零且物理追平的首个持续稳定窗口须在 250 ms 内开始。按窗口返回边界查找，随后至少一整秒保持无积压、平均 ≥60 FPS、P99 ≤16.67 ms、最大值 ≤33.33 ms。稳定观察期不计入恢复时间。观察不足判失败。

### 双人集中换装

仅 `cold` 和 `preloaded` 传顶层 `swaps`，两名核心角色各一项。

| 字段 | 采集要求 |
| --- | --- |
| `actor`、`old_layers`、`new_layers` | 角色 ID、完整旧装和新装的双层 ID 数组。逐步对照实际穿戴，两套须完全切换。切换前后均须有真实层间和身体受力。 |
| `exclusive`、`prepared` | 目标专属资源清单与请求前已准备清单，均为 ID 数组。排除共享依赖，包含实际网格、纹理、绑定和碰撞资源。冷加载时已准备清单为空，预载时须完整。 |
| `request_step`、`effect_step`、`collision_step` | 两人必须在同一物理步提出请求。各人装备效果和碰撞在同一步接管，允许两人先后完成。 |
| `request_us`、`ready_us`、`effect_us`、`visible_us`、`retired_us` | 分别记录请求进入、清单资源齐备、切换生效、首次显示、旧装回收的真实时间。预载须在请求前准备完毕。返回 `swap.actors` 各自等待与显示、回收耗时和 `swap.slower_ms`。等待上限需用真实装备另行标定，本工具不预设上限。 |

采集器须保留原始遥测、回放输入和资产清单供复核。判分器检查记录的一致性及整帧门槛，无法独立证明采集器输出的物理量来自真实求解。确认实际接线、资源峰值、画面和物理效果仍需独立的宿主验证。
