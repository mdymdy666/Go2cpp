# frame-standalone（S4 第三模块切割）报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-28；产出：`/UserData/CodexWorkSpace/frame-standalone`（非 git 仓库，22 个源文件）
- 真树：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- 复制基准与验证 HEAD：`b0f1b6b39a65b3c80c770971874cced3e88630c9`（`feat/isolated`）

## 1. 结构

| 目录 | 内容 |
|---|---|
| `include/frame/` | frame_codec.hpp、error_bridge.hpp、detail/crc32_ieee.hpp（内置 CRC-32/IEEE） |
| `include/frame/error/` | error 最小集：error.hpp / code.hpp / error_local.hpp（header-only） |
| `include/frame/container/` | 仅 README：实测零引用，闭包为空 |
| `src/frame/` | frame_codec.cpp（唯一代码差异：CRC 调用改 `detail::Crc32Ieee`） |
| `tests/` | 4 类：test_frame_codec（验收/压测）、_extra（扩展边界）、_mutation（512 单比特）、_stream（随机切分） |
| `examples/` | encode_decode / stream_framing / error_recovery |
| 根与文档 | CMakeLists.txt（STATIC `frame` + INTERFACE `frame_header_only`）、bench/、docs（README/API/GUIDE）、PROGRESS.md、README.md |

## 2. 闭包裁剪

- 实际闭包 = **frame + error**。`container` 在 frame 全部源码/测试中零引用
  （`grep -rn 'go2cpp::container'` = 0），按 §2.0.1「按实际 import 修正」不纳入。
- 唯一跨闭包依赖 `go2cpp::hash::Crc32`（src/frame/frame_codec.cpp:27/94）：
  内置 `detail/crc32_ieee.hpp`（256 项查表，同一反射多项式 `0xEDB88320`、初值
  `0xFFFFFFFF`、结果异或），替换 2 行调用；黄金向量与 Python `zlib.crc32` 对拍通过。
- include 重写：`go2cpp/frame/` → `frame/`、`go2cpp/error/` → `frame/error/`。
- 门禁：`#include "go2cpp/` = **0**；闭包外 `go2cpp::` = **0**（仅 `frame`/`error`）。

## 3. 验证（干净目录，WSL2 GCC 13.3.0，Release）

- 配置 + 构建：0 error；1 条 GCC 13 `-Wnonnull` 第三方头误报 warning
  （`test_frame_extra` 的 `vector::assign`；测试/示例已移除 `-Werror`，保留告警）。
- `ctest --test-dir build --output-on-failure`：**4/4 passed**（0.70 s）。
- 断言：frame_codec **2,046,242 checks / 0 failures**（1e6 帧压测 2.83 Mframes/s）；
  frame_extra **436**；frame_mutation **57**（512/512 单比特翻转全部 `kChecksumMismatch`）；
  frame_stream **58,504**（1000 帧 / 19,199 次 Feed / 0 mismatch）。
- examples：**3/3 rc=0**（往返重编码一致；3 帧流式解码；四类畸形码 + 桥接 + Reset 恢复）。
- 源码变异：magic 校验改坏 → frame_codec_test **failures=7（红）**；还原 →
  **2,046,242 checks / 0 failures（绿）**。

## 4. 主仓

- 源码未改；仅新增本报告。工作区干净（仅既有未跟踪 `scripts/run_tunnel_pair.py`）。
- 同步策略：主仓 frame 变更后按 PROGRESS.md「同步清单」重跑；本副本非 git 仓库，不可 revert。
