# 子线 TODO（2026-11-22，待确认后开发）

> 用户提出两条新子线：**A 配置模块目录化原子更新**、**B 网络流频道（Net Channel）**。
> 本文件是**理解草案 + 待确认决策点**；确认后再排期开发（不抢占大任务 4 收尾）。

## 子线 A：config 模块增强（目录化 · 模块化 · 原子更新）

### A. 需求（用户原话要点）
1. 启动时可**指定配置文件或目录**；
2. 未指定时，在**项目根目录下的 `config/`** 创建；
3. 以后按**目录方式、模块化**管理，而非单文件动态监听更新；
4. **以目录为单位的原子化更新**；
5. **不影响其他功能**（现有 config API/监听/热重载语义不能回退）。

### A. 设计草案（待确认）
| 项 | 草案 |
|---|---|
| 入口 | `Config::Open(path)`：`path` 是文件→单文件兼容模式；是目录→目录模式；未传或空→`<project_root>/config/`（自动创建） |
| 项目根判定 | ① 编译期 `GO2CPP_PROJECT_ROOT`（CMake 注入）；② 运行期从 exe 所在目录向上找 `CMakeLists.txt`/`config/`；③ 环境变量 `GO2CPP_CONFIG_ROOT` 覆盖 |
| 目录布局 | `config/<module>.ini`（每模块一文件）；可选 `config/<module>/<section>.ini` 二级 |
| **原子更新** | 写「新目录」`config.new/` → 校验（全部文件解析成功）→ **原子替换**：Linux `renameat2(RENAME_EXCHANGE)`（不存在时回退 `rename`）；Windows `MoveFileEx`（目录）或「旧目录改名 + 新目录改名」两阶段；失败回滚；进程内**快照切换**（`shared_ptr<Snapshot>`）保证读者看到一致视图 |
| 监听 | 目录级：Linux `inotify`（IN_CREATE/IN_MODIFY/IN_MOVED_TO）；Windows `ReadDirectoryChangesW`；**防抖合并**（如 50ms 窗口）后再做一次**全量一致性校验**（hash/版本号）→ 切换快照 |
| 兼容 | 旧 `Open(file)`/`Watch()` 单文件语义保留（deprecated 标记 + 弃用期）；目录模式下 `Watch(callback)` 语义扩展为「任意模块变更回调（带模块名）」 |
| 不影响其他功能 | 现有 config 测试全保留；新增目录模式测试与原子性测试（并发读写、崩溃残留清理） |

### A. 待确认问题（影响设计）
1. **项目根判定**：用编译期宏（CMake 注入绝对路径，跨机器不可移植）还是运行期向上查找？还是环境变量优先？
2. **原子更新语义**：要求「读者永远看不到半更新目录」还是「最终一致（短暂半更新可接受）」？前者需要快照机制 + 目录替换，后者简单得多。
3. **旧单文件监听**：是否保留（弃用期）还是直接删（breaking change）？
4. **目录布局**：`config/<module>.ini` 平铺，还是 `config/<module>/**` 层级？
5. **动态 IP 更新场景（子线 B 要复用）**：是否允许「只更新某个文件」也**整体原子**（即每次变更都重写整目录快照）？

## 子线 B：网络流频道（Net Channel）

### B. 需求（用户原话要点）
1. net + 分布式层面，**结合并发层 ContextChannel** 做**上层中间层**；
2. 目标：**网络层能像本地并发程序一样开发**（Send/Recv/Select/Close 语义）；
3. 提供**本机并发场景下的 net** 与**动态分布式设施**：
   - 分布式通道：`2PCChannel`、`RaftChannel`；
   - 动态配置：用子线 A 的 config 目录生成文件 → **动态 IP 更新**（方便维护）；
   - **分布式锁**：RedLock 全部功能（**锁续期**、**动态监听**），可用 **ZooKeeper 式 `/locks/...`** 路径命名空间。

### B. 设计草案（待确认）
| 层 | 内容 |
|---|---|
| L1 传输抽象 | `net::Stream`/`net::Listener`（已有 Socket）→ `Channel<T>`：`Send(T)`/`Recv()->T`/`TrySend`/`Close`/`Select`（与并发 ContextChannel 同形） |
| L2 协议适配 | `ChannelCodec<T>`（序列化：reflect/json 或 frame）；背压（有界队列）；断线重连（指数退避） |
| L3 本机并发 | loopback/TCP 下与 `go2cpp::ContextChannel<T>` 同 API；`net.Channel` 可在 Fiber 中阻塞（走 Scheduler） |
| L4 分布式通道 | `2PCChannel`（prepare/commit/abort 状态机 + 超时/回滚）、`RaftChannel`（**接口 + 可插拔共识**；完整 Raft 实现工作量大，建议先接口 + 内存/单机参考实现） |
| L5 动态地址 | 与子线 A 联动：`config/net/<service>.ini` 热更新地址表 → 客户端池动态刷新（原子切换） |
| L6 分布式锁 | RedLock：多实例 quorum、**续期**（watchdog）、**动态监听**（锁释放通知）、ZK 式 `/locks/<name>` 路径命名空间；依赖 Redis → **需要最小 RESP 客户端**（项目现无 redis 模块，需先实现或接口 + 内存 mock） |

