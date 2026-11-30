# net-standalone 九阶段同步报告（2026-11-30）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）
- 主仓：`/UserData/CodexWorkSpace/Go2cpp` @ `feat/isolated` / `19c496a`（非 E: 旧副本）；目标：`/UserData/CodexWorkSpace/net-standalone`（非 git）。
- 范围：`182643b..19c496a` 对 `src/network/` 的 4 个 perf commit。
## 1. 范围判定（关键）
| 主仓改动 | 落点 | 处理 |
|---|---|---|
| `004a71d`/`eee765b`：http 单遍头解析、`get_view`/`add_trusted`、`to_string_into` | 无 | 不移植：闭包按设计剔除 http/http2/ws |
| `102142f`：epoll 批量 256→1024 | `io.cpp` / `io_backend.cpp` | 同步 |
| `9e7f089`：零超时探测替代 ET re-arm | `io.cpp` | 同步 |
归一化（`go2cpp::`→`g2cnet::`、include→`net/`）后 diff：两文件与主仓**改前版本逐字节一致**，差异恰为 11+1 个 hunk，无历史漂移。HTTP 若移植需连带 `bufio_socket`/`socket_stream` 约 5k 行闭包外代码，超出授权。
## 2. 同步内容
- `src/net/io.cpp`（+35/−8）：`fast_wakes`+`kFastWakeLimit=4`；粘性 `pending_read`；零超时 poll 探测；`timer_advanced` 仅更早 deadline 才 tickle；两个批量 256→1024。
- `src/net/io_backend.cpp`（+2/−2）：`kMaxEvents=1024`，`epoll_event events[]` 去值初始化。
- `tests/test_io_fastpath.cpp`（新增 101 行）：4096 字节常驻可读下逐字节 `WaitFor(kRead)` 全 ready 不丢唤醒；空管道 30 ms 超时返回 `kTimeout`。
## 3. 验证（可复跑）
```bash
cd /UserData/CodexWorkSpace/net-standalone
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DNET_BUILD_TESTS=ON -DNET_BUILD_EXAMPLES=ON
cmake --build build -j4 && ctest --test-dir build --output-on-failure
```
- CMAKE/BUILD/CTEST rc=0；**6/6 passed**（0.11 s，含新测试）；examples **3/3 rc=0**（`protocol_parse decoded=3 failed=0`）。
- warning 4 条均为既有 `winsock_init.hpp`；`#include "go2cpp/` 门禁 = 0。
## 4. 性能与变异（`taskset -c 0`，20 万次常驻可读 `WaitFor`，3 轮）
- `kFastWakeLimit=4`：**694.0/698.3/697.3 ns/op**（ready=200000/200000）；变异为 0：1804.5/1806.3/1713.0 ns/op → 快路径 **≈2.6×**。主仓 `request_parse` 247.53/257.54 ns 属 HTTP，本项目无该目标，不可比。
- 正确性向变异 `force_rearm=true→false` 仍全绿（`update_interest_locked` 仍 MOD，属安全兜底非不变量），故改用上述性能变异（红→还原绿，变异点即优化点）。
## 5. 未做 / 风险 / 下一步
- 未做：HTTP 九阶段（无落点，需产品决策扩容闭包）；主仓 `test_io_a2` 的 5,134,258 checks 未移植（依赖 hook/test_support）。
- 风险：低（加速路径带 safe fallback）；回滚 = 还原两文件，备份在 `/tmp/net_sync/*.bak`。
- 下一步：父 agent 决策是否给 net-standalone 扩容 http；不扩容则 A5 的 HTTP 项应改派给含 http 的 standalone。
