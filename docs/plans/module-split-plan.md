# 模块切割计划（2026-11-28 起，无人值守长期任务）

> 用户指令（2026-11-28 09:00）：**接下来一段时间无人值守**；在确保大任务 1 完成后、完成一次额外滚动验证，
> 自行准备模块切割工作——再走一遍**解耦 + 性能优化 + 现实多场景功能增强 + 插件灵活化 + 正确性验证 + 文档同步**，
> 最后成为**一个单独的可编译运行的项目**。
> 目标记录：`goal-8dc42a9e-9dfb-4d89-b4d3-998160e53366`（max 200 轮）。

## 0. 阶段总览

| 阶段 | 内容 | 退出条件 |
|---|---|---|
| **S1 大任务 1 收尾** | B 剩 bento ④、C 剩 5 模块 CV | 矩阵 A/B/C/D 全 32/32 ✅ |
| **S2 额外滚动验证** | 全量 ctest + quick_regression + 五维抽查 + Windows 子集 | 378 全绿 + guardrail 全过 + 无回归 |
| **S3 切割试点（json）** | 解耦 → 独立骨架 → 性能 → 多场景 → 插件 → 正确性 → 文档 | 独立项目可编译运行 + 测试全绿 |
| **S4 复制到其他模块** | 按 json 模板剪出 hash/error/frame/container 等（视时间） | 每个独立项目可编译运行 |

## 1. 试点选择：为什么是 json

- **自包含度高**：解析/序列化核心不依赖网络/线程/文件系统（仅 `error`/`reflect` 轻依赖）；
- **有工业对照**：已与 nlohmann/RapidJSON 对比（0.72–0.86× vs nlohmann；2.13–3.65× vs RapidJSON）——**优化空间明确**；
- **插件化天然**：编码器（UTF-8/转义策略）、压缩（zstd/zlib 可选）、allocator、自定义类型注册都是可插拔点；
- **多场景**：DOM/SAX/流式解析、大文件、错误恢复、NDJSON——现实场景丰富；
- **已有 4/4 测试 + 变异证据**：迁移成本低。


## 2.0 切割原则（用户 2026-11-28 10:05 补充，强约束）

| # | 原则 | 说明 |
|---|---|---|
| **P1** | **切割可附带依赖闭包** | 不追求「纯单模块」。例：`net` 可带上**调度器**（go2cpp::concurrency 的 scheduler/fiber），`json` 带 `error` + `reflect` 最小集，`hash` 带 `error`，`frame` 带 `error` + `container`，`storage` 带 `error` + `container`。闭包内的模块**一并剪出**（可裁剪到最小子集），保证独立项目可编译运行 |
| **P2** | **所有改动先在主项目完成** | 可扩展性接口、性能优化、多场景增强、插件化改造、正确性验证、文档——**全部先在 `/UserData/CodexWorkSpace/Go2cpp` 内落地、提交、跑绿**，然后才执行切割（复制/裁剪）。**禁止边切边改**（会失去主项目回归保障） |
| **P3** | **切割前的主项目门槛** | ①全量 ctest 378 全绿；②`quick_regression.sh` 7 项全过；③所有改动已 commit、工作树干净（除未跟踪 `scripts/run_tunnel_pair.py`）；④矩阵四维 32/32。不满足不切 |

## 2.0.1 候选模块的依赖闭包（初版，按实际 import 修正）

| 主模块 | 推荐附带 | 理由 |
|---|---|---|
| **json** | error（必需）、reflect（可选，做类型注册时需） | 解析错误用 error；类型注册可走 reflect 适配层 |
| **hash** | error（小） | 校验失败返回错误 |
| **frame** | error、container（小） | 帧编解码错误码、容器 |
| **net** | **concurrency（调度器/fiber）**、error、platform（socket 抽象） | 网络 I/O 依赖调度器与平台抽象 |
| **container** | error（小） | 分配失败错误 |
| **error** | 无 | 最底层 |
| **storage** | error、container、platform（文件） | KV 依赖 |
| **media** | error、frame（RTP）、concurrency（jitter 定时） | 媒体链路 |

## 2.1 修订后的 S3 流程

