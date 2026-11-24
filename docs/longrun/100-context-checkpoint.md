# 100 · 上下文进度检查点（2026-11-22 22:40）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

## 一、当前状态

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **分支**：`feat/isolated`
- **HEAD**：`89cd52c`（标准跑法复核提交；其后工作树仅保留 `cmake/Go2CppModules.cmake` 裁剪半成品，未提交）
- **定时任务**：`schedule-c50d0450-d768-4cea-9871-3a5301dac633` —— **用户要求取消**（本检查点写入时已删除）
- **进程**：Windows `tasklist` 无 `go2cpp_*`/`ninja`/`cmake`/`cl.exe` 残留；WSL 曾清理一次
  `go2cpp_tunnel_test`（197% CPU × 19 分钟）+ `ctest` + 包裹 bash

## 二、本次已完成的重大成果（全部已提交）

### tunnel（从「别人不用」到「三平台可用」）
- **P0-1 流泄漏**（ee7117b）：HEAD/304 无 body 完成即释放；50×HEAD 120s → 流 0（基线 50 泄漏）、fd/线程 7/7。
- **P0-2 并发**（64c1cd5）：max-streams 统一 1024、超限 503+指标（172/172）、CLOSE 超车修复；**1000 并发 21.4% → 100%**。
- **T-03 Spawn 静默**（219b3d4）：Spawn 返回 bool + `spawn_failures_total` + ERROR 日志（errno）+ 公网 503。
- **T-08 client RSS**（d2773a1）：分配器常驻根因（glibc mmap 阈值 128K→256K）；mallopt + 60s idle trim；**66.5MB → 10.0MB**。
- **安全批一**（ee7117b）：token 必填、禁子域顶替、session-id 绑定（sha256 前 16B）、max_connections/registrations。
- **TLS**（0ad8c14/aa10aa9/4530831/7ca1d09）：Linux OpenSSL 透明层（control+data 每连接 TLS、fail-closed）+ CLI
  `--tls/--tls-cert/--tls-key/--tls-ports/--tls-ca` + session-id 回传；**Windows 无 OpenSSL → fail-closed（rc=2，env 路径堵死）**。
- **T-04 协程模型**（621f116）：accept 单线程 + 每连接协程（ucontext）——Linux 明文 1000 并发 **11–12 线程/91–119MB**
  （旧 4807–5105/482–512MB）、1.13–1.23s（旧 3.5s）。
- **架构债 A**（68b49b5）：`FiberRuntime` → `concurrency/coroutine.hpp`（580 行，零状态派生）。
- **TLS 协程**（94d4eb8）：WaitFd 每 fd watcher（libuv uv__io_t）+ 每等待节点（Go sudog）；**TLS echo 1000/1000 6 线程、
  端到端 1000/1000 12 线程 0.64s**（旧线程模式 4499–4687）。
- **Windows 协程**（97d9256）：`detail::MakeContext/JumpContext`（fcontext）；**MSVC/MinGW 1000/1000 @ 42 线程**（旧 6032）。
- **metrics 端点**（4f0b6c6）：`/__tunnel__/metrics`（Prometheus 10 项）+ `/__tunnel__/status` JSON + `--metrics-token`。
- **易用性**（0891cb9）：`run_pair.py` 零参数一条命令（明文/TLS）+ quickstart 60 行；**CI 脚本**（ca0407b，8/8 PASS 62.6s）。
- **测试覆盖**（a2819bd）：7 组 184 checks；`go2cpp_tunnel_test` 5,501,102 checks/0；4 变异红绿。
- **文档 13 份**：audit/stress/stress-final/stress-v2/security/tls/tls-coroutine/tls-coroutine-impl/before-after/reply/deploy/
  doc-index/windows-verify/windows-coroutine/tests（`docs/reports/t3/tunnel-*.md`）+ 主文档 153 行 + 部署 120 行 + 集成示例。

### Go API（可审计）
- **覆盖率矩阵**（28941c8/`scripts/go_api_coverage.py`）：Go 1.27.1 AST 3320 导出符号 → **API 28.37%**（942/3320）、
  核心 32.34%、Top20 加权 38.2%；**80% 未达成且数学上限 65.3%**（15 零覆盖包），A+B 全做 79.91%（**325–670 人日**）。
