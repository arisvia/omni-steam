# OmniSteam 系统架构设计文档

> Windows x64 功能完整；Linux/macOS 注入链、钩子与冒烟已闭环，限制见能力矩阵与 §5。

## 1. 架构总览

**"隐身注入核心 (Headless Core) + 独立管理面板 (Decoupled Manager)"**：

- **Core (`libomnisteam.dll/.so/.dylib`)**：零 UI 进程内探针，等 Steam 核心模块加载后安装 detour hook：所有权伪装、Depot 密钥回填、Manifest 请求码注入。不监听任何端口。
- **Manager (`omnisteam.exe` CLI/Web)**：独立生命周期进程，三层 `StaticAssets` → `ApiRouter` → `WebServer`：游戏检索、Lua 生成、密钥库、WebDAV 云存档。
- **通信契约**：**只有文件系统**——Lua 目录（目录监视热重载）、`depotkeys.bin`、`core_status.json` 心跳。无 Socket、无进程内依赖。

### 平台能力矩阵

| 能力 | Windows x64 | Linux x86_64 | macOS x86_64/arm64 |
| :--- | :--- | :--- | :--- |
| 注入载体 | `xinput1_4.dll` 代理劫持 | `LD_PRELOAD`（Manager 自动启动） | `DYLD_INSERT_LIBRARIES`（Manager 自动启动；spawn interpose 重注入） |
| Hook 引擎 (funchook) | ✅ | ✅ | ✅（universal；arm64 `mprotect` 实测可用） |
| 函数签名库 | ✅ 15 函数 | ✅ 16 函数（含 `OptedInMaskImpl` 兜底） | ✅ 16 函数双 slice（`rva`/`rva_arm64` 按加载 slice 选择） |
| 所有权/解密/请求码解锁 | ✅ | ✅ 主链路锚点齐备；`CUtlMemoryGrow` 设计挂起（Plat_Alloc 原生堆兜底） | ✅ 同左（arm64 slice 原生覆盖） |
| Manager CLI/Web/云存档 | ✅ | ✅ | ✅ |

## 2. 全链路数据流（Unlock 主链路）

```
 [Manager 进程]                    [Steam 进程 + Core Hook]
 ① /api/search ──► Steam Store API
 ② /api/unlock ──► SteamApi.GetAppDetails + DepotKeyStore.FindDepotKeysForApp
                   (depotkeys.bin 23万+ 条, CDN 同步)
 ③ ScriptManager.SaveGameUnlock
        ├── <luaDir>/<appid>.lua         ───┐
        └── steamapps/appmanifest_X.acf  ───┤ 文件契约
                                            ▼
 ④ Core 初始化线程: 等 steamclient64.dll (默认 600s)
        → Config/AntiCheatGuard/DlcStore/PatternLoader
        → LuaConfig.ParseDirectory(双缓冲快照) → DirectoryWatch 热重载
        → HookManager.InstallHooks()
 ⑤ 库可见性 ◄── Hooks_SteamUI.FillInAppOverview (PurchasedTime=0 时合成时间戳)
 ⑥ 所有权判定 ◄── Hooks_Package.CheckAppOwnership
        bOwnsLicense=true / bFreeLicense=false / PackageId=0
        (反作弊白名单 AppID 直通原生逻辑)
        ├─ GetPackageInfo(PackageId=0) → CUtlMemoryGrow 增量注入 AppIdVec/DepotIdVec
        └─ MarkLicenseAsChanged → UI 刷新
 ⑦ 内容下载 ◄── Hooks_Decryption.ConfigStore_GetBinary ("depots\<id>\DecryptionKey" 回填)
 ⑧ Manifest 授权 ◄── Hooks_NetPacket (eMsg 151/147)
        发送侧: 缓存命中→即时映射 jobid; 未命中→异步查上游(omnisteam/opensteamtool/wudrm/steamrun)写持久缓存
        接收侧: 有界等待 2.5s, 追加字段注入 eresult=OK + request_code
 ⑨ 特殊场景 ◄── Hooks_Misc.SpawnProcess (-onlinefix → AppID 480 + OptedInMask 还原真身)
        Hooks_NetPacket.LegacyKey (eMsg 730 拦截, 本地合成 785 应答)
 ⑩ 状态回传 ──► core_status.json 心跳 (cache 目录)
 ⑪ 热重载: Manager 改 lua → DirectoryWatch → LuaConfig 双缓冲重建
        → Hooks_Package.SyncInjectedLicenses → Package 0 增量增删(不重复膨胀)
```

