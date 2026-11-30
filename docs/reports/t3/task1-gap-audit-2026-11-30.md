# 大任务 1 未达标项审计（2026-11-30）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse` 核对，不是 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，开工 HEAD `4534ed0`；写作期间并行提交 `e4ab1c1`（container 交错槽否决）、`ae3126c`（本文件 112 行版被并行提交）、`be6ef87`（本报告终稿）。
> 性质：**只读**；未构建、未跑测试/bench、未改代码/测试/矩阵。开工 `git status --short`：`M include/go2cpp/container/flat_map.hpp`（他人）+ 2 个未跟踪文件，未触碰。
> 方法：只转引现有报告数字并保留其时点；口径冲突一律显式标注，不把「有测试/有 CV/有对照」当作「15 项全过」。
> 结论：严格按三件套 15 项，**0/32 全过**（`three-piece-audit-2026-11-29.md:71`）；按九阶段/D2 口径，**7 达标 + 9 接近 + 16 部分**（`nine-stage-final-2026-11-30.md:10-12`，但合计 34，见 R3）。**大任务 1 尚未验收通过**。
> **S 级执行（2026-11-30，HEAD `ae3126c` → `7ae9581`）**：R1/R2/R3/R10 已裁定关闭；R4–R6 旧值已在 TODO/终局报告同步；net/network 证据节见 `module/net.md` §9、`module/network.md` §12（net 无九阶段材料，1.0624× 系 network 错记，7 达标更正为 6）。

## ① 大任务 1 验收标准 checklist（逐条来源）

| # | 标准 | 量化判据 | 来源 |
|---|---|---|---|
| C1 | A 跨平台 | 所有模块 Windows 真实工作，或显式能力位 + 文档；无「从未编译」模块 | `docs/longrun/00-master-plan.md:13-18` |
| C2 | B 测试增强 | 每模块 4 类：①≥1e6 迭代 ②≥10 万固定种子随机 ③≥3 真实场景 ④混合 + 变异红绿 | `00-master-plan.md:20-25` |
| C3 | C 性能 | 5 轮中位 + CV<5% + 绑核 + 低负载 + 同窗 A/B；指令数/IPC/cache-miss；≥2 工业库×5 维 | `00-master-plan.md:27-32` |
| C4 | D 正确性 | 每模块 ≥3 轮不共享上下文审查；连续一轮无 P1+ | `00-master-plan.md:34-38` |
| C5 | 终局 D2 | 核心路径（≥1 主流程）**≤1.1×**，或差距 **≤2× 且有书面优化计划**；超出判未达 | `task1-forced-completion-plan.md:19-20`；`00-master-plan.md:40` |
| C6 | 四维矩阵 | 31/32/33 模块 × 4 维全 ✅、无 🟡/⏳，每格有证据 | `task1-forced-completion-plan.md:11-13,27-34`；矩阵 `:47-60` |
| C7 | 三件套 15 项 | 每模块 15/15：①分层图 ②所有权 ③拷贝 ④扩展点 ⑤objdump ⑥cachegrind ⑦18 类 ⑧L1 ⑨L2 ⑩L3 ⑪L4 ⑫L5 ⑬L6 ⑭CV ⑮2 库 5 维 | `three-piece-audit-2026-11-29.md:9-12`；`nine-stage-final:4` |
| C8 | 九阶段 | 每模块阶段①–⑤完成；总账 7 达标/9 接近/16 部分 | `nine-stage-final:6-14` |
| C9 | L1–L6 | L1 API+checks、L2 1e6、L3 10 万 seed、L4 3 场景、L5 混合、L6 变异 | `three-piece-audit:12` |
| C10 | ⑥⑦ + 交付 | cachegrind、18 类全表、example、bench 归档（nine-stage 的 ⑧⑨ 注解与三件套 ⑧=L1/⑨=L2 冲突，见 R10） | `nine-stage-final:38`；`todo:33-42` |
| C11 | 工程交付 | 全量 ctest 全绿 + flaky=0；9 个 standalone 同步九阶段改动 + whole-archive 复验 | `nine-stage-final:54-60`；`todo:6-19` |
| C12 | 不虚报 | D2 口径调整、L1 缺证据必须写进终局报告；未做模块保持 🟡 | `task1-forced-completion-plan.md:44-46` |

