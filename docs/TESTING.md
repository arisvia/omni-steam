# OmniSteam 测试体系 (Testing/Modules)

测试位于 `tests/`，按业务拆分；零外部框架、`assert` 驱动，秒级编译执行，离线 CI 稳定。

## 一、测试套件与模块映射表

| CTest 测试名 | 源码文件 | 核心覆盖 |
| :--- | :--- | :--- |
| PlatformTests | tests/test_platform.cpp | 特征搜索、十六进制编解码、凭据票据、反作弊白名单 |
| HttpTransportTests | tests/test_http.cpp | URL 白名单、超时预算/强制错误、WinHTTP/libcurl 边界 |
| IpcMetadataTests | tests/test_ipc_metadata.cpp | Ownership/PackageInfo 偏移、特征扫描、IPC 序列化、Manifest 解析 |
| ScriptManagerTests | tests/test_script_manager.cpp | AppID/DLC/Token 生成、DepotKey 去重、Denuvo 票据、生命周期、AppID=0 |
| CloudSaveTests | tests/test_cloud_save.cpp | 存档路径探测（userdata/compatdata）、WebDAV |
| PackagingIntegrationTests | tests/test_packaging_integration.cpp | 发布资源、SteamOS/Decky、签名完整性、xinput1_4.def 序数 |
| DepotKeyTests | tests/test_depot_keys.cpp | depotkeys.bin 加载、二分查找、恶意头防护 |
| PicsTokenTests | tests/test_pics_token.cpp | eMsg 8903 令牌注入/覆盖/跳过、逐字节保留、畸形拒绝 |
| StatsProtoTests | tests/test_stats_proto.cpp | varint（负数 10 字节）、fixed64、追加覆盖、repeated 剥离、畸形拒绝 |
| SteamApiMetadataTests | tests/test_steam_api.cpp | Store+PICS 合并、预购/下架 DLC、depot 归属、名称优先级 |
| HookStatusTests | tests/test_hook_status.cpp | Hook 快照、core_status.json 序列化、门禁基线字段 |
| NetPacketWireTests | tests/test_net_packet_wire.cpp | UnpackRaw 截断/越界安全拒绝（无 hook 依赖） |
| StatsCacheTests | tests/test_stats_cache.cpp | 成就捐赠者缓存并发写入与持久化完整性 |
| JsonFieldTests | tests/test_json_field.cpp | 深度作用域不遮蔽、转义/引号感知配平、畸形与饱和计数 |
| ApiRouterTests | tests/test_api_router.cpp | Host/Origin 回环、token 门、数值边界、路径白名单、__OMNI_KEEP__、404 |
| WebServerTests | tests/test_web_server.cpp | 启停幂等端口复用、半包丢弃、413、8 线程并发、16 连接上限 |
| PackageDeltaTests | tests/test_package_delta.cpp | GrowAndAppend 三分支、FastRemoveValue、零膨胀、Preorder 门、redist 过滤 |
| LuaConfigTests | tests/test_lua_config.cpp | addappid 解锁+密钥、stat/inject 回退、沙箱置 nil、错误不污染、热重载、无撕裂 |
| DirectoryWatchTests | tests/test_directory_watch.cpp | 非法参数拒绝、嵌套编辑回调（G9）、新子目录监视、停止/重启、多根触发 |
| ManifestCacheTests | tests/test_manifest_cache.cpp | QCRM v1、坏 magic/版本拒绝、超限重写、负缓存 TTL、并发写不撕裂 |
| NetPacketLogicTests | tests/test_net_packet_logic.cpp | 请求码形状、jobid 双形态、KV1 RichPresence、games_played 顶置、畸形安全 |
| HookLifecycleTests | tests/test_hook_lifecycle.cpp | 12 钩子全登记全 false、装/卸幂等、Detour 事务（no-op/回滚/还原） |
| AutostartTests | tests/test_autostart.cpp | 文件后端替身、空格路径引号、非默认端口、删除幂等、Refresh 保留端口 |

## 二、运行测试

