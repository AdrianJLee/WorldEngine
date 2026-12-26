# WorldEngine 局部形变实验

在普通网格或蒙皮模型上划出一个盒形区域，即可观察固定面、自由面和模型表面在受压、卸载、移动和急停时的变化。实验使用原有模型和材质，每个实例单独变形。未挂组件或未勾选启用的实体不分配局部求解域。

## 运行演示

已生成工程时，运行工程根目录下的 `CharacterPhysicsLab-Play.cmd`。进入 LocalLab 后，青色圆点标记当前测量的模型顶点。自动演示每 3.5 秒完成一轮加压和卸载。面板显示的是该点沿模型 Z 轴的压陷量、整个代理体积与初始体积之比，以及最近 120 个固定步的压陷曲线。

- 按住 P 施压，松开观察回弹。也可用面板按钮持续施压或卸载。
- 按 M 或点「切换左右」把同一个选区镜像到另一侧。此操作同时解除持续施压。
- 拖动载荷滑条试验 100–4500 Pa。点「关闭模拟」查看原始网格。再次开启时从静止状态出发。
- 交互面板由 LocalLab 关卡脚本控制。手工调参请在编辑态操作，以免关卡脚本按实验步骤改写参数。

## 给自己的模型添加局部形变

1. 打开编辑器，选择具备空间变换和普通或蒙皮网格渲染器的实体。在层级右键菜单选择「局部形变」，或在属性面板「添加组件」中搜索 Deformable。
2. 设置模型绑定姿势下的中心和半尺寸。人台可用「左胸预设」。其他模型先对照实际网格定位。单位为米，实体缩放由引擎应用。线框标出影响范围，交叉线表示固定面，箭头指向受压方向。
3. 勾选「启用」。建议先把重力比例设为 0，试压从 0 增至 1500 Pa，再将试压归零。若无变化，检查自由面朝向、盒内是否有原模型顶点、模型尺度以及网格细分。
4. 提高体积模量会增强抗压能力，提高剪切模量会增强保持形状的能力。阻尼影响衰减速度。边缘比例控制与原表面的过渡。密度、尺寸、固定面或材料变化会重建试样，连续试压请改变载荷。
5. 保存关卡后重开，参数随实体保存。瞬时位移和速度不写回源模型或关卡。脚本可调用 `Physics.LocalVolumeStats(entity, point)`，先检查 `Ready`。可选的 `point` 位于绑定空间，返回的 `Offset` 也在绑定空间。非均匀缩放时，世界位移应按模型矩阵的线性部分换算。

本阶段每个实体只有一个局部盒。27 个节点、48 个四面体和 9 个固定锚点构成试样。自由面的均匀试压用于标定，不能代表手指、衣物或其他角色的真实接触。根变换可引发惯性，原蒙皮继续工作。骨骼独立惯性、自动组织划分、柔性接触、分层服装反压和结构破坏尚未在此流程中验收。

## 对照场景

| 关卡 | 检查内容 |
| --- | --- |
| LocalLab | 可操作人台与即时测量，默认启动场景 |
| VolumeControl | 同一蒙皮资产的两个静止实例，仅一个实例执行加压、回弹、停用与重启 |
| MotionControl | 两个人台均保留动画图，根节点同时移动和急停，无直接试压 |
| CushionControl | 两个非均匀缩放的无骨架椭圆软垫，在同一织物材质下比较压陷与恢复 |
| GarmentPair | 两个人台和四件动态衣物，用于核对既有布料链路 |
| CrowdControl | 额外加入 50 个动画人台，用于测量人群基线 |

GarmentPair 和 CrowdControl 不具备完整身体双向耦合或自主平衡，不能计作正式角色性能成绩。角色正式判分见 [SCORING.md](SCORING.md)。

## 在新目录复现

从引擎仓库根目录执行，使用已构建 Runtime、Editor 的同配置构建目录和 Python 3.10 以上版本。示例使用 Visual Studio 生成器。先生成工程和 Game 模块，再采集。生成器会拒绝覆盖已有目录。

```powershell
$bench = 'tests/benchmarks/character-physics'
$engine = (Resolve-Path 'build/x64-Debug').Path
$lab = 'E:/WorldEngineProjects/CharacterPhysicsLab'
python -B "$bench/project.py" $lab --build $engine --scene LocalLab
cmake -S $lab -B "$lab/build/x64-Debug" -A x64 "-DWE_ROOT=$PWD" "-DWE_ENGINE_BUILD_DIR=$engine"
cmake --build "$lab/build/x64-Debug" --config Debug --target Game
python -B "$bench/project.py" $lab --check
python -B -m unittest discover -s $bench -p test_score.py
```

每次运行指定未使用过的输出目录。脚本只改临时工程副本。对照图去掉施压脚本并保留同一个组件。图像检查要求同一构建、尺寸、帧数和资产清单，并比较两个不同实例对应区域的像素变化。若用 Release，传入对应的引擎构建目录和 `--config Release`，并先将独立工程 Game 构建到 `build/x64-Release`。配置该工程时显式传入 `-DCMAKE_BUILD_TYPE=Release`，否则快速构建模式会查找 Debug 引擎库。

```powershell
$run = 'build/local-lab-samples'
foreach ($api in 'opengl','vulkan') {
    foreach ($scene in 'VolumeControl','CushionControl','MotionControl','LocalLab') {
        $dir = "$run/$api-$scene"
        $params = @($lab,'--build',$engine,'--backend',$api,'--scene',$scene)
        python -B "$bench/capture.py" @params --out "$dir-load"
        if ($scene -in @('VolumeControl','CushionControl')) {
            python -B "$bench/capture.py" @params --unloaded --out "$dir-rest"
            python -B "$bench/check_surface.py" "$dir-load" "$dir-rest"
        }
    }
}
```

采集按显示帧计时，脚本按固定物理步验收。高刷新率设备可能先到达截图帧。若日志缺少试验结束标志，应增大 `--frames` 并重新采集加载和参考两组。LocalLab 自动采集会注入 P、M、P 检查左右两侧，直接启动时由操作者控制。
