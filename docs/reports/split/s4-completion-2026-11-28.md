# S4 完成报告：四个模块独立项目（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 依据 `docs/plans/module-split-plan.md` P1–P3 + 闭包表；主仓基线 HEAD 见本报告提交。
> 产出目录：`/UserData/CodexWorkSpace/{hash,error,frame,net}-standalone` + `json-standalone`（S3b）。

## 1. 四个独立项目验收

| 项目 | 规模 | 干净目录验证 | 闭包外引用 |
|---|---|---|---|
| **hash-standalone** | 35 文件（8 算法头 + 6 cpp + 4 类测试 + oracle tsv + 3 示例 + 3 文档 + bench） | cmake/build 0 error 0 warning；**ctest 1/1**；examples 3/3 rc=0；CRC32 20,303 MiB/s、SHA-256 448 MiB/s | `go2cpp::` 非 hash = **0** |
| **error-standalone** | 18 文件（7 error 头 + legacy.cpp + 2 TU/21 用例 + 3 示例 + 3 文档） | cmake/build rc=0；**ctest 2/2（0.29 s）**；error_test 68,724 checks/0；深 Join 100k 7.60 ms / 1M 77.24 ms；3 示例 rc=0 | `#include "go2cpp/` = **0**（18 处 legacy 自引用为设计） |
| **frame-standalone** | 22 文件（frame 头 + error 最小集 + 空 container 闭包 + 4 类测试 + 3 示例 + 3 文档） | cmake/build 0 error；**ctest 4/4（0.70 s）**；frame_codec 2,046,242 checks、mutation 57（512/512 单比特检出）、stream 58,504；3 示例 rc=0 | `#include "go2cpp/` = **0**、闭包外 = **0** |
| **net-standalone** | 88 文件（952 K 头 + 1.5 M 源；network 核心 + 调度器 + error + platform 全套 + 5 测试 + 3 示例 + 3 文档） | cmake/build OK（warnings=4）；**ctest 5/5**；tcp_echo 回显 25 B、udp_echo OK、protocol_parse decoded=3 failed=0；3 示例 rc=0 | `#include "go2cpp/` = **0**（21 处 `go2cpp/` 仅为注释路径） |

## 2. net 的闭包说明（如实）

- **实际闭包命名空间 15 个**：`net`(36) / `debug`(116) / `error`(37) / `platform`(28) / `log`(14) / `io`(12) / `sync`(11) / `core`(10) / `hash`(7) / `detail`(7) / `config`(7) / `scheduler`(4) / `hook`(4) / `fiber_local`(4) / `go`(3)——**全部代码已复制进 `include/net/` 与 `src/net/`**，因此是**自包含**的（`#include "go2cpp/` = 0）。
- **偏离与建议**：任务原设想「net + concurrency + error + platform」四命名空间；实际 net 还依赖 debug（日志/断言宏，116 处最多）、log、io、sync、core 等。建议后续用 **namespace alias** 把这些收敛到 `go2cpp::concurrency::*` / `go2cpp::platform::*`，使外部可见命名空间收敛（不阻塞切割完成）。
- **中文注释**：`include/net/io_backend.hpp` 等仍写「转发到 `go2cpp/network/io_backend.hpp`」——独立项目内这些是**旧路径注释**，不影响编译；建议后续统一改为 `net/` 路径。

## 3. json-standalone 完善（S3b 追加，`f5876fa`）

| 项 | 结果 |
|---|---|
| install/export + find_package | 安装 **30 文件**；consumer `find_package(json 1.0 CONFIG)` 链接 `json::json` + `json::header_only` → **rc=0** |
| bench 重跑（3 次 × 5 轮） | parse **0.377×/0.836×**、dump **1.263×/1.312×**（1 MB 1.310/2.047 ms） |
| Windows MinGW 13.2 | configure/build rc=0、**ctest 4/4**、install 30、consumer rc=0、3 示例 rc=0 |
| JoinError/WalkErrors | `legacy.hpp` 153→~330 行 + `test_error_graph`；变异 6 failures 红→绿 |

## 4. 结论

**S4 完成**：hash / error / frame / net 四个模块均已成为**独立可编译运行项目**（干净目录 cmake+build+ctest+examples 全绿、`#include "go2cpp/` = 0），加上 json-standalone 共 **5 个独立项目**。

**遗留（不阻塞）**：
1. net 命名空间收敛（namespace alias，建议）；
2. 各独立项目 `git init` + `v1.0.0` tag（用户决定）；
3. 独立项目 Windows 侧仅 json 验证过（hash/error/frame/net 未跑 Windows）；
4. `scripts/run_tunnel_pair.py` 仍未跟踪（保留/删除）。

## 5. 追加：concurrency-standalone 与 6 库共存验收（2026-11-28 12:15）

- **concurrency-standalone**（用户点名「最复杂的部分」）：53 头 + 16 源 + **14 tests** + 3 examples；
  命名空间 **`g2cconcurrency`**；`ctest 14/14`（84.61 s）；`nm` 中 `go2cpp::` = **0**。
- **命名空间隔离**：6 个项目全部改为 g2c 前缀（`g2cjson`/`g2chash`/`g2cerror`/`g2cframe`/`g2cnet`/`g2cconcurrency`），
  详见 `namespace-g2c-2026-11-28.md`。
- **6 库 whole-archive 链接**：**rc=0**（combo6 2.0 MB）——此前 `go2cpp::error/legacy` 的 multiple definition 彻底消失。
- **结论**：**6 个独立项目可同时引入**；S4 从原计划 4 个扩展到 6 个（含最复杂的调度器）。