- **170 个 A 类别名**（f739b38）+ **sync/atomic 94 符号**（04bf488，100%，三平台 × C++20/C++17 全 195/0）。

### 其他
- **config 目录化强原子**（345a97d/9b56a5e/2eccd06/090e39c）：`config/<module>/<section>.ini`、torn=0（80 万读×100 更新）、
  读性能 ratio ≤1.08、Linux 13/13 + MinGW 133+26 checks、MSVC forceinline 44→17ns。
- **安全 P2**（21987e2）：18 解析 TU 栈保护 + `-lssp` 静态（0/268 DLL 依赖）+ CET + `/guard:cf`。
- **代码质量**：Linux 0 warning、MinGW winsock **18→0**、MSVC C=667 记录；compiler.hpp 24 处迁移 + 例外清单。
- **依赖审计**（2914a62）：boost/fmt/libcurl=**none**（可删）、sqlite 可选、OpenSSL production；**TLS 配置 2 风险已修**
  （912bd70：net.cpp 条件编译 + 自适应 TLS 默认）。
- **标准跑法**（89cd52c）：sync 5.53s（门禁 300s）、tunnel Linux 明文/TLS PASS、MinGW 0.66s、MSVC 0.41s、p2p 需参数。

## 三、未完成 / 恢复入口

### 2 个 agent 的检查点（用户要求保存后等待唤醒）
| agent | 任务 | 检查点（应已写） |
|---|---|---|
| `63169d39-d027-43d1-b79d-3f3790106181` | 大任务 4 全量复测（→04-VERIFICATION + task4 §1/§2） | `docs/longrun/agent-63169d39-checkpoint.md` |
| `b7641ab5-a2d2-4162-9bb1-c3d18962dbd8` | 大任务 4 性能定稿（→05-PERF §9/§11/§12 + task4 §3） | `docs/longrun/agent-b7641ab5-checkpoint.md` |

**唤醒方式**：`send_message(<agent_id>, "继续")`（它们读自己的检查点恢复）。

### 大任务 4 剩余（未定稿）
1. **正确性**：全量复测（Linux/MinGW/MSVC 最新 HEAD）→ `04-VERIFICATION.md` 定稿；
2. **性能**：`05-PERF.md` §9/§11/§12 定稿（A 类现状：fast cap0 1.90× 达标、lease 0.947× 达标、hub 1.241×、
   fiber cap0 3.11× emutls 硬约束、D 类 19 项工具链）；
3. **代码质量**：MSVC 667 warning 分类/清零（已记录，未清）；
4. **`task4-phase3-report.md`** 最终定稿。

### 新 TODO（用户已加入 `docs/plans/subline-todo.md`）
1. **Go API 覆盖率矩阵**：已完成（28.37% 可审计）；**路线图**：现实 43.7% 需再补 ~500 符号（A 类第二批已中断）；
2. **项目裁剪**：`cmake/Go2CppModules.cmake` 有 +47 行半成品（`GO2CPP_MODULE_NET` 开关）；需完成 core-only 构建验证；
3. **T-05**（Windows 路径模式未覆盖）；**Windows TLS 真加密**（Schannel 3–5 人日 / 静态 OpenSSL 1.5–2 人日）；
4. **子线 B**（net/分布式 Channel）：只留 TODO，等用户指示。

### 关键注意
- **`go2cpp_tunnel_test` 慢**：正常 82–98s，但在 63169d39 的 ctest 中出现 5.5min+、185–197% CPU——需查是否与
  `GO2CPP_MODULE_NET` 裁剪半成品（构建不完整）有关；agent 检查点里应有判断；
- **进程纪律**：跑测试必须 `timeout`；跑完 `ps aux | grep go2cpp_` 确认 0 残留（今晚两次因无超时导致卡顿）。
- **文件所有权**：同文件多 agent 曾两次冲突（`coroutine.hpp` 被整体覆盖后合并、`m_fiber_mode` 交叉）——下次派发
  必须写「区段所有权」（`#if` 分支/函数级）。

## 四、2026-11-23 补充（#347/#231 定性 + 教训）