## ② 逐项状态（现有报告数字，不重跑）

### 2.1 四维矩阵 / 九阶段总账

| 判据 | 现状 | 判定 | 证据 |
|---|---|---|---|
| C1 A 跨平台 | 矩阵声称 32/32 ✅，但 tunnel Schannel 1,322 行零测试、platform 仅代码审查未实机、path Windows 分支未真机编译、net 无 Win 证据 | 🟡 弱证据 | `30-module-matrix.md:33,37,38,45` |
| C2 B 测试 | 矩阵声称 32/32 ✅；但 L6 变异 23✅/1🟡/**8❌**（concurrency/io/encoding/error/reflect/tools/frame/platform） | 🟡 | `three-piece-audit:67`；`frame.md:241`；`platform.md:186` |
| C3 C 性能 | 矩阵声称 32/32 ✅；但全项目工业 1.1× 仅 3 项胜出（bento HTTP/network N2/p2p STUN）；⑮ 1✅/5🟡/26❌ | 🟡 口径≠打赢 | `30-module-matrix.md:7`；`three-piece-audit:69` |
| C4 D 正确性 | 矩阵声称 32/32 ✅（3 轮 + P1 清零）；旧审计 11/15 模块 ≥3 轮、4 个仅 2 轮，时点不同 | 🟡 需复核 | `30-module-matrix.md:54,59`；`task1-completion-audit:55` |
| C5 D2 终局 | container find 2.13–2.56×、compress 速度 0.665/0.726×、bento 帧 2.61×、app 1.947×、tunnel 4.7× | ❌ 未达 | 见 2.3 |
| C6 矩阵 | 表体 **33 行**（含 log），汇总自称「32 模块行」，标题「31 模块」；汇总 32/32 四维 ✅ | ❌ 分母不成立，见 R2 | `30-module-matrix.md:1,13-45,47-60` |
| C7 15 项 | **0/32 全过**；最接近 rpc/network/p2p 缺 5 项；json/media 缺 5.5 | ❌ | `three-piece-audit:71` |
| C8 九阶段 | 7+9+18=**34**（media、kv/storage 重复），分母不是 32 | 🟡 口径 | `nine-stage-final:10-12` |
| C9 L1–L6 | L1 27✅、L2 29✅、L3 23✅、L4 26✅、L5 28✅、L6 23✅/8❌ | 🟡 | `three-piece-audit:62-67` |
| C10 ⑥⑦ | ⑥ 3/32、⑦ 3/32；⑧⑨ 未做 | ❌ | `three-piece-audit:60-61`；`nine-stage-final:38` |
| C11 全量 | 主构建 ctest **396/396**；flaky 0；裁剪仅 json/error 已提交，hash 未跟踪已验，余 6 个待做 | 🟡 | `nine-stage-final:54-56`；`dfaf577`/`e65bbea`；`docs/reports/split/hash-standalone-sync-2026-11-30.md:1-29` |

### 2.2 「7 个达标」模块的证据链缺口

| 模块 | 核心比值（达标证据） | 仍缺项 | 结论 |
|---|---|---|---|
| hash | SHA-256 **1.027× OpenSSL / 0.930× Go**，2,282.66 MiB/s CV 0.31%（`hash.md:223-232`） | ⑥ cachegrind（标 L2，`hash.md:204`）；examples（阶段 9，非三件套⑧，`:265`） | 1.5 项，核心达标 |
| compress | 压比 **1.0685×**、16 B **0.958×**（`compress.md:313-322`） | ⑥ 未跑（`:338`）；⑦ 无全表（待核）；⑮ 压缩 0.665×/解压 0.726× ❌（`:316-317`）；examples（阶段 9） | 3 项，核心部分达标 |
| kv（矩阵 storage 行，`libgo2cpp_kv.a`；同模块待核，见 R3） | Put **563.51 ns vs SQLite 660.51**；2 库×5 维（`storage.md:1234-1236`） | 5 轮 CV **11.06/17.85/7.24%**（`nine-stage-final:36`）；⑥ 只 I refs、⑦ 只 5/18（`storage.md:1235`） | 2 项 + CV 超线 |
| logging | **0.543× spdlog / 0.0037× glog**（`logging.md:830-831`） | ④ SinkRegistry、⑦ 后 13 类、⑫ 磁盘满（`:832-833`） | 1.5 项，核心达标 |
| net | N1 **1.0624×**（`nine-stage-final:24`） | 模块报告**无九阶段节**（`net.md` 仅 248 行，§8 为旧结论）；⑤⑥⑦⑮ 未见九阶段证据 | 4 项，**证据链缺失** |
| network | N1 **1.0987×**（贴线 0.13 pp，`network.md:666-679`） | ⑩ L3、⑪ L4、⑫ L5、⑮ 2 库×5 维均未做（`:670-674`） | 4 项，**仅单点达标** |
| media(SRTP) | SRTP **0.745× OpenSSL**；jitter 同功能 **0.513×/0.213×**（`media.md:944-969`） | ⑥⑦ 未做；⑩ 10 万种子未做（`:929`）；⑮ 第 2 库为参考实现（`:994`） | 2.5 项，子项达标 |

### 2.3 D2 超线项（核心路径 >1.1×）

| 项 | 当前值 | 标准 | 归因 | 证据 |
|---|---|---|---|---|
| container find 100k/1M | **2.13× / 2.56×**（1k 1.03×、10k 1.13×；交错槽试验 4.93×/6.37× 已回退） | ≤1.1× | C 超线 | `container.md:358-365,393-461`；`52e50b5` |
| container iterate | **0.81×** | ≤1.1× | 已达标 | `container.md:303` |
| tunnel 延迟 p50 | **6.838 → 0.520 ms**（增量 6.699 → **0.382 ms**，D2 ≤2× 达标；严格 3.8× 差值来自两跳回环建连） | ≤1.1×（或 ≤2×+计划） | **已关闭 @`2b91e4a`**（eventfd 唤醒替代 2 ms 轮询） | `tunnel.md §3.5`；R7 |
| bento 帧 | **2.61×**（对 protobuf；T2 记 2.68/2.52×） | ≤1.1×（D2 ≤2×+计划） | C 超线 | `three-piece-audit:38,94`；`t2-module-4dim-gap:44` |
| app | **1.947×** | ≤1.1×（D2 ≤2×+计划） | C 超线 | `three-piece-audit:94` |
| compress 速度 | **0.665× / 0.726×**（即慢 1.50×/1.38×） | ≤1.1× | C 超线 | `compress.md:316-317` |

### 2.4 9 个「接近」模块的缺口（nine-stage 口径）

> 缺口值取 `nine-stage-final:11`；与 three-piece 的 15 项缺口值不可比（rpc 4 vs 2.5、encoding 8.5 vs ~3），见 R11。
> ⑥⑦ 状态取 `three-piece-audit` 对应行；⑧⑨ 按三件套是 L1/L2（多已达标），example/bench 另计。

| 模块 | 缺口值 | ⑥⑦ 状态 | 其他关键缺口 | 证据 |
|---|---|---|---|---|
| error | 1.5 | ⑥🟡 ⑦✅ | ⑭🟡 ⑮🟡 | `three-piece-audit:20` |
| bufio | 2.0 | ⑥🟡 ⑦🟡 | ④🟡 ⑮🟡 | `:39` |
| reflect | 2.0 | ⑥❌ ⑦🟡 | ⑮🟡 | `:21` |
| rpc | 2.5 | ⑥❌ ⑦🟡 | ①③⑤🟡 ⑮❌ | `:49` |
| math | 2.5 | ⑥❌ ⑦🟡 | ④🟡 ⑫🟡 | `:31` |
| json | 2.5 | ⑥🟡 ⑦🟡 | ①⑤🟡 ⑮🟡 | `:45` |
| encoding | ~3 | ⑥❌ ⑦❌ | ①❌ ⑬❌ ⑭❌ ⑮❌ | `:23` |
| concurrency | 3.5 | ⑥🟡 ⑦✅ | ③④⑧⑭🟡 ⑮❌ | `:18` |
| media | 4.0 | ⑥❌ ⑦❌ | ④⑩⑪⑮🟡 | `:46` |

### 2.5 18 个「部分」模块的缺口（⑥⑦ + example/bench）

> 共性：⑥ cachegrind 与 ⑦ 18 类全表在 18/18 均未完成（`nine-stage-final:38` 自认）；example/bench 归档基本未做。
> 缺口值取 `three-piece-audit` 行尾；path 的「13」与逐项统计不符（≈2.0），见 R11。

| 模块 | 缺口值 | ⑥⑦ | example/bench | 其他关键缺口 | 证据 |
|---|---|---|---|---|---|
| io | 9 | 全缺 | 缺 | ①③⑤⑬⑭⑮ | `three-piece-audit:19` |
| tools | 4.5 | 全缺 | 缺 | ①③⑤⑭⑮ | `:22` |
| platform | 8 | 全缺 | 缺 | ①③⑤⑪⑬⑮ | `:26` |
| frame | 7 | 全缺 | 缺 | ①⑤⑬⑮ | `:35` |
| tunnel | 6 | 全缺 | 缺 | ④⑤⑪⑮ | `:44` |
| debug | 7.5 | 全缺 | 缺 | ①③⑤⑩⑮ | `:29` |
| app | 3 | 全缺 | 缺 | ③⑮ | `:43` |
| distributed | 4 | 全缺 | 缺 | ③④⑫⑭⑮ | `:30` |
| os | 7.5 | 全缺 | 缺 | ①③⑤⑭⑮ | `:32` |
| path | 13（疑笔误） | ⑥🟡⑦🟡 | 缺 | ④⑮ | `:33` |
| log | 8.0/15 | ⑥⑭⑮缺 | 缺 | ⑭⑮ | `30-module-matrix:29` |
| metrics | 5.5 | 全缺 | 缺 | ⑤⑦⑮ | `:41` |
| config | 10 | 全缺 | 缺 | ③⑭⑮ | `:34` |
| container | 5.5 | 全缺 | 缺 | ①②③⑤⑭ | `:28` |
| relay | 4.5 | 全缺 | 缺 | ③⑤⑭ | `:37` |
| rd_net | 4.5 | ⑥⑮缺 | 缺 | ①③⑦⑭ | `:27` |
| bento | 6.5 | 全缺 | 缺 | ①②③⑤⑮ | `:38` |
| storage | 6.5 | 全缺 | 缺 | ④⑩⑭⑮ | `:42` |

## ③ 必须修清单（阻塞大任务 1 验收）

| # | 模块/项 | 当前值 vs 标准 | 归因 | 成本 | 建议 | 证据 |
|---|---|---|---|---|---|---|
| M1 | **7 个达标模块证据链**（net 最重） | 见 2.2；**2026-11-30 核查**：net 无九阶段材料（`net-*` 三份研究实为 network），network 已有 §9/§10 两轮 | B 证据不足 | M | **net §9 已补（归属核查 + L1–L6 + 未做清单）；network §12 已补未做项复核**；剩余 L3/L4/L5/⑮ 归 M3 | `module/net.md` §9；`module/network.md` §12 |
| M2 | **container find 100k/1M** | 2.13×/2.56× vs ≤1.1×；交错槽 4.93×/6.37× 已回退 | C 超线 / A 试过否决 | L | 必须修：交错槽已否决（`52e50b5`），需新单访问方案（9–16 B/槽）+ 变异 + 四档复测；16 B 可能超 L3 | `container.md:393-461`；`e4ab1c1`/`52e50b5` |
| M3 | **network 非 N1 证据** | ⑩⑪⑫⑮ 未做 | A 未做 | M | 必须修：10 万 seed、3 场景、混合、libuv 运行时 5 维；否则「达标」只有单点 | `network.md:670-674`；2026-11-30 复核仍未跑，理由见 `network.md` §12 |
| M4 | **tunnel B2 credit 窗口** | 无按流 WINDOW_UPDATE；TODO 判 P1 | A 未做 / D 等级冲突 | M | 必须修（按用户/TODO 的 P1）：至少加会话级排队上限 + 拒绝新 OPEN；同时复核 P1/P2 等级 | `todo:47`；`tunnel.md:455,527`（报告判 P2/不修） |
| M5 | **裁剪同步 A4–A9 + A10 复验** | json/error 已提交、hash 已验未跟踪；余 6 个 standalone 未同步 | A 未做 | L | 必须修（用户明确入 TODO）：A4–A9 逐 standalone 同步 + ctest，A10 whole-archive 复验；A2 报告需先提交 | `todo:6-19`；`dfaf577`/`e65bbea`；split 报告 |
| M6 | **15 项/矩阵分母口径裁定** | 31/32/33/36 四个分母；15 项 0/32 与「7 达标」混用 | D 标准误解 | S | 必须修：在终局报告固定分母（建议 33 行含 log）、明确「7 达标」是 D2 子项达标而非 15 项全过 | `30-module-matrix.md:1,47`；`three-piece-audit:71`；`nine-stage-final:10-12` |

## ④ 可接受（降级）清单（「稍微降低要求」的理由）

| # | 项 | 当前 | 降级理由 | 证据 |
|---|---|---|---|---|
| A1 | **json dump** | **0.834×/0.909×**（低负载窗口） | 已翻案达标，nine-stage 的 1.296× 是旧值，关闭 | `json.md:505-555`；`3d2dbd6`/`4534ed0` |
| A2 | **media jitter** | **0.513×/0.213×**（同功能参考实现） | 已翻案；旧 1.793× 是 naive 非同功能对照，关闭 | `media.md:944-969`；`4c14c56` |
| A3 | **storage/config/rd_net CV** | 11.06/17.85/7.24%；5.06%；7.1% | 负载窗口 + 已给 best-of-N；作为已知限制登记，建议低负载 S 复测（不阻断） | `nine-stage-final:36-37`；`todo:29-31` |
| A4 | **⑥ cachegrind** | 3/32 | WSL2 无 `perf_event`（物理不可得）；D1/D8 已授权 callgrind/objdump/物理下限替代，裸机再补 L1 | `task1-forced-completion-plan.md:19,59`；`three-piece-audit:60` |
| A5 | **⑦ 18 类全表** | 前 5 类 + 部分下限 | 每模块 2–4 h、32 模块 >1 周；前 5 类已覆盖热点，收益递减 | `todo:37`；`logging.md:832` |
| A6 | **⑧ example / ⑨ bench 归档** | 多数未做 | 文档性交付，不影响核心比值与正确性判定；可并入文档总收 | `nine-stage-final:38`；`todo:39-40` |
| A7 | **media ⑮ 第 2 库** | 同功能参考实现（非工业库） | 已显式声明「不冒充库」；jitter 0.513× 有逐包对拍，可接受 | `media.md:942,994` |
| A8 | **compress 速度 0.665×/0.726×** | 慢 1.50×/1.38× | 在 D2「≤2× 且有书面计划」内；动态 Huffman 是压比达标的已知代价 | `compress.md:316-326` |
| A9 | **三件套 ①–④ 文档缺口** | ① 0✅/4🟡/28❌；③ 2✅ | 属文档性架构自检，不改变代码正确性；降级为「模块报告有依赖表/所有权表即可」 | `three-piece-audit:55-58` |
| A10 | **L1 perf 0/32** | 全项目 0 项 | WSL2 物理不可得，已标 L1-sim/L2；列为裸机前置条件，不阻塞 | `30-module-matrix.md:58,64` |

## ⑤ 待复核（数字过时 / 口径可疑）

| # | 疑点 | 冲突 | 建议 |
|---|---|---|---|
| R1 | 指定文件 `docs/reports/t3/t3-module-4dim-gap.md` **不存在** | **已裁定（2026-11-30）**：以 `docs/reports/t3/t2-module-4dim-gap.md` 与 `docs/reports/t3/t2-4dim-final-2026-11-29.md` 为准；`t3-` 前缀为笔误，本审计 2.3 的转引即来自 T2 两文件 | ✅ 关闭 |
| R2 | 模块分母 **31/32/33/36** | **已裁定**：固定 **33 行 = 32 模块 + log，kv 归 storage**；`30-module-matrix.md` 标题/注记/汇总与 `nine-stage-final` 注记已统一 | ✅ 关闭 |
| R3 | nine-stage **7+9+18=34** | **已重算**：唯一模块集 33 = 5 整模块核心比值达标（hash/compress/storage/logging/network）+ 1 子项达标（media，整模块仍接近）+ 2 微基准就绪（net/p2p）+ 8 接近 + 17 部分；旧 34 重复 media/storage 且漏 p2p | ✅ 关闭 |
| R4 | container 3.53×/3.04× | **已更新（2026-11-30）**：以 `container.md:358-365` 四档（1.02/1.15/2.13/2.56×）+ iterate **0.81×** 为准；TODO B1/B2 已改写 | ✅ 关闭 |
| R5 | json dump 1.296× | **已更新**：低负载 **0.834×/0.909×**（常规 0.850×/0.899×，`json.md:505-555`；`3d2dbd6`/`4534ed0`）；TODO B3 标完成 | ✅ 关闭 |
| R6 | media jitter 1.793× | **已更新**：同功能 **0.513×/0.213×**（`media.md:944-969`；`4c14c56`）；旧 1.793× 为非同功能对照，作废；TODO B4 标完成 | ✅ 关闭 |
| R7 | tunnel 延迟 6.80 vs 1.44 ms | 口径复核确认同机同窗仍 5.7×；根因 2 ms 轮询 | **已关闭 @`2b91e4a`**：p50 6.838→0.520 ms、增量 0.382 ms（D2 达标）；变异（禁用唤醒+2 ms）→ 4.596 ms 红 → 还原 0.491 绿 |
| R8 | bento 帧/app 超线 | bento 2.61× vs T2 2.68/2.52×；app 1.947× 无对照基线条目 | 补 5 维表与同窗证据，再判 D2 |
| R9 | storage「达标（有条件）」 | 同页 CV 11.06/17.85/7.24% 超 5%；best-of-5 是否算 ⑭ | 明确「best-of-N 仅作参考，不替换 5 轮 CV」 |
| R10 | three-piece 0/32 vs 7 达标 | **已裁定**：两套编号并列——九阶段①–⑤=步骤、三件套①–⑮=项；「7 达标」（更正后 6）仅指 D2 核心比值子项，≠15 项全过（严格 0/32）；`nine-stage-final` 顶部注记已写死 | ✅ 关闭 |
| R11 | path 缺口 13、encoding 8.5 vs ~3、rpc 4 vs 2.5 | three-piece 表内 path 逐项≈2.0，13 疑笔误；nine-stage 与 three-piece 缺口值口径不同 | 统一按 15 项重算缺口值，path 修正 | `three-piece-audit:33`；`nine-stage-final:11` |

## ⑥ 建议的下一步顺序

1. **S（先做，1 天内）**：M6 口径裁定 → 更新矩阵分母与 TODO 旧数字（R4–R6）→ storage/config/rd_net 低负载复测（A3）→ net/network 证据节（M1/M3 的文档部分）。
2. **M（本周）**：tunnel B2 P1（M4，先定级）→ network L3/L4/L5/⑮（M3）→ hash/compress/kv/logging/media 的 ⑥⑦⑧⑨ 补节（M1）。
3. **L（下周）**：container 新单访问布局（交错槽已否决）+ 四档复测（M2）→ 裁剪同步 A4–A9 + A10 复验（M5）。
4. **最后**：重跑全量 ctest + 更新终局报告；按 C5/D2 判「核心路径 ≤1.1×」；未达项保留在「已知限制」，不得写成达标。

---

## ⑦ 2026-11-30 收口（B1 撤销 / R 项关闭）

| 项 | 处理 | 依据 |
|---|---|---|
| **B1 rpc 64 B** | **撤销**：不再作为大任务 1 阻塞项，转 backlog | `task1-final` §7/§9 |
| R4 container | **已关闭**：container 定 `std::unordered_map`（1.0×、零依赖），旧 3.53× 数字作废 | `container.md`「最终选择」`fb712f2` |
| R5 json dump | **已关闭**：0.834×/0.909×（低负载窗口） | `json.md:505-555` |
| R6 media jitter | **已关闭**：0.513×/0.213×（同功能） | `media.md:944-969` |
| R7 tunnel | **已关闭**：0.382 ms（`2b91e4a`） | `tunnel.md §3.5` |
| R8 bento/app | **降级为观察项**：bento 0.802× 已达标；app 2.0287× 为代码级对照，待补同窗 | `bento.md §3.7` |
| R9 storage | **标注保留**：best-of-N 仅参考，不替换 5 轮 CV | `storage.md` |
| R11 path/rpc 缺口 | **待复核**（不阻塞；rpc 随 B1 撤销） | 本节 |
