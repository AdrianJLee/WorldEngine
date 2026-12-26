# Steam Online

`we.online.steam` 是可选的 Windows x64 引擎插件。项目通过 `platform:steam` 使用已登录的 Steam 身份、好友邀请和私有大厅。玩法仍可用 WorldOnline 的私密房间和连接协商。离线项目无需安装 SDK。

在已配置的引擎构建目录中显式启用插件。将 `WE_STEAMWORKS_SDK` 指向你获准使用的 SDK 根目录，其中应包含 `public/steam/steam_api.h` 和 `redistributable_bin/win64/steam_api64.{lib,dll}`。

```powershell
cmake -S . -B build/x64-Debug -DWE_NETWORK_STEAM=ON "-DWE_STEAMWORKS_SDK:PATH=$env:WE_STEAMWORKS_SDK"
cmake --build build/x64-Debug --config Debug --target Runtime WePlugin_SteamOnline
```

在项目清单中将 `we.online.steam` 加到 `plugins.enabled`。开发构建在 Runtime 和 Editor 旁的 `bin/online/steam/` 放置 SDK 运行库。发布时仅按授权分发所需的运行库，禁止随包带上 SDK、开发用的 `steam_appid.txt` 或后台密钥。

参阅[接入步骤、Luau 与 C++ 示例、双账号短测](../../docs/dev/network-steam.md)和 Valve 的 [Steamworks API 概览](https://partner.steamgames.com/doc/sdk/api)。本仓库不包含 Steamworks SDK 或测试账号。
