# 同类项目对比

> 基线: 2026-11。OmniSteam 是**客户端侧 (steamclient) Hook 方案**，与游戏侧 API 包装方案（如 SmokeAPI）互补而非互斥。

## 1. 总览矩阵

| 维度 | **OmniSteam** | OpenSteamTool | GreenLuma | SmokeAPI | Goldberg Emu |
| :--- | :--- | :--- | :--- | :--- | :--- |
| 注入点 | 客户端进程内 hook | 客户端进程内 hook | 客户端 DLL 劫持 | **游戏侧** steam_api 包装 | 游戏侧 steam_api 替换 |
| 平台覆盖 | Win ✅ / Linux ✅ / macOS ✅ | Win 为主 | Win | 跟随游戏 API | 全平台 |
| 配置方式 | Lua + TOML + Web 面板 | Lua + 远程签名 TOML | ini | JSON | ini |
| DLC 自动发现 | ✅ Store API 实时抓取 | 部分 | ❌ | 部分 | ❌ |
| Depot 密钥库 | ✅ 内置 23万+ CDN 同步 | 社区分发 | ❌ | ❌ | ❌ |
| 成就/统计伪造 | ✅ 双协议 + 供体 SteamID + 离线兜底 | ✅ CloudRedirect | ❌ | ✅ | 本地存档模拟 |
| 云存档管理 | ✅ WebDAV 版本化备份还原 | ✅ 重定向 | ❌ | ❌ | ❌ |
| 管理界面 | Web 仪表盘 + CLI + Decky 插件 | CLI 为主 | 无 GUI 托管 | 无 | 无 |
| 反作弊安全策略 | ✅ 30+ 竞技白名单直通 | 部分 | ❌ | N/A(游戏侧) | N/A |
| 签名自适应 | ✅ 五级自愈链 | 远程 TOML 手动更新 | n/a | n/a | n/a |
| 分发完整性校验 | ✅ sha256 边车可选验证 | ❌ | 安装包 | GitHub release | release |

## 2. 各家优势借鉴

| 项目 | 优点 | OmniSteam 的取舍 |
| :--- | :--- | :--- |
| **GreenLuma** | 十余年生产验证；极简部署；老版本兼容记录完整 | 简单可靠 > 功能堆叠。`xinput1_4` 代理同样追求"零配置可工作"底线。 |
| **OpenSteamTool** | 协议级实现质量高（proto 齐全）；签名按版本分发；活跃维护 | 已吸收供体 SteamID 服务、上游特征锚点、`bFreeLicense=false` 语义。差异化在 Manager 仪表盘、WebDAV 存档、反作弊白名单、五级自愈寻址，以及签名采集全自动化（CI 锚点→派生→验证→回推）。 |
| **SmokeAPI** | 游戏侧包装规避客户端检测面；单游戏粒度精细；社区庞大 | 对**无法以客户端身份启动**的场景（绿色版/独立启动器）是唯一解。见 §4 G1。 |
| **Goldberg Emu** | 完全离线；局域网联机模拟独一无二 | 离线兜底价值高，但替换式方案对在线功能（DLC 校验服务端化）长期风险更高。 |

## 3. OmniSteam 的护城河

1. **零维护函数寻址**：签名采集全自动，Steam 更新后无需人工介入即可恢复（竞品普遍需等维护者发版）。
2. **安全纵深**：反作弊白名单直通是硬性账号保障；Host/Origin 回环校验、路径白名单、Lua 沙箱、密码不回显在同类中罕见。
3. **供应链可信**：depotkeys/Core 包 sha256 边车验证；签名数据全部派生自 Valve 官方字节流。
4. **全生命周期闭环**：发现→解锁→密钥匹配→库内可见→下载授权→成就→云存档备份，外加 Decky 插件与 Doctor 自检。

## 4. 增强需求池

| # | 需求 | 说明 | 规模 |
| :- | :--- | :--- | :--- |
| G1 | 游戏侧 steam_api 包装模式 | SmokeAPI 对等能力，覆盖非客户端拉起场景 | 大 |
| G2 | 下载进度上报到仪表盘 | Core 写 progress 文件，`/api/status` 聚合展示 | 小 |
| G3 | Doctor 日志打包导出 | 一键 zip 日志+版本+配置脱敏快照 | 小 |
| G4 | Dashboard 多语言切换 | 中/英 i18n 资源表 | 小 |
| G5 | 每应用 manifest 固定 UI | `setManifestid` 的面板可视化 | 小 |
| G6 | Core 自动更新通道检查 | 启动时对比远端版本号提示升级 | 小 |
| G7 | 家族共享许可模拟 | FamilyGroups 协议族扩展 | 中 |
| G8 | 离线 LAN 联机桥接 | Goldberg 式本地 lobby 广播 | 大 |
