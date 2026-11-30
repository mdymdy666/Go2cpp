# bento-standalone（bento_core 独立包）交付记录 — 2026-11-28

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **产物**：`/UserData/CodexWorkSpace/bento-standalone`（WSL 真树；**不是** Windows 旧副本）
- **来源**：`/UserData/CodexWorkSpace/Go2cpp` @ **`54e939b`**（`feat/isolated`）
- **命名空间**：**`g2cbento`**；头文件根 `include/g2cbento/`；`#include "go2cpp/` = **0**
- **口径**：bento_core 子集 = `frame` + `bwe_gcc` + `bandwidth` + `backoff` + `congestion` + `heartbeat`
  + 本地 detail（CRC-32/IEEE、大小端）。全模块裁剪未做，闭包与理由见 `bento-deps-2026-11-28.md`。

## 1. 目录与规模

```
bento-standalone/
├── CMakeLists.txt            # g2cbento 静态库 + 2 测试 + 3 示例 + install/export
├── include/g2cbento/net/*.hpp       6 个头（frame/bwe_gcc/bandwidth/backoff/congestion/heartbeat）
├── include/g2cbento/detail/         crc32.hpp / endian.hpp
├── src/g2cbento/net/*.cpp           6 个 TU
├── src/g2cbento/detail/crc32.cpp
├── tests/test_bc.cpp                B/C 4 类（1e6/随机/场景/混合）+ 帧用例
├── tests/test_core.cpp              bandwidth/backoff/heartbeat/congestion 冒烟
├── examples/{frame_roundtrip,bwe_trace,bwe_vs_bbr}.cpp
├── README.md  docs/README.md        # 用法、闭包与边界
└── build/                           # 验证产物（可删）
```

include+src **787 行**（上游 8 个文件 3,146 行 → 裁剪 + 等价重写）；测试/示例另计。

## 2. 命名空间与路径映射

| 上游 | 独立包 |
|---|---|
| `go2cpp::bento::net::X` / `go2cpp::bento::X` | `g2cbento::X` |
| `go2cpp::hash::Crc32` / `IEEETable` / `ByteSpan` / `AsBytes` | `g2cbento::detail::*` |
| `go2cpp::net::{Read,Write}BE{16,32}` | `g2cbento::detail::*` |
| `#include "go2cpp/bento/net/*.hpp"` | `#include "g2cbento/net/*.hpp"` |
| `#include "go2cpp/hash/crc32.hpp"`、`.../network/endian.hpp` | `#include "g2cbento/detail/*.hpp"` |

## 3. 验证（干净目录，可复跑）

```bash
cd /UserData/CodexWorkSpace/bento-standalone
rm -rf build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBENTO_BUILD_TESTS=ON -DBENTO_BUILD_EXAMPLES=ON
cmake --build build -j8
ctest --test-dir build --output-on-failure
```

实测（`54e939b` 源，2026-11-28）：

| 项 | 结果 |
|---|---|
| 配置 | `-- Build files have been written to: .../build`，无 warning/error（`grep -ciE "warning\|error"` = **0**） |
| 构建 | `[100%] Built target` ×6（`g2cbento`、2 测试、3 示例），0 error |
| ctest | **5/5 passed，0 failed**（3.37s） |
| B/C 测试 | `bento_test_bc` → **106,214 checks / 0 failures**（与主仓新测试同源同数字） |
| 组件测试 | `bento_test_core` → **77 checks / 0 failures** |
| 示例 | 3 个 example 均 exit 0：`frame_roundtrip`（64B 往返 + 视图）、`bwe_trace`（降速 15 次）、`bwe_vs_bbr`（GCC 17,908 B/s vs BBR 1,562 B/s） |
| include 检查 | `grep -rn '#include "go2cpp/'` = **0**；`grep -rn go2cpp`（include/src/tests/examples）= **0** |

## 4. 与主仓行为差异

- 帧编码/解码算法逐字节一致（同 20B 头 + CRC-32/IEEE），但 CRC 实现由 PCLMUL/SSE4.2 **降级为 256 项查表**：
  语义等价（1e6 编解码 + 10 万随机往返全过），性能非本题验收项（主仓 C 数字仍是硬件路径口径）。
- 其余 6 个组件为原样源码，仅命名空间/头文件路径改写；无逻辑改动（`git diff` 无法跨项目比对，等价性由 ctest 覆盖）。
- 未带 `protocol`/`channel`：其帧族语义与 link 强耦合，纳入会拖入 `error`/`crypto`/`relation`。

## 5. 风险 / 回滚

- 风险：独立包与主仓未来分叉（主仓改 `bwe_gcc`/`frame` 后不会自动同步）；CRC 性能不同口径。
- 回滚：独立项目为新增目录，删除 `/UserData/CodexWorkSpace/bento-standalone` 即完全回滚；主仓只新增
  `tests/bento/test_bwe_frame_bc.cpp`、`tests/bench/bento_bwe_frame_bench.cpp` 与文档，无生产代码改动。
- 下一步：若父任务需要「bento 全模块」独立包，须先裁 `platform + os + network` 三件套（预计 ≥3 万行）。