### 关键自愈与保护

- **请求码持久缓存**：`cache/manifest_request_codes.bin` 存 GID→code；瞬时上游失败不设负缓存 TTL，Steam 下次重试即恢复。
- **增量许可同步**：跟踪已注入 ID 集合，热重载差量 FastRemove/Grow-append，避免 Package 0 膨胀。
- **RVA 缓存**：`cache/pattern_<SHA256>.cache` 按二进制哈希键控；512MB 合理性上限，损坏自动丢弃重搜。
- **非阻塞退出**：SpawnProcess 派发后台静默备份，游戏退出单次文件落地；Steam 退出时挂钩内存留由 OS 回收，杜绝 Loader Lock 下逆序卸载引起 CRT fastfail（BEX64）。

## 3. Core 子系统明细

| 模块 | 职责与关键点 |
| :--- | :--- |
| `Hooks_Package` | 所有权/许可改写（函数链见 §2 ⑥）；原子并发防护、白名单短路、广播重入守卫 |
| `Hooks_NetPacket` | CM 协议：手写 varint 解析（ProtoFields，越界防护）、追加字段改写、32 槽互斥包池；成就双协议伪造 + Tier 3 离线保底（k_EResultOK）；RichPresence 无死锁投递；Denuvo eMsg 5527/858 |
| `Hooks_CallBack` | C API 回调边界拦截，线程局部标志隔离 + FIFO 异步事件队列（LicensesUpdated_t），杜绝锁重入死锁 |
| `Hooks_IPC` | CUtlBuffer C API 边界改写 GetSteamID 应答；零注入代理与游戏侧解耦 |
| `PicsTokenInjector` | eMsg 8903 addtoken access_token 追加/覆盖，其余字段逐字节保留 |
| `Hooks_Decryption` | 大小写不敏感零分配快速拒绝，仅命中 decryptionkey 时分配 |
| `Hooks_Manifest` | setManifestid 固定的 GID 启动时预取至 `depotcache/` |
| `Hooks_SteamUI` | FillInAppOverview 合成 PurchasedTime，库内即时显示 |
| `Hooks_Misc` | SpawnProcess/OptedInMask（原子真实 AppID）；addinject 轮询注入；MonitorGameLifecycle 退出静默备份 |
| `PatternLoader` | 五级解析：SHA256 RVA 缓存 → 本地 TOML → 运行时符号表（仅导出可命中）→ 内置特征（旧版兜底）→ 远程签名库（`windows-x64`/`linux-x64`/`macos-universal`）；RVA 合理性校验、歧义跳过；基址经 `BinaryParser::GetModuleBase` |
| `SymbolTable` | ELF dynsym+symtab / Mach-O LC_SYMTAB / PE 导出表；`__cxa_demangle` |
| `LuaConfig` | 双缓冲快照、统一 `Has(id)` 谓词；沙箱移除 io/package.loadlib/os.* |
| `DlcStore` | Steam API 异步发现 + 本地二进制缓存（锁外写盘、原子替换） |
| `AntiCheatGuard` | 30+ 竞技游戏（CS2/Dota2/TF2/Apex 等）直通原生逻辑 |

## 4. Manager 子系统明细

