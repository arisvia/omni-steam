# OmniSteam 各平台注入方案评估、选型与实施状态

> 状态基线：2026-11。

## 1. 评判标准
- **隐蔽性**：不触发 Steam 完整性自检、不破坏系统只读保护、不被常见安全策略拦截。
- **稳定性**：Steam 自更新后不失效、不崩溃死锁、支持子进程继承。
- **易用性**：部署步骤少、免 root / 免管理员提权。

---

## 2. Windows

| 方案 | 隐蔽性 | 稳定性 | 易用性 | 结论 |
| :--- | :--- | :--- | :--- | :--- |
| **DLL Proxying (`xinput1_4.dll`)** | 极高 (OS 原生加载) | 极高 (启动即加载) | 高 | **已采用** |
| DLL Proxying (`dwmapi.dll`) | 高 | 中 (64 位 steam.exe 可经 KnownDLLs 直取系统 dwmapi) | 高 | 已退役 |
| 外部注入 (CreateRemoteThread) | 低 (易被杀软拦截) | 中 (依赖时机) | 低 (需常驻 Injector) | 不推荐 |
| AppInit_DLLs / 注册表劫持 | 低 | 低 | 极低 | 避免 |
| 快捷方式包装 | 中 | 高 | 中 (自更新覆盖即失效) | 备选 |

**实施状态：完整可用**
- `src/Platform/Windows/Proxy/xinput1_4.cpp`：转发 System32 `xinput1_4.dll` 全部导出（含 100-108 序数），
  `DLL_PROCESS_ATTACH` 时按自身模块绝对路径加载同目录 `libomnisteam.dll`（宿主 exe 目录与默认搜索为回退）。
- Core 初始化线程等待 `steamclient64.dll` 加载（最长 60s，超时明确报错退出，不留半装状态）。
- RVA 缓存按二进制 SHA256 键控。
- Manager `CoreInstaller` 支持本地产物部署与 Release/Nightly 远程下载解压（校验解压结果）。

---

## 3. Linux / Steam Deck

| 方案 | 隐蔽性 | 稳定性 | 易用性 | 结论 |
| :--- | :--- | :--- | :--- | :--- |
| **`LD_PRELOAD` 预加载** | 极高 | 极高 (完整继承子进程) | 极高 | **已采用** |
| 动态库篡改 / 符号覆盖 `steamclient.so` | 极低 (自检触发重下) | 极低 (更新即失效) | 极低 | 避免 |
| ptrace 注入 | 低 (yama 限制) | 中 (需 root/CAP_SYS_PTRACE) | 低 | 不推荐 |

**实施状态：注入载体、函数寻址与库可见性全部闭环**（真机冒烟基线见 ROADMAP §2.8）

- 注入：`scripts/omnisteam.sh` 与 SteamOS 免 root 安装脚本（environment.d）就绪；Core 进入 Steam 后可正常初始化、解析 Lua、写心跳。
- Hook 层：16 个函数锚点由 `derive_signatures.py` 产出（含 `GetPackageInfo` 与 `steamui.so` 的 `FillInAppOverview`），
  `Steam_BGetCallback`/`Steam_FreeLastCallback` 走导出符号。
- 仅支持 64 位：收割按 64 位目录枚举输入，工具层遇到非 x86_64 镜像直接报错而非跳过。
  客户端确实并行分发 `cmd/linux32`、`ubuntu12_32` 的同名件，但运行时从不消费它们。
- Manager `InstallCore` 自动下载校验 `libomnisteam.so` 落位 `ubuntu12_64/`；
  `Manager::SteamLauncher`（`POST /api/steam/launch`）双 fork+setsid detached 启动 Steam 并前置 `LD_PRELOAD`（保留既有 preload 链）。

### SteamRT (pressure-vessel) 穿透要点

1. `LD_PRELOAD` 必须指向容器内可见路径——`ubuntu12_64/libomnisteam.so`（bootstrap 复制而来）可用，`/tmp` 副本不可见。
2. pv 只把 preload 转成 `--ld-preload`，**其余环境变量一律清洗**。故 `OMNISTEAM_CACHE_DIR` 到不了内层宿主，
   状态文件落在默认 `$HOME/.cache/omnisteam/`（`$HOME` 同路径 bind 进容器，宿主外可读）——外部工具必须两处都认。
3. 进程链：`steamrt64/steam` → `srt-client-container` → `srt-bwrap` → pv-adverb → 容器内 `steamrt64/steam`（真宿主）。
   每一跳都继承 preload；32 位子进程的 `wrong ELF class: ELFCLASS64` 是预期忽略。
4. 冷启动容器里真宿主数分钟后才 `dlopen` `steamclient.so`（此前在跑 bootstrap 自检），
   核心等待上限默认 600s。`OMNISTEAM_TARGET_MODULE_WAIT_SECONDS` 在容器内收不到覆盖，必须靠默认值。

---

## 4. macOS

