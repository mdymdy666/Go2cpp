# net 二次滚动（阶段③，@ cd1dbb3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 输入：`docs/research/net-industry.md`（①）、`docs/research/net-gap.md`（②，N1–N7）。
- 滚动原则：**只做能进 L1/Ir 证据链、且不改协议语义**的项；每完成一项必须能给出「改前/改后」同窗口数字，
  否则不进 src。共享面（`socket.hpp`、`io.cpp`、`socket_compat.hpp`）本轮一律不动。

## 滚动后执行序列

| 轮次 | 项 | 动作 | 验收（同窗口） | 回滚 |
|---|---|---|---|---|
| R1（本轮） | N2+N3+N4 | 头解析单遍化：`memchr('\n')` 定行尾、行内 `memchr(':')`、value 位图表校验、`add_trusted` 免二次校验、`parse_method` 长度分派 | `--parse 1e6` 的 `ns_per_op` 下降；`a3_network_bench --parse` 指令数（objdump）下降；`test_http_e2e`/`test_network_cross` 全绿 | 单 commit revert |
| R2（本轮） | N5 | `Headers::get_view()` 零分配 + `StaticFiles` 4 处条件头改用 | 静态 N1 比值（5 轮中位）≤ R1 后数字且不退化；304/Range 行为测试绿 | 单 commit revert |
| R3（本轮，证据） | N1 | A/B 5 轮 × 20000 请求，go2cpp vs nginx 同窗口交替；`--parse` 5 轮中位 + CV | `NET_RATIO ≤ 1.1`；CV ≤ 5% | 无需回滚（仅测量） |
| R4（下轮） | N6 | `Socket::SendAllV` + `Response` 视图化，头/内存 body 一次 `writev` | 大 body（64 KiB）路径 syscall 数与吞吐 | 需要 `socket.hpp` 属主同意 |
| R5（下轮） | N7 | 16 KiB 读缓冲 + 单轮读预算 32（libuv） | 长头（8 KiB 头）与慢连接场景 P99 | 需要 `serve_connection` 回归 |

## 本轮裁剪理由（写进报告「未做」）

1. **N6 需要改 `Socket` 公共头**：`include/go2cpp/network/socket.hpp` 是 io/platform 两个 agent 近期改动面，
   本轮净收益（一次 memcpy）低于冲突风险；
2. **N7 没有证据**：现有 8 KiB 缓冲对 1 KiB 静态请求一次 recv 就够，长头场景在真实 A/B 里不出现；
   按「无证据不优化」留到有 P99 数据再做；
3. **HTTP/2 的 HPACK 动态表复用**已有独立实现（`src/network/http2`），不在 N1 静态路径上，不混入本轮；
4. **TLS 层**（`GO2CPP_WITH_TLS`）与静态 N1 无关，本轮 bench 构建 `-DGO2CPP_WITH_TLS=OFF` 与基线一致。

## 风险与对策

- **风险 1：`add_trusted` 放松头部校验** → 对策：解析器在调用前**必须**完成与 `valid_header_name`/`valid_header_value`
  等价的校验；用变异测试（注入空格头名、CTL 值）证明仍拒绝/丢弃；公共 `Headers::add` 路径完全不变。
- **风险 2：单遍扫描漏掉 CRLF 边界**（半包/粘包回归）→ 对策：`test_http_e2e` 的半包/流水线用例逐字节喂入；
  变异「把行尾判断改成 `\n` 单字节」应使粘包用例变红。
- **风险 3：`get_view` 返回悬垂视图** → 对策：文档注明「返回视图指向 Headers 内部存储，Headers 修改即失效」，
  静态路径只在本请求内使用；API 测试覆盖空值/缺失头。
