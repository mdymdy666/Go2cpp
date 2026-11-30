# os 差距矩阵（阶段②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `d768379`（feat/isolated），**不是** `E:\CodexWorkspace\Go2Cpp`。
  基线口径：`three-piece-why-rest24-2026-11-29.md:73`（os 7.5/9，`1❌2🟡3❌5🟡6❌7❌8🟡14❌15❌`）。
- 读法：只读 `src/os/**`、`include/go2cpp/os/**`、`tests/os/**`；行号为当前 HEAD；数据未复跑处标「未复跑」。
- 判定标记：✅ 达标 / 🟡 有但不合格 / ❌ 无。

## 1. 逐维矩阵（15 维）

| # | 维度 | 判定 | 代码/文档证据（file:line） | 根因 | 本轮动作 |
|---|---|---|---|---|---|
| ① | 分层图+依赖方向 | ❌ | 无 os 分层图；`docs/modules/os.md` 仅组件清单；`os.hpp` 头注释仍称「目录遍历留待后续」，与 `dir.hpp:120-202` 已实现矛盾 | A 从未画 | ⑤ 补「syscall 封装→File/Dir/Proc→Channel/MQ/SHM→Supervisor/Pool→Monitr」分层 + 方向表 |
| ② | 所有权/借用契约 | 🟡 | `File/SharedMemory/MessageQueue/Pipe/Pty` RAII + 幂等 `Close`（`shm.cpp:100-104`、`pty.hpp:156-160`）；`Process` 持有子进程「谁持有谁 Wait」（`proc.hpp:602`）；但无成表，`ProcessOptions` 全值拷贝未标「借用/拥有」 | D 把生命周期当所有权 | ⑤ 补 8 行所有权表（持有/借用/失效点） |
| ③ | 拷贝次数 | ❌ | 未量化。`Spawn` 路径：`ProcessOptions` 按 const& 传入但 argv/env 逐项 `std::string`（`proc.hpp:443-446`）；fork 前 `plan.argv/envp` 再建一次指针数组（`proc.cpp:723` 附近）；`Run` 收集输出 `std::string` 增长 | A 从未量化 | ④ `StatMany` 不做路径拷贝（`string_view` 入、结果出）；⑤ 用 malloc 计数实测 spawn/stat |
| ④ | 扩展点计数 | ✅ | 进程后端：`ProcessBackend`（`proc.hpp:553`）+ `DefaultProcessBackend()`（`:574`）+ 平台 TU（`Go2CppModules.cmake:325-329`）= **2 处**；通道：`ChannelRegistry::Register`（`channel.hpp:566/572/578`）= **1-2 处**；`Condition` 注入（`supervisor.hpp:106-131`）= 1 处 | — | ⑤ 计数表引用，不加新扩展点 |
| ⑤ | objdump 指令数 | ❌ | `docs/reports/asm-os.md` 为旧档（迁移前）；本轮无 `objdump` 前后对比；`os.md:65` 无指令数 | D 旧档当现行 | ⑤ 对 `Spawn`/`StatMany` 出 `.text` 指令数（`objdump -d` + 符号范围） |
| ⑥ | perf/IPC/cachegrind | ❌ | WSL2 `perf_event_paranoid=2` 无 PMU（团队已知）；os 无 cachegrind/Ir 数据；旧文档 29.5 GiB/s 无装置复跑 | E 无权限 + A 未做替代 | ⑤ 用 callgrind 补 spawn/stat 的 Ir（无 PMU 的替代证据） |
| ⑦ | 18 类对照+物理下限 | ❌ | 全仓「18 类」在 os 下 0 命中；仅 API 覆盖矩阵（`os.md` §5），无「syscall 语义类」对照 | A 从未做 | ⑤ 补前 5 类：进程启动/文件 IO/目录遍历/IPC 通道/共享内存 + 物理下限（syscall 次数×最小指令） |
| ⑧ | L1 测试量 | 🟡 | `go2cpp_os_test` 23 场景；A2 单轮 `checks=134`、error_bridge 276；`os.md` 记录 1,189,900 operations；但无 ctest 全量通过率（本轮未跑） | B 证据分散/未复跑 | ⑤ 复跑 `go2cpp_os_test` 记录 checks/failures |
| ⑨ | L2 1e6 | ✅ | `test_os_file.cpp:654 ScenarioMillionRoundTrip`（1e6 次往返，已有） | — | ⑤ 复跑记录 |
| ⑩ | L3 10 万固定种子 | ✅ | `test_os_file.cpp:1152 ScenarioRandomFileOps100k`，种子 `0x20261128b0`，8 类随机操作，`mismatch=0`（`os.md` B 阶段段） | — | ⑤ 复跑记录 |
| ⑪ | L4 ≥3 场景 | ✅ | 23 场景（`test_os_file.cpp:1302 main`），含大小文件/错误/ENOENT/目录当文件/关闭后读 | — | — |
| ⑫ | L5 混合 | ✅ | `ScenarioMixedFilePipeline`（`:1055`）写者/慢读者/关闭后 EBADF；另有 A2 混合并发 | — | ⑤ 补信号/子进程崩溃混合（见 ⑤） |
| ⑬ | L6 变异 | 🟡 | `os.md` 有两次变异记录（`ReadAt` 关闭检查、超长路径 5000→10），但不在本 HEAD 复现；本轮④新增 `StatMany` 必须变异 | B 记录非本轮 | ④ 改坏 `StatMany` 边界→红→还原绿 |
| ⑭ | 5 轮 CV+同窗口 | ❌ | 无 5 轮 `taskset`；`os.md:65` 自述「未做 5 轮、未算 CV」；A2 单轮 1.423 ms/spawn 不可作验收 | A 未做 | ⑤ 5 轮 spawn/stat 中位 + CV + 同窗口对照 |
| ⑮ | ≥2 库×5 维 | ❌ | 无 libuv/Boost.Process 实物对照；`os.md` 无对照章节；本轮①只做源码调研 | A 从未做 | ⑤ vs libuv（fork/exec/stat）+ Boost.Process（spawn）至少 2 库×5 维；受环境限制时用同机 C 探针，记偏差 |