| 方案 | 隐蔽性 | 稳定性 | 易用性 | 结论 |
| :--- | :--- | :--- | :--- | :--- |
| **`DYLD_INSERT_LIBRARIES`** | 极高 | 极高 | 高 | **已采用** |
| `LC_LOAD_DYLIB` 篡改 | 低 (破坏签名, Gatekeeper 阻止) | 低 | 低 | 不推荐 |
| task_for_pid / mach_vm 注入 | 极低 (受 SIP 限制) | 低 | 极低 | 避免 |

**实施状态：注入链与全钩子寻址已在 Apple Silicon 真机闭环**

**启动链（真机测绘）**：SIP 不剥离 `DYLD_INSERT_LIBRARIES`（Valve 开发者签名可插入）；
`Steam.app/steam_osx` 先 *exec* 到 `Steam.AppBundle/Steam/Contents/MacOS/steam_osx`（同 pid，DYLD 穿透，
插入路径必须绝对）；随后**最终宿主是一次新 pid 的 spawn，环境被清洗，DYLD 在该跳丢失**。
因此单靠外层环境变量永远只能命中中间进程。

**落地方案：`__DATA,__interpose` 重注入**（`src/Platform/Darwin/SpawnInterpose.cpp`，直接编入核心源码——静态库会被 dead-strip）。
拦截 `posix_spawn`/`posix_spawnp`/`execve`，目标为 steam 宿主时把 `DYLD_INSERT_LIBRARIES=<本 dylib 绝对路径>` 写回 envp 再放行。
文件包装脚本路线已否决：Steam 包完整性修复会还原被替换的二进制。

**两条硬约束**：
1. 解析被拦截函数必须 `extern "C"` 直绑 libsystem_kernel 的 `__posix_spawn`/`__execve` 系统调用桩。
   插入型 dylib 装载在 libSystem 之后，`dlsym(RTLD_NEXT)` 找不到它们（全部 ENOSYS）；
   而 `dlopen`+`dlsym` 可能解析回我们自己的 interposer 造成无限递归。
2. 重注入按目标 basename 门控（只注入 `steam_osx`/`steam`）。Steam Helper/CEF 带 library-validation 签名，插入未签名 dylib 会被 dyld abort。

**运行前提**：headless runner 无 LaunchServices，需 `-inhibitbootstrap -skipinitialbootstrap` 跳过更新器循环
（等价 `steam.cfg` 的 `BootStrapperInhibitAll enable`），并直接拉起 `ipcserver`（launchd headless 不会重启它，否则 `SteamAPI_Init failed`）。

**Hook 寻址**：universal dylib 两 slice 各自按已装载 slice 的 `mach_header.cputype` 选择 `rva` / `rva_arm64`（缺字段 fail-closed）。
funchook 在 macOS arm64 的 `mprotect` 实测可用，arm64 原生宿主 12 钩子全部改写成功。

**Rosetta x86_64**：签名解析与钩子安装同样成功，但 x64 Chromium-on-arm 装钩后崩溃，
故该探针仅作签名校验（warning），门控由 arm64 原生探针承担。

---

## 5. 跨平台共性保障

| 机制 | 实现 |
| :--- | :--- |
| Hook 引擎 | funchook v1.1.3 + Capstone 5.0.1（x86/x64/ARM64），事务化 attach/commit |
| 目录监视热重载 | Windows `ReadDirectoryChangesW` / Linux `inotify` / macOS `kqueue`，双缓冲快照切换 |
| HTTP 栈 | WinHTTP（TLS 1.2+ 强制）/ libcurl，统一 UA 与端点常量 (`OmniEndpoints.h`) |
| 配置契约 | TOML 全局配置 + Lua 解锁脚本 + 二进制密钥库，三平台完全一致 |

### 运行时可调环境变量

默认值即生产行为，仅诊断/CI 覆盖。

| 变量 | 平台 | 默认 | 作用 |
| :--- | :--- | :--- | :--- |
| `OMNISTEAM_CACHE_DIR` | 全部 | Win `%LOCALAPPDATA%\OmniSteam\cache`；macOS `$HOME/Library/Caches/OmniSteam`；Linux `$XDG_CACHE_HOME/omnisteam`，无则 `$HOME/.cache/omnisteam` | Lua/密钥库/`core_status.json` 落位目录。SteamRT pv 会清洗环境，容器内真宿主只能用默认值（见 §3）。 |
| `OMNISTEAM_TARGET_MODULE_WAIT_SECONDS` | 全部 | `600` | 等宿主装载 `steamclient` 的上限，超时则放弃挂钩（不崩宿主）。取值 1–3600，越界回退默认。容器内只能靠默认值。 |
| `OMNISTEAM_INTERPOSE_DEBUG` | macOS | 关 | `=1` 时逐条打印被拦截的 spawn/exec。默认关闭：Steam 每个子进程都会触发，一次启动上万行会淹没真正的证据。 |
| `OMNISTEAM_FORCE_DIRECT_SPAWN` | macOS | 关 | `=1` 时把更新器最后一跳 `sh -c "sleep 1; open -n '<App>'"` 改写成直接 exec 宿主二进制（headless runner 无 LaunchServices 会话）。产品默认不动 Steam 的启动方式。 |
