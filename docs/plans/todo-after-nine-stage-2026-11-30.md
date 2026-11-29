# 九阶段之后的 TODO（2026-11-30）

> 用户指令（2026-11-30）：「这个 container find 应该是可以优化到和标准库差不多的。先把裁剪加入 TODO。对能大任务 1 阶段，能达标的必须全部达标」。
> 本文件是**执行清单**，每项有验收标准与当前状态。

## A. 裁剪同步（用户明确要求入 TODO）

| # | 任务 | 验收 | 状态 |
|---|---|---|---|
| **A1** | 把主仓九阶段改动同步到 `json-standalone` | 同步后 clean build + ctest + examples 全绿 | 待做 |
| **A2** | 同步到 `hash-standalone` | 同上 | 待做 |
| **A3** | 同步到 `error-standalone`（`context.hpp`/`ErrorScope Merge`） | 同上 | 待做 |
| **A4** | 同步到 `frame-standalone`（`FrameView`/`SplitFrames`/`EncodeInto`） | 同上 | 待做 |
| **A5** | 同步到 `net-standalone` | 同上 | 待做 |
| **A6** | 同步到 `concurrency-standalone`（`select` vtable/`channel_data_plane`） | 同上 | 待做 |
| **A7** | 同步到 `p2p-standalone` | 同上 | 待做 |
| **A8** | 同步到 `media-standalone`（`ProtectBatch`/DTLS 口径） | 同上 | 待做 |
| **A9** | 同步到 `bento-standalone`（frame/BWE 优化） | 同上 | 待做 |
| **A10** | 同步后**六个/九个项目一起 whole-archive 链接**复验（g2c 命名空间不冲突） | `-Wl,--whole-archive` rc=0 | 待做 |

## B. 能达标必须达标的攻坚（用户「能达标的必须全部达标」）

| # | 模块 | 当前 | 目标 | 状态 |
|---|---|---|---|---|
| **B1** | **container flat_map find** | **1k 1.02× / 10k 1.15× / 100k 2.13× / 1M 2.56×**（四档 5 轮中位；小表 micro_find 1.05×/1.14×） | ≤1.1× | **部分完成**：小表达标；100k/1M 判当前布局物理下限（工作集超 L2 1 MiB/核 → 每 find 两次串行随机访存；交错槽 A/B `233f9f9`→revert `52e50b5`，大表回归 4.93×/6.37×）。证据 `container.md:358-401` |
| **B2** | **container flat_map iterate** | **0.81×**（1.27–1.45 vs 1.64 ns，范围 0.72–0.88） | ≤1.1× | **已完成（达标）**（`container.md:303`） |
| **B3** | **json dump** | **0.834× / 0.909×**（低负载窗口；常规同窗 0.850×/0.899×） | ≤1.1× | **已完成（达标）**（`json.md:505-555`；`3d2dbd6`/`4534ed0`） |
| **B4** | **media jitter** | **0.513× / 0.213×**（同功能参考实现，10 场景逐包对拍 17,646 checks） | 同功能后判定 | **已完成（达标）**（`media.md:944-969`；`4c14c56`） |
| **B5** | **storage 5 轮 CV** | 11.06/17.85/7.24%（负载窗口） | 低负载窗口 CV<5% | 待派（等 load<1.0） |
| **B6** | **config getvalue CV** | 5.06%（负载窗口） | 低负载窗口 CV<5% | 同 B5 |
| **B7** | **rd_net bench CV** | 7.1%（单轮） | 5 轮 CV<5% | 同 B5 |

## C. 16 个「部分」模块的 ⑥⑦⑧⑨ 补齐

| 项 | 内容 | 涉及模块 | 状态 |
|---|---|---|---|
| **C1** | ⑦ 18 类全表（当前多数只做前 5 类） | 全部 | 待做（每模块 2–4 h） |
| **C2** | ⑥ cachegrind（WSL2 无 perf 时用 callgrind 替代） | io/tools/platform/frame/tunnel/debug/app/distributed/os/path/log/metrics/config/container/relay/rd_net/storage/bento | 待做（每模块 1–2 h） |
| **C3** | ⑧ example（可单独运行） | 无 example 的模块 | 待做 |
| **C4** | ⑨ benchmark 归档（可复现命令） | 全部 | 待做（已有 bench 的补命令文档） |
| **C5** | ⑦ 三件套②（第二轮，用复查版） | 全部 32 模块 | 待做（最大工作量） |

## D. 遗留 P1

| # | 项 | 状态 |
|---|---|---|
| **D1** | **tunnel B2：credit 窗口（WINDOW_UPDATE + 会话排队上限）** | 待修（P1） |
| **D2** | `go2cpp_math_b4_test` 未入 ctest（`GO2CPP_TRIM` 挡住 DEFER 注册） | 待解决（换注册方式） |
| **D3** | `scripts/run_tunnel_pair.py` 未跟踪 | 待定（保留/删除） |

## E. 执行顺序

1. **B2/B3/B4 已完成**（iterate 0.81×、dump 0.834–0.909×、jitter 0.513×/0.213×），关闭；
2. **B1**：小表已达标；100k/1M 已试交错槽布局（`233f9f9`→revert `52e50b5`）大表回归，转「布局级单访问 + 控总量」研究项；
3. **B5/B6/B7**（低负载窗口一次跑完；2026-11-30 S 级尝试时 loadavg 1.35 > 1.0 门禁，未跑，见 `nine-stage-final` 注记）；
4. **A1–A10**（裁剪同步，每项目 1 agent 并行）；
5. **D1**（tunnel B2 P1）；
6. **C1–C5**（长期，按模块分批）