## 2. 关键差距拆解

### 2.1 ⑤/⑥/⑮ 为什么是「同一批交付物」

⑤ objdump、⑥ Ir、⑮ 库对照都需要「可独立编译的最小探针」：`spawn` 一次 + `stat` 一次 + libuv `uv_spawn`/`uv_fs_stat` 一次。
os 现有测试二进制混了 23 场景，无法直接量单路径；本轮 ⑤ 用 `tests/os/bench_os_syscalls.cpp`（独立 main，手工 g++）产指令数与计时，
不注册 CMake（避免共享 cmake 冲突）。

### 2.2 ⑧ API 覆盖 86.9% 的真缺口

- 未覆盖 52 行：`AsyncIoBinding` 6 项（需 `IOManager`+Fiber）、`monitor` 20 项（窄接口扫描不到）、`channel` 7 项、`proc` 3 项。
- 本轮 ④ 新增 `StatMany` 会新增 1 个 public API，必须同步测试，覆盖率按新分母重算（见 ⑤ 报告）。

### 2.3 ② 所有权现状（已核）

| 对象 | 持有者 | 借用/弱引用 | 失效点 |
|---|---|---|---|
| `File` | 调用方（栈/成员） | 无 | `Close()` 或析构；关闭后 `Read/Write` 返回 EBADF |
| `Process` | 调用方 | 无 | `Wait` 后仍可 `Kill`（返回 ESRCH）；析构不隐式 wait |
| `SharedMemory` | 调用方 | `SharedRingBuffer` 借用 `ring()` | `Unlink` 只删名字，映射存活到 `Close` |
| `Pty` | 调用方 | `AsyncIoBinding` 持 `shared_ptr` 快照（`io_capability.hpp:126`） | `Release*/Close*` 幂等 |
| `Supervisor/Pool` | 调用方 | `ManagedSpec` 值拷贝 | `Stop/Shutdown` 后 `Submit` 拒绝 |

## 3. 本轮（阶段 1-4 + ⑤部分）动作清单

1. ④ 开发 `StatMany`：`include/go2cpp/os/dir.hpp` + `src/os/dir.cpp` + `tests/os/test_os_file.cpp` 场景；1 项 1 commit。
2. ⑤ 产 `docs/reports/t3/asm-os.md`（现档，补 objdump 指令数）、`docs/research/os-bench.md`（5 维对照 + CV）。
3. ⑤ 架构 4 项（分层图/所有权/拷贝/扩展点）+ 18 类前 5 + L1/L2 复跑写进 `docs/reports/t3/module/os.md` 新段。
4. 不做（记 ⑮/⑥ 限制）：真实 PMU `perf`（WSL2 无权限）、libuv/Boost 本地安装（无网络/时间），用源码函数语义 + 同机探针替代并在报告标「替代证据」。
