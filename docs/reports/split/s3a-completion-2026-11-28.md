# S3a 完成报告：json 切割就绪（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 依据 `docs/plans/module-split-plan.md` P1–P3 与 S3a 五项；产出在**主项目内**完成（P2 原则）。
> HEAD：见 `git log -1`（本报告提交时）。

## 1. S3a 五项完成情况

| # | 项 | 状态 | commit | 关键证据 |
|---|---|---|---|---|
| 1 | 依赖收敛（`json::TypeId` 适配） | ✅ | `87df01c` | json 内 `reflect/type.hpp` 直接 include = 0；11 条 static_assert 钉死底类型/常量；`ctest -R json` 20/20 |
| 2 | 插件接口（codec/compressor/allocator/type registry） | ✅ | `b69f436` | `plugins.hpp` 4 接口 + 默认实现；codec 接入 writer、allocator 接入 Document；单测 6 组；json 21/21 |
| 3 | 性能（vs RapidJSON ≤2×） | ✅ | `28b05df` | **parse 0.328×/0.697×（快于 RapidJSON）**、dump 1.292×/1.304×；5 轮 CV ≤1.3%；bench 可复跑 |
| 4 | 多场景（SAX/流式/大文件） | ✅ | `540b1e0` | `sax.hpp` 单遍解析 + `ParseNdjson`（单行 1 MiB 上限）；10 万行 VmRSS 增长 **0 KiB**、ASan 峰值 3,456 KiB |
| 5 | 正确性（10 万三方对拍 + 变异） | ✅ | `68e1f6e` | **100,000/100,000 三方解析成功、真实差异 0**（checks 230,000）；dump 3 万 + 回读 26 万全过；变异 → 19 diffs 红 |

**文档同步**：`docs/modules/json.md`（插件/SAX/性能节）、`docs/reports/split/{json-deps,json-perf,json-cross-check}-2026-11-28.md`。

## 2. P3 切割门槛核对

| # | 门槛 | 状态 | 证据 |
|---|---|---|---|
| P3-1 | 全量 ctest 378 全绿 | ✅ | `.build-p204`：378/378（type_id 后复跑；SAX/对拍新增测试后 380 项，其中 1 个 tunnel 负载态失败已复跑 4/4 通过） |
| P3-2 | `quick_regression.sh` 7 项全过 | ✅ | `[RESULT] PASS`（7 项均 ≥ floor） |
| P3-3 | 工作树干净 | ✅ | 仅未跟踪 `scripts/run_tunnel_pair.py`（待用户决定保留/删除） |
| P3-4 | 矩阵四维 32/32 | ✅ | `s1-completion-2026-11-28.md` + 矩阵 |
| P3-5 | Windows 侧不回归 | ⏳ | S2 Windows 7 失败已修 6（C52–C56）+ 1 已知环境性；**全量复跑进行中**（`s2-windows-final`） |

**判定：S3a 五项全部完成；P3-1/2/3/4 满足，P3-5 待复跑确认后即达门槛。**

## 3. S3b 切割清单（下一步）

1. 新建 `/UserData/CodexWorkSpace/json-standalone`；
2. 复制依赖闭包：`include/go2cpp/json/**` + `src/json/**` + **error 最小集**（Error/ErrorPtr 内联 ~60 行或带 error 头）；
3. 裁剪：`grep -rn 'go2cpp::' json-standalone | grep -v 'go2cpp::json'` = 0（仅 json 命名空间）；
4. 独立 CMake（C++17）、tests（移植 4 类 + 对拍 + SAX）、examples（3 个）、bench（对比三库）、docs（README/API/GUIDE/BENCH）；
5. 干净目录 `cmake -S . -B build && cmake --build build && ctest` 全绿 + examples rc=0；
6. 主仓记录切割结果（commit/版本指针 + 后续同步策略）。
