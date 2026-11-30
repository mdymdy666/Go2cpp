# 未覆盖组 1 五维验收：bento / frame（app 不在本次范围）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（WSL2，**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支** `feat/isolated`｜**HEAD** `a5ae206（验证起点；落盘时 HEAD=41490de，他人只提交 docs，未重建 .build-p204）`｜**日期** 2026-11-27 13:00–13:25
> **构建** `.build-p204`（Release，`GO2CPP_WITH_APP/BENTO/FRAME=ON`、`GO2CPP_BENTO_TESTS=ON`，未重配）
> **环境** WSL2 Linux，12 核；测量窗口 loadavg **0.71 / 0.66 / 0.36**（并行 agent 在跑 go_api/monitor/media 等，数字仅现场记录）
> **方法** 只读审计 + 现场复跑 ctest 子集 + 单跑 2 个测试二进制 + `a3_bento_bench --frame`（`taskset -c 2`，n=3）。
> **纪律** 未改代码、未提交；仅新增本报告。

**app**：不在本次范围（已单列为「大任务 5」）。附录仅保留本轮已跑证据，不做五维评级。

## 1 bento（`go2cpp_bento` 及子库）

| 维度 | 评级 | 证据 | 问题 |
|---|---|---|---|
| ① 正确性 | **强** | `ctest -R '^bento_' --timeout 180` → **59 条：58 passed / 0 failed / 1 skipped，97.38 s**；跳过项 `bento_netem`（需 root/CAP_NET_ADMIN，`cmake/Go2CppBento.cmake:858-859,882`）。单跑：`bento_test_transport` **1010 checks**、`bento_test_omni_server_m1` **checks=273 failures=0 skips=0**、`bento_test_frame` **13482 checks**。60 条口径 = 59 + 交叉 `app_bento`（#304 Passed，见附录）。 | 仅单轮，未见 flaky；`bento_netem` 常态 SKIP 使 tc 弱网路径无自动门禁（P1）。 |
| ② 性能 | **中上** | ①微基准：`a3_bento_bench`（`tests/bench/a3_bento_bench.cpp`，未注册 ctest）、`bento_bench_protocols`（#241 Passed）、`bento_bench_weaknet`（#284，只验正确性）；`taskset -c 2 ./.build-p204/a3_bento_bench --frame --rounds 3 --iters 200000`：**encode 64.42 ns / decode 60.59 ns（CV 0.710% / 0.467%）**，protobuf 对照 23.93 / 24.39 ns，**ratio 2.69× / 2.48×**。②**端到端已补（P2 关闭）**：新增 `tests/bento/bench_bento_link.cpp` + `go2cpp_bento_link_bench`（`cmake/Go2CppBento.cmake:639-650`，不注册 ctest），LinkServer + PeerHub 单进程 UDP 回环（`127.0.0.1:0`，200k × 256B 可靠 STREAM，逐条校验 seq/长度/魔数/填充）；`taskset -c 2 ./.build-bentobench/go2cpp_bento_link_bench 200000 5`：**median 131401 msg/s、32.08 MiB/s，bad=0，CV 4.78%（n=5，min 126635 / max 140362）**，测量窗口 loadavg 1.12/0.67/0.49 → 1.47/0.77/0.53（12 核非空载）。 | 端到端仅单进程回环、单连接，无丢包/弱网/真实网卡场景；`bento_bench_protocols --perf` 仍依赖外部端口（P2）。 |
| ③ 功能/易用性 | **中上** | 文档 10 篇 `docs/modules/bento-*.md` 共 **2597 行**；抽查 3 处签名一致：`Endpoint`（`transport.hpp:84-87` ↔ `bento-transport.md:55`）、`RelayOptions` 超时默认（`relay.hpp:124-145`，write 2000/idle 30000/connect 3000 ↔ 文档 :145）、`BindEndpoint` 默认 `127.0.0.1:0`（`omni_server.hpp:204-206` ↔ `examples/bento/README.md` 路径 1）。`examples/bento/` 仅 README，提供 3 条最短路径 + 一条构建命令。 | 无独立可执行 demo（README 自述理由：默认 OFF）；首次上手需自建构建目录（P2）。 |
| ④ 易扩展性 | **强** | `GO2CPP_WITH_BENTO`（`Go2CppBento.cmake:17`，默认 OFF）、测试开关 `GO2CPP_BENTO_TESTS`（:363，默认 ON）独立；裁剪映射 `bento=GO2CPP_WITH_BENTO`（`Go2CppTrimming.cmake:90`）并做 `GO2CPP_MODULE_BENTO` 配置期校验；线上协议自带 `kFrameMagic/kFrameVersion`（`bento/net/frame.hpp:66-69`）。 | 无显式 ABI/API 版本宏（协议层有 version 字段）；依赖 `go2cpp_bento` 的上层需显式开 ON（app 即如此）。 |
| ⑤ 可用性 | **中上** | 默认值安全：Omni 默认绑 `127.0.0.1:0`；`LinkConfig::require_encryption=true` 且 PSK 必须 32B（`examples/bento/README.md`）；超时齐全（`grep -rn timeout include/go2cpp/bento` = 175 处，Relay 2 s/30 s/3 s、PeerHub 5 s/5 s）；返回值式错误码（`Result`/`FrameStatus`），不抛异常。 | Windows 覆盖有限：netem/weaknet 目标在 `if (NOT WIN32)` 内（`Go2CppBento.cmake:566-569,854-862`）；旧矩阵记录 link_server 偶发卡死、`omni_server_m1` Windows `failures=2`（`docs/30-module-matrix.md:31`），**本次未复验**（仅 Linux）。 |

