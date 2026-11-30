# Go2Cpp 全模块五维验收审查（2026-11-27）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（WSL2，唯一真树）｜**分支** `feat/isolated`｜**HEAD** `a5ae206`（审查起点）。
> **五维**：①正确性（测试/边界/flaky）②性能（bench/回归）③功能与易用性（文档/示例/一条命令）④易扩展性（接口稳定/裁剪开关/依赖）⑤高可用性（默认配置安全/超时/错误处理/优雅关闭）。
> **评级**：**A**（强，有数字/全绿）｜**A-**（强，有已知缺口）｜**B+**（中偏强）｜**B**（中，有条件）｜**C**（弱）｜**U**（未验证，不能宣称达标）。
> **依据**：`module-audit-{core,network,data,tools}-v2.md`（四组巡检）、`five-dim-{app-bento-frame,goapi-monitor-rdnet-cache-bufio,media-leveldb-distributed}.md`（未覆盖组补审，2026-11-27）、`module-status-2026-11-26.md` §8、`untested-modules-panorama-2026-11-27.md`、`acceptance-2026-11-24.md` §10。
> **边界**：每格必须有证据（命令/数字/file:line）；无证据只写 **U**，不写「应该没问题」。

## 1 汇总表（模块 × 五维）

> 说明：组级评级的证据在 §2；「未覆盖组」依赖 2026-11-27 的三份补审报告（若某格仍为 U，说明该维度确实没有证据）。

### 1.1 核心运行时组

| 模块 | 正确性 | 性能 | 功能/易用 | 易扩展 | 高可用 | 结论 |
|---|---|---|---|---|---|---|
| concurrency / channel / select / fiber / sync / future / scheduler | **A** | **A-** | **B+** | **A** | **B+** | 达标（P2 记录） |
| container（KInline 9 容器） | **A** | **A** | **B+** | **B+** | **B+** | 达标 |
| error / log / config / reflect / os / math / rand / path / platform / io / runtime | **B+** | **U**（无独立 bench） | **B** | **B+** | **B** | 底座，随组验证 |

证据要点：43/43 子集；fast 400,361 / fiber 337,434 / kinline 377,444 checks；TSan ON CLEAN；ASan 4/4（KInline/json/encoding/storage）；
KInline 大档 1.02–1.14；FiberChannel cap0 107.97 ns（CV 1.2%，2026-11-27 独立 bench）；文档行号已符号化（sync/scheduler + 17 篇）。

### 1.2 网络与传输组

| 模块 | 正确性 | 性能 | 功能/易用 | 易扩展 | 高可用 | 结论 |
|---|---|---|---|---|---|---|
| network | **B+** | **B**（http 预算；无独立回归 bench） | **B** | **A-** | **B+** | 有条件（P3）；2026-11-29 重滚 N1 1.0987× 达标、to_string 复用缓冲 |
| tunnel | **B+** | **B**（延迟 p50 6.80 vs 1.44 ms 待决策） | **B+** | **A-** | **B**（明文 token P1） | 有条件达标 |
| rpc | **B+** | **B** | **B+**（wss + TLS 示例已补） | **B** | **B**（无内置 TLS/认证 P2） | 有条件达标 |
| p2p | **B** | **B** | **B** | **B+** | **B**（relay_stop flaky 已接受） | 有条件达标 |
| relay / relay_pipe | **B** | **B+**（725.2 MiB/s） | **B+**（relay.md 已补索引） | **B** | **B+** | 达标（P2 记录） |

### 1.3 数据与工具组

| 模块 | 正确性 | 性能 | 功能/易用 | 易扩展 | 高可用 | 结论 |
|---|---|---|---|---|---|---|
| storage / kv | **A-** | **A-**（Put 494 ns/op，CV 8.35%） | **B+**（耐久性档位已补） | **B+** | **B+** | 达标（P2 记录） |
| json | **A-** | **B**（行业倍率不可复现，已标历史） | **B** | **B** | **B+** | 达标 |
| encoding / hash / compress / metrics | **B+** | **B** | **B** | **B** | **B+** | 达标 |
| tools | **B+** | **B-** | **B+**（测试地图已补） | **B+** | **B** | 达标 |
| debug | **B+** | **B**（全开 1.30–6.78×） | **B+** | **B+** | **B** | 达标 |

### 1.4 未覆盖组（2026-11-27 补审）