- **#347 tunnel_test「卡死」根因**：工作树裁剪半成品 `cmake/Go2CppModules.cmake` 破坏 CMake reconfigure →
  `ninja` 无法重编 → 跑的是 2026-11-22 19:57 旧 exe（旧 exe 卡在端到端）。**回滚该 cmake + 重建后：84.13s、
  checks=5,501,102 failures=0**。
- **#231 bento_http_server**：3/3 rc=0 → **flaky**。
- **裁剪 TODO 重做时必须**：独立分支/独立 build，**不得把半成品留在主工作树的 cmake**；测试前先 `ninja` 确认
  reconfigure 成功 + exe 新鲜。

## 五、2026-11-23 16:25 最终状态（大任务 4 三份报告定稿）

| 文档 | 状态 | 关键数字 |
|---|---|---|
| `04-VERIFICATION.md` | **定稿**（§9.1–§9.7） | Linux **371/371**；MinGW **255/259（98.5%）**；MSVC **271/275（98.5%）**；#347=构建产物过期（已修）；#231=flaky |
| `05-PERF.md` | **定稿**（§8–§12） | 37 项 **6/31/33/4**；A 类 fast cap0 1.90×（≤2×）、lease renew 0.947×（≤10% 达标）、hub 1.24–1.39×、fiber 3.11×（emutls）；**≤10% 未达成（6/37）** |
| `task4-phase3-report.md` | **定稿**（11-23 段 + 头部） | 三平台数字 + 五维对照 + 9 条未完成项 |

- **三平台 fail 集合**：MinGW 3（token/配对/flaky）、MSVC 3（token/配对/参数）——**跑法类，无稳定产品缺陷**；
- **bench n=15**：`relay/fast` 的 exe 未构建（需 `GO2CPP_BUILD_BENCHMARKS=ON`）；**05-PERF §12 已有 11-22 的 15 轮数据**
  （@0a57af9，含 b9c30d8/dc42a71），其后仅 tunnel 协程改动（不影响 math/relay/fast bench）→ **数据有效，不重跑**。
- **剩余（新 TODO，非大任务 4）**：项目裁剪（cmake 半成品已回滚，TODO 重做）、Go API A 类第二批/Top 缺口补齐、
  T-05（Windows 路径模式）、Windows TLS 真加密、子线 B（等用户）。

## 六、fiber cap0 优化路线（2026-11-23 17:45，工业界依据）

- **现象**：MinGW 687ns vs MSVC 228ns = **3.01×**（cap0，无缓冲 rendezvous；cap64 仅 28ns、cap1024 5.5ns → cap0 是最坏场景）。
- **工业界标准做法**（都有源码）：
  - **Boost.Context** `jump_fcontext(from, to, data)`——切换函数携带 from/to，**零 TLS**；
  - **libco** `co_swap(from, to)`——同上；
  - **Go runtime** `getg()` 是 1 条指令（编译器插入），C++ 无此机制 → 只能**显式传参**；
  - **seastar** 每核 `engine` 成员（每 worker 结构体字段，非 TLS）；
  - **C++20 coroutine** `coroutine_handle` 显式对象——标准方向。
- **本项目路线**：
  - **P0-a**：切换函数携带 from/to + park/wake 显式传 `Fiber*`（零 TLS）——预期 -300ns；
  - **P0-b**：`WorkerContext` 每 worker 栈上结构体（批 1 已铺），把 `t_scheduler`/`t_task`/`t_machine_id` 全搬入——预期 -100ns；
  - **P1-a**：`ChannelBindManaged` shared_ptr → `intrusive_ptr`（同线程非原子）——-20~40ns；
  - **P1-b**：热路径同 DLL/inline（减少跨 DLL PLT）——-30~60ns；
  - **P2**：换 native TLS 工具链（UCRT/LLVM-MinGW）——彻底消除 emutls（**工具链决策**）。
- **预期**：P0 后 ~2.37×；P1 后 ~1.97×（边缘）；P2 后 ~1.3×（稳定 ≤2× 需 P2）。
- **已否决**：方案 C（包装 TLS）——实测 MinGW **+10.6% 回归**（3.12×→3.47×），已回滚（f37fd2e/3ce9410 记录）。
- **当前**：0a714c29 在做 cap0 归因（对账 458ns 差距），之后派批 2（P0-a/P0-b 剩余）。

