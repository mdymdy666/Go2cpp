# S3b 完成报告：json 独立项目切割（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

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

## 6. 完善结果（2026-11-28 晚，S3b 补做四项）

> 验证环境：WSL2 Ubuntu 24.04 / GCC 13.3 / CMake 3.28.3（Linux）；
> Windows 11 / MinGW-W64 13.2.0（Brecht Sanders）/ CMake 4.1.0（`MinGW Makefiles`）。
> 独立项目根：`/UserData/CodexWorkSpace/json-standalone`（Windows 快照 `E:\CodexWorkspace\json-standalone`）。

### 6.1 install / export（`find_package(json)`）

`CMakeLists.txt` 新增 `install(TARGETS json json_header_only EXPORT jsonTargets ...)`
（`EXPORT_NAME` 固定为 `json` / `header_only`）、`install(DIRECTORY include/)`、
`install(EXPORT jsonTargets NAMESPACE json::)`、`cmake/jsonConfig.cmake.in` +
`configure_package_config_file`、`write_basic_package_version_file`（SameMajorVersion）。

验证（WSL）：

```bash
cmake -S . -B /tmp/json-inst-b -DCMAKE_BUILD_TYPE=Release -DJSON_BUILD_TESTS=OFF -DJSON_BUILD_EXAMPLES=OFF
cmake --build /tmp/json-inst-b -j4
cmake --install /tmp/json-inst-b --prefix /tmp/json-inst   # 30 个文件
```

最小消费者（`find_package(json 1.0 CONFIG REQUIRED)` + `json::json` + `json::header_only`）：

```text
consumer ok a=1 b=x ok=1 dump={"a":1,"b":"x","nested":{"ok":true}}
INNER_RC=0
```

Windows 侧同一流程：install rc=0（30 文件），consumer configure/build/run 均 rc=0。

### 6.2 bench 重跑（独立项目，3×5 轮 / `taskset -c 2`）

| 操作 / 输入 | 本项目中位 | RapidJSON 中位 | 比值 | CV（本项目/对标，3 次范围） |
|---|---:|---:|---:|---:|
| parse 77 B | 64.6 ns | 171.3 ns | 0.377× | 0.84–2.65% / 0.27–1.10% |
| dump 77 B | 203.5 ns | 160.2 ns | 1.263× | 0.58–2.35% / 0.33–3.37% |
| parse 1 MB | 1.310 ms | 1.570 ms | 0.836× | 0.90–2.27% / 1.44–1.87% |
| dump 1 MB | 2.047 ms | 1.561 ms | 1.312× | 1.32–5.55% / 1.42–4.78% |

3 次独立进程 × 每次 5 轮，取 3 个进程级中位的中位（抑制单窗口抖动）。
与 S3a-3（`b69f436`：0.328× / 1.292× / 0.697× / 1.304×）同量级；本项目绝对值
parse 1 MB 1.310 ms、dump 1 MB 2.047 ms，与主仓表 1.302 / 2.157 ms 接近。
比值差异主要来自对照侧窗口（本次 RapidJSON parse 1 MB 中位 1.570 ms vs 主仓 1.940 ms），
**不表示代码回退，两个窗口的绝对数字不混用**。

### 6.3 Windows 独立构建

- 快照：`E:\CodexWorkspace\json-standalone`（复制时排除 `build/`）；
- 构建：`cmake -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DJSON_BUILD_TESTS=ON -DJSON_BUILD_EXAMPLES=ON`；
- 结果：configure rc=0 / build rc=0 / `ctest` **4/4 passed**（`test_cross_check`
  因 Windows 侧缺 nlohmann/rapidjson 头被 CMake 跳过，属预期）+ 3 个示例 rc=0；
- 失败定性：**0 个功能失败**；唯一未执行项是 `test_cross_check`（环境缺三方头，非代码缺陷）。

### 6.4 `JoinError` / `WalkErrors` 移植

- `include/json/error/legacy.hpp` 由 153 行扩到约 330 行，新增：`ErrorVisitResult` /
  `ErrorVisitor` / `WalkErrors`、`JoinError`（换行展开嵌套 Join、`UnwrapAll`、`AddError`）、
  `Join` 工厂、`errors::` 命名空间、`AsMutable` / `errors_is` / `errors_as`；
- 新增 `tests/test_error_graph.cpp`（7 组测试、约 40 断言），已注册进 CTest；
- Linux `ctest` **5/5 passed**（含 `test_cross_check`），Windows **4/4 passed**；
- 变异验证：把 `JoinError::Message` 的换行改为 `" | "` → `test_error_graph` 报
  **6 个 failure**；还原后 `all checks passed`。

### 6.5 结论

四项完善全部完成：安装/导出可用、bench 已在新窗口重跑、Windows 独立构建全绿、
错误图 API 已移植并有测试与变异证据。独立项目当前状态 = S3b 主体 + 上述四项；
风险仅剩「Windows 缺三方头导致 cross_check 跳过」「无 reflect 的 TypeIdOf 回退」等
已记录项，无新增 P0/P1 问题。