## 2 frame（`go2cpp_frame`）

| 维度 | 评级 | 证据 | 问题 |
|---|---|---|---|
| ① 正确性 | **强** | `ctest -R 'bento_frame|go2cpp_frame|app_frame' --timeout 300` → **6/6 passed，1.05 s**（专属 `go2cpp_frame_test`/`go2cpp_frame_codec_test`/`go2cpp_frame_extra_test` + 交叉 `bento_frame`/`app_frame`/`app_frame_bits`）。单跑 `go2cpp_frame_codec_test`：**checks=117792 failures=0**，覆盖随机切分 5000 帧、fuzz 500 轮、恶意 length、Reset 重连、error-bridge。 | 本次单轮全绿；无 flaky 观测。 |
| ② 性能 | **中上** | 独立 bench 已入库：`tests/frame/bench_frame.cpp` + `go2cpp_frame_bench`（`cmake/Go2CppFrame.cmake`，不注册 ctest）。`taskset -c 2 ./.build-frbench/go2cpp_frame_bench 200000 5`（每轮 200k 帧、n=5、CRC-32、64 B/4 KiB 两种载荷）：**64 B 约 63–67 ns/帧、4 KiB 约 573–639 ns/帧（多轮中位，跨运行波动 ≤11%，CV 0.5–2.3%），bad=0**；运行窗口 loadavg 0.11–0.25（12 核、非独占，跨运行波动 ≤8.5%）。原测试自报 1e6 帧 / 0.190 s = 5.26 Mframes/s 含随机切分与逐字节校验，口径不同不可直接比。 | 已有单线程微基准；仍无多连接/端到端吞吐场景（P2）。 |
| ③ 功能/易用性 | **强** | `docs/modules/frame-codec.md` **269 行**；API 段与 `frame_codec.hpp:187-205`（FrameSpec 默认 header 12 / max_payload 65536 / CRC-32）及 `:287-335`（`Encode`/`Feed` 签名）一致；`examples/frame/{README.md,bench_frame.cpp}` 存在；文档 §2 给一条命令（`cmake -S . -B .build-frame` → build → `ctest -R go2cpp_frame_codec_test`）。 | 文档示例目录 `.build-t3-frame` 引用陈旧（`frame-codec.md:47-48`），实际仓库用 `.build-p204`（P3）。 |
| ④ 易扩展性 | **强** | `GO2CPP_WITH_FRAME` 默认 **ON**（`Go2CppFrame.cmake:12`），关闭时仅不建目标、不影响既有目标；单依赖 `go2cpp_hash`（:21，CRC-32）；`FrameSpec` 全参数化（magic/version/header_len∈[12,4096]/max_payload/checksum 可插拔），线上 version 不做协商降级；被 rpc/tunnel 依赖（`Go2CppTrimming.cmake:147-148`）但可裁剪。 | 无版本宏，只有线上 `version` 字段；接口稳定，扩展成本低。 |
| ⑤ 可用性 | **强** | 默认 `max_payload=65536`、`header_len=12`、默认 CRC-32；`Encode` 超限返回 `kPayloadTooLarge` **不截断**，失败时 `out` 保持为空；`Feed` 出错立即清空内部缓冲（帧边界不可信）；`err=nullptr` 宽松但不吞状态；线程模型（一实例一字节流）文档明示。 | 明确不做半帧超时/加密/重传（文档 §1），属分层设计而非缺陷。 |