## 七、2026-11-23 18:15 收尾状态（定时任务已取消）

- **HEAD**：`d95a0b2`（未来计划）+ 之前成果；分支 `feat/isolated`。
- **大任务 4 状态**：
  - 三份报告**已定稿**（04-VERIFICATION §9.1–§9.10、05-PERF §8–§12、task4-phase3-report 11-23 段）；
  - **性能判据已变更**（04 §10）：MSVC 为基准、MinGW 仅参考；**MinGW 性能对齐关闭**（subline-todo「不做了」）；
  - 正确性：Linux 371/371、MinGW 255/259、MSVC 271/275（fail 全为跑法/flaky，0 稳定产品缺陷）。
- **本轮清零成果**：flaky 7/8（bento/config_perf/rd_net/future/park/config_watch/debug_scheduler）、OOM 12 处、
  hub C4714（-8.1%）、status 默认鉴权、文档 22/22、fiber 方案 B 批 1（-4.3%，架构改进保留）。
- **剩余问题与计划**：全部记录在 **`docs/plans/future-plan.md`**（五维判据 + 5 个决策项 + P0/P1/P2 清单 + 工作量）。
- **已关闭**：MinGW 性能对齐、FORTIFY/CET（记录）、loose-api 22/22。
- **定时任务**：`schedule-7bae456d` **已取消**（按用户要求）。
- **恢复入口**：读本文件 + `future-plan.md` → `git log -1` → 按 future-plan §三 P0 开始（三平台复测/bench_tunnel 定性/文档同步）；
  决策项需负责人确认。

## 八、2026-11-23 23:30 最终检查点

- **HEAD**：`ff644d4`（最终收尾报告）→ 其后有 10-progress/worktree 归档提交；分支 `feat/isolated`。
- **Linux 全量 ctest 最终**：**371 项，1 flaky**（`p2p_test_relay_stop` 3/3 复跑绿）→ **有效 371/371**（04 §9.9）。
- **MinGW/MSVC**：255/259（98.5%）、271/275（98.5%）——3 fail 均为跑法（token/配对/参数），0 稳定产品缺陷。
- **本轮全部成果**（详见 `docs/reports/t3/final-summary-2026-11-23.md`）：
  flaky 8/8、OOM 12 处、hub C4714（-8.1%）、status 默认鉴权、**公网入口 TLS**（0b5415d）、栈保护扩展（6 TU）、
  MSVC warning 14→0、8 业务点宏迁移、工作树 24 项归档、**两处真实回归修复**（CloseKey FORCE_INLINE ABI / 批 1 回滚）。
- **判据**（04 §10）：正确性/功能/易用性/可扩展性达成；**性能改为 MSVC 基准、MinGW 仅参考**（MinGW 性能对齐关闭）。
- **剩余项**：`docs/plans/future-plan.md`（P0：MinGW/MSVC 子集复跑（进行中 2ec1c2dd）；P1：T-05、Go API 二批（需新建
  slices/maps 头，暂缓）；决策项：Windows TLS 真加密、ACL、裁剪、工作树 24 项处置）。
- **定时任务**：`schedule-9667f4e0-ef02-4cfa-946d-754ac4b50817`（15 分钟/轮，active，**绝对禁止停止**）。
- **恢复入口**：读本文件 + `future-plan.md` + `final-summary-2026-11-23.md` → `git log -1` → 按 future-plan P0 继续。

## 九、2026-11-24 01:30 补充

- **T-05 修复（4543768）**：`RelayBytes` 空闲超时（默认 90s）+ `PumpOne` 累计 1s 读超时 → Windows 半开连接不再永久泄漏；
  `tunnel_test` 5,501,102 checks 0 failures。
- **未完成**：server raw splice watchdog（`EofClosingStream` 类型问题，TODO ~0.5 人日）。
- **工作树 24 项遗留已处置**（6 批 warning/小修复提交，测试验证 go2cpp_tests 全绿 + 67 项受影响测试 100%）。