| 模块 | 职责 |
| :--- | :--- |
| `WebServer` | 回环 127.0.0.1 HTTP：完整请求读取、15s 收包超时、每连接独立线程（上限 16）、可靠 shutdown |
| `ApiRouter` | REST 路由；Host/Origin 回环校验（DNS 重绑定/CSRF）、可选 `[webui] token` 门（`X-Omni-Token`）、数值防溢出、密码永不回显（`passwordSet` + `__OMNI_KEEP__`）、脚本路径受管目录校验 |
| `StaticAssets` | 单文件嵌入式仪表盘（搜索/解锁/脚本/云存档/Doctor） |
| `ScriptManager` | Lua 生成（转义防注入）、appmanifest 预创建、启用/停用/删除（路径白名单 + mtime 内存缓存） |
| `DepotKeyStore` | 23万+ 密钥：多路径加载 → CDN 四镜像更新 → config.vdf 补录；32 位安全算术 + 数量上限 + 强制排序保二分 |
| `CoreInstaller` | 本地部署或 Release 下载解压（退出码 + `.sha256` sidecar 校验）；心跳状态机（PID 存活清理陈旧状态）；nightly 未开放（fail-fast） |
| `CloudSaveManager`+`SavePathResolver`+`WebDavClient` | 存档探测（userdata/compatdata/macOS 原生）→ 按位置命名空间快照（本地/远端各 5 份）+ 按位置还原（兼容旧扁平备份） |
| `Doctor` | 系统自检（Steam 进程/安装状态/密钥库/网络） |
| `DaemonService` | 常驻服务（零 Socket 文件事件队列，游戏退出触发云存档） |
| `ConfigManager` | omnisteam.toml 读写（值转义 + 原子替换） |

## 5. 已知限制与断点

| 项 | 现状 |
| :--- | :--- |
| `addinject` DLL 注入 | 仅 Windows（CreateRemoteThread，跨位数防护）；POSIX 显式返回失败 |
| `CUtlMemoryGrow` | 设计挂起，Plat_Alloc 原生堆兜底（ROADMAP §2 条目 2） |
| Linux `steamui.so` | 只随桌面客户端发布（steamcmd 无此模块）；经 steamrt64 自更新构建收割后 UI 钩子已附着，宿主从未启动桌面客户端时该项可选 |

已完成项（addtoken、Stats 上报、仪表盘鉴权、Denuvo 隐身交付、IPC 回调安全拦截）见 ROADMAP §1；设计依据：[RFC 001](rfc/RFC_001_STEALTH_DENUVO_TICKET_DELIVERY.md)（纯协议层票据交付，规避命名管道/跨进程代理检测）、[RFC 002](rfc/RFC_002_SAFE_IPC_CALLBACK_HOOKING.md)（C API 边界 + 异步事件队列）。

## 6. 目录导览

```
├─ include/OmniPlatform/     公共头：OmniPlatform.h(平台API)、OmniEndpoints.h(URL集中)、
│                            SteamTypes.h(协议魔数/结构布局/偏移量唯一真相源)
├─ src/Hook/                 八大 Hook 模块 + HookMacros.h(事务化 attach/detach 宏)
├─ src/Platform/{Win,Linux,Darwin,Common}/  平台抽象层
├─ src/Utils/                Config(Lua/TOML)、Metadata(DlcStore/ManifestClient/PatternLoader)、
│                            Security(AntiCheatGuard)、Process(ProcessInjector)
├─ apps/manager/src/         Manager 三层架构 + 业务模块（见 §4）
├─ plugins/decky-omnisteam/  Steam Deck Decky Loader 插件
├─ scripts/                  Linux/SteamOS 安装与启动脚本
├─ tests/                    二十三个 CTest 套件（见 TESTING.md）
├─ tools/                    check_code.py 质检、depot_key_sync.py（独立密钥采集/导入合并工具）/ depot_key_tool.py / process_issue_key.py、
│                            harvest_signatures.py / derive_signatures.py / validate_signatures.py 签名采集/派生/校验、
│                            sync_upstream_patterns.py 上游锚点同步
└─ source/                   上游参考源码（仅本地参考，不入库/不参与构建）
```