### B. 待确认问题（影响范围/工期）
1. **范围**：RaftChannel 是「完整 Raft 实现」还是「接口 + 参考实现（可插拔）」？完整 Raft 是大工程（选主/日志复制/快照/成员变更）。
2. **Redis 依赖**：RedLock 必须有 Redis；项目无 redis 客户端——是先实现「最小 RESP 客户端」还是「接口 + 内存后端 + 文档说明」？
3. **ZooKeeper**：是「路径风格（`/locks/...`）自研」还是接入真实 ZK 客户端？后者需 ZK C 客户端依赖。
4. **网络通道的阻塞语义**：`Recv()` 在 Fiber 中阻塞是否走 Scheduler（需要 net 与 concurrency 深度集成）——已确认要做，但优先级？
5. **分阶段**：是否同意「L1–L2（本机 Channel）→ L5（动态地址）→ L4（2PC）→ L6（RedLock）→ L4（Raft 接口）」的优先级？

## 开发排期（草案，待确认）
| 阶段 | 内容 | 依赖 |
|---|---|---|
| S1 | 子线 A 全部（目录/原子/监听/兼容） | 无 |
| S2 | 子线 B L1–L3（Channel + codec + 本机） | S1（配置入口） |
| S3 | 子线 B L5（动态地址） | S1 + S2 |
| S4 | 子线 B L4 2PCChannel | S2 |
| S5 | 子线 B L6 RedLock（含续期/监听/RESP 或接口） | S1 + S3 |
| S6 | 子线 B L4 RaftChannel（接口 + 参考实现） | S2 稳定后 |


## 用户决策（2026-11-22 15:50，子线 A 已确认，可开发）

1. **项目根判定**：**编译期 CMake 指定**（`GO2CPP_PROJECT_ROOT` 编译期宏，默认 `${CMAKE_SOURCE_DIR}`）。
2. **原子性**：**读者永不看到半更新**（强原子）；场景是**读极多、写极少** → 读路径必须**零锁/原子快照**（性能优先）；
3. **旧单文件监听**：**保留**（不以它为默认方式）；**一旦指定单文件或目录，模式固定不可更改**；
4. **目录布局**：`config/<module>/<section>.ini`（层级）。

## 子线 B（Net Channel）：**等待用户后续指示**（用户明确「非常复杂，先加入 TODO，后续等我说」）

> 本文件的 B 草案保留作为讨论起点；**不排期、不开发**，等用户指示后再细化。


## TODO：Go API 覆盖率矩阵（可审计版，2026-11-22 用户要求「加入 TODO 即可」）

> 现状：大任务 1 的「Go 80% 以上常用接口」**没有系统性证据**——`go-api-compat.md` 验证的是
> 「JinShan relay 的 Go 依赖」（net/sync/channel/time/io 五类），不是 Go 标准库全集。
> 包级粗估约 35/40（≈87%），但 5–6 个是部分实现，**API 级覆盖率未知**；明确缺口：`regexp`、
> `log/slog`、`encoding/xml`、`text/template`、`unicode/utf8` 独立包、`database/sql`、`net/textproto`。

### 任务（待排期，预计 1–2 天）
1. **导出 Go 符号清单**：`go doc -all <pkg>` 或 `go list -f '{{.GoFiles}}'` + AST，覆盖 Go 常用 ~40 包；
2. **导出项目公开符号**：`clang -Xclang -ast-dump` 或正则扫描 `include/go2cpp/**`；
3. **生成三列矩阵**：`Go 符号 → 项目符号（file:line）→ 测试（file:line）`；
4. **统计**：包级覆盖率、API 级覆盖率（按符号数）、Top 20 核心包加权覆盖率；
5. **输出** `docs/modules/go-api-coverage.md`（含缺口清单 + 优先级 + 建议补齐顺序）。

### 验收
- 矩阵可复跑（脚本 + 命令）；
- 每行有 file:line 或「缺失」标记；
- 给出「是否达到 80%」的**可审计结论**（而不是拍脑袋）。


## TODO：项目裁剪工作（2026-11-22 用户要求「加入 TODO」）

> 目标：**可裁剪构建**——核心最小集可独立编译/运行，其余模块与第三方依赖按需启用；同时裁剪无用代码与产物体积。
> 当前状况：37 个模块目录 + 40 个顶层头 + 5 个第三方库（boost/fmt/sqlite/libcurl/openssl，见
> `important_docs/compiler_diff/MinGW_With_MSVC/01-*.md`）全部默认构建，无模块级开关矩阵。

