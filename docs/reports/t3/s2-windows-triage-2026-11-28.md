# S2 Windows 剩余失败定性（2026-11-28）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `540b1e0`（feat/isolated）。
> Windows 证据：`E:\CodexWorkspace\Go2Cpp\.build-win-verify\Testing\Temporary\LastTest.log`（同轮 271 测试，MinGW-w64 g++ 13.2 / Release）。
> Linux 对照：WSL2 `.build-triage`（Release / Ninja / `-j12` / 12 核），下列数字均本轮实测。

## 0. TIMEOUT 属性与「超时」口径
- 树内**没有**「默认 1500s」；各测试单独设：`tunnel=900`（`cmake/Go2CppTunnel.cmake:122`）、`go2cpp_config_watch_test=300`（`cmake/Go2CppOpsLogConfig.cmake:71`）、`go2cpp_container_test=300`（`cmake/Go2CppTests.cmake:1025`）。
- Windows 的 127s / 173s **均小于各自属性**，日志是 `Test Failed`（断言失败），不是 `Timeout`；只有 container 的 300s 是属性真正触发（`Test time = 300.01 sec`）。
- 因此「三个超时」实为 **2 个失败耗时 + 1 个真超时**；**不调 cmake TIMEOUT**（调大只会掩盖 container 卡死）。

## 1. go2cpp_hash_test（test_hash_stress.cpp:229/230）
- 现象：`[hash] mixed: completed=8 canceled=0`，229/230 双红（failures=2），3.26s。
- Linux 复现：连跑 5 次均 `completed=4 canceled=4 checks=40`，0 失败。
- Windows 特性：主线程 `sleep_for(1ms)` 轮询 `started>=16`；Windows timer 粒度 ~15.6ms，而取消组每块 `sleep_for(100µs)` 被 round 到 <1ms，4 线程 × 96 块在主线程醒来前跑完 → `cancel.store(true)` 已晚。
- 定性：**测试同步假设缺陷（平台适配）**，非 hash 实现缺陷；`started>=16` 只保证取消组总量 16 块，不保证 cancel 时仍有线程在循环内。
- 建议修复：改每取消线程独立计数（`started[t]>=4` 再 cancel），或去掉 100µs 睡眠 / 增大 kBytes；断言保留 `completed+canceled==4`。不动生产代码。

## 2. go2cpp_simulated_network_test（mixed）
- 现象：`produced=4500/4500 delivered=128 dropped=4372 queue_full=4372 transport_reject=0`，`test_simulated_network.cpp:605 inner->rejected>0` 红；6.36s。
- Linux 复现：全绿（checks=108352 failures=0），`delivered=1829 transport_reject=2671 queue_full=0 peak_pending=15`。
- Windows 特性：发送端 4500×400µs 依赖真实睡眠撑过 300ms；Windows sub-ms 睡眠≈0，300ms 前已发完全部包，断连后再无 SendTo → `rejected=0`；2ms 延迟 + 128 包队列 + 慢消费者 → 队列满丢 4372。
- 定性：**测试依赖墙钟的时序假设失效（平台适配）**；不变式 `sent=delivered+dropped` 仍成立，非模拟器缺陷。
- 建议修复：断连改为确定性同步（等 `inner->forwarded` 达阈值 / 已发 N 包）；断言 `rejected>0 || queue_full>0` 或按平台分支。

## 3. tunnel（127s）
- 现象：`checks=5501135 failures=2`，`tests/tunnel/test_tunnel.cpp:770/771`（`GET /shop/slow` + `ShutdownWrite()` 后 `ResponseStatus!=200`、body 不符）；`time elapsed 00:02:07`，**非超时**（属性 900s）。
- Linux 复现：`checks=5501146 failures=0`，墙钟 **111.17s**（`/usr/bin/time`）。
- Windows 特性：写半关闭（`shutdown(SD_SEND)`）后对端响应未回传 / 未正确传播；Windows shutdown 语义与 Linux 不同，relay 侧可能提前关连接。
- 定性：**Windows 平台真缺陷（写半关闭传播）**，非测试或环境问题。
- 建议修复：relay 在 Windows 上把本地写半关闭映射为 MuxStream FIN 并保持读方向；不建议 `#if _WIN32` 跳过断言。

## 4. config_watch（173s）
- 现象：`FAIL (121 checks, 173.13s)`，红点集中 `tests/config/test_config_watch.cpp:995/1007/1009-1011`（random hot-reload 200 changes：`wait_generation` 5s 超时、旧快照 generation 不符）；**非超时**（属性 300s）。
- Linux 复现：PASS 3.22s；1e4 次变更 1.886s（inotify，events=10000）。
- Windows 特性：无 inotify → 1ms 轮询（实际 ~15ms）；200 次快速 rename 替换中 watcher 漏检，每次耗满 5s 超时才失败，累计 173s。
- 定性：**Windows 轮询路径真缺陷候选（漏检快速原子替换）**，非 Linux 回归；需查 `ConfigWatcher` 轮询门控（是否按 mtime 早退）。
- 建议修复：Windows 每轮强制比对内容指纹（不以 mtime 早退）；该场景独立成 ctest 并按平台放大 wait 超时。

## 5. container（300s）
- 现象：`Test time = 300.01 sec`（`TIMEOUT 300` 生效被杀），输出停在 `scenario 3: producer/consumer FIFO queue` 之后，无失败打印。
- Linux 复现：全绿，墙钟 **2.58s**。
- Windows 特性：3a/3b 用 `condition_variable` 无界 `wait`；MinGW winpthreads 的 CV 唤醒丢失 / 时序差异使消费者永久等待 → join 不返回。
- 定性：**测试同步缺陷（Windows 工具链 CV 行为暴露）**，容器库本身无失败。
- 建议修复：`wait` 改 `wait_for(5s, pred)` + deadline 断言；scenario 3 拆成独立 ctest（含进度打印）以便定位；**不调大 TIMEOUT**。

## 结论
- 真回归（生产代码 Windows 路径）：tunnel 写半关闭（P1）、config_watch 轮询漏检（P1 候选）。
- 平台适配（测试假设）：hash、simulated_network、container。
- 口径纠正：127s / 173s 不是超时；仅 container 撞 300s 属性。
- 变更：无（未改代码 / cmake；按所有权仅新增本报告）。复现：`.build-triage` 下 `./go2cpp_hash_test` 连跑 5 次、`./go2cpp_simulated_network_test`、`/usr/bin/time ./go2cpp_{container,config_watch,tunnel}_test`。
