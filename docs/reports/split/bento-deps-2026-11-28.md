# bento 依赖闭包分析（裁剪前置，2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树 / HEAD**：`/UserData/CodexWorkSpace/Go2cpp` / `54e939b`（`feat/isolated`）
- **命令**：`grep -rhn 'go2cpp::' include/go2cpp/bento src/bento | grep -oE 'go2cpp::[a-z_]+' | sort | uniq -c | sort -rn`

## 1. 全模块闭包（实测）

| 上游命名空间 | 引用数 | 需要的附属 |
|---|---|---|
| `go2cpp::bento` | 281 | 自身 |
| `go2cpp::net` | 74 | endian / socket / address |
| `go2cpp::error` | 68 | 错误码（link/http/omni 用） |
| `go2cpp::platform` | 67 | socket 选项 / 时钟 |
| `go2cpp::os` | 33 | 进程/文件（app 子库） |
| `go2cpp::hash` | 22 | crc32（帧）、sha256（file_transfer） |
| `go2cpp::http` / `sse` / `go` / `config` | 6 / 3 / 3 / 2 | HTTP/SSE 适配、go 兼容层 |

规模：`src/bento/**` + `include/go2cpp/bento/**` 共 **95 文件**；`src/bento` 38 个 TU（link.cpp 3,695 行、channel/omni/http/ws/keystore 均千行级）。
**结论**：全模块独立包必须连带 `platform + os + network + encoding + error`（≥3 万行、真实 socket/文件），
超出本轮 75 分钟预算与「干净构建 + ctest + 3 examples 全绿」的可验证范围。

## 2. 选定口径：`bento_core`（任务允许的降级路径）

按 `t2-module-4dim-gap.md §4/§5`，bento 的 B/C 缺口只在 **BWE/帧**；`media-standalone` 已带一份
`media_bento_core`（protocol/relation/congestion/bandwidth/fec/channel/bwe_gcc）。两者取一后选**独立 bento_core 包**：
不与 media 重复、且能把 B/C 主题（帧 + BWE）作为一等公民验证。

### 2.1 子集与闭包

| 上游 | 行数 | 上游依赖 | 本包处置 |
|---|---|---|---|
| `net/frame.{hpp,cpp}` | 369 + 425 | `hash/crc32`、`network/endian` | detail 等价替换 |
| `net/bwe_gcc.{hpp,cpp}` | 379 + 517 | 无（纯计算） | 原样 |
| `net/bandwidth.{hpp,cpp}` | 102 + 134 | 无 | 原样 |
| `net/backoff.{hpp,cpp}` | 113 + 84 | 无 | 原样 |
| `net/congestion.{hpp,cpp}` | 527 + 958 | 无 | 原样（BWE 的工业/同模块对照） |
| `net/heartbeat.{hpp,cpp}` | 205 + 106 | `<chrono>`（可注入时钟） | 原样 |
| `hash/crc32.cpp`（342 行，含 PCLMUL/SSE4.2） | 342 | `platform/compiler.hpp` | 重写 256 项查表 IEEE（~60 行） |
| `network/endian.hpp` | 213 | 无 | 重写 4 个 BE 读写（~40 行） |

合计 **include+src 787 行**（6 个 net 组件 + 2 个 detail），零 socket / 零线程 / 零平台层。

### 2.2 依赖替换的正确性约束

- `Crc32::ChecksumIEEE` + `Crc32::Update` 必须满足 `Update(crc(a), tab, b) == crc(a ++ b)`（帧头 16B + 载荷分段校验，
  `frame.cpp:204-211`）；独立包 `tests/test_bc.cpp` 的 10 万随机帧往返 + 1e6 编解码覆盖该等价关系。
- `ReadBE16/32`、`WriteBE16/32` 只被 frame.cpp 使用，按网络序实现，无需平台头。

## 3. 未纳入（明确边界）

`link`、`link_server`、`peer_hub`、`relay`、`channel`、`protocol`、`fec`、`http_server`、`ws_server`、
`keystore`、`omni_server`、`socks5`、`session_*`、`app/*`、`error/*`、`reflect/*`：
依赖 platform/os/network/encoding 或真实 socket，属于「bento 全模块裁剪」范围，本轮不做。