### 任务（待排期，预计 2–4 天）

1. **模块级裁剪（CMake option 矩阵）**
   - 分级：`core`（runtime/fiber/scheduler/channel/context/error/time/sync/io 基座，**必选**）→
     `net`（socket/net/http/websocket）→ `rpc`/`p2p`/`tunnel`/`relay`/`distributed` → `storage`/`cache` →
     `media`/`frame`/`metrics`/`debug`/`config`/`logging`/`reflect`/`json`/`encoding`/`hash`/`compress`/`math`/`tools`
   - 每个模块 `GO2CPP_MODULE_<NAME>=ON/OFF`；关闭时：不编译源、不拉依赖、测试目标不注册
   - **验证**：`core-only` 构建 0 error + 核心测试全过；逐模块追加构建；依赖拓扑文档（谁依赖谁）
2. **依赖裁剪（第三方库归零）**
   - 逐个核查 `boost/fmt/sqlite/libcurl/openssl` 是 **production 依赖** 还是 **仅测试/对照依赖**（01-*.md 的调研材料）；
   - 仅对照用途的 → 移到 `-DGO2CPP_WITH_BENCH_REF=OFF`（默认 OFF）；production 依赖 → 评估可替换性
     （如 fmt → C++23 std::format）
3. **代码裁剪**
   - `docs/modules/loose-api.md` 的宽松 API 收编或删除；
   - 31 个 `TODO(...)` 标记逐条处置（收编/删除/保留说明）；
   - dead code（`nm` 未引用的公开符号）、未用 include、未用的测试辅助
4. **产物裁剪**
   - 按模块拆静态库（`go2cpp_core` / `go2cpp_net` / ...），exe 只链所需；
   - 体积/依赖审计：`objdump -p` + `size`，记录最小核心集 vs 全量的体积差与 DLL 依赖
5. **输出**：`docs/plans/trimming.md`（模块矩阵 + 依赖矩阵 + 依赖拓扑 + 最小构建命令 + 体积数据）

### 验收
- `core-only` 构建（0 error）+ 核心 ctest 全过有证据；
- 逐模块开关的组合至少验证 3 种（core / core+net / 全量）；
- 第三方依赖矩阵明确「production / test-only / none」；
- 体积数据（至少 3 组对比）。


## TODO：MinGW 性能对齐 —— **【不做了】（用户决策 2026-11-23）**

> **状态：不做（明确关闭）**。保留此条目是为了记录决策与依据，避免以后有人重新捡起来。

### 决策
- **性能以 MSVC 为基准**（Windows 原生编译器）；
- **MinGW 只要求「能编译 + 功能一致（正确性）」**；
- 性能项（A 类 ≤2.2×、D 类登记）仅作**参考数据**，**不作为验收判据**。

### 依据（为什么不做）
1. MinGW 的 **emutls**（`thread_local` 慢 5–10×）、**libmingwex x87 exp/log**（慢 9.4×）、**winpthreads**（pthread 模拟层）
   是「GCC 在 Windows 适配层」的**历史包袱**，**代码无法根治**（方案 C 实测 +10.6% 回归；方案 B 批 1 只 -4.3%）；
2. **工业界**：Chrome/Electron 不用 MinGW、Rust 官方推荐 `windows-msvc`（`windows-gnu` 二等公民）、Qt 官方二进制用 MSVC；
3. **Linux 侧（GCC 13.3 + glibc 2.39）没有这些问题**（native TLS/NPTL/现代 libm）——**跨平台 GCC 价值已被 Linux 覆盖**；
4. **收益比**：继续投入（方案 B 批 2/P1/P2，2–3 天 + 1 周工具链迁移）**最多到 2.0–2.2×**，稳定 ≤2× 仍需换 MSVC——**不值得**。

### 保留的成果（已提交，不撤销）
- **fdlibm exp/log 移植**（79c0d71）：MinGW 9.4×→1.44×，**Linux/Windows 都受益**；
- **位运算 Max/Min**（8eaadc4）：3.4×→1.2×；
- **方案 B 批 1**（8e31de9）：`WorkerContext.current` + `JumpContextFast(from,to)`，**无回归**（cap0 -4.3%，作为架构改进保留）；
- **hub C4714 修复**（d7d63ab）：MSVC `-8.1%`；
- **cap0 归因报告**（6fee47c）：工业依据 + 458ns 拆解（供未来参考）。

### 不再做（明确关闭）
- fiber cap0 **方案 B 批 2/P1**（剩余 TLS 搬迁、intrusive_ptr、节点池）；
- **P2 工具链迁移**（UCRT/LLVM-MinGW——且 emutls 是 GCC 的，换 CRT 不解决）；
- MinGW **性能复测/对齐**（05-PERF 的 MinGW vs MSVC 37 项判据**失效**，改为参考）。
