# 多人关卡流式加载

进入 `GameHost::StartLevelStreaming` 后，房主和专服按已加入玩家的活动范围加载区块。离线和客户端沿用主相机路径。普通整关卡启动方式保持不变。

## 接入关卡

1. 用 `LevelCooker::CookPackage` 将分区内容烘焙到关卡内容目录的 `cooked/` 下，保留索引和每个 `.wchunk`。调用 `StartLevelStreaming(levelId, contentDir, &error)` 时传入上一级内容目录，也可以让运行时通过 VFS 读取对应文件。
2. 该接口成功后会建立空场景。通过 `host.GetScene()` 装入常驻玩家实体和必要的父节点，或由权威逻辑生成玩家。确保玩家可独立于所驱动的区块存在。只把玩家放进尚未加载的区块会使首个观察点无法产生。
3. 在检查器中为玩家添加网络身份，启用 `Enabled` 和 `SyncTransform`，关闭 `Dormant`。由权威端将 `Owner` 绑定到已加入的玩家编号。调用 `host.StartRuntime()` 后正常驱动 `host.Tick(...)`。专服无需相机或渲染器。

每个席位最多提供一个世界坐标。选择顺序与[动态实体的观察点](network-dynamic.md)一致，优先选择该玩家拥有且 UUID 最小的预置同步实体，缺少时选择 UUID 最小的动态根。流送会排除休眠、禁用、数据层未激活、待销毁和已撤销的实体。位置按权威场景中的当前局部变换及继承链计算，客户端提交的位置不会直接进入流送接口。未加入、离场或仅保留重连名额的玩家均不占用观察点。

## 区块何时进出

`project.we.yaml` 的 `streaming.view_distance` 与 `streaming.unload_distance` 用米表示。任一观察点到区块包围盒的最近距离小于等于内圈半径时，请求加载一次。只要仍有观察点位于外圈内或边界上，区块就会保留。两圈之间的观察点可以保留已加载区块，但不会单独触发加载。多点调度不使用相机视锥。

没有有效观察点时撤销所有需求。离开的区块移除场景实体，已解码的数据可以留在内存中供再次进入时使用。可通过 `GetLevelStreaming()->ActiveChunks()` 和 `ActiveEntityCount()` 查看已激活内容。`LoadedChunks()` 包含内存缓存。活动场景的激活在结构命令提交时生效。切换到其他场景会释放原流送实例和对应的差量状态。

自定义宿主可以调用 `LevelStreamingRuntime::UpdateObservers(frameTime, positions, count)`，或只用 `SpatialGridDriver::EvaluateObservers` 取得变化列表。每帧提交一次完整集合，上限为 `SpatialGridDriver::MaxObservers`（32）。指针只在调用期间使用。`nullptr, 0` 表示空集合。超限或非零数量配空指针会返回 `false`，保留原需求。单点调用仍可用 `Update` 和 `EvaluateStreaming`。

## 回归验证

`World.LevelStreaming` 从示例项目的 `LargeWorldShowcase.wlevel` 读取原点平台和约 800 米外的信标，在临时目录烘焙两个区块。测试使用 `NetworkCoop.wlevel` 的两名玩家和默认的 256 米内圈、320 米外圈。Windows 用例启动无窗口专服和两个本机客户端，检查玩家加入、父节点移动、重叠区域、休眠与唤醒、离场、暂停时撤销待激活区块和场景切换。单独的运行时用例还检查单帧预算、内外圈滞回、无效输入和空集合。
