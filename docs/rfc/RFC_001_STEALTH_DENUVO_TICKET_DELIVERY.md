# RFC 001: 隐身化 Denuvo 票据传递方案

- **状态**: Proposed
- **日期**: 2026-09-28
- **目标组件**: `libomnisteam` (Core), `omnisteam` (Manager), `OmniPlatform`

---

## 1. 问题定义

上游项目（如 BetterSteamTools）的做法是：Steam 客户端内开放 `\\.\pipe\OpenSteamTool_<pid>` 公开命名管道，
再通过 `CreateRemoteThread` 或 DLL 注入把辅助模块注入目标游戏，游戏内模块向管道取票。

| 风险 | 说明 |
| :--- | :--- |
| **检测面** | 全局命名管道易被 EAC / BattlEye / Ricochet / Denuvo Anti-Tamper 枚举并列入已知规则；跨进程注入直接触发杀软与反作弊内核钩子，导致闪退或封号。 |
| **违背架构原则** | OmniSteam 立项原则是 Headless 隐身注入——核心在 Steam 内**零 Socket、零监听端口、零额外常驻线程**。开放命名管道直接打破这一点。 |

---

## 2. 票据交互机制

Denuvo 游戏与 Steam 客户端的票据交互分两类：

1. **客户端网络协议层**：游戏调 `SteamUser()->RequestEncryptedAppTicket()`，客户端组装 eMsg 5527 发往 CM，
   收到响应后解码交还游戏。**此路径无需注入游戏进程**——只要在 `RecvPkt` 拦截 eMsg 5527/858，
   把本地缓存的 ticket 写入 protobuf 响应即可。
2. **本地文件 / 离线激活层**：部分游戏的 Denuvo 模块会把设备绑定的激活响应存到本地
   （`dbdata`、`%LOCALAPPDATA%\Denuvo\...` 或游戏同级目录）。票据就位后 Denuvo 优先读本地缓存，甚至不发 IPC 握手。

---

## 3. 方案：双模零管道

```
                    ┌─────────────────────────┐
                    │    Manager CLI / Web    │
                    │   (omnisteam import)    │
                    └────────────┬────────────┘
                                 │ 原子写盘, 用户权限 ACL
           ┌─────────────────────┴─────────────────────┐
           ▼                                           ▼
 模式 A: 协议层伪装 (主力)                     模式 B: 游戏侧零侵入代理 (独立游戏)
 ┌──────────────────────┐                     ┌──────────────────────┐
 │  libomnisteam.dll    │                     │  本地代理 DLL        │
 │  (在 Steam 客户端内) │                     │  (dxgi.dll/version)  │
 ├──────────────────────┤                     ├──────────────────────┤
 │ 拦截 eMsg 5527 / 858 │                     │ 读取用户本地票据库   │
 │ 追加 Ticket 字节流   │                     │ 本地模拟激活握手     │
 │ 零网络监听、零管道   │                     │ 零跨进程注入、无检测 │
 └──────────────────────┘                     └──────────────────────┘
```

### 3.1 模式 A：客户端纯协议层伪装（主力）

不触碰游戏进程，仅在 `libomnisteam.dll` 内增强现有 `Hooks_NetPacket`：

1. Manager 导入票据时写入 `%LOCALAPPDATA%\OmniSteam\credentials\<appid>\AppTicket`。
2. `Hooks_NetPacket` 拦截 eMsg 5527 与 858。
3. 服务器返回 `eresult != k_EResultOK` 或未拥有时，读本地票据，用 `ProtoFields` 追加
   field 2 (`k_EResultOK`) 与 field 3 (`ticketBytes`)。
4. 游戏经标准 Steamworks API 接收，反作弊无法从任何跨进程行为中发现异常。

### 3.2 模式 B：游戏侧零侵入代理

对脱离客户端直接拉起或有特殊本地绑定的游戏，采用"文件放置"而非动态注入：

1. 提供只读包装器（编译为 `version.dll` 或 `steam_api64.dll` 包装层）。
2. 用户或 Manager 复制至游戏安装目录。
3. 包装器启动时读 `%LOCALAPPDATA%\OmniSteam\credentials\<appid>\AppTicket`，本地响应 `GetAuthSessionTicket`。
4. **严禁 `CreateRemoteThread` 或修改游戏二进制**，避免触发反作弊静态签名。

---

## 4. 安全对照

| 攻击面 | 上游方案 | 本方案 |
| :--- | :--- | :--- |
| 系统管道枚举 | 暴露 `\\.\pipe\OpenSteamTool_*`（高危） | **零管道、零命名内核对象** |
| 跨进程注入 | `CreateRemoteThread` 注入游戏（必被 EAC/BE 拦截） | **零跨进程内存操作** |
| 文件权限隔离 | 管道默认 ACL 开放（易被提权攻击） | 票据目录限定当前用户 SID |
| 反作弊误伤 | 所有游戏一视同仁挂钩 | `AntiCheatGuard` 竞技游戏白名单直通 |

---

## 5. 验收标准

1. Steam 在 Windows / Linux 下运行时，`Process Hacker` / `handle.exe` 检测不到任何由 OmniSteam 创建的命名管道或 Socket 监听。
2. 导入合法 Denuvo 票据后，游戏在 Steam 客户端内拉起时能成功解析 `RequestEncryptedAppTicket` 并进入主界面。
3. 竞技类白名单游戏启动时，票据模块绝不介入，原生直通。
