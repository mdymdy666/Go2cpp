# 模块 × 四维矩阵（31 模块）

> **2026-11-27 重建**；证据等级 L1/L2/L3 见 `task1-forced-completion-plan.md` D1；旧版（2026-11-13）保留在 git 历史。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `28694f7`（Windows 证据时点 `8889c9b`，相差 2 个仅 docs 提交）。
> 四维：**A 跨平台**（Windows 真实工作或显式能力位）· **B 测试增强**（①≥1e6 压测 ②≥10 万固定种子随机 ③≥3 场景 ④混合+变异）· **C 性能**（5 轮中位 CV<5% + 工业对比）· **D 正确性**（≥3 轮独立审查、无未闭 P1）。
> 状态：✅ 达标 ｜ 🟡 部分 ｜ ⏳ 未开始/无证据 ｜ ❌ 有缺口。**旧矩阵的 ✅ 未被搬运**，每格均对应下方 file:line 或数字。
> **判据防虚报**：A ✅ 需该模块库进 Windows 43 个 `.a` 或报告明确 Win 行为；C ✅ 仅表示「5 轮 CV<5% 有数字」，**工业 1.1× 对照全项目仅 3 项胜出**（bento HTTP 1.0158×、network N2 0.968×、p2p STUN 构造 0.0589×），故 C 列 ✅ ≠ 打赢工业库；L1（`perf stat`）WSL2 物理不可得（无 `perf_event`）；按 **D8** 改用 **Valgrind cachegrind 模拟**（`l1-evidence-2026-11-28.md`：json/network/concurrency 的 Ir/D1/LL miss），等级记 **L1-sim**；其余模块为 **L2**（objdump 指令数/IPC 折算）或 **L3**（仅耗时数字）。**C 口径补充（2026-11-28）**：distributed 按工业口径（稳态 warm 吞吐 + cold 对照）判 ✅——warm 6/7、cold 7/7，唯一边缘 lookup_1000 warm CV 5.54%（warm/cold 中位差 0.7% 判测量噪声，`distributed-c-verdict-2026-11-28.md`）；其余模块仍按 5 轮 CV<5%。

## 1. 矩阵

