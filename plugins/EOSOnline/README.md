# Epic Online Services

`we.online.eos` 为 Windows x64 的可选引擎插件，默认关闭。通过 `platform:eos` 使用 Epic Account Portal、Connect、好友校验和邀请制大厅。私密房间和游戏协商仍由 [WorldOnline](../../Services/Online/README.md) 处理。

使用已获授权的 [EOS PC SDK](https://dev.epicgames.com/docs/epic-online-services/platforms/windows)。将 `WE_EOS_SDK` 指向含 `Include/eos_sdk.h`、`Lib/EOSSDK-Win64-Shipping.lib` 和 `Bin/EOSSDK-Win64-Shipping.dll` 的 SDK 目录。仓库不提供 SDK、账号或凭据。缺文件时显式启用会使配置失败。

```powershell
cmake -S . -B build/x64-Debug -DWE_NETWORK_EOS=ON "-DWE_EOS_SDK:PATH=$env:WE_EOS_SDK"
cmake --build build/x64-Debug --config Debug --target Runtime WePlugin_EOSOnline
```

项目将 `we.online.eos` 加入 `plugins.enabled`。插件构建后把运行库复制到 Runtime 和 Editor 的 `bin/online/eos/`，首次 `Guest` 才加载。专服和离线项目无需加载 SDK。仅按授权分发客户端运行库。

[接入文档与真机短测](../../docs/dev/network-eos.md)列出应用权限、客户端环境变量、Luau 登录轮询、私密房邀请入局和重入流程。客户端禁止配置可信服务器策略、专服密钥或发行后台凭据。
