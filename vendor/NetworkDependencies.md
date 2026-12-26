# WorldEngine 网络依赖

Windows 版 WorldRuntime 和[独立网络工程](../Services/README.md)使用下列本地源码构建传输层。游戏模块通过 WorldRuntime 使用网络接口。离线模式不要求启动大厅、中继或平台 SDK。仓库根及各上游的 `.gitmodules` 记录 URL，gitlink 固定提交。下表中的许可标识来自各检出目录里的文件。

| 相对 third_party 的路径 | 上游及版本 | 固定提交 | 许可文件 |
| --- | --- | --- | --- |
| libdatachannel | [paullouisageneau/libdatachannel](https://github.com/paullouisageneau/libdatachannel) v0.25.0 | `af4d275e6a61ba3da7ed83dec8d2edb63f51a2bc` | LICENSE · MPL-2.0 |
| libdatachannel/deps/libjuice | [paullouisageneau/libjuice](https://github.com/paullouisageneau/libjuice) 1.7.6 | `9924b454794e00237192c799b7d07d9c7b00af2e` | LICENSE · MPL-2.0 |
| libdatachannel/deps/usrsctp | [paullouisageneau/usrsctp](https://github.com/paullouisageneau/usrsctp) 0.9.5.0 | `6a768c4618ca2442cfda21064075f84ff94c1863` | LICENSE.md · BSD-3-Clause |
| libdatachannel/deps/plog | [SergiusTheBest/plog](https://github.com/SergiusTheBest/plog) 1.1.10 | `94899e0b926ac1b0f4750bfbd495167b4a6ae9ef` | LICENSE · MIT |
| mbedtls | [Mbed-TLS/mbedtls](https://github.com/Mbed-TLS/mbedtls) 3.6.8 | `82e69999f91126589a28b70dd75b69fbcabe2711` | LICENSE · Apache-2.0 OR GPL-2.0-or-later |
| mbedtls/framework | [Mbed-TLS/mbedtls-framework](https://github.com/Mbed-TLS/mbedtls-framework) | `ced31491c5ec907a6be533512f19dc1779230ac1` | LICENSE · Apache-2.0 OR GPL-2.0-or-later |

## 备料与复建

在可访问上游或镜像的机器上从引擎仓库根运行以下命令。已有完整源码时跳过这一步。检查各级输出，必选项行首应为空格，`-` 表示缺失，`+` 表示与父级不一致。

```sh
git submodule update --init -- third_party/libdatachannel third_party/mbedtls
git -C third_party/libdatachannel submodule update --init -- deps/libjuice deps/usrsctp deps/plog
git -C third_party/mbedtls submodule update --init -- framework
git submodule status -- third_party/libdatachannel third_party/mbedtls
git -C third_party/libdatachannel submodule status -- deps/libjuice deps/usrsctp deps/plog
git -C third_party/mbedtls submodule status -- framework
```

离线复制时保留上表对应的嵌套目录、许可文件和提交清单。构建只读这些源码，不执行 Git 更新。仅构建中继时只需 libdatachannel 下的 libjuice 源码、`Services/`、`cmake/` 与 `tests/Network/RelayFixture.cpp`、`RelayMeter.h`。不需要图形 SDK、WorldRuntime、游戏工程或关卡。

完整端点使用静态链接、libjuice、usrsctp 与 Mbed TLS。未启用媒体、示例、WebSocket 和上游测试，可省略 `deps/json` 和 `deps/libsrtp`。Mbed TLS 的配置阶段仍需要 framework。数据通道的 DTLS 实现调用了 SRTP 配置接口，`MBEDTLS_SSL_DTLS_SRTP` 必须在库及消费者之间保持一致。不要复用来自其他 TLS 提供方的旧构建缓存。

## 发行与升级清单

角色发布工具将本文件及上表六份上游许可文本放进各包的 `licenses/network` 并登记内容摘要。试验程序不随游戏打包。准备对外分发时，逐项核对上表原文、版权声明、适用的 NOTICE 和逐文件例外，保存对应源码的获取方式及下游补丁。明确 Mbed TLS 及 framework 所选许可。核对 Mbed TLS 源码内置的 `3rdparty/everest`、`3rdparty/p256-m` 以及 libjuice 的 `src/picohash.h` 的原始标注。发行审核单独进行。

升级时在独立分支变更父级 gitlink，逐项复核传递依赖、许可、平台、编译定义和二进制大小，更新表格并从空缓存重跑各配置及中继互通测试。需撤回时恢复上次验证的 gitlink 和本文件对应版本，按上面的步骤重新展开源码，在新的构建目录复验。
