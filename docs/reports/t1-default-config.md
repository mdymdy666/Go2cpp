# T1.1 默认配置矩阵（2026-11-17，大任务 3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 方法：提取 `CMakeLists.txt` 与 `cmake/*.cmake` 的全部 `option(GO2CPP_*)`（含跨行默认值），
> 按「核心默认 ON / 可选模块默认 OFF / 调试与工具默认 OFF」分组；运行时 `Options` 结构体默认值
> 作为下一轮补充（本轮先完成 CMake 面）。
> 证据：`grep -rhA2 'option(GO2CPP' CMakeLists.txt cmake/*.cmake`。

## 1. 默认 ON 的核心能力（默认构建即具备）

| option | 默认 | 说明 |
|---|---|---|
| `GO2CPP_BUILD_TESTS` / `GO2CPP_BUILD_EXAMPLES` | ON / ON | 测试与示例 |
| `GO2CPP_WITH_TLS` | ON | OpenSSL TLS 传输 |
| `GO2CPP_WITH_P2P` | ON | P2P NAT 穿透（STUN/ICE/relay） |
| `GO2CPP_WITH_DISTRIBUTED` | ON | registry/lock/election |
| `GO2CPP_WITH_KV` | ON | 内嵌 KV |
| `GO2CPP_WITH_RPC` | ON | RPC 框架 |
| `GO2CPP_WITH_TUNNEL` | ON | 公网 tunnel |
| `GO2CPP_WITH_RELAY` / `RELAY_PIPE` | ON / ON | Relay Hub / 双向字节中继 |
| `GO2CPP_WITH_FRAME` / `WITH_REFLECT` | ON / ON | 帧编解码 / 反射序列化 |
| `GO2CPP_WITH_FEC_CONTROLLER` / `WITH_REORDER_HISTOGRAM` | ON / ON | 自适应 FEC / 重排直方图 |
| `GO2CPP_WITH_RD_NET` | ON | JinShan rd::net 兼容层 |
| `GO2CPP_CONCURRENCY_HOT_FLAGS` / `NETWORK_HOT_FLAGS` / `TLS_INITIAL_EXEC` | ON | 热路径编译选项 |
| `GO2CPP_ENABLE_EBPF` | ON | eBPF 程序（可用性另判） |
| `GO2CPP_WITH_OPS_LOG_CONFIG` | ON | 运维日志轮转/配置监听 |

## 2. 默认 OFF 的可选模块（默认构建不含）

`GO2CPP_WITH_CLI`、`GO2CPP_WITH_MCP`、`GO2CPP_WITH_APP`、`GO2CPP_WITH_BENTO`、
`GO2CPP_WITH_MEDIA`、`GO2CPP_WITH_LEVELDB`、`GO2CPP_WITH_SQLITE`、`GO2CPP_WITH_PICOQUIC`
（QUIC）、`GO2CPP_WITH_GO_API`、`GO2CPP_WITH_RELAY_TSAN`（默认 ON，见上）。

## 3. 默认 OFF 的调试/工具/构建开关

`GO2CPP_DEBUG_DUMP`、`GO2CPP_DEBUG_SOCKET`、`GO2CPP_REPLAY`、`GO2CPP_MIGRATION_API`、
`GO2CPP_DIAGNOSTIC`、`GO2CPP_DIAGNOSTIC_QUIC`、`GO2CPP_BUILD_ENHANCED`（一键预设：
DEBUG_DUMP + DIAGNOSTIC + REPLAY + MIGRATION_API）、`GO2CPP_ENABLE_LTO`、`GO2CPP_ENABLE_TSAN`、
`GO2CPP_BUILD_BENCHMARKS`、`GO2CPP_VERIFY_METRICS`、`GO2CPP_WITH_LEVELDB`。

## 4. 判定与建议

1. **默认构建是「核心网络/并发/存储库」**：tunnel/p2p/rpc/kv/distributed/relay 默认可用，
   而 app/bento/media/cli/mcp 默认关闭——与「库优先、应用可选」定位一致，**建议保持**；
2. **默认配置下的功能性缺口**（用户视角）：无 CLI、无 app 层、无媒体、无 bento、无 QUIC、
   无 SQLite/LevelDB —— 需要在 `docs/configuration.md` 与 README 给「默认能力矩阵」；
3. `GO2CPP_BUILD_ENHANCED` 已是「全功能调试预设」，建议在文档中作为「开发者快速全开」入口；
4. **下一轮**：运行时默认值（30+ 个 `Options` 结构体：超时/重试/缓冲/日志级别/TLS 校验）
   逐项审计，产出「默认值 vs 生产建议」对照表。

## 5. 结论

CMake 面矩阵完成（40+ option 全覆盖）；结论：默认配置合理（核心能力全开、重模块可选），
主要缺口是**文档未把「默认能力矩阵」写清楚**——并入 T3 文档同步。