### 1. 完整套件 (CTest)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure -C Release
```

单套件：`ctest --test-dir build -R <测试名>`；二进制在 `build/bin/` 可直接执行。

### 2. 本地工件目录（项目内、已忽略）

中间产物只放这两处，勿新建 `source/`、`tmp/` 等顶层目录：

- `.deps/`：FetchContent 本地检出（目录名见下方参数）。
- `.cache/`：`binrt/`（SteamRT 运行体）、`run-<id>/`（三平台客户端+签名）、`refs/`（旧版参考客户端，删了取不回：`71b391fe…steamclient64.dll` / `abd32eb3…steamclient64.so` / `42776e12…steamclient.dylib` / `1bf1a790…steamui.dylib`）、`watch_run.sh`。

Windows FetchContent git 浅克隆会卡死，配置须指向本地检出：

```bash
-DFETCHCONTENT_SOURCE_DIR_CAPSTONE=.deps/capstone-src
-DFETCHCONTENT_SOURCE_DIR_FUNCHOOK_SRC=.deps/funchook_src-src
-DFETCHCONTENT_SOURCE_DIR_LUA_SOURCE=.deps/lua_source-src
-DFETCHCONTENT_SOURCE_DIR_SPDLOG=.deps/spdlog-src
-DFETCHCONTENT_SOURCE_DIR_TOMLPLUSPLUS=.deps/tomlplusplus-src
```

`.cache/` 是 `derive_signatures.py`/`validate_signatures.py`/`verify_abi_layout.py` 的输入镜像；重取：`bash .cache/fetch_run_artifacts.sh <run-id> <artifact-name>...`。

## 三、测试设计规范

1. **跨平台**：临时文件统一 `std::filesystem::temp_directory_path()`。
2. **零网络强制依赖**：网络模块本地兜底或纯解析验证。

## 四、提交前质检

```bash
python tools/check_code.py --fix
```

include 完整性、括号/预处理器配平、全量 clang-format（排除上游参考 `source/`）。

## 五、布局锚点复看

`static_assert(offsetof(...))` 只证明头文件自洽。钩子写入的 `AppOwnership`（PackageId 0x00、
ReleaseState 0x04、ExistInPackageNums 0x14、bOwnsLicense 0x24、bFreeLicense 0x28、bFamilyShared 0x35）
与 `CNetPacket`（m_pubData 0x10、m_cubData 0x18）需外部证据：偏移错位时钩子仍附着、进程存活，
**唯一症状是解锁静默失效**。

### 1. 静态语义门禁（无需账号，已进 `signature-harvest.yml` 三平台 job）

在**已发布 RVA** 上反汇编客户端的 `CheckAppOwnership` 核对写入偏移（签名 TOML：data 分支 `signatures/<platform>/<sha16>.toml`）：

```bash
python tools/verify_abi_layout.py --scan-root steam-dist-cls/linux-x64 \
  --signatures signatures-out --strict --negative-control
```

`CONFIRMED` 全命中；`PARTIAL` 未观察到（比较搬进被调方，正常）；`CONTRADICTED` **禁止发布这套 RVA**（退出码 1）。
`--negative-control` 位移 1 字节必须 CONTRADICTED，否则门禁空转。
`CNetPacket` 不覆盖：RecvPkt 只经包对象 vtable 取载荷，静态定不了具体类。

### 2. 运行时布局探针（真机）

```bash
python tools/smoke_status.py ~/.cache/omnisteam/core_status.json --platform windows
```

`observed` = 真实对象数，`matched` = 按**我们的偏移**解释得通的个数：

| 观察结果 | 含义 | 门禁 |
| :--- | :--- | :--- |
| `ownership 8/9 coherent` | 自填结构在 0x24/0x00/0x04 同时自洽 | ok |
| `layout drift: ... 0/N coherently` | 写对函数、写错字段 | **FAIL** |
| `layout probe unobserved` | 匿名会话没有可检查的许可 | warn |
| `missing layout object` | 旧核心没发布探针 | **FAIL** |

**Package 0 与判据冲突**：探针要求 `bOwnsLicense && PackageId!=0 && ReleaseState<=Disabled`，
注入许可走 `kInjectedPackageId = 0`（ROADMAP §2 条目 2）恒不自洽，仅原生非零 PackageId 计 matched。
实测 `86733271337f4da1`：`ownership = 1/21579 coherent`，唯一 mismatch
`appId=105600 owns=true packageId=0 releaseState=4`，无 `packageId != 0` → 无漂移证据；
`matched == 0 → FAIL` 对仅配 Package 0 注入的机器误报。当前判据：

| 情况 | 判读 |
| :--- | :--- |
| `matched > 0` | 原生非 Package 0 许可解码成功 → 正面证据 |
| `matched == 0` 且 mismatch `packageId` 恒 0 | Package 0 注入所致，非漂移证据 |
| mismatch 出现 `packageId != 0` | 真漂移 → **FAIL** |

已知限制：mismatch 日志由 `layoutWarned` 门控、每进程只记第一条（"只有一条"≠"只发生一次"）；
`matched == 1` 来源未经证实。判据待改（Package 0 视为自洽、单列 `ownershipPackageZero`、
解除单条 WARN 门控）；§3 关闭条件暂为"**mismatch 日志无 `packageId != 0`**"。

### 3. 关闭 ROADMAP §2 条目 4 的产品级复看（真实账号，每机一次）

CI 匿名会话只能证明"没漂"，需真实账号看**解锁结果**：

1. 装当前核心，真实账号登录，Lua 注入未拥有 AppID+一个 DLC。
2. 库内两者出现（`FillInAppOverview` 合成 `PurchasedTime`）且可安装。
3. 下载能起：请求码经 `Hooks_NetPacket` 注入，CDN 直接开跑，无 "No Internet Connection"。
4. `ownershipObserved > 0`（三平台各一份）；`ownershipMatched > 0` 仅加分项（§2）。
5. `logs/omnisteam_core.log` 的 `AppOwnership layout probe mismatch` 无 `packageId != 0`。
6. 三平台计数、mismatch packageId、客户端哈希贴回 `docs/ROADMAP.md` §2 条目 4 即关闭。