### S3a · 主项目内准备（不切割，先改）
1. **可扩展性/插件化接口**：在 `include/go2cpp/json/plugins.hpp` 落地 `IJsonCodec` / `ICompressor` / `IAllocator` / `TypeRegistry`（主项目内可实现 + 单测）；
2. **性能优化**：数字解析快路径 / 字符串扫描优化 → 与 RapidJSON 比值从 2.13–3.65× 降到 **≤2×**（5 轮 CV<5%，cachegrind Ir 记录）；
3. **多场景增强**：SAX/回调 API + 流式大文件（内存有界）+ 错误恢复（kCollect 已有，补文档与示例）；
4. **正确性**：与 nlohmann/RapidJSON 随机 10 万对拍 + 3–5 条变异；
5. **文档**：主仓 `docs/modules/json.md` 同步；`module-split-plan.md` 记录「已具备切割条件」；
6. **提交**：每项独立 commit + 全量 ctest 全绿 + guardrail 全过（P3 门槛）。

### S3b · 切割（复制/裁剪，不改逻辑）
1. 在 `/UserData/CodexWorkSpace/json-standalone` 新建干净目录；
2. **复制依赖闭包**：json 源码/头 + error（+ reflect 最小集，若用）——裁剪掉闭包外引用（`grep` 验证零外部依赖）；
3. 独立 CMake（C++17，header-only + 可选静态库）、tests（移植 4/4 + 对拍）、examples（3 个）、bench（对比三库）、docs（README/API/GUIDE/BENCH）；
4. 干净目录 `cmake -S . -B build && cmake --build build && ctest` 全绿 + examples rc=0；
5. 主仓记录切割结果（指针 + 版本/commit）与主线关系（后续同步策略）。

### S4 · 其他模块
按 §2.0.1 闭包表逐个剪（hash → error → frame → net+调度器 …），每个独立项目重复 S3b 步骤；主仓保留原模块（切割是「导出副本」，不是删除）。

## 2.2 原始 S3 步骤（保留参考）：S3 详细步骤（json 切割）

### 2.1 依赖分析（先做）
```bash
cd /UserData/CodexWorkSpace/Go2cpp
grep -rn '#include "go2cpp/' src/json/ include/go2cpp/json/ | grep -v 'json/' | sort | uniq -c | sort -rn
grep -rn 'go2cpp::' src/json/ include/go2cpp/json/ | grep -oE 'go2cpp::[a-z_]+' | sort | uniq -c
```
产出 `docs/reports/split/json-deps.md`：依赖模块清单 + 可剥离性判定（必须/可选/可内联）。

### 2.2 解耦
- **error**：若只用到 `go2cpp::error::Error`/`Status`，在独立项目内**内联一个轻量 error**（≤200 行），或把 error 一并剪出；
- **reflect**：若用于字段映射 → 改为**可选适配层**（`json_reflect_adapter.hpp`），核心不依赖 reflect；
- **container/string**：用 `std::` 替代或内联 tiny 版本；
- 目标：**核心 `json_core` 零外部依赖**（仅 C++17 标准库）。

### 2.3 独立项目骨架
```
json-standalone/
  CMakeLists.txt            # C++17, header-only + 可选编译库
  include/json/{parser,serializer,value,error,codec}.hpp
  src/                      # 若做编译库
  tests/                    # 单元 + 对拍 + fuzz harness
  examples/                 # 3 个最小示例（解析/序列化/流式）
  bench/                    # 对比 simdjson/nlohmann/RapidJSON
  docs/{README,API,GUIDE,BENCH}.md
  .github/workflows/ci.yml  # 可选
```

### 2.4 性能优化（有工业对照）
- 目标：vs RapidJSON 从 2.13–3.65× **降到 ≤2×**（D2 口径）；
- 手段（按架构>汇编顺序）：① 减少临时分配（arena/string_view）② SIMD 跳过空白/字符串扫描 ③ 数字解析快路径（已有）④ 避免 double 转换；
- 每步 5 轮 CV<5% + 记录 Ir（cachegrind）。

### 2.5 多场景功能增强
- **DOM**（现有）+ **SAX/回调**（新增）+ **流式**（NDJSON 大文件，现有部分）；
- 大文件（≥1 GiB 流式，内存有界）、错误恢复（`kCollect`）、JSON Pointer / Patch（RFC 6901/6902，可选）；
- 每场景一个测试 + 一个示例。

