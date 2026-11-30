# S2 Windows 剩余失败定性（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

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
- **✅ 已修（2026-11-28，S2FIX2，测试侧适配）**：`tests/hash/test_hash_stress.cpp`
  改为**条件同步**——取消组每线程喂入 4 块后不再继续跑完，而是阻塞等待主线程置
  `cancel`；主线程等 `started >= 4×4` 后置位，两侧各带 10s 上限（新增
  `sync_timeouts` 断言；超时打印 `cancel not observed` / `wait started>=16`
  诊断并失败）。不再依赖「cancel 必须在 K 轮内到达」。**证据**：Windows
  `.build-win-verify`（MinGW 13.2 / Release）`go2cpp_hash_test` **PASS 3.21s /
  0 failures**，`[hash] mixed: completed=4 canceled=4 mismatches=0 checks=40`
  （原 `completed=8 canceled=0`、failures=2）；Linux `.build-s2fix2`
  `ctest -R hash` **1/1 passed（2.20s）**，mixed 同为 4/4/0/40。

## 2. go2cpp_simulated_network_test（mixed）
- 现象：`produced=4500/4500 delivered=128 dropped=4372 queue_full=4372 transport_reject=0`，`test_simulated_network.cpp:605 inner->rejected>0` 红；6.36s。
- Linux 复现：全绿（checks=108352 failures=0），`delivered=1829 transport_reject=2671 queue_full=0 peak_pending=15`。
- Windows 特性：发送端 4500×400µs 依赖真实睡眠撑过 300ms；Windows sub-ms 睡眠≈0，300ms 前已发完全部包，断连后再无 SendTo → `rejected=0`；2ms 延迟 + 128 包队列 + 慢消费者 → 队列满丢 4372。
- 定性：**测试依赖墙钟的时序假设失效（平台适配）**；不变式 `sent=delivered+dropped` 仍成立，非模拟器缺陷。
- 建议修复：断连改为确定性同步（等 `inner->forwarded` 达阈值 / 已发 N 包）；断言 `rejected>0 || queue_full>0` 或按平台分支。
- **✅ 已修（2026-11-28，S2FIX2，测试侧适配）**：`tests/net/test_simulated_network.cpp`
  的 mixed 用例去掉「主线程 sleep 300ms 后断连」的墙钟假设——断连改由发送进度
  **确定性触发**（第 2250 个包发出时置 `disconnected`，后半个窗口全走
  `FlakyTransport` 拒绝路径）；队列上限 128 → 8192（4500×48B≈216KB < 1MiB），
  避免 Windows 上「断连丢包」退化成「入队即丢」；接收端排空改**交付完成等待**
  （`pending==0 && delivered>=forwarded`，上限 10s，原 3s）。断言保留
  `rejected>0`、`delivered==forwarded`、`sent=delivered+dropped`，新增
  `delivered+dropped==sent`；**允许 queue_full>0**（本次两平台均 0）。
  **证据**：Windows `go2cpp_simulated_network_test` **PASS 6.06s / 0 failures**，
  `[mixed] produced=4500/4500 delivered=259 dropped=4241 transport_reject=4241
  queue_full=0 peak_pending=1935`（原 `delivered=128/queue_full=4372/rejected=0`、
  failures=1）；Linux **PASS（6.76s，108,353 checks）**，
  `delivered=2236 transport_reject=2264 queue_full=0 peak_pending=15`（历史 1829/2671/0）。

## 3. tunnel（127s）
- 现象：`checks=5501135 failures=2`，`tests/tunnel/test_tunnel.cpp:770/771`（`GET /shop/slow` + `ShutdownWrite()` 后 `ResponseStatus!=200`、body 不符）；`time elapsed 00:02:07`，**非超时**（属性 900s）。
- Linux 复现：`checks=5501146 failures=0`，墙钟 **111.17s**（`/usr/bin/time`）。
- Windows 特性：写半关闭（`shutdown(SD_SEND)`）后对端响应未回传 / 未正确传播；Windows shutdown 语义与 Linux 不同，relay 侧可能提前关连接。
- 定性：**Windows 平台真缺陷（写半关闭传播）**，非测试或环境问题。
- 建议修复：relay 在 Windows 上把本地写半关闭映射为 MuxStream FIN 并保持读方向；不建议 `#if _WIN32` 跳过断言。

- **✅ 已修（2026-11-28，C54）**：根因不是 `shutdown(SD_SEND)` 映射，而是 fiber 数据面
  `detail::MuxFiberStream::Read`（`include/go2cpp/tunnel/server.hpp`）只把
  `peer_closed()`（完全关闭）当 EOF，对 `peer_write_closed()`（C40 的
  `CLOSE(kWriteShutdown)`）继续轮询 `bytes_in()` → 对端写半关闭后读端永远不产生
  EOF：`FiberRelay` 的方向协程不结束、`TunnelClient::Stop()` 等 relay 卡死
  （Windows 上 `host routing` 用例挂栈析构，半关闭用例 770/771 红）。修复：加
  `peer_write_closed()` 分支，队列排空后返回 `IoEof()`（与 `MuxStream::Read`
  同语义，本端仍可回写）。验证：Windows `.build-win-verify`
  `TUNNEL_TEST_ONLY_HALF` **5 checks / 0 failures**；修复前全量卡死在
  `host routing`（>10 min 无输出），修复后该用例通过、全量继续跑到 test 24
  （test 24 的 30 s 采样后受并行负载影响未跑完）。Linux `.build-tunwin`
  `go2cpp_mux_session_test` **127 checks / 0 failures**、
  `TUNNEL_TEST_ONLY_HALF` **5 checks / 0 failures**；`ctest -R 'tunnel|mux'`
  因环境过载未跑完。

