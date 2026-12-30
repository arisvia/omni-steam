# OmniSteam 开发路线图 (Roadmap)

> 状态基线：2026-12。Windows 全功能可用（带账号已复看）；Linux/macOS 注入链、钩子与三平台冒烟已闭环，剩带账号产品级复看与完整安装验收（见 §2 条目 4）。
> 冒烟基线：run 52428439490（2026-12-29）— Windows 20 ok / 2 warn / 0 fail、Linux 20 / 2 / 0、macOS arm64 19 / 3 / 0。
> 三平台 `GetOrAddAppData` 与 `FillInAppOverview` 均已附着（Linux/macOS 曾因签名缺口未附着，现已由 data 分支补齐）。

## 1. 核心架构与功能现状 【主体落地；平台状态见各行】

| 模块 | 实施状态 | 核心实现与保障 |
| :--- | :--- | :--- |
| **跨平台底层 (OmniPlatform)** | ✅ Windows / Linux / macOS | funchook 统一挂钩；系统目录监视双缓冲热重载；跨平台统一进程探测（`/proc`、`sysctl`、Toolhelp）；macOS universal（arm64+x86_64）构建。**steamclient 签名三平台全覆盖（win 15 / lin 16 / mac 16，mac 含 arm64 双字段）；Linux `steamui.so` 经 steamrt64 自更新构建收割，UI 钩子已附着（§2 条目 12/13）**。 |
| **协议与所有权核心 (Core)** | ✅ 三平台真机冒烟通过（macOS arm64 12 钩子全附着）；⚠️ Linux/macOS 带账号复看未做（§2 条目 4） | Package 0 原生增量扩容；AES 密钥快速回填；追加字段式请求码与令牌改写；无锁化 RichPresence 状态投递。逻辑全平台共享，函数锚点三平台均已发布（Linux TOML 16/16）。 |
| **成就系统与高可用** | ✅ Windows / macOS；Linux 匿名冒烟通过，带账号复看见 §2 条目 4 | Player.GetUserStats / eMsg 818 双协议劫持；stats 节点宕机/断网 Tier 3 自动本地合成空响应保底。 |
| **安全与防崩溃机制** | ✅ 全平台 | 30+ 款竞技游戏反作弊白名单直通；进程退出 detours 由 OS 回收杜绝 Loader Lock 崩溃；`g_watchThread` 显式分离。 |
| **Manager 独立管理端** | ✅ Web / CLI / 托盘 | 本地 23 万+ Depot 密钥与 CDN 实时同步；Lua 一键生成与 Base/DLC Depot 密钥单趟合并；Windows 状态托盘与有序关停。 |
| **跨平台云存档** | ✅ WebDAV / 本地快照 | `remotecache.vdf` 零开销路径解析；游戏退出单次文件事件唤醒；本地滚动快照与 WebDAV 双通道。 |
| **CI 与自动化签名维保** | ✅ 3 平台原生 Runner（Linux x64 / Windows x64 / macOS universal） | 限定名 VProf string-xref + 重定位解析后的跨 ABI vtable 锚点移植；`validate_signatures.py` 双机制交叉校验，不一致即拒绝发布；`verify_abi_layout.py` 在**已发布 RVA** 上复核钩子写入偏移的结构体语义（含"整体位移 1 字节必须被拒"的负向对照），三平台 job 均已接入。 |

## 2. 非 Windows 平台差距清单 【🔧 剩条目 4 带账号复看与条目 9 残留验证；其余已闭环】

三平台冒烟全绿（run 52428439490，2026-12-29；warn = 匿名会话布局探针未观察 + `CUtlMemoryGrow` 设计挂起）。
已闭环条目的技术细节与历史决策过程见 [history/ROADMAP_ARCHIVE.md](history/ROADMAP_ARCHIVE.md)。

