# RFC 002: 安全化 IPC 与回调拦截规范

- **状态**: Proposed
- **日期**: 2026-09-28
- **目标组件**: `libomnisteam` (`Hooks_CallBack`, `Hooks_IPC`)

---

## 1. 问题定义

Steamworks 通过异步回调（Callback & CallResult）通知客户端 UI 与游戏状态变更
（`LicensesUpdated_t`、`SteamServersConnected_t`、`EncryptedAppTicketResponse_t`）。
上游 BetterSteamTools 挂钩客户端内部回调分发器（`CCallbackMgr::Dispatch` 或 `Steam_BGetCallback`），
在原生回调流中注入、篡改或丢弃回调。

| 风险 | 说明 |
| :--- | :--- |
| **死锁** | 回调分发时持有全局回调锁。Hook 内同步调用任何依赖该锁的 Steam 内部接口即死锁。 |
| **ABI 漂移** | 不同版本 SDK 与 steamclient 内部结构可能存在对齐差异（`pack(8)` vs `pack(4)`）。强转错误导致栈破坏或非法访问。 |
| **反作弊敏感度** | 部分自研反作弊会检查回调投递时序与序列号，盲目伪造易触发不一致报警。 |

---

## 2. 设计原则

1. **C 导出优先于 C++ 虚表**：Hook `Steam_BGetCallback` / `Steam_FreeLastCallback` 等稳定公开 C API 边界，
   避免直接挂钩参数随时可能增减的 `CCallbackMgr` 成员函数。
2. **异步队列与非重入防护**：严禁在回调分发上下文同步调用可能重入的 Hook 逻辑；合成回调必须经线程安全队列在安静期投递。
3. **反作弊穿透**：任何涉及 AppID 的回调（统计、成就、票据）若命中 `AntiCheatGuard::IsProtected()`，必须直接放行原生逻辑。
4. **编译期断言**：在 `SteamTypes.h` 中为关键回调 ID 建立 `static_assert`。

---

## 3. 架构

```
                    Steam 客户端 / 游戏调用 Steam_BGetCallback
                                     │
                                     ▼
                      ┌──────────────────────────────┐
                      │    hkSteam_BGetCallback      │
                      └──────────────┬───────────────┘
                                     │
                     是否有待消费的本地合成回调队列?
                                    / \
                              Yes  /   \ No
             ┌───────────────────▼─┐   ┌─▼──────────────────┐
             │ 提取并消费合成事件  │   │  调用 oBGetCallback│
             │ (LicensesUpdated 等)│   └─────────┬──────────┘
             └─────────────────────┘             │
                                      原生回调返回
                                                 │
                                命中白名单游戏 or 未拦截 AppID?
                                                / \
                         ┌───────────────────▼─┐   ┌─▼─────────────────┐
                         │   透明直通原生返回  │   │ 字段按需改写/增强 │
                         └─────────────────────┘   └───────────────────┘
```

### 3.1 核心回调清单

| 回调常量 | ID | 触发场景 | 安全处理策略 |
| :--- | :--- | :--- | :--- |
| `k_iCallback_LicensesUpdated` | 125 | 账户许可证列表更新 | 增量重载后仅在 Package 0 扩展完成时触发一次；**零频率风暴防护** |
| `k_iCallback_EncryptedAppTicketResponse` | 154 | 加密票据响应就绪 | 仅针对已配置 Lua 的解锁 AppID 合成 `k_EResultOK`；非目标 App 原样透传 |
| `k_iCallback_SteamServersConnected` | 101 | 客户端连上 CM 服务器 | 只读观察，用于重置 PICS 令牌与签名缓存，**不篡改** |
| `k_iCallback_UserStatsReceived` | 1101 | 用户成就与统计就绪 | 经 `AntiCheatGuard` 过滤，白名单游戏禁止拦截 |

### 3.2 内存对齐与断言

```cpp
#pragma pack(push, 8)
struct LicensesUpdated_t {
    enum { k_iCallback = 125 };
};
struct EncryptedAppTicketResponse_t {
    enum { k_iCallback = 154 };
    EResult m_eResult;
};
#pragma pack(pop)

static_assert(LicensesUpdated_t::k_iCallback == 125, "Callback ID drifted");
static_assert(EncryptedAppTicketResponse_t::k_iCallback == 154, "Callback ID drifted");
```

---

## 4. 落地步骤

1. **只读监控**：挂钩 `Steam_BGetCallback`，仅记录回调到达日志，验证高并发（启动下载、连续启动游戏）下无崩溃与死锁。
2. **针对性合成**：用标准 `LicensesUpdated_t (125)` 回调队列分发替换现有 `MarkLicenseAsChanged`，提升 SteamUI 侧边栏刷新速度。
3. **白名单接入**：将 `AntiCheatGuard` 接入回调层，确保竞技游戏全链路无干扰。