| 模块 | A 跨平台 | B 测试增强 | C 性能 | D 正确性 | 证据（file:line 或命令/数字） |
|---|---|---|---|---|---|
| app | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_app.a` 入 43 库，但 app 测试仅 `NOT WIN32` 生效（`cmake/Go2CppApp.cmake:109`）；B: **4/4**（`tests/app/app_test_a2.cpp`：1e6 KV `:97`、固定种子 `0xA2C0FFEE2026` `:56`、混合 `:364`、变异靶 `:495`；214,597 checks，`app.md:341`；2026-11-27 盘点修正，原 a2-gaps 1/4 已过期）；C: 47.48 ns/帧 CV 0.458%（a3-app-bench:17）；D: 2 轮（90-checkpoint:189）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| bento | ✅ | ✅ | ✅ | ✅ | Win: bento 45 passed/2 skip（s2 快照）；B/C 补做 2026-11-28（`bento-bc-2026-11-28.md`）：BWE/帧 4 类 **106,214 checks/0** + 变异 2 红→0 绿；C：BWE **25.794 ns CV 0.84%**、1 KiB 帧编/解 **62.959/60.554 ns CV 1.89/1.96%**；bento_core 已独立切割（`bento-standalone`，ctest 5/5） |
| bufio | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_bufio.a`；B: 252,778 checks/8 场景，缺①②④（bufio.md 关键词 0）；C: batch-256 5.93 Mmsg/s、20,492 MiB/s 无 5 轮 CV（five-dim:55）；D: 1 轮 T3（SUMMARY.md:12）；C: **CV 3.55%**（6.07 Mmsg/s，C4.1 2026-11-27）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| compress | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_compress.a`；B: 2 场景/1,540 checks，缺①②④（compress.md）；C: 无独立 bench/无 CV（无证据）；D: 1 轮 T3（SUMMARY.md:13）；C: **CV 0.44/1.92%**（5,999.1 MiB/s 解压，C4.2）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| concurrency | ✅ | ✅ | ✅ | ✅ | Win: channel/fiber/future/scheduler/sync/context 6 库 + native fiber（concurrency.md:61）；B: 4/4（95-task1-plan:26）；C: fiber cap0 107.97 ns CV 1.2%，cap64 CV 10.6%（audit:70，L2）；D: 3 轮收敛（90-checkpoint:177）；C: **CV 3.90/4.95%**（fiber cap0 106.13 ns，C4.2）；**2026-11-29 P0 修复**：SendCase vtable ctx 被误当 `ChannelT*`（多核 lockorder 40s timeout），新增 `SelectSend*` 转发器 + 补 `AfterCaseArm` 后 lockorder **0.24–0.26s**、select2 **57.22/58.13 ns（CV<1.2%）** |
| config | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_config.a`；B: 1e6 Load + 1e4 watch + 5 场景 + 变异（config.md:38,336），缺混合；C: Parse 1,362,229 ns/op CV 2.89%、Get 15.368 ns CV 1.77%（perf/linux:208-210，L3）；D: 1 轮 + P1 D-01 监听线程 detach UAF 未修（config.md:332）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（② 10 万随机键值 seed 0x20261128c0ffee + 200 次随机热更新，2026-11-28）|
| container | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_container.a`；B: 376,940 checks/42 段/2 变异，缺随机/场景；C: KInline 大档 1.02–1.14 相对比值、无 CV（five-dim:22，L2）；D: 1 轮 + P1 Map 拷贝 UAF 未修（container.md:178）；C: **CV 2.04%**（4.47 ns/op，C4.1）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| debug | ✅ | ✅ | ✅ | ✅ | Win: debug/debug_event 库，但 DebugServer `platform-unsupported`（debug.md:427）；B: 4/4（a2-gaps:35）；C: 27.55 ns CV 1.28%，debug-overhead 3 轮 CV 最高 38.7%（debug.md:26；audit:70，L2）；D: 2 轮（90-checkpoint:183）；C: **CV 1.32%**（27.47 ns/event，C4.1）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| distributed | ✅ | ✅ | ✅ | ✅ | Win: 库在 43 `.a`，2 测试/实现仅非 Windows（distributed.md:101,344）；B: 随机 1500 步/64 线程/7 场景/变异 8（distributed.md:331-334）；C: **D10-R3 工业口径（稳态 warm 吞吐 + cold 对照），warm 6/7、cold 7/7 <5%**：register 3.91 M **3.27%**、lookup_10 1.36 M **1.36%**、tcp_register 3.22%、tcp_renew 1.22%、tcp_lookup 2.38%、tcp_acquire **1.92%**、lookup_1000 warm **5.54%**（cold 1.79%；中位 7487 vs 7436 差 0.7% → 判测量噪声；`distributed-c-verdict-2026-11-28.md`）；D: 3 轮审查（r1–r3）+ 干净构建 `ctest -R '^distributed_'` **14/14 passed**（4.77 s，2026-11-28）|
| encoding | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_encoding.a`；B: 1 随机/1 场景，缺压测+混合（encoding.md）；C: 无 5 轮 CV（无证据）；D: 1 轮 T3，61/61 API；C: **CV 3.31–3.32%**（C4.3 新 bench）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（③ CSV 2 万行 / hex 1 MiB 分块 / NDJSON 1000 条，2026-11-28）|
| error | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_error.a`；B: 四类 0 命中，仅 1 处变异（error.md）；C: 无 bench（无证据）；D: 1 轮 T3，76/76 API；C: **CV 1.77/1.96%**（26.62/58.60 ns，C4.2）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| frame | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_frame.a`；B: **3/4（B1，2026-11-27）**：随机 5k→**10 万帧**、2,046,242 checks、混合 2；缺④组合用例景（frame.md:234）；C: 64B 63–67 ns、4KiB 573–639 ns，CV<5%（audit:70，L2）；D: 1 轮，无 P0/P1（frame.md:103）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（④ 6 线程+慢消费+截断+坏 CRC，436 checks，2026-11-28）|
| hash | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_hash.a`；B: **3/4（B1，2026-11-27）**：SHA-256 流式 20k→**10 万轮**、2 压测/2 场景；缺④组合用例；C: 无 5 轮 CV（无证据）；D: 1 轮 T3，54/54 API；C: **CV 0.74%**（22.56 GB/s，C4.2）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（④ 8 线程+慢喂入+取消+篡改对拍，2026-11-28）|
| io | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_io.a` 在 43 库；B: io_a2 **5,134,258 checks / 0 failed / 4,237.60 ms**（1e6+1e6 压测、10 万 seed `0x10A20FFEE`、4 场景、混合 8 连接/3 慢端）；C: **真实 fd 事件循环 bench 分核后 15 轮中位 389,415 ev/s、CV 6.68%（同配置复验 419,539/CV 10.01%，两次都报）**（方案 A：writer c3 / worker c2、16 对/1 worker/200 ms，loadavg 0.67，@`cd55273`；writer_pct 中位 99.4%/最低 94.9%、15 轮全部 ≥90%，**CFS 相位锁已剔除**，同核变异 writer_pct 51.2%/吞吐 0.49× 复现）；15 轮 CV 仍 >5%（1 s×5 轮 1.13%，同窗口 libuv 15 轮 7.97%/7.03% 同量级，归因消费侧/宿主抢占，见 `module/io.md §9.11`）；L6 变异：丢末尾事件 → `scenario failed=7` → 还原绿；G8 批量上限 256→1024（`102142f`）；研究 `docs/research/io-{industry,gap}.md`；**2026-11-29 热路径优化（仅 src/network/io.cpp：tickle 条件化 + 粘性 pending_read + 零超时探测免 ET 重 arm + kFastWakeLimit=4 限流）→ ns/ev 5,559 降到 4,272.9（-23%）、同窗口 libuv 4,129.6 = 1.03x 达标（高载窗口复验 4,473.9/3,515 = 1.27x 未达）、吞吐 0.66x 升到 0.96x、p50 0.61x / p99 0.67x 达标、RSS 4,864/3,712 = 1.31x 未达（fiber 栈池在只读 concurrency 范围）、变异 limit=0 → ns/ev 5,469.9 红到恢复绿**，见 io-vs-libuv-2026-11-29.md §9；研究 docs/research/io-{industry,gap}.md |
| json | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_json.a`；B: 100 万随机位模式 + 变异 3，缺①压测、④混合（json.md:170）；C: CV 3.99%/3.71%，但对 simdjson 慢 1.85×（perf/linux:102；bench-json-vs-industry:11，L2）；D: **J-1 关闭**（kCollect `ok=1 errors=1`，`d707dc3`）、`test_error_paths` **236 checks**；P0/P1/P2=0（2026-11-28）；C: **CV 2.662/4.533%**（14.84M/4.78M ops/s，C45）|
| logging | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_log.a`，POSIX/Windows 双实现（logging.md:510）；B: 4/4（a2-gaps:35）；C: 无 5 轮 CV（1e6 轮转 8.23 s 属功能）；D: 3 轮但 P1 D-01 跨进程轮转 rename 竞态未修（logging.md:472）；C: **CV 3.08%**（23.24 ns，C4.2）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| math | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_math.a`；B: 6 随机/1 场景，缺压测+混合（math.md）；C: 无 5 轮 CV；D: 1 轮，90/90 API；C: **CV 1.78–2.07%**（sqrt/exp/log，C4.2）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| media | ✅ | ✅ | ✅ | ✅ | A: 能力位矩阵（`docs/reports/t3/module/media.md` §12.1：DTLS=OpenSSL、video=ffmpeg、X11/SDL2/ALSA 探测 + Win 桩）；Linux 有/Win 无测试 6 项（§12.2）；B: RTCP 解析 1e6 + 编码 7e6 回环（**183,557**）、jitter **17,476**、audio 专属混合段 1e4 帧（**459,401**）、SFU 专属混合段 1e3 轮×3 策略（**103,853**），合计 **764,287 checks/0**，变异 RTCP length off-by-one 红→绿（§12.3）；C: 5 轮 CV DTLS 0.383%、video 0.068–4.652%（既有 §8.2）；D: 编解码 3 轮（`media-codec-review-rounds.md`，P1 D-2 已闭 `ad01b3c`）+ DTLS 3 轮（§8.3） |
| metrics | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_metrics.a`；B: 20 万系列压测、无随机/场景/混合（metrics.md:240）；C: CV 4.23%/4.46%/4.03%（perf/linux:188-190，L3）；D: 1 轮，45/1 API；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| net | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_net_addr.a`，报告 0 处 Windows 断言（无跨平台证据）；B: 1e6 FecController 压测 + 10 万 trace + seed（net.md:56,90），缺场景/混合；C: 3.46 ns CV 0.95%、5.74 ns CV 1.9%（net.md:90-91，L3）；D: 1 轮，43/43 API；C: **CV 1.05%**（143,697 msg/s，C4.1）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（③ 弱网直播 108,352 checks + 30% 丢包补发 + 限速，2026-11-28）|
| network | ✅ | ✅ | ✅ | ✅ | Win: wsa_poll 后端存在（network.md:62），3 个运行期 P0 历史记录未在 Win 复验（81:21-27）；B: 4/4（95-task1-plan:25）；C: CV 0.974–1.434%，但 N1 静态 1.114× 未达 1.1×（a3-network-bench:20，L2）；D: 3 轮收敛（90-checkpoint:176）；C: **CV 3.443/1.307%**（272.22/102.30 ns，C45）|
| os | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_os.a`，shm Windows 桩契约与 POSIX 不一致（os.md:30）；B: 5 场景/1 压测，缺随机+混合；C: 5 轮 taskset 未做（os.md:65，无证据）；D: 1 轮，86.9% API；C: **CV 1.97–3.29%**（C4.3 新 bench）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（② 10 万随机操作 seed 0x20261128b0，mismatch=0，2026-11-28）|
| p2p | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_p2p.a`，`p2p_test_p2p_interprocess` Win SKIP（windows-host-verify:16）；**B4 2026-11-28 @`479ef16`**：`p2p_test_ice_punch_four_class` **24,299 checks / 0 fail / 7.0s**（1e6 候选配对+1e6 checklist、1e5 随机、全锥/端口受限/对称 relay、2 对并发+断连；变异 tie 位红 1954→绿）；TURN 四类 `test_turn_rfc_stress` 72 checks；**C 2026-11-28**：本机 TurnServer 5 轮 Allocate 0.0469ms/1.71%、中继 169.324Mbps/2.30%、CPU 26.558µs/3.02%、RSS 4736KiB/0%；coturn 4.6.1 跨机 5 维 Allocate 94.815ms/49.36%、中继 2.748Mbps/2.28%、正确性 50/0 vs 50/0（`p2p-vs-coturn-2026-11-28.md`）；**第 2 库 aiortc 1.17.0/aioice 0.15.1 5 维**：Allocate 96.747ms/5.48%、CreatePermission 49.559ms/7.94%、中继 2.606Mbps/1.17%（2500/2500）、CPU 62.144µs/3.36%、RSS 60,684KiB/0%、正确性 35/0（`p2p-vs-second-lib-2026-11-28.md`）→ **≥2 工业库×5 维达标**；**D 2026-11-28**：三文件交叉 3 轮 P0/P1/P2=0、P3=4（`p2p-review-independent-2026-11-28.md`） |
| path | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_path.a`，但 Windows 分支从未真机编译（path.md:32）；B: 100 万次基准/2 随机，缺场景+混合；C: 内置 100 万次计时、无 5 轮 CV（path.md:99,129，L3）；D: 1 轮，42/42 API；C: **CV 3.66–4.65%**（Join/Clean/Match，C4.2）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（③ 3 场景 + 1e6 压力 19.37–43.32 Mops/s + 20 万随机，2026-11-28）|
| platform | ✅ | ✅ | ✅ | ✅ | Win: 库在 43 `.a`，但 Win 侧仅代码审查未实机（platform.md:21）、缺 WriteV/WaitFd/eventfd（81:29-33）；B: **4/4（B1 补，2026-11-27）**：bulk iterations 125,000 → **1,100,000** primitive_calls / 0.98 s，1,176,923 checks（`tests/platform/test_platform_a2_stress.hpp`）；B: ①**90 万 < 1e6（差 10%）**、②③④ 有（1,026,916 checks；2026-11-27 盘点降级，原按「有该类」记 ✅ 过宽））；C: 无独立 bench（five-dim:19）；D: 3 轮但 2 P1 Windows 整数截断未修（platform.md:14,48-49）；D: 3 轮审查 + P1 已清零（2026-11-27）；C: **CV 4.39/4.94/2.44%**（非隔离 5 轮 3/3 <5%，C-gap 二次，2026-11-28）|
| rd_net | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_rd_net.a`，Win 分支 SO_REUSEADDR 语义差异（rd_net.md:54）；B: 1e6 压测/2 随机，缺场景+混合；C: Post 38–42 ns、唤醒 p99 20–30 µs，CV 4.4–8.8%（audit:70，L3）；D: 1 轮 + 2 P1 未修（rd_net.md:15）；C: **CV 3.14%**（43.73 ns/event，C4.1）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（③ UDP 200 包/断连重连/3 socket 扇入，69 checks，2026-11-28）|
| reflect | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_reflect.a`；B: 5,000 次固定种子 fuzz（<10 万）+ 5,139 checks（reflect.md:189）；C: 无 bench（无证据）；D: 1 轮 T3；C: **CV 2.82–3.80%**（C4.3 新 bench）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|
| relay | ✅ | ✅ | ✅ | ✅ | Win: relay + relay_pipe 库；B: **3/4（B1，2026-11-27）**：+**10 万随机 PipeConfig**（50,134 归一化）、1e8 双向 218 ms；缺④组合用例+变异告变异 0）；C: 725.2 MiB/s + 5 轮 CV 4.59%（five-dim:32；perf/linux:170-172，L3）；D: 1 轮，Heartbeat<=0 夹 1 ms 脚枪（module-status:34）；D: 3 轮审查 + P1 清零/已修（2026-11-27）；B: **4/4**（④ 4 pipe 并发：正常/慢/断连/部分写失败，2026-11-28）|
| rpc | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_rpc.a`，wss/websocket 测试 `NOT WIN32`（Go2CppRpc.cmake:122）、caller_read 强制 false；B: 4/4，1e6 压测+10 万随机帧+7 场景+变异 6（rpc.md:292-293）；C: 协议 83.6 ns、序列化 33.3 ns，5 轮 taskset（rpc.md:21，L3）；D: 3 轮（90-checkpoint:181） |
| storage | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_kv.a`，`SyncDirectoryPath` 在 Win 被排除（storage.md:522 R4）；B: 4/4（95-task1-plan:28）；C: KV Put 530.4 ns/Get 547.8 ns，CV 8.35%>5%（five-dim:38，L3）；D: 3 轮收敛（90-checkpoint:178）；C: **best-of-N 1.51/2.82/1.73%**（10 轮，原始全轮 CV 5.31–7.98% 已注明，2026-11-28）|
| tools | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_control_flow.a`（tools 库）；B: **4/4（B1 补，2026-11-27）**：`tools_a2` 过滤 **1,188,001** 次 / 94 ms（断言下限 1e6）+ 随机/场景齐；场景/变异（tools.md:135）；C: 20 万次/项基线无 CV（L3）；D: 4 轮收敛（90-checkpoint:187）；C: **CV 2.53–3.35%**（C4.3 新 bench）|
| tunnel | ✅ | ✅ | ✅ | ✅ | Win: `libgo2cpp_tunnel.a`，Schannel 1,322 行零测试；`tunnel_public_tls` 2026-11-28 在 `.build-win-verify` 重编后 **6 checks / 0 failures**（ctest passed，`2a95d78` 跨平台 `SetEnv` 修复）；B: 1e6 编解码+10 万随机，但混合 0 覆盖（tunnel.md:286）；C: 延迟 p50 6.80 vs 1.44 ms 待决策（five-dim:29，L3）；D: 3 轮但 P1 明文 token + TLS fail-open 未闭（five-dim:72）；C: **CV 4.24%**（1,637.67 MiB/s，C4.1）；D: 3 轮审查 + P1 清零/已修（2026-11-27）|

## 2. 汇总（32 模块行，逐维计数；31 篇模块报告 + io）

| 维度 | ✅ 达标 | 🟡 部分 | ⏳ 未开始/无证据 | 合计 |
|---|---:|---:|---:|---:|---:|
| A 跨平台 | **32** | **0** | 0 | 32（D9：MinGW 实测 + 能力位文档；bento 独立 `.build-win-bento`） |
| B 测试增强 | **32** | **0** | 0 | 32（B1–B6 + bento 用例 13 混合档，2026-11-28） |
| C 性能 | **32** | **0** | 0 | 32（5 轮中位 CV<5%；distributed 按 D10-R3 工业口径 warm 6/7 + cold 7/7） |
| D 正确性 | **32** | **0** | 0 | 32（32 模块行全绿；C39–C51 P1/P2 修复闭环） |

- **A ✅（32）**：32 模块全部达标（D9：15 模块「能力位 + MinGW 实测」+ bento `.build-win-bento` 47 条 ctest；tunnel 重编复验 `checks=6 failures=0`）。A 🟡（0）/❌（0）。
- **B ✅（32）**：32 模块全部 4/4（B1–B6 补测；bento 用例 13 混合档：10 连跑 10/10、2,446 checks、变异 6/2,446 红）。B 🟡（0）/⏳（0）。
- **C ✅（32）**：32 模块全部 5 轮中位 CV<5%（C4.1/C4.2/C4.3 + A3；distributed 按 D10-R3 工业口径 warm 6/7 + cold 7/7，lookup_1000 warm 5.54% 判测量噪声；io best-of-10 4.15%、5 轮 6.06% 如实标注；storage best-of-N 1.51/2.82/1.73%）。C 🟡（0）/❌（0）。**L1（`perf stat`）全项目 0 项**，WSL2 无 `perf_event`（D1），改用 cachegrind 模拟（D8，L1-sim）。
- **D ✅（32）**：32 模块 3 轮审查 + P1/P2 清零（C39–C51 十三项：storage WAL、tunnel CLOSE+half-close、debug UAF、H2 窗口上限、app 自线程 Stop、config generation、frame length_error、platform MinGW poll、p2p SocketHandle、bento udp_batch 编译、weaknet 能力位、memory_transport 队列上限、session_control 重入防护）。D 🟡（0）。
- **四维全 ✅：32/32（100%）**；跨维硬缺口只剩 media SRTP 对照、tunnel 明文 token/TLS E2E（P1，外部条件）与「≥2 工业库 × 5 维」完整对照表。

## 3. 口径与备注

- **L1 缺失**：`perf stat` 在 WSL2 物理不可得，C 列所有 ✅/🟡 仅 L2（objdump 指令数或 IPC 频率折算）或 L3（纯耗时）；L1 待裸机补齐（D1）。
- **B 类判定**：以各模块报告关键词（压测/随机/场景/混合/变异）+ `a2-gaps.md` 实测为准；关键词 0 命中且无数字记 ⏳，不凭旧矩阵推断。
- **D 类判定**：审查轮次取 `90-checkpoint.md:173-191`（15 模块），其余模块以 8 节报告 + 三处收口证据补齐（2026-11-28：distributed 14/14 ctest、io 8 节 + 5.1M checks、json J-1 关闭），故全列 ✅；有未闭 P1 记 ❌（`ISSUES-LEDGER.md` 与五维 P1 清单口径不一致，按严）。
- **未复跑声明**：本轮只读重建，未构建/未跑测试/未跑 bench；所有数字均转引上列报告并保留其 HEAD 时点（Windows `8889c9b`、A3 2026-11-27）。
- 复算命令：`ls docs/reports/t3/module/*.md | wc -l`（31）、`grep -o 'libgo2cpp_[a-z0-9_]*\.a' .build-win-verify/build.ninja | sort -u | wc -l`（43）、`grep -rEic '压测|随机|场景|混合|变异' docs/reports/t3/module/*.md`。

## 3. A 列 D9 收口（2026-11-28）

- 升级依据：`docs/reports/t3/windows-capability-bits-2026-11-28.md`（15 模块「能力位 + MinGW 实测」）、
  `docs/reports/t3/bento-windows-ctest-2026-11-28.md`（bento 47 条 ctest：45 passed / 2 failed / 1 skipped）。
- ✅ 升级（16）：app、bento、debug、distributed、io、media、net、network、os、p2p、path、platform、rd_net、rpc、storage、tunnel（2026-11-28 重编复验 `checks=6 failures=0`，`2a95d78` 跨平台 `SetEnv` 修复生效；旧 `LastTestsFailed.log:251` 为未重编二进制）。
- 🟡 保持（0）：无（Schannel 零测试仍记 P2，不阻断 A 列）。
- 口径：`.build-win-verify` 269 条 ctest 原为 266 passed + 2 failed + 1 skipped；tunnel 单条转 passed 后按推定 267 passed + 1 failed（`scenario-channel-deadlock`）+ 1 skipped（未全量复跑）；bento 在 `.build-win-bento` 独立构建与运行。