1. **签名锚点补全**：✅ 完成。重定位解析（ELF addend / Mach-O rebase + chained fixups）打通 strip 后 RTTI 遍历，Windows 锚点按 Itanium 槽位序跨 ABI 移植；win 15 / lin 16 / mac 16 函数，`validate_signatures.py` 双机制交叉校验守门。
2. **Package 0 扩容**：✅ 主链路完成。`GetPackageInfo` 三平台自动派生（被调指纹 + `package_info_print` 注册点双机制）；许可双链 `MarkLicenseAsChanged` / `ProcessPendingLicenseUpdates` 已发布；`CUtlMemoryGrow` 设计挂起（钩子可选、Plat_Alloc 原生堆兜底，fail-closed 不发布）。
3. **steamui 库可见性**：✅ 三平台端到端接线完成。steamclient / steamui 双模块各自哈希、基址与应用 TOML；fat Mach-O `rva` + `rva_arm64` 按已装载 slice 选择（缺字段 fail-closed）；arm64 slice 16/16 由四类 slice 原生机制覆盖。
4. **ABI 逐平台验证（静态已闭环；带账号复看待补）**：`tools/verify_abi_layout.py` 在已发布 RVA 上反汇编 `CheckAppOwnership` 核对钩子写入字段语义，一字节位移负向对照全部被拒，接入三平台 CI。Windows 带账号复看已完成：库内注入与下载启动通过，**完整安装未验收**。**未闭环**：Linux/macOS 带账号复看与完整安装验收（步骤见 `docs/TESTING.md` §布局锚点复看）。已知限制：探针判据 `PackageId!=0` 与 Package 0 注入（`kInjectedPackageId=0`）冲突，注入许可恒被判不自洽，`matched==0→FAIL` 误报漂移；关闭判据改为"mismatch 日志无 `packageId != 0`"，判据待改（见 TESTING.md §五.2）。
5. **i386 移除**：✅ 完成，不留"跳过"兼容层。32 位工具链直接 `FATAL_ERROR`；收割按位置只枚举三处 64 位树，32 位镜像硬报错；仅 Valve 自身启动链保留 32 位（文件内已注明归属）。
6. **注入自动化**：✅ Manager `SteamLauncher` + `POST /api/steam/launch` 落地（Windows 代理 DLL / Linux `LD_PRELOAD` / macOS `DYLD_INSERT_LIBRARIES`），SteamRT 容器穿透已验证。
7. **macOS arm64**：✅ 闭环。最终宿主是新 pid spawn、环境被清洗，用 `__DATA,__interpose` 拦截 spawn 重注入 DYLD；funchook arm64 mprotect 实测可用，真机 12 钩子全附着。
8. **真机冒烟**：✅ 三平台全绿（run 52428439490：Win 20/2/0、Lin 20/2/0、macOS arm64 19/3/0，warn 为匿名会话布局探针未观察 + `CUtlMemoryGrow` 挂起）；`core_status.json` 逐 hook 上报 + `smoke_status.py` 守门，Manager `/api/status` 透传。
9. **内置字节特征对当前客户端失配（降级不删除，已落地）**：内置特征仅作旧版兜底，可用性依赖派生层 TOML；`g_patterns` 改为三平台统一清单 + 空特征降级。**残留**：① `BBuildAndAsyncSendFrame` 不在 Windows TOML，内置特征是唯一机制（根治待 derive 指针表 xref 层）；② `GetOrAddAppData` 旧别名已撤销（签名错误曾致 memchr 崩溃），新派生已在三平台冒烟中附着，但**仅 Windows 有带账号验证**，Linux/macOS 仍需实机复看。
10. **macOS universal CI**：✅ 闭环。cmake_args 引号、PEP 668 一次性 venv、CommonCrypto 替代 OpenSSL（arm64-only openssl@4 致 x86_64 slice 链接失败），三平台 build + harvest 全绿。
11. **新客户端编码漂移**：✅ 三处已适配。macOS chained fixups 解析器按 `fixup-chains.h` 重写；许可排空循环兼容双步长/反向位移；Windows `FillInAppOverview` 冷块 + r9 中转指纹。
12. **Linux 真实运行体与热补丁桩**：✅ 签名按 steamrt64 自更新稳定构建发布（sha256 双采样不变才收）；funchook 搬不动 8 位条件跳转，改发 `OptedInMaskImpl` 尾跳目标兜底。
13. **Linux UI 克隆体歧义**：✅ 消解。`FillInAppOverview` 两个 GCC 克隆体以"已解析调用者的直接被调求交"判别（`AMBIGUITY_CALLER`，只剩一个才发布），真机已附着（`0x19bfac0`）。

## 3. 后续演进规划 【📋 规划中】

1. **纯本地成就 Schema 离线构造**：客户端本地解包游戏 appcache / Schema 元数据并拦截 `CMsgClientGetUserStatsResponse` 合成本地响应，消除外部供体（Donor）依赖。
2. **离线 LAN 联机广播支持**：局域网 Lobby 广播与 SteamSockets 本地模拟，覆盖断网对战场景。
3. **游戏侧 steam_api 伴侣模式**：覆盖非 Steam 客户端直接拉起场景的对等 API 代理。
