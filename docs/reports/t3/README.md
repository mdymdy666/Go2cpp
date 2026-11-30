# 大任务 3（重做版）：模块审计索引

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 每个模块一份 `docs/reports/t3/module/<module>.md`，7 项模板：
> 默认配置 / 扩展性 / 性能 / public API 面 / 用法演示 / 文档时效 / 结论。
> 每项必须有 file:line / 命令 / 数字证据；缺证据标「未做 + 原因」。

## 进度：8/31 模块完成

| # | 模块 | 报告 | 状态 | 说明 |
|---|---|---|---|---|
| 1 | app | `module/app.md` | ✅ 已完成 | 应用层流框架（默认 OFF）；C 组 09bca69 |
| 2 | bento | `module/bento.md` | ✅ 已完成 | UDP 传输（默认 OFF） |
| 3 | bufio | `module/bufio.md` | ✅ 已完成 | 缓冲 IO |
| 4 | compress | `module/compress.md` | ✅ 已完成 | gzip/CRC |
| 5 | concurrency | `module/concurrency.md` | ✅ 已完成 | channel/fiber/scheduler/sync/timer |
| 6 | config | `module/config.md` | ✅ 已完成 | 配置 |
| 7 | container | `module/container.md` | ✅ 已完成 | 容器 |
| 8 | debug | `module/debug.md` | ✅ 已完成 | 调试（默认 OFF） |
| 9 | distributed | `module/distributed.md` | ✅ 已完成 | 分布式 |
| 10 | encoding | `module/encoding.md` | ✅ 已完成 | 编码 |
| 11 | error | `module/error.md` | ✅ 已完成 | 错误 |
| 12 | frame | `module/frame.md` | ✅ 已完成 | 帧编解码 |
| 13 | hash | `module/hash.md` | ✅ 已完成 | 哈希 |
| 14 | json | `module/json.md` | ✅ 已完成 | JSON（自研引擎） |
| 15 | logging | `module/logging.md` | ✅ 已完成 | 日志 |
| 16 | math | `module/math.md` | ✅ 已完成 | 数学 |
| 17 | media | `module/media.md` | ✅ 已完成 | 媒体（默认 OFF） |
| 18 | metrics | `module/metrics.md` | ✅ 已完成 | 指标 |
| 19 | net | `module/net.md` | ✅ 已完成 | 网络模拟/工具 |
| 20 | network | `module/network.md` | ✅ 已完成 | 网络核心 |
| 21 | os | `module/os.md` | ✅ 已完成 | OS 抽象 |
| 22 | p2p | `module/p2p.md` | ✅ 已完成 | P2P NAT |
| 23 | path | `module/path.md` | ✅ 已完成 | 路径；C 组 8f4079a |
| 24 | platform | `module/platform.md` | ✅ 已完成 | 平台兼容 |
| 25 | rd_net | `module/rd_net.md` | ✅ 已完成 | JinShan rd::net 兼容；C 组 f252e75 |
| 26 | reflect | `module/reflect.md` | ✅ 已完成 | 反射序列化；C 组 8ec354f |
| 27 | relay | `module/relay.md` | ✅ 已完成 | Relay Hub/Pipe；C 组复核 |
| 28 | rpc | `module/rpc.md` | ✅ 已完成 | RPC；C 组 2f5a978 |
| 29 | storage | `module/storage.md` | ✅ 已完成 | KV/LevelDB/SQLite/ORM；C 组 c9aee8f |
| 30 | tools | `module/tools.md` | ✅ 已完成 | 工具；C 组 349c3ca |
| 31 | tunnel | `module/tunnel.md` | ✅ 已完成 | 公网 tunnel；C 组 f7161ae |

## 批次计划

B1 核心：concurrency、network、rpc、tunnel、p2p、distributed、storage、logging；
B2：debug、bento、media、app、json、frame、reflect、config、metrics、relay；
B3：os、platform、net、rd_net、tools、bufio、compress、encoding、hash、math、container、path、error；
收尾：汇总报告 + Linux/Windows 全量回归 + F7 更新。