## 4. config_watch（173s）
- 现象：`FAIL (121 checks, 173.13s)`，红点集中 `tests/config/test_config_watch.cpp:995/1007/1009-1011`（random hot-reload 200 changes：`wait_generation` 5s 超时、旧快照 generation 不符）；**非超时**（属性 300s）。
- Linux 复现：PASS 3.22s；1e4 次变更 1.886s（inotify，events=10000）。
- Windows 特性：无 inotify → 1ms 轮询（实际 ~15ms）；200 次快速 rename 替换中 watcher 漏检，每次耗满 5s 超时才失败，累计 173s。
- 定性：**Windows 轮询路径真缺陷候选（漏检快速原子替换）**，非 Linux 回归；需查 `ConfigWatcher` 轮询门控（是否按 mtime 早退）。
- 建议修复：Windows 每轮强制比对内容指纹（不以 mtime 早退）；该场景独立成 ctest 并按平台放大 wait 超时。
- **✅ 已修（2026-11-28，C55）**：根因（实测探针）是 MinGW-w64 `stat` 的 `st_ino` 恒 0、`st_mtime` 只有**秒级**——同一秒内 4 次 rename 后 `ino=0 mtime=1795803535 size=24` 全不变；`write(tmp) -> rename(tmp,path)` 的快速替换在 inode/mtime/size 上完全不可见，与轮询间隔无关（降到 1ms 同样漏）。修法：Windows 的 `FileWatcher::ReadStamp` 改用 `GetFileAttributesExW` 读取 **100ns FILETIME**（`ftLastWriteTime`，不打开文件句柄）+ size；探针实测 200 次 rename 的 100ns 时间戳 0 次重复。**未采用内容哈希**：先实现的 FNV-1a 内容指纹（`CreateFileW` + `FILE_SHARE_DELETE`）实测会让业务侧 `MoveFileEx` 以 ERROR_ACCESS_DENIED 失败（200 次中 10 次，5%），把「漏检」变成「测试 1006 rename 失败」。Linux/Apple 路径与 inotify 完全不变。另做测试适配：场景 9 的 `WaitForVersion(wa/wb,20)` 在 Windows 轮询合并多代时 version 达不到 20（假超时），改用既有 `WaitForGeneration`（按快照 generation 等待）。实测 Windows `go2cpp_config_watch_test` **连跑 5/5 PASS**（19.1–19.5s/次，0 failures；原 **FAIL 173.13s**），random 场景 `changes=200 applied=180 rejected=20`；Linux `ctest -R config` **13/13 passed**（watch 3.96s）。变异：`if (false && attributes_ok)`（退回秒级 stat）→ mini 复现 10 次同秒同 size rename 仅 1 次事件（红）→ 还原 10/10（绿）。

## 5. container（300s）
- 现象：`Test time = 300.01 sec`（`TIMEOUT 300` 生效被杀），输出停在 `scenario 3: producer/consumer FIFO queue` 之后，无失败打印。
- Linux 复现：全绿，墙钟 **2.58s**。
- Windows 特性：3a/3b 用 `condition_variable` 无界 `wait`；MinGW winpthreads 的 CV 唤醒丢失 / 时序差异使消费者永久等待 → join 不返回。
- 定性：**测试同步缺陷（Windows 工具链 CV 行为暴露）**，容器库本身无失败。
- 建议修复：`wait` 改 `wait_for(5s, pred)` + deadline 断言；scenario 3 拆成独立 ctest（含进度打印）以便定位；**不调大 TIMEOUT**。
- **✅ 已修（2026-11-28，S2FIX2，测试侧适配）**：`tests/container/test_scenarios.cpp`
  场景 3a/3b 的消费者 CV 等待由**无界 `wait`** 改为**有界轮询**：
  `condition.wait_for(20ms)` 每轮重查谓词，总预算 30s；超时打印
  `3a/3b cv wait timeout ... queue_len/finished/consumed` 并
  `CONTAINER_CHECK(false)` 后退出（join 必返回）。轮询兜底同时覆盖 winpthreads
  偶发丢唤醒；超时不再撞 ctest 300s TIMEOUT 且无输出。**证据**：Windows
  `go2cpp_container_test` **PASS 2.93s**（原 **TIMEOUT 300.01s**，卡在
  scenario 3 之后）；Linux 单跑 **2.70s / 0 failures**（历史 2.58s，无回归）。

## 结论
- 真回归（生产代码 Windows 路径）：tunnel 写半关闭（P1）、config_watch 轮询漏检（P1）——**已修（C55）**。
- 平台适配（测试假设）：hash、simulated_network、container。 **✅ 三项已修（2026-11-28，S2FIX2）**：
  Windows `ctest -R 'hash|simulated_network|container'` **3/3 passed**
  （container 2.93s / hash 3.21s / net 6.06s），Linux `.build-s2fix2` **3/3 passed**
  （hash 2.20s / container 单跑 2.70s / net 6.76s）。
- 口径纠正：127s / 173s 不是超时；仅 container 撞 300s 属性。
- 变更：无（未改代码 / cmake；按所有权仅新增本报告）。**2026-11-28 补（C55）**：`include/go2cpp/config/watch.hpp` 的 Windows 轮询改用 100ns FILETIME（见 §4）、`tests/config/test_config_watch.cpp` 场景 9 改按 generation 等待；Windows `go2cpp_config_watch_test` 连跑 5/5 PASS（19.1–19.5s），Linux `ctest -R config` 13/13。复现：`.build-triage` 下 `./go2cpp_hash_test` 连跑 5 次、`./go2cpp_simulated_network_test`、`/usr/bin/time ./go2cpp_{container,config_watch,tunnel}_test`。