## 3 Top 问题

| 级别 | 问题 | 位置 |
|---|---|---|
| P1 | `bento_netem` 需 root/CAP_NET_ADMIN，无权限即 exit 77 → 常态 SKIP；tc 弱网路径无自动门禁（本轮 1/59 跳过） | `cmake/Go2CppBento.cmake:858-859,882`；`tests/bento/test_netem.sh` |
| P1 | bento Windows 旧缺陷未复验：link_server 偶发卡死（1/2）、`omni_server_m1` Windows `failures=2` | `docs/30-module-matrix.md:31` |
| P2 | bento 默认 OFF + `examples/bento/` 无独立 demo，首次上手需自建构建目录 | `cmake/Go2CppBento.cmake:17`；`examples/bento/README.md:3-5` |
| ~~P2~~ **已关闭** | bento 端到端吞吐 bench——**已补** `tests/bento/bench_bento_link.cpp` + `go2cpp_bento_link_bench`（200k × 256B UDP 回环，median 131401 msg/s / 32.08 MiB/s，bad=0，CV 4.78%） | `cmake/Go2CppBento.cmake:639-650`；`tests/bento/bench_bento_link.cpp` |
| ~~P2~~ **已关闭** | frame 性能此前无独立 bench（仅测试自报 5.26 Mframes/s）——**已补** `tests/frame/bench_frame.cpp` + `go2cpp_frame_bench`（64 B 约 63–67 / 4 KiB 约 573–639 ns/帧，bad=0，CV 0.5–2.3%） | `cmake/Go2CppFrame.cmake`；`tests/frame/bench_frame.cpp` |
| P3 | frame 文档示例目录 `.build-t3-frame` 陈旧 | `docs/modules/frame-codec.md:47-48` |

## 4 结论

- **bento：有条件达标**。Linux 功能正确性强（58/59 + 1 有理由 SKIP，273/1010/13482 checks 全过），扩展性与默认安全配置到位；端到端吞吐基准已补（200k × 256B UDP 回环 median 131401 msg/s / 32.08 MiB/s，bad=0，CV 4.78%），剩余扣分为「Windows 旧缺陷未复验」与弱网/多连接场景未覆盖。
- **frame：达标**（Linux 口径）。6/6 全过、117792 checks、文档/示例/开关齐全；原唯一缺口（无独立 bench）已补齐并入库数字（64 B 约 63–67 / 4 KiB 约 573–639 ns/帧，bad=0）。
- **app：未验证（不在本次范围，大任务 5）**。

## 5 复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ctest --test-dir .build-p204 -R '^bento_' --timeout 180 --output-on-failure   # 59: 58 pass / 1 skip
ctest --test-dir .build-p204 -R 'bento_frame|go2cpp_frame|app_frame' --timeout 300 --output-on-failure  # 6/6
./.build-p204/bento_test_transport            # [PASS] 1010 checks
./.build-p204/bento_test_omni_server_m1       # checks=273 failures=0
./.build-p204/go2cpp_frame_codec_test         # checks=117792 failures=0
taskset -c 2 ./.build-p204/a3_bento_bench --frame --rounds 3 --iters 200000
taskset -c 2 ./.build-bentobench/go2cpp_bento_link_bench 200000 5        # 端到端：median 131401 msg/s / 32.08 MiB/s，bad=0
```

## 附录：app 已跑证据（不评级）

`ctest --test-dir .build-p204 -R '^app_' --timeout 300 --output-on-failure` → **13/13 passed，7.49 s**（`app_frame`/`app_stream_table`/`app_resource`/`app_kv`/`app_connection`/`app_load`/`app_realtime_resume`/`app_gateway`/`app_realtime_room`/`app_bento`/`app_http`/`app_frame_bits`/`app_a2`；另 `app_frame`/`app_frame_bits` 在 frame 子集重复通过）。