### 2.6 插件化
- **Codec 插件**：`IJsonCodec`（UTF-8/UTF-16 转码、转义策略可换）；
- **压缩插件**：`ICompressor`（zlib/zstd 可选，默认无）；
- **Allocator 插件**：`IAllocator`（arena/pmr）；
- **类型注册**：`TypeRegistry`（自定义类型 ↔ JSON，类似 reflect 但解耦）；
- 用 `std::function`/虚接口 + 工厂注册；提供 2 个内置实现 + 1 个自定义示例。

### 2.7 正确性验证
- 移植现有 4/4 测试（含 1e6 压测、10 万随机、3 场景、混合+变异）；
- **对拍**：与 nlohmann/RapidJSON 随机输入 10 万次逐一比对；
- **fuzz**：libFuzzer harness（可选，若环境有 clang）；
- **变异**：核心解析分支 3–5 条红绿。

### 2.8 文档同步
- `README.md`（定位/安装/快速开始/性能表/与 Go2Cpp 关系）；
- `API.md`（逐 API + 示例）、`GUIDE.md`（场景指南）、`BENCH.md`（对比数据 + Ir）；
- 在 Go2Cpp 主仓 `docs/plans/module-split-plan.md` 记录切割结果与指针。

### 2.9 独立可编译验证
```bash
cd /UserData/CodexWorkSpace/json-standalone
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build            # 全绿
./build/examples/parse_demo       # rc=0
./build/bench/bench_json          # 5 轮 CV
```

## 3. 无人值守纪律

- 定时任务 **40 分钟/轮，不停止**（唯一停止：goal 完成或用户指示）；
- 每轮：查残留进程（0）→ 推进 1 项 → 更新 `10-progress.md` + 矩阵 → 指名提交；
- 并行 ≤3（用户已授权加大时按需 5–6，但文件隔离）；
- 共享文件（矩阵/台账）主 agent 串行；提交前 `git diff --cached --stat` 复核；
- 失败如实记录（不写成通过）；bench 必给 loadavg/CV；
- 连续 3 轮零进展 → 换方法/降级子项继续，不停止。

## 5. 执行结果（2026-11-28）

| 阶段 | 状态 | 产出 |
|---|---|---|
| **S1 大任务 1 收尾** | ✅ 完成 | 四维 32/32（`s1-completion-2026-11-28.md`） |
| **S2 滚动验证** | ✅ PASS | Linux 378/378 + guardrail 7/7；Windows 269/1（仅环境性，`s2-windows-final-2026-11-28.md`） |
| **S3a 主项目内 json 增强** | ✅ 完成 | type_id/plugins/性能/SAX/对拍（`s3a-completion-2026-11-28.md`） |
| **S3b json 切割** | ✅ 完成 | `json-standalone`（ctest 4/4、零闭包外引用，`s3b-standalone-2026-11-28.md`） |
| **S4 其他模块** | ✅ 完成 | `hash-standalone`、`error-standalone`、`frame-standalone`、`net-standalone`（`s4-completion-2026-11-28.md`） |

**5 个独立项目**（`/UserData/CodexWorkSpace/*-standalone`）均通过干净目录 `cmake + build + ctest + examples` 验证，`#include "go2cpp/` = 0。

**遗留（不阻塞）**：
1. `net-standalone` 命名空间收敛（15 → 4，namespace alias；`net-deps-2026-11-28.md` 已记录）；
2. 各独立项目 `git init` + `v1.0.0` tag（用户决定）；
3. hash/error/frame/net 的 Windows 独立构建（仅 json 验证过）；
4. `scripts/run_tunnel_pair.py` 未跟踪（保留/删除待定）。

### 追加（2026-11-28 12:15）：concurrency 独立切割 + g2c 命名

- 用户点名「调度器是最复杂的部分」→ 新增 **concurrency-standalone**（53 头/16 源/14 tests/3 示例，`g2cconcurrency`）；
- 用户决策「命名空间要修改一下」→ 6 个项目统一为 **g2c 前缀**（`g2cjson`/`g2chash`/`g2cerror`/`g2cframe`/`g2cnet`/`g2cconcurrency`），
  依据工业界惯例（nlohmann::json、rapidjson:: 的唯一前缀）；
- **6 库 whole-archive 链接 rc=0**（不再有 multiple definition）；报告：`namespace-g2c-2026-11-28.md`。
