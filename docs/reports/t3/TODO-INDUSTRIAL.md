# 工业级验收 TODO：不严格模块补做清单（2026-11-18）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 判定标准（用户四维 + `ACCEPTANCE-TEMPLATE.md` 8 节）：
> ① 代码正确性缺陷清单；② 默认配置；③ 扩展性；④ 性能+安全优化；⑤ **public API 100% 覆盖矩阵
> （逐 API → 测试证据，缺失补测）**；⑥ 安全审计（6 项）；⑦ 用法+文档；⑧ 结论；
> 另：AGENT.md 六层测试（L1 功能/L2 边界/L3 错误/L4 并发/L5 性能/**L6 变异**）。

## 一、已达标（8 节 + API 矩阵 + 安全审计 + 正确性清单）

| 模块 | 报告 | 备注 |
|---|---|---|
| metrics | 10 节 | 42 API 矩阵、9 缺口补测（14 checks）、S1–S6 |
| relay | 10 节 | 20/20 API、6 项安全、5 条正确性 |
| platform | 8 节 | 49/49 API、12 项补测（39 checks）、P1×2/P2×4 |

## 二、不严格模块（16 个）→ 逐模块 TODO

> 「旧 7 项」= 默认配置/扩展性/性能/API 统计/用法/文档/结论——**缺**：正确性缺陷清单、
> 100% API 覆盖矩阵（逐 API 判定 + 补测）、安全审计、L6 变异。

| # | 模块 | 缺口（对照 8 节） | 补做 TODO | 量级 |
|---|---|---|---|---|
| 1 | concurrency | 旧 7 项；无正确性清单/无安全审计/无逐 API 矩阵（769 条目/365 去重）；无 L6 变异 | 补 3 节 + 逐 API 矩阵 + 缺测补测 + 变异（fiber/channel 各 1 条） | L |
| 2 | network | 旧 7 项；缺 3 节；ws/sse/http2 无基准 | 补 3 节 + API 矩阵 + 3 个基准 target + 变异 | L |
| 3 | tunnel | 旧 7 项；缺 3 节；85 声明仅统计 | 补 3 节 + API 矩阵（85）+ 变异 | M |
| 4 | rpc | 旧 7 项；缺 3 节；68 声明仅统计；`tcp_no_delay` 死字段 | 补 3 节 + API 矩阵（68）+ 修死字段 + 变异 | M |
| 5 | distributed | 旧 7 项；缺 3 节；108 唯一名仅判定 | 补 3 节 + API 矩阵（108）+ 变异 | L |
| 6 | p2p | 旧 7 项；缺 3 节；139 唯一名；中继吞吐未复测 | 补 3 节 + API 矩阵（139）+ 中继基准 + 变异 | L |
| 7 | storage | 旧 7 项；缺 3 节；253 public 仅统计 | 补 3 节 + API 矩阵（253）+ 变异 | L |
| 8 | logging | 旧 7 项；缺 3 节；101 唯一名 | 补 3 节 + API 矩阵（101）+ 变异 | M |
| 9 | debug | 旧 7 项；缺 3 节；190 唯一名；端到端 6 场景未跑 | 补 3 节 + API 矩阵（190）+ 端到端基准 + 变异 | L |
| 10 | bento | 旧 7 项；缺 3 节；434 public 仅统计；S1/S2 未低负载复测 | 补 3 节 + API 矩阵（434）+ S1/S2 复测 + 变异 | XL |
| 11 | media | 旧 7 项；缺 3 节；729 public 仅统计；examples 链接失败 | 补 3 节 + API 矩阵（729）+ 修 examples 链接 + 变异 | XL |
| 12 | app | 旧 7 项；缺 3 节；179 唯一名 | 补 3 节 + API 矩阵（179）+ 变异 | M |
| 13 | frame | 旧 7 项（93 行，仅 1 条 tests-only）；缺 3 节 | 补 3 节 + API 矩阵（小）+ 变异 | S |
| 14 | json | 旧 7 项 + 补充测试；缺安全审计/正确性清单；数组快路径回滚 | 补 2 节 + 四类错误路径测试 + 重做数组快路径 + 变异 | M |
| 15 | reflect | 旧 7 项（70 行）；缺 3 节 | 补 3 节 + API 矩阵（小）+ 变异 | S |
| 16 | config | 旧 7 项；缺 3 节；无 bench 目标 | 补 3 节 + bench target + 变异 | S |

## 三、跨模块 TODO（所有模块共享缺口）

| # | 项 | 说明 | 量级 |
|---|---|---|---|
| G1 | **L6 变异测试** | 目前仅 json 数组快路径做过（已回滚）、debug 4 条、rpc 3 条做过；其余模块基本没有。每个模块至少 1 个「改坏→红→还原→绿」（app/config 已补，2026-11-27） | L（按模块分摊） |
| G2 | **Windows 实机验证** | platform 明确未做 Windows 编译/运行；media 的 X11/音频在 Windows 无等价 | M |
| G3 | **性能 5 轮基线** | 部分模块引用历史数字（bento S1、network ws/sse/h2、config、storage persistence、p2p 中继、debug 端到端） | L |
| G4 | **示例覆盖** | examples/ 现有 15 个目录；p2p/distributed/debug/bento/config/reflect 无独立示例（部分有理由） | M |
| G5 | **正确性缺陷修复** | 见 `ISSUES-LEDGER.md`：P0 6 项 + P1 5 项（relay 90s、metrics 越界/UAF、relay 溢出、media 示例链接） | M |

## 四、执行顺序建议

1. **P0 修复批次**（ISSUES-LEDGER C1–C6）：relay 90s + metrics 越界/UAF + relay 溢出 + media 示例；
2. **小模块补 3 节**：frame/reflect/config/tunnel（4 个，各 1 轮）；
3. **中模块补 3 节 + API 矩阵**：rpc/logging/app（3 个，各 1 轮）；
4. **大模块**：concurrency/network/distributed/p2p/storage/debug（各 1–2 轮，含基准）；
5. **超大模块**：bento/media（各 2 轮，含低负载复测/examples 修复）；
6. **跨模块**：G1 变异（每模块 1 条）+ G2 Windows + G3 基准 + G4 示例。

## 大任务 4 遗留 TODO（2026-11-20 21:15）

- [x] **MinGW 的 exp/log 性能（9.4×/6.9×）**：不自行研发，**直接移植工业库实现**——候选：
  - **fdlibm**（Sun，freely redistributable，需带版权声明）：`__ieee754_exp`/`__ieee754_log` 纯 double 多项式，精度 ≤1 ULP；
  - **musl libm**（MIT）：`exp.c`/`log.c`，结构更现代（含 `exp2`/`log2`）；
  - 或 **ARM optimized-routines**（BSD）：SSE2/AVX2 版本，性能更好。
  移植后：`#if GO2CPP_CC_MINGW` 使用移植实现（MSVC 保留 UCRT std::exp/std::log，不降低 MSVC 性能），
  对拍 100 万随机点 + 边界（max_ulp ≤1）+ 性能 5 轮中位；验收标准「MinGW exp/log 相对 MSVC ≤2×」。
  - **已完成（2026-11-22，工作区 HEAD 91371a5，未提交）**：`src/math/exp_log.cpp` 移植 Sun fdlibm
    `e_exp.c`/`e_log.c`（经 FreeBSD msun 取用，版权声明原样保留；修改点见文件头），`math.hpp` 在
    `GO2CPP_CC_MINGW` 下把 `Exp`/`Log` 路由到 `detail::FdlibmExp/FdlibmLog`，MSVC/Linux 仍用 UCRT/libm；
    `src/math/math.cpp` 以 `#include "exp_log.cpp"` 编入（`cmake/` 不在本任务文件所有权内）。
  - **精度**：`tests/math/test_exp_log.cpp` 对 exp/log 各跑 100 万随机 double + 特殊值/边界（±Inf/NaN/±0/
    次正规/溢出下溢阈值/√2 与 1 附近），max_ulp：Linux GCC 13.3 = 1、MinGW 13.2 = 1、MSVC = 1
    （oracle：非 MSVC 用 80 位 `expl/logl` 再舍入，MSVC 用 UCRT；与 `std::exp/log` 第二参考也均 = 1）。
  - **性能（同机 Ryzen 9 8945HX；5 轮中位、轮间 CV ≤1.6%；输入域 exp∈[-5,5]、log∈[1e-3,1e3]）**：
    MinGW 移植后 exp **4.242 ns/op**、log **3.972 ns/op**；MSVC UCRT exp 2.475、log 2.967 ns/op →
    **1.71× / 1.34×，满足 ≤2×**。移植前 MinGW（libmingwex x87）同器 exp 31.520、log 24.370 ns/op，
    移植后 **7.4× / 6.1×** 加速。`go2cpp_math_test [math][bench]` 复测：MinGW exp 31.46→212.47 Mops/s、
    log 39.44→219.84 Mops/s；MSVC 331.35/309.74 Mops/s（移植前 321.99/297.90，无回退）。
  - **变异**：把范围归约系数 `kInvLn2` 由 1.4426950408889634 改为 1.4428390408889634 →
    ULP 测试红（`exp max_ulp=2`、`failures=1`）→ 还原后绿（`max_ulp=1`、`failures=0`）。
  - **构建**：Linux `.build-t4-linux`（CMake Release）`go2cpp_math_test` 0 error；MinGW
    `build-mingw13b`、MSVC `build-msvc` 同目标 0 error。
