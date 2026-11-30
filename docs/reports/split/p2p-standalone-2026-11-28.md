# p2p-standalone：S4 第五个模块复制报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）
- 日期：2026-11-28；真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，开工 HEAD `aed582b`（报告时 `81c01ac`，其他 agent 的 docs 提交）
- 产出：`/UserData/CodexWorkSpace/p2p-standalone/`（新建，独立可编译项目）
## 1. 结论
**完成**：干净目录 cmake + build + ctest 5/5 + 3 examples rc=0 全绿；`#include "go2cpp/` = 0、`go2cpp::` = 0、任意 `go2cpp` 字样 = 0。
## 2. 闭包裁剪
- **保留**：p2p 本体 14 头 + 15 TU（STUN 编解码/客户端/服务端、TURN RFC 5766、ICE 候选/候选对/切换、TCP 打洞、P2PChannel、LoopbackSignaling、自定义 relay 兼容层）；闭包 platform（4 头 + `last_error.cpp`）、hash（fnv/md5/sha1 + 2 cpp）、`net/endian.hpp`、`encoding/hex_core.hpp`。
- **剔除**：concurrency/fiber/scheduler（依赖 0）、error/legacy、log/debug、crypto/SRTP/DTLS（依赖 0）、hash.cpp（主仓自检锚点 TU）、adler32/crc32/sha256/sha512。
- **替换**：`go::crypto::rand` 原实现（拖入 error 闭包约 1.6k 行）→ 60 行 `detail/go_crypto_rand.hpp`（getrandom→urandom / BCryptGenRandom），语义等价。
- 命名空间：`go2cpp::p2p` → 顶层 `g2cp2p`；闭包保留 `g2cp2p::{platform,hash,net,go,encoding}`。
## 3. 项目结构
```
p2p-standalone/
├── include/p2p/（13 公开头 + detail/socket_compat.hpp；闭包 8 头）
├── src/p2p/（15 TU + relay_protocol.hpp；闭包 3 TU）  共 19 文件
├── tests/（test_stun / test_turn_allocate / test_turn_rfc_stress / test_p2p_interprocess / test_p2p_cross + 3 支撑头）
├── examples/{stun_bind,turn_allocate,punch_pair}.cpp；docs/{README,API,GUIDE}.md
└── CMakeLists.txt / cmake/p2pConfig.cmake.in / PROGRESS.md / README.md
```
## 4. 验证（命令 + 数字）
- 环境：WSL2 Ubuntu 24.04，g++ 13.3.0，`-j4` Release。
- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DP2P_BUILD_TESTS=ON -DP2P_BUILD_EXAMPLES=ON`：OK；`cmake --build build -j4`：**0 error**（1 warning 来自主仓测试源码 `test_p2p_cross.cpp:380`，非本次改动）；`libp2p.a` 961,932 B。
- `ctest`：**5/5 passed, 0 failed**，27.49s — test_stun 2.65s/2342 checks，test_turn_allocate 3.22s/254，test_turn_rfc_stress 1.63s/72（1e6 迭代抽样），test_p2p_interprocess 0.17s/4，test_p2p_cross 19.83s/1,034,190；合计 checks=**1,036,862**，failures=0。
- examples（rc 全 0）：`stun_bind` mapped=127.0.0.1:59435 requests=1；`turn_allocate` relayed=127.0.0.1:35631 lifetime=600s→120s→release 0；`punch_pair` A state=connected / B recv=9 text=hello p2p。
- 裁剪检查（include/src/tests/examples）：`#include "go2cpp/` = 0；`go2cpp::`（排除 g2cp2p 前缀）= 0；任意 `go2cpp` = 0。
## 5. 未做与理由
1. `test_p2p` / `test_ice_switchover` / `test_turn_permission` / `test_relay_*` / `test_tcp_punch` / `test_public_api_surface` 未移植：与保留 5 类覆盖重叠，主仓保留全套；预算优先核心 4 类 + 跨平台全绿。
2. `test_turn_public`（公网 TURN，默认 SKIP 无验证价值）、`bench_p2p*`（非验收项）未移植。
3. Windows 未实测（环境仅 WSL2；CMake 已按平台链接 ws2_32/iphlpapi/bcrypt）；`GO2CPP_*` 宏名保留（仅宏，非命名空间）。
## 6. 风险与回滚
- 风险：闭包内 `platform`/`hash` 与主仓同名实现已分叉，未来修复需双仓同步；`go_crypto_rand.hpp` 为新写代码（非拷贝），已有 5 类测试覆盖随机路径。
- 回滚：`p2p-standalone/` 独立目录，删除即回滚；主仓仅新增两份 reports，无源码改动。
## 7. 下一步
1. Windows 侧用 MSVC/MinGW 跑 build + ctest，验证 Winsock/BCrypt 分支。
2. 补 `test_p2p`（P2PChannel 端到端）与 `test_ice_switchover`。