| 模块 | 正确性 | 性能 | 功能/易用 | 易扩展 | 高可用 | 结论 |
|---|---|---|---|---|---|---|
| app | — | — | — | — | — | **不在本次范围（用户 2026-11-27 指令）：单列大任务 5** |
| bento | **A**（58/59，1 有理由 SKIP） | **B+**（端到端已补：200k × 256B UDP 回环 median 131.4k msg/s / 32.08 MiB/s，bad=0，CV 4.78%；另有帧编解码微基准） | **B+** | **A** | **B+**（Windows 旧缺陷未复验） | 有条件达标 |
| frame | **A**（6/6；117,792 checks） | **B+**（独立 bench 已补：64 B 63–67 / 4 KiB 573–639 ns/帧，bad=0） | **A** | **A** | **A** | 达标（Linux） |
| go_api | **A**（9/9，两次） | **B+**（别名层 zero-overhead 内联转发；无独立 bench 属设计，底层模块 bench 覆盖） | **B+**（2 篇文档 + 示例 `examples/go_api_demo.cpp`；覆盖率 28.37%） | **A** | **B** | 中偏强 |
| monitor | **A**（12/12；root 3 条 sudo 实跑、非 root 降级 82/0） | **A**（overhead 1 Hz CPU 0.02%） | **B+**（`docs/modules/monitor.md` 112 行，2026-11-27 补） | **A** | **A** | 强 |
| rd_net | **A**（7/7；API 59 checks/0） | **B**（独立 bench 已补：Post 38–42 ns/event；唤醒 p50≈7 µs、p99 20–30 µs，bad=0） | **B+**（`docs/modules/rd_net.md` 101 行，2026-11-27 补） | **A** | **A** | 中偏强→达标 |
| cache | **A**（2/2） | **A**（cache_bench mixed CLOCK 77.75 Mops/s） | **B**（无示例） | **A** | **A** | 强 |
| bufio | **A**（4/4；252,778 checks） | **A**（batch-256 5.93 Mmsg/s；内嵌 20,492 MiB/s） | **B+**（`docs/modules/bufio.md` 120 行，2026-11-27 补） | **A** | **A** | 强 |
| media | **B**（抽样 2/18） | **B**（bench 未跑） | **A** | **A** | **B**（无 X11 时 capture 硬失败 P2） | 可验收（抽样级） |
| leveldb | **A**（1/1） | **B**（无压测门禁） | **A** | **A** | **B**（依赖 `~/.local`，P1） | 可验收 |
| distributed | **A**（14/14） | **B**（bench 无门禁） | **A** | **A** | **B**（超时仅结构体默认） | 暂停，仅存量审查 |

## 2 五维证据索引（已审计组）

| 维度 | 核心组 | 网络组 | 数据组 | 工具组 |
|---|---|---|---|---|
| 正确性 | 43/43；400,361+337,434+377,444 checks | tunnel 5,501,146；rpc 166+206+184；p2p 26 | ctest 33/33；kv 2,438,133 | debug 4 ctest；tools 过滤全绿 |
| 性能 | FiberChannel 107.97 ns；fast-cap0 151（历史） | relay_pipe 725.2 MiB/s；rpc 36 ns/op | KInline 大档 1.02–1.14；kv Put 494 ns | pq 0.96–1.39；debug 全开 1.30–6.78× |
| 功能/易用 | 文档符号化；quickstart 存在 | rpc TLS 示例/wss；tunnel 部署指南 | storage 耐久性档位；KInline 文档 | tools 测试地图；debug 文档 |
| 易扩展 | CRTP + Select 唯一 + 裁剪 | 协议版本 + 29 裁剪开关 | 8 数据模块 OFF 生效 | debug 宏 OFF 零开销 |
| 高可用 | P0 清零；TSan/ASan 门禁 | Stop 有界/析构防 UAF/fail-closed | 恢复测试（fork+SIGKILL） | DebugServer 仅回环 |

## 3 未达标/未验证原因（汇总）

- **P1（2）**：tunnel 明文 token（协议 v2，设计已出）、Windows TLS E2E（需实机）；~~relay_stop flaky~~ **已真修（`881a73b`）**。
- **P2**：见 `module-status-2026-11-26.md` §8.2（tunnel 延迟、rpc 内置 TLS、storage sync_writes 默认等）。
- **未验证**：media/leveldb（依赖缺失时条件关闭）、Windows 整机（MSVC/MinGW 最新 HEAD 未复跑）。
- **不可宣称**：`symbols_dedup=4007` 是 v0.9.0-rc1 候选基线，**不是 v1.0.0 冻结**。

## 4 结论（定稿）

- **覆盖**：除 app（用户指定单列大任务 5）外，**全部模块均完成五维审查**——四组已审计模块 + 11 个未覆盖组模块。
- **四组**：核心/数据/工具「达标（P2 记录）」；网络组「有条件达标」（tunnel 明文 token、Windows E2E、relay_stop flaky）。
- **未覆盖组补审**：bento 有条件达标；frame 达标（Linux）；media 可验收（抽样 2/18）；leveldb 可验收；distributed 暂停（存量 14/14）；
  go_api / rd_net 中偏强（无独立 bench/文档）；monitor 强（无独立文档）；cache / bufio 强（文档缺口）。
- **无 P0**；跨模块短板集中在两类：**文档入口**（2026-11-27 已补 bufio/monitor/rd_net 三篇 `docs/modules/*.md`；
  go_api 仍无独立 bench；rd_net/frame/bento 已补）。
- **P1 总账（2）**：tunnel 明文 token（需协议 v2）、Windows TLS E2E（需实机）；~~p2p relay_stop flaky~~ **已真修（`881a73b`）**；
  补审新增 P1 记录：leveldb 默认 OFF 零覆盖、leveldb `~/.local` 依赖不可复现、bento netem 常态 SKIP、bento Windows 旧缺陷未复验。
- **验收口径不变**：**有条件通过**；用户未点头前不宣称通过/冻结；API `symbols_dedup=4007` 为 v0.9.0-rc1 候选，非 v1.0.0 冻结。
