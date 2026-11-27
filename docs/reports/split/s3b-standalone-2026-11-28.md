# S3b 完成报告：json 独立项目切割（2026-11-28）

> 主仓基线：`fac668f`（S3a 完成）；产出 **`/UserData/CodexWorkSpace/json-standalone`**（独立可编译运行）。
> 原则：P1 依赖闭包（json + error 最小集）/ P2 主项目先完成 / P3 门槛（S3a 报告）。

## 1. 独立项目结构

| 项 | 内容 | 规模 |
|---|---|---|
| `include/json/` | 23 个头（含 `error/legacy.hpp` 最小集、`platform/compiler.hpp` 宏子集、`type_id` uint32 回退） | 7,801 行 |
| `src/json/` | 8 个 cpp | 2,422 行 |
| `tests/` | 4 个（`test_json_parser`、`test_sax`、`test_cross_check`、`test_plugins`） | — |
| `examples/` | 3 个（`parse_demo`、`dump_demo`、`sax_stream_demo`） | — |
| `bench/` | `bench_json_vs_industry`（`JSON_BUILD_BENCH=ON`） | — |
| `docs/` | README / API / GUIDE / BENCH（4 篇）+ 根 README + `PROGRESS.md` | — |

## 2. 独立验证（本次亲自复跑，非转引）

命令与结果（干净目录 `/tmp/js-verify`）：

| 步骤 | 命令 | 结果 |
|---|---|---|
| 配置 | `cmake -S . -B /tmp/js-verify -DCMAKE_BUILD_TYPE=Release -DJSON_BUILD_TESTS=ON -DJSON_BUILD_EXAMPLES=ON` | **rc=0** |
| 构建 | `cmake --build /tmp/js-verify -j4` | **rc=0**（0 error） |
| 测试 | `ctest --test-dir /tmp/js-verify` | **4/4 passed**（`test_json_parser` 27,634 checks；`test_cross_check` 230,000 checks / **diffs=0**） |
| 示例 | `parse_demo` / `dump_demo` / `sax_stream_demo` | 前两者 **rc=0**；`sax_stream_demo` 需 stdin 输入（空输入输出 0 记录，符合预期） |
| 闭包门禁 | `grep -rn 'go2cpp::' include src tests \| grep -v 'go2cpp::json' \| wc -l` | **0**（零外部命名空间引用） |

## 3. 与主仓关系

- **导出副本，非删除**：主仓 `json` 模块保持原样（HEAD `fac668f`），独立项目是快照 + 裁剪；
- **版本指针**：主仓 commit `fac668f`（S3a 完成时）；独立项目 `PROGRESS.md` 记录；
- **后续同步策略**：主仓 json 继续演进，独立项目按里程碑同步（diff 查看 `include/json` 与 `include/go2cpp/json`）；
- **命名空间**：保持 `go2cpp::json`（最小改动），README 说明来源。

## 4. 未做与后续

| 项 | 状态 | 说明 |
|---|---|---|
| 性能基准重跑 | ⏳ | `BENCH.md` 引用主仓 S3a-3 数据（parse 0.328×/0.697×、dump 1.292×/1.304×）；独立项目可按 `docs/BENCH.md §3` 复跑 |
| `install(TARGETS)` / `jsonConfig.cmake` | ⏳ | 发布前补（`find_package(json)` 支持） |
| `JoinError` / `WalkErrors` / `errors` 移植 | ⏳ | error 最小集未含；按需补 |
| Windows 独立构建 | ⏳ | 未验证（MinGW 可试） |

## 5. 结论

**S3b 达成**：json 已从 Go2Cpp 剪出为**独立可编译运行的项目**——干净目录 `cmake`+`build`+`ctest` 全绿、3 个示例可跑、**零 `go2cpp::` 闭包外引用**。S4（复制到 hash/error/frame/net 等）可按此模板继续。
