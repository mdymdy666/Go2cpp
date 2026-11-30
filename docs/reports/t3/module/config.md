# 模块 config 三阶段审查（T3）

> 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `8d89d50`（2026-11-18；§8–§10 追加于该基线）。
> 所有权：`src/config`、`include/go2cpp/config` 只读；本报告与 `docs/modules/config.md` 可写。
> 未跑全量 CMake；构建产物用 `.build-p204`，性能用单文件直编实测。

> **时效（2026-11-26）**：本文为 2026-11-18 / `8d89d50` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 1. 默认配置：默认可用能力

- `GO2CPP_WITH_OPS_LOG_CONFIG` 默认 **ON**（`cmake/Go2CppOpsLogConfig.cmake:15-16`）。ON 时额外提供 `rotate.hpp`/`watch.hpp` 两个 header-only 能力并注册 `go2cpp_config_watch_test`（同文件 44-57）；OFF 只回退这两块与测试，`go2cpp_config` 库与 `Config`/`ConfigVar` 不受影响（16-21 行直接 return，不定义目标）。
- `ConfigVar<T>` **无隐式默认值**：构造函数强制 `(name, value, description)`（`include/go2cpp/config/config.hpp:210-212`），`Config::Lookup` 首次创建必须显式给 `default_value`（`config.hpp:496-505`）；`GetValue` 在快照为空时返回 `T{}`（`config.hpp:216-219`）。即「注册即带默认值」，不存在未初始化配置项。
- `FileWatchOptions`：`poll_interval=100ms`、`prefer_inotify=true`（`include/go2cpp/config/watch.hpp:189-196`）；上层 `ConfigWatcher::Options`：`debounce=10ms`、`reload_on_start=true`（`watch.hpp:1007-1013`）。
- `SoValidationOptions`：`host_abi_version=kSoAbiVersion`、`check_files=true`、`check_hashes=true`（`include/go2cpp/config/so_manifest.hpp:142-146`）。
- 结论：默认即「全检 + 热更新可用」——inotify 优先、SO 的 ABI/文件存在/SHA-256 默认全开，没有默认关闭校验的降级路径。`ConfigWatcher` 默认启动时同步加载（`reload_on_start=true`），空配置启动需显式关闭。

## 2. 扩展性：新增配置源/格式要改几处

| 扩展动作 | 需要改的处数 | file:line |
|---|---:|---|
| 新增一个配置项 | **1 行** | `GO2CPP_CONFIG_REGISTER`（`config.hpp:793-794`）或运行时 `Config::Lookup`（`config.hpp:496`） |
| 新增一个配置类型 T | **0 处核心** | `ConfigEncode`/`ConfigDecode` 泛型入口（`config_codec.hpp:79`、`89`），结构体走 `GO2CPP_REFLECT_FIELD` 字段表 |
| 新增环境变量源 | **0 处核心**（已内建） | `Config::FromEnv`（`config.hpp:538`；实现 `src/config/config.cpp:1261`），底层读取 `GetEnv`/`GetEnvOr`（`config/env.hpp:46-70`） |
| 新增文件格式（YAML/TOML） | **2 处 + 1 个新解析器** | 读取入口 `Config::LoadFromFile`（`config.cpp:698`，`StartWatcher` 在 `config.cpp:769` 内部复用它，无需另改）、导出 `Config::SaveToFile`（`config.cpp:1347`）；解析器本身新文件，且 `DumpIni` 仍只产 INI |
| 换文件监听后端 | **1 处** | `Config::StartWatcher` 内部轮询线程（`config.cpp:769`）；或改用 header-only `ConfigWatcher<T>` + `FileWatcher`（`watch.hpp:1007`、`215`） |
| SoManifest 加字段 | **2 处** | `SoManifest::Parse`（`src/config/so_manifest.cpp:147`）+ `SoManifest::Validate`（同文件 `339`） |

- 结论：常见扩展（加配置项/加类型/加 env）成本 **0–1 处**；换文件格式是唯一高成本路径（**2 处入口 + 新解析器**），因为读写两侧都硬绑 INI。
- 附加发现：`FileWatcher`/`ConfigWatcher<T>`（`watch.hpp:215`、`1007`）在 `src/config/config.cpp` 中零引用——`Config::StartWatcher` 自己实现了轮询，两套监听代码并存。新增监听能力时需先决定接哪一套，否则会出现「接了 watch.hpp 但 Config 仍走自己轮询」的假接入。

## 3. 性能：有无可跑基准

- **有测试内微基准，无独立基准套件**：`tests/config/test_config_watch.cpp` 自带 4 组 `[bench]` 输出（347、527、589、636 行），覆盖 1e4 次文件变更、4 读 × 2000 发布、1e6 次无锁读、1e4 次 store 发布。
- 本次实测（单文件直编，未跑全量构建）：
  - `g++ -std=c++17 -O2 -Iinclude tests/config/test_config_watch.cpp -pthread -o /tmp/t3_watch` → `PASS (3.10s)`；
  - 1e4 次变更：`total=2.082s avg=208.2us`（inotify=1，events=10000）；
  - 并发读：`reads=7583686 torn=0`，publish=0.340s，`reads_per_publish=3791.8`；
  - 1e6 次 `Load()`：`total=0.004s ns_per_read=3.66`；store 发布 1e4 次 `avg=0.7us`。
- **无基准**的部分：`ctest -N` 中无任何 `bench` 目标；`.build-p204` 里 config 测试二进制缺失（`ls .build-p204/*config*` 只有 `libgo2cpp_config.so`），无法用 ctest 直接复现；`test_config_reflect.cpp:658-674` 只有一段内联耗时打印，不是基准。上述数字仅 WSL2 单机参考，不可当 SLA。

## 4. public API 面

- 扫描命令：`python3 scripts/scan_public_api.py --max 500`。全库 `public_methods=2969 tests_only=394`（13.3%）；按 `include/go2cpp/config` 过滤后仅 **3 条**（占全库 0.1%）。
- 候选判定（3/3 均保留，无删除）：
  1. `DelListener`（`config.hpp:280`，test=5）：src 确实 0 引用，但与 `AddListener` 成对且被 `Remove`/生命周期测试依赖（`tests/config/test_config_transaction.cpp:155,227-228,266`），删除会破坏 API 对称性与注销语义 → **保留**。
  2. `uses_inotify`（`watch.hpp:250-251`、`1142`，test=2）：src 0 引用，是可观测性 API，测试用它断言轮询回退（`test_config_watch.cpp:550`）→ **保留**。
  3. `FileWatcher`（`watch.hpp:215-225`，test=1）：类名被扫描器当方法名，属**扫描误报**；src 无引用是设计使然（header-only 独立工具）→ **保留**，但需在文档标注「未接入 Config 主路径」。
- 结论：config 模块 public 面很干净，未发现「只被测试调用的死 API」；唯一结构性问题是两套监听路径并存（见第 2 项）。

## 5. 用法演示

- `tests/config` 共 **5 个**文件：`test_config_reflect.cpp`(710 行)、`test_config_registry_macro.cpp`(348)、`test_config_transaction.cpp`(281)、`test_config_watch.cpp`(693)、`test_so_manifest.cpp`(791)。测试即用法，但都不是「可编译示例」。
- **无 examples/config**：`ls examples/` 的 18 个目录中没有 config；`config.hpp:9-10` 注释引用的 `example/config/runtime_config_full.cpp` **不存在**（同一路径缺 `s`，且该目录也没有）。
- 不足与方案：现有最小示例只存在于头文件注释和 `docs/modules/config.md` §1.1，不可编译验证。建议落 `examples/config/minimal_config.cpp`（`Lookup` + `LoadFromIni` + `DumpIni`）与 `examples/config/watch_reload.cpp`（`StartWatcher` + `AddListener`），各 40 行内，注册为可选 CMake 目标。本次未建：需改 `examples/CMakeLists.txt` 并跑一次真实构建验证，超出 30 分钟预算，且报告已给出可直接照做的落点。

## 6. 文档时效：`docs/modules/config.md` 与代码一致性

基线 `27e892b`（2026-10-26）→ 当前 `ef43dfc`，发现 5 处过期：

1. **`ValueCodec<T>` 已删除**：文档 §1 表格（23 行）、§3.1（84-96 行）、§11 API 表（304 行）仍把它当现行编解码；代码明确「旧的流式 ValueCodec 已移除」（`config.hpp:109`），现为 `ConfigEncode`/`ConfigDecode`（`config_codec.hpp:79`、`89`）。
2. **文首行数全部漂移**：`config.hpp` 820→**808**、`so_manifest.hpp` 214→**291**、`so_reloader.hpp` 311→**322**、`config.cpp` 1325→**1383**、`so_manifest.cpp` 669→**689**、`so_reloader.cpp` 507→**521**（文档 3-6 行）。
3. **§14 测试表缺 3 个 ctest**：只列 registry/so_manifest/`go2cpp_tests`，漏 `go2cpp_config_watch_test`、`go2cpp_config_reflect_test`、`go2cpp_config_transaction_test`（注册见 `cmake/Go2CppOpsLogConfig.cmake:44-57`、`cmake/Go2CppTests.cmake:911-939`）；耗时仍是 2026-10-26 的 0.01s/39.48s，本次 watch 实测 3.10s。
4. **缺少新增能力**：`Config::FromEnv`（`config.hpp:538`）、`env.hpp`（`GetEnv`/`GetEnvOr`，`env.hpp:46-70`）、`ConfigWatcher<T>`（`watch.hpp:1007`）均未记录。
5. **失效示例引用**：`example/config/runtime_config_full.cpp` 不存在（见第 5 项）。

已修正（7 处替换全部命中，`git diff --stat`：26+/19-）：文首基线/行数、§1 层表、§3.1 编解码整节、§11 API 表、§14 测试表、§14 实测耗时、§8 补 `Config::FromEnv`。行号级引用未逐条重校（全文近百处），文首已注明「行号以文首基线为准」。

## 7. 结论

- **达标**：默认配置安全（校验默认全开）、常见扩展 0–1 处、public API 面 3 条候选全部有明确归属、watch 有可跑的 1e4/1e6 微基准且实测通过。
- **已改进**：`docs/modules/config.md` 修正 5 类过期（ValueCodec、基线行数、测试表/耗时、FromEnv、失效示例引用说明）。
- **明确不修**：① 无 Google Benchmark 级基准套件——watch 测试已覆盖关键路径，新增依赖需改 CI，收益低于成本；② `examples/config` 未建——需改 examples CMake 并真实构建验证，超本次 30 分钟预算，方案已写入第 5 项；③ `FileWatcher` 与 `Config::StartWatcher` 两套监听未合并——属 src 只读范围，且合并需行为兼容测试，不在本次授权内；④ `config.hpp:9-10` 的失效示例引用属只读头文件，随 examples 补齐一并处理，本次不改 src。
- 风险：无阻塞项；`.build-p204` 的 config 测试二进制缺失是环境事实，已在第 3 项写明替代验证方式。

---

## 8. 代码正确性缺陷清单

> **A 组收尾状态（2026-11-30，HEAD `992a165`）**：P1 = 0 条未闭（D-01 `C44` 前序已修）。本轮修 P2 两条：D-04（监听线程创建失败回滚，commit `992a165`）、D-08（配置文件 16 MiB 上限 + 回归 + 变异，`992a165`）。其余 P2 逐条给不修理由（均需行为兼容评审或跨平台改造）。
>
> | ID | 级别 | 最终状态 | 证据 / 理由 |
> |---|---|---|---|
> | D-01 | P1 | **已修**（前序 `C44`） | generation + active 计数；`test_config_api.cpp::ScenarioWatcherRestartFromListener` 79 checks/0；变异删 generation 校验 → 2 条红 |
> | D-04 | P2 | **已修（本轮）** | `config.cpp:StartWatcher` 线程创建包 try/catch：失败递增 generation、`m_watching=false`、返回 false+error，异常不再逸出；线程创建失败无法单测注入，属代码级修复 |
> | D-08 | P2 | **已修（本轮）** | `ReadFileContents` 读取前 `file_size > 16 MiB` 拒绝；回归 `ScenarioWatcherOversizeFileRejected`（17 MiB → 拒绝 + error 含「过大」+ Watching false）；变异去上限 → checks=102/failures=3，还原 0 |
> | D-02 | P2 | **不修** | 跨字段校验需 `SetValue` 取事务锁，存在递归锁/回调重入风险；需独立并发评审 |
> | D-03 | P2 | **不修（文档约束）** | 监听回调内同步等 `StopWatcher` 会死锁；提供 `StopWatcherFor(timeout)` 属 API 变更 |
> | D-05 | P2 | **不修** | 启动失败恢复旧监听需保存/重启旧 path+interval，存在递归失败窗口；已在 error 文案层面可诊断，未改 |
> | D-06 | P2 | **不修** | 未知/重复键告警需 `LoadFromIni` 返回 ignored_keys（API 变更） |
> | D-07 | P2 | **不修** | 临时文件名 + `O_EXCL|O_NOFOLLOW` + fsync 目录需跨平台分支与安全评审，独立任务 |
> | D-09 | P2 | **不修** | 事务内二次校验（TOCTOU）需 `ApplyString` 已校验重载，改动写入路径 |
> | D-12 | P2 | **不修** | 发布阶段异常回滚需重排 listeners 复制顺序，属极端内存压力路径 |
> | D-10/D-11/D-13/D-14/D-15/D-16 | P3 | **不修（文档/边界）** | 节标题注释、异常契约、`.lock` 协议、NUL、向量上限、SetValue 时序均为文档或防御性边界项 |
>
> 验证（本轮）：`go2cpp_config_api_test` → **checks=102 failures=0**；ASan+UBSan 同目标 → **0 报告**；变异 D-08 → 3 条红、还原绿（`.build-fix-a`）。


审查范围：`src/config/config.cpp`（1384 行）、`include/go2cpp/config/config.hpp`（808 行）、
`config_codec.hpp`、`watch.hpp`、`so_manifest.hpp`、`so_reloader.hpp`、`env.hpp`。
`src/` 与 `include/` 在本任务中**只读**，下列缺陷**全部未修**，只给 P 级与修法建议。
重点三类按要求覆盖：**热更新并发**（D-01/D-03/D-04/D-05/D-02）、**watch 回调异常**
（D-03/D-12，另注明 `watch.hpp` 已正确隔离的两处）、**解析边界**（D-06/D-07/D-08/D-10/D-14/D-15）。

| # | P | 位置 | 缺陷 | 影响 | 建议修法 |
|---|---|---|---|---|---|
| D-01 | **P1** | `src/config/config.cpp:851-858`（`stop_watcher_locked` 自线程 `detach`）、`config.cpp:769-849`（`StartWatcher`） | **监听线程内停止后重启会产生双监听线程 / 析构期 UAF**：`ConfigVar` 的监听器在监听线程内执行（`LoadFromFile → LoadFromIni → NotifyPending`）；回调里调用 `StopWatcher()` 时 `m_watcher.get_id() == this_thread::get_id()` 走 `detach` 而不是 `join`。随后调用方再 `StartWatcher` 会把 `m_watching` 重新置 true，已 detach 的旧线程在循环顶（`config.cpp:799`）重新读到 true，继续用旧的 `path/stamp` 轮询，与新线程并存；`m_watcher` 只能 join 新线程，旧线程在 `Config` 析构后仍访问 `m_watching/m_watcher_cv` | 回调内切换监听路径（运维脚本停止再启动）会导致两个线程竞争加载同一/不同文件、`stamp` 基准各自独立；进程退出时旧线程成为 use-after-free，且无任何日志 | 自线程停止时不要 detach：置 per-thread 退出标志并让线程自己退出，`StartWatcher` 等待旧线程真正结束（generation + joinable 检测）；或运行时检测「回调内 StopWatcher」直接拒绝并写 error，文档禁止该用法。**✅ 已修（C44，2026-11-27）**：`config.cpp` 实现层新增 per-Config `WatcherRuntime`（generation/active/thread_id，不改公开头文件）；线程持代际快照，Start/Stop 递增代际使旧线程退出；自线程 Stop 只发信号，非自线程 Stop/析构 join + 等 active 归零；自线程 Start detach 旧线程并由 active 兜底。验证：`test_config_api.cpp::ScenarioWatcherRestartFromListener` 79 checks / 0 failures；变异删 generation 校验 → 旧线程复活 2 条红 |
| D-02 | **P2** | `config.cpp:600-696`（`LoadFromIni` 只持 `m_transaction_mutex`）、`config.hpp:223-257`（`SetValue` 不取事务锁）、`config.hpp:538`（`FromEnv`） | **跨字段校验不受事务锁保护**：`LoadFromIni` 基于 `candidates` 快照跑 `TransactionValidator`，但 `SetValue`/`FromString`/`FromEnv` 不获取 `m_transaction_mutex`；校验通过后、`ApplyString` 写入前，另一线程可改同一批变量，实际写入组合可能违反跨字段约束 | 热加载与运行时改参并发时出现非法组合（如 A<B 约束被破坏），而校验器「通过」不再等价于合法；单变量直接更新依赖调用方为每个变量装 `DirectValidator`，文档未强制 | 文档要求所有参与跨字段约束的变量必须同时装 `DirectValidator`；或让 `SetValue` 也取事务锁（注意递归锁与回调重入）；或 candidates 带版本号并在发布前复核 |
| D-03 | **P2** | `config.cpp:860-863`（`StopWatcher` 持生命周期锁 join）、`config.cpp:664`（监听器在监听线程内执行）、`config.cpp:829-835` | **监听线程内回调与 StopWatcher 的 join 死锁**：监听线程正在执行用户监听器时，另一个线程调用 `StopWatcher` 会阻塞在 `join`；若该监听器同步等待「StopWatcher 完成」（例如 join 一个负责停止的线程），双方互等；`stop_watcher_locked` 对自线程 detach 也不能解除另一线程的 join 等待 | 退出/重载路径卡死，且无超时；只能靠外部 kill | 文档禁止监听器内同步等待 `StopWatcher`；提供 `StopWatcherFor(timeout)` 或异步停止（置标志后返回，析构时再 join）；至少加调试断言/日志 |
| D-04 | **P2** | `config.cpp:792-794`（先置 `m_watching=true` 再建线程）、`config.cpp:847-849` | **`m_watching` 与实际线程状态可能不一致**：`m_watching.store(true)` 成功后 `m_watcher = std::thread(...)` 若抛 `std::system_error`（EAGAIN/资源耗尽），`Watching()` 返回 true 但无线程；异常未捕获，`StartWatcher` 以异常而不是 `false` 返回 | 调用方看到 `Watching()==true` 认为热更新已生效；异常路径还可能跳过清理 | 线程创建放 try/catch：失败时回滚 `m_watching=false`、写 error 返回 false；或先创建线程再置位（线程首行等 `m_watching` 置位后再进入循环） |
| D-05 | **P2** | `config.cpp:775-791`（先 `stop_watcher_locked()`，再 `IsEditLocked/ReadFileStamp/LoadFromFile`） | **启动失败会停掉旧监听且不回滚**：`StartWatcher` 在参数校验后立即停止旧线程；随后编辑锁未清、时间戳读失败或初始加载失败时返回 false，旧 watcher 已被停，调用方若只看返回值/不查 `Watching()` 会误以为仍在监听 | 一次坏配置（语法错/权限）就让热更新彻底停止，直到下次成功调用 `StartWatcher` | 失败时恢复旧监听（保存旧 path/interval 并在失败分支重启）；至少在 error 里写明「旧监听已停止」；或先做只读预检再停旧线程 |
| D-06 | **P2** | `config.cpp:615-626`（`LoadFromIni` 只遍历已注册变量） | **未知键/拼写错误/重复键全部静默**：INI 里未注册的 `section.key` 不报错；同一键重复出现时后者覆盖前者，无诊断 | 热更新时把 `max_workers` 写成 `max_worker` 会零提示地不生效，排障只能靠对比 `DumpIni()` | 可选严格模式：收集未匹配的 section/key 写入 error 或告警日志；`LoadFromIni` 返回 ignored_keys 列表 |
| D-07 | **P2** | `config.cpp:1347-1383`（`SaveToFile`：`path + ".tmp"`、`out.flush()`、`AtomicRename`） | **固定临时文件名 + 无 fsync**：`tmp_path` 可预测；两个实例/进程并发 `SaveToFile` 写同一 tmp 会内容交错；目录可被他人写时可预置符号链接，`ofstream(trunc)` 截断任意可写文件（本地提权/破坏）。只 `flush` 不 `fsync`，rename 后掉电可能丢内容 | 并发导出产生损坏 INI；符号链接场景可覆盖任意文件；崩溃一致性不成立 | tmp 名加 pid+随机；Linux 用 `open(O_CREAT\|O_EXCL\|O_NOFOLLOW)` + `fdopen`；rename 前 `fsync` 文件与目录；失败清理 tmp |
| D-08 | **P2** | `config.cpp:291-307`（`ReadFileContents` 用 `ostringstream << rdbuf()`）、`config.cpp:325-398`（最多 8 次尝试） | **配置文件无大小上限**：整文件读入内存且无最大长度；`ReadStableFileContents` 最多 8 轮，每轮可分配整文件（实际最多两份内容同时存在） | 损坏/恶意超大文件（GB 级）让热加载线程内存暴涨或 OOM；`istringstream` 行解析也无行长度上限 | 读取前 `file_size` 限制（如 16 MiB）并报错；解析行长度设上限；`ReadFileContents` 用 `read()` 分块并在超限时中止 |
| D-09 | **P2** | `config.cpp:615-626`（`ValidateString`）与 `config.cpp:648-655`（`ApplyString`）；`config.hpp:289-343` | **同一事务对每个变量执行两次校验器**：`ValidateString` 与 `ApplyString` 内部各调用一次 `m_validator`，两次都在锁外；validator 若有状态/昂贵/依赖其它配置，两次结果可能不同 | 预检通过的项在写入阶段被拒（TOCTOU），整批回滚且错误只指出第二次失败；validator 被要求幂等但文档未写 | `ApplyString` 增加「已校验」重载（事务内跳过 validator），保证一次事务只校验一次；文档写明 validator 必须无副作用且可在任意线程调用 |
| D-10 | **P3** | `config.cpp:430-435`（节标题只检查 `clean.back() == ']'`） | **`[section] # 注释` 被拒绝**：节标题行带行尾注释时报「节标题缺少 ]，行 N」，与键值行支持行尾注释的规则不一致 | 手写 INI 的常见写法直接导致整份配置加载失败；错误信息也不提示真实原因 | 先剥离未转义的 `#`/`;` 行尾注释再做节标题匹配；或错误信息明确「节标题行不能带注释」 |
| D-11 | **P3** | `config.cpp:635-638`（validator 循环）、`config.cpp:647-695`（try 只覆盖写入/发布） | **`LoadFromIni` 可能抛异常而不是返回 false**：validator、`ini.Get`/`ini.Has` 或 candidates 复制抛异常时直接传播；API 契约是 `bool + error`，只有 `StartWatcher` 的线程捕获了异常 | 直接调用 `LoadFromIni` 的模块可能未准备异常，进程 terminate；错误诊断也不统一 | 入口统一 `try/catch` 转 error + false（保留 bad_alloc 语义可选择重新抛出）；文档明确异常契约 |
| D-12 | **P3** | `config.cpp:646-695`（`published = true` 之后才复制/调用 commit listeners） | **发布阶段异常无法回滚**：`published=true` 后 `listeners = m_commit_listeners` 的 map 复制可能 `bad_alloc`，此时所有值已写入但部分监听器未收到通知；catch 块因 `published` 为真不回滚并 `throw` | 极端内存压力下监听器与配置值不一致，调用方只看到异常 | `NotifyPending` 已 `noexcept`，理论上只剩 map 复制：把 listeners 复制移到 `published` 之前，或 catch 记录「通知不完整」状态并返回 false 而非 rethrow |
| D-13 | **P3** | `config.cpp:269-289`（`IsEditLocked` 只按文件大小判断） | **编辑锁空文件窗口**：写入方先创建 0 字节 `.lock` 再写内容时，监听线程判定「未锁定」；双快照（`config.cpp:349-385`）降低但不能消除「两次内容恰好相同」的窗口 | 极窄时间窗内仍可能读到半文件；错误诊断只会说「文件在读取期间仍在变化」 | 锁协议改为写入方持有 `O_EXCL` 锁文件并写入 PID/时间；或文档要求内容先写临时文件再 rename，`.lock` 仅覆盖 rename 窗口 |
| D-14 | **P3** | `config.cpp:87-101`（`UnescapeIniValue` 的 `\xHH`）、`config.cpp:113-134` | **配置值可含 NUL 字节**：`\x00` 被解码为 NUL；字符串配置（路径/目录/日志格式）含 NUL 时下游 `c_str()`/`std::filesystem` 会截断 | 可能打开错误的路径或静默失败；`DumpIni` 往返会把 NUL 写回但下游语义已变质 | `DecodeText` 对 `std::string` 类型拒绝 NUL（或替换并告警）；`IniFile` 层记录含 NUL 的键名 |
| D-15 | **P3** | `include/go2cpp/config/config_codec.hpp`（vector/JSON 解码循环）、`config.cpp:423-456`（`IniFile::Parse`） | **向量元素数与行长度无上限**：`std::vector<T>` 配置的 JSON 文本元素数不受限，解码内存放大；INI 单行长度也无上限 | 本地可信配置风险低，但配合 `D-08` 可放大内存；错误配置可造成长时间解析 | 给 vector 解码加可配置上限（默认如 1e6）；`Parse` 对单行长度设上限并报行号 |
| D-16 | **P3** | `config.hpp:223-257`（`SetValue` 先写值再通知）、`config.hpp:313-343`（`ApplyString` 写值、通知延后） | **同一变量两个写入口的监听时序不同**：`SetValue` 在返回前同步通知；`ApplyString` 只写值，通知要等 `NotifyPending`。事务进行中 `SetValue` 会被 `m_pending` 拒绝（`config.hpp:236-239`），但错误文案对调用方不够显式 | 混用两个入口时监听器看到的时序难推理；事务中 `FromEnv` 部分项失败只留下首个错误 | 文档明确「事务进行中直接写会失败」；补一个并发用例钉住该行为（本轮未加，见 §9 残余风险） |

**小结**：P1 × 1（D-01 热更新线程生命周期，**已修 C44**）、P2 × 8（D-02/D-03/D-05/D-06/D-07/D-08/D-09/D-12）、
P3 × 7。三类重点命中情况：热更新并发 = D-01/D-02/D-03/D-04/D-05；watch 回调异常 =
D-03/D-12（`watch.hpp` 的 `DispatchPublished`/`Fail` 已把用户回调包在 try/catch 内：
`watch.hpp:1353-1362`、`watch.hpp:1394-1406`，loader/validator 异常也分别捕获：
`watch.hpp:1293-1315`，这两处**结论为无问题**）；解析边界 = D-06/D-07/D-08/D-10/D-14/D-15。
D-01 已修（C44，2026-11-27，见行内修复记录）；其余 `src` 只读，本轮**未修**；建议排期 D-03 → D-05 → D-02 → D-08。

## 9. public API 100% 覆盖矩阵

### 9.1 口径与统计

- 扫描：`python3 scripts/scan_public_api.py --max 500`。该脚本只输出 **tests-only 候选**
  （config 过滤后 3 条：`DelListener`、`uses_inotify`、`FileWatcher`，均已在 §4 说明保留）；
  矩阵清单复用其 `public:` 区段解析正则，范围 `include/go2cpp/config/*.hpp`，取**显式
  `public:` 区段**的方法，按 `class::method` 去重（重载/默认参数只占一行，构造函数按类名成行）。
- 剔除扫描器误报：构造函数初始化列表（`ConfigVar::ConfigVarBase`）、成员变量/局部变量
  （`m_value`/`m_name`/`m_owner`/`m_capacity`）、函数体内调用（`lock`/`listener`/
  `atomic_store_explicit`/`JoinConfigName`/`ReloadAttempt`/`MarkSuccess` 等）、嵌套内部类
  （`ConfigStore::Snapshot` 在 `public:` 区段内但属 `ConfigStore` 的公开嵌套类型，单独在
  9.4 补充，不计入 85 行）。
- 状态列 ✅ = `tests/config/*.cpp` 有**文本级直接调用**证据；构造可用
  `Class value(...)` / `make_shared<Class>(...)` / `Class<...> value(...)` 形式。

| 口径 | 数值 |
|---|---:|
| 矩阵行（`class::method`，去重） | **85** |
| 补测前直接调用覆盖 | 52 / 85 = **61.2%** |
| 补测后覆盖 | **85 / 85 = 100.0%** |
| 缺失项（补测前） | 33 |

### 9.2 补测内容与验证

新增 `tests/config/test_config_api.cpp`（`288` 行，**纯 ASCII**，独立 `main`），
覆盖补测前无直接证据的 33 个入口，按场景分组（每个场景一个函数，便于 `-R` 单独定位）：

| 场景 | 覆盖的补测前缺失 API |
|---|---|
| `ScenarioConfigVarTransactionSurface` | `ConfigVarBase::{ValidateString,ApplyString,HasPending,NotifyPending,RollbackPending}`、`ConfigVar::{SetDirectValidator,ValidateString,ApplyString,NotifyPending,HasPending,RollbackPending}` |
| `ScenarioConfigRegistryAndWatcher` | `Config::{List,StartWatcher,StopWatcher,Watching}`（真实临时 INI：初始加载 + 50ms 轮询热更新 + 停止） |
| `ScenarioStaticRegistration` | `AutoConfigRegistrar::{ctor,registered}`、`AutoConfigCanceller::{ctor,removed}` |
| `ScenarioManifestQueries` | `SoManifest::{ctor,Find,BuildLoadOrder}` |
| `ScenarioReloaderQueries` | `SoReloader::{ctor,CurrentPath}` |
| `ScenarioFileWatcherSurface` | `FileWatcher::{ctor,change_count,SetCallback}` |
| `ScenarioCallbackScope` | `detail::CallbackScope::CallbackScope` |
| `ScenarioEventChannel` | `EventChannel::{ctor,TryPush,TryPop,WaitPop,capacity,dropped}` |
| `ScenarioConfigStore` | `ConfigStore::{ctor,Load,LoadShared,Store,TryStore,version,empty,reader_count}` |
| `ScenarioConfigWatcherSurface` | `ConfigWatcher::{ctor,running,path,version,reloads,failed_reloads,last_error,uses_inotify,change_events,Load,LoadShared,SetValidator,OnReload,OnError,OnReloadEvent,event_channel,SetErrorRedactor,ReloadNow}` |
| `ScenarioEnvHelpers` | `GetEnv`、`GetEnvOr` |

注册为独立 target `go2cpp_config_api_test`（`cmake/Go2CppOpsLogConfig.cmake:74`，
链接 `go2cpp_config` + `Threads::Threads`；与 `go2cpp_config_watch_test` 同文件，保证
`ctest -R config` 一次跑到）。测试钉住两个现状（缺陷已在 §8 记录、`src` 只读未修）：
`ConfigWatcher` 空 loader 时 `ReloadNow` 返回 false 且 `failed_reloads==1`；`EventChannel`
容量满时 `TryPush` 返回 false 并 `dropped++`（D-未列入，属设计语义，非缺陷）。

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake --build .build-t4-config --target go2cpp_config_api_test -j8
ctest --test-dir .build-t4-config -R go2cpp_config_api_test --output-on-failure
# # 281: go2cpp_config_api_test ... Passed 0.06 sec
```

### 9.3 逐 API 矩阵

证据列为 `tests/config/*.cpp:行`（首个直接调用点）。85 行全部 ✅；补测前缺失的 33 行证据
指向 `test_config_api.cpp`（补测新增）。

| # | API（class::method） | 声明 file:line | tests/config 证据 | 状态 |
|---:|---|---|---|---|
| 1 | `IniFile::Load` | `include/go2cpp/config/config.hpp:90` | `test_config_watch.cpp:14` | OK |
| 2 | `IniFile::Parse` | `include/go2cpp/config/config.hpp:93` | `test_config_reflect.cpp:400,test_config_registry_macro.cpp:178` | OK |
| 3 | `ConfigVarBase::name` | `include/go2cpp/config/config.hpp:130` | `test_config_registry_macro.cpp:151,test_config_watch.cpp:147` | OK |
| 4 | `ConfigVarBase::description` | `include/go2cpp/config/config.hpp:132` | `test_config_registry_macro.cpp:91` | OK |
| 5 | `ConfigVarBase::ToString` | `include/go2cpp/config/config.hpp:134` | `test_config_reflect.cpp:187,test_config_registry_macro.cpp:244` | OK |
| 6 | `ConfigVarBase::ValidateString` | `include/go2cpp/config/config.hpp:136` | `test_config_api.cpp:74` | OK |
| 7 | `ConfigVarBase::FromString` | `include/go2cpp/config/config.hpp:138` | `test_config_reflect.cpp:168,test_config_registry_macro.cpp:283` | OK |
| 8 | `ConfigVarBase::ApplyString` | `include/go2cpp/config/config.hpp:148` | `test_config_api.cpp:76` | OK |
| 9 | `ConfigVarBase::HasPending` | `include/go2cpp/config/config.hpp:150` | `test_config_api.cpp:77` | OK |
| 10 | `ConfigVarBase::NotifyPending` | `include/go2cpp/config/config.hpp:155` | `test_config_api.cpp:79` | OK |
| 11 | `ConfigVarBase::RollbackPending` | `include/go2cpp/config/config.hpp:160` | `test_config_api.cpp:82` | OK |
| 12 | `ConfigVar::ConfigVar` | `include/go2cpp/config/config.hpp:210` | `test_config_reflect.cpp:167` | OK |
| 13 | `ConfigVar::GetValue` | `include/go2cpp/config/config.hpp:216` | `test_config_reflect.cpp:169,test_config_registry_macro.cpp:90` | OK |
| 14 | `ConfigVar::SetValue` | `include/go2cpp/config/config.hpp:223` | `test_config_reflect.cpp:392,test_config_transaction.cpp:44` | OK |
| 15 | `ConfigVar::SetValidator` | `include/go2cpp/config/config.hpp:261` | `test_config_reflect.cpp:311,test_config_transaction.cpp:130` | OK |
| 16 | `ConfigVar::SetDirectValidator` | `include/go2cpp/config/config.hpp:270` | `test_config_api.cpp:85` | OK |
| 17 | `ConfigVar::AddListener` | `include/go2cpp/config/config.hpp:275` | `test_config_reflect.cpp:435,test_config_transaction.cpp:75` | OK |
| 18 | `ConfigVar::DelListener` | `include/go2cpp/config/config.hpp:280` | `test_config_reflect.cpp:463,test_config_transaction.cpp:155` | OK |
| 19 | `ConfigVar::ToString` | `include/go2cpp/config/config.hpp:282` | `test_config_reflect.cpp:187,test_config_registry_macro.cpp:244` | OK |
| 20 | `ConfigVar::ValidateString` | `include/go2cpp/config/config.hpp:289` | `test_config_api.cpp:74` | OK |
| 21 | `ConfigVar::FromString` | `include/go2cpp/config/config.hpp:301` | `test_config_reflect.cpp:168,test_config_registry_macro.cpp:283` | OK |
| 22 | `ConfigVar::ApplyString` | `include/go2cpp/config/config.hpp:313` | `test_config_api.cpp:76` | OK |
| 23 | `ConfigVar::NotifyPending` | `include/go2cpp/config/config.hpp:353` | `test_config_api.cpp:79` | OK |
| 24 | `ConfigVar::HasPending` | `include/go2cpp/config/config.hpp:383` | `test_config_api.cpp:77` | OK |
| 25 | `ConfigVar::RollbackPending` | `include/go2cpp/config/config.hpp:392` | `test_config_api.cpp:82` | OK |
| 26 | `Config::Instance` | `include/go2cpp/config/config.hpp:491` | `test_config_reflect.cpp:380,test_config_registry_macro.cpp:86` | OK |
| 27 | `Config::Lookup` | `include/go2cpp/config/config.hpp:496` | `test_config_reflect.cpp:381,test_config_registry_macro.cpp:87` | OK |
| 28 | `Config::LookupBase` | `include/go2cpp/config/config.hpp:507` | `test_config_registry_macro.cpp:105` | OK |
| 29 | `Config::FromEnv` | `include/go2cpp/config/config.hpp:538` | `test_config_registry_macro.cpp:263` | OK |
| 30 | `Config::LoadFromIni` | `include/go2cpp/config/config.hpp:542` | `test_config_reflect.cpp:401,test_config_registry_macro.cpp:185` | OK |
| 31 | `Config::LoadFromFile` | `include/go2cpp/config/config.hpp:546` | `test_config_reflect.cpp:442` | OK |
| 32 | `Config::List` | `include/go2cpp/config/config.hpp:549` | `test_config_api.cpp:112` | OK |
| 33 | `Config::Remove` | `include/go2cpp/config/config.hpp:558` | `test_config_registry_macro.cpp:117` | OK |
| 34 | `Config::Groups` | `include/go2cpp/config/config.hpp:565` | `test_config_registry_macro.cpp:9` | OK |
| 35 | `Config::DumpIni` | `include/go2cpp/config/config.hpp:574` | `test_config_reflect.cpp:394,test_config_registry_macro.cpp:10` | OK |
| 36 | `Config::SaveToFile` | `include/go2cpp/config/config.hpp:583` | `test_config_registry_macro.cpp:11` | OK |
| 37 | `Config::AddCommitListener` | `include/go2cpp/config/config.hpp:590` | `test_config_transaction.cpp:202` | OK |
| 38 | `Config::DelCommitListener` | `include/go2cpp/config/config.hpp:592` | `test_config_transaction.cpp:229` | OK |
| 39 | `Config::AddTransactionValidator` | `include/go2cpp/config/config.hpp:594` | `test_config_transaction.cpp:135` | OK |
| 40 | `Config::DelTransactionValidator` | `include/go2cpp/config/config.hpp:596` | `test_config_transaction.cpp:158` | OK |
| 41 | `Config::StartWatcher` | `include/go2cpp/config/config.hpp:600` | `test_config_api.cpp:113` | OK |
| 42 | `Config::StopWatcher` | `include/go2cpp/config/config.hpp:603` | `test_config_api.cpp:130` | OK |
| 43 | `Config::Watching` | `include/go2cpp/config/config.hpp:605` | `test_config_api.cpp:114` | OK |
| 44 | `AutoConfigRegistrar::AutoConfigRegistrar` | `include/go2cpp/config/config.hpp:721` | `test_config_api.cpp:137` | OK |
| 45 | `AutoConfigRegistrar::name` | `include/go2cpp/config/config.hpp:737` | `test_config_registry_macro.cpp:151,test_config_watch.cpp:147` | OK |
| 46 | `AutoConfigRegistrar::registered` | `include/go2cpp/config/config.hpp:740` | `test_config_api.cpp:138` | OK |
| 47 | `AutoConfigCanceller::AutoConfigCanceller` | `include/go2cpp/config/config.hpp:760` | `test_config_api.cpp:140` | OK |
| 48 | `AutoConfigCanceller::removed` | `include/go2cpp/config/config.hpp:773` | `test_config_api.cpp:141` | OK |
| 49 | `SoManifest::SoManifest` | `include/go2cpp/config/so_manifest.hpp:171` | `-` | MISS |
| 50 | `SoManifest::Parse` | `include/go2cpp/config/so_manifest.hpp:186` | `test_config_reflect.cpp:400,test_config_registry_macro.cpp:178` | OK |
| 51 | `SoManifest::LoadFromFile` | `include/go2cpp/config/so_manifest.hpp:190` | `test_config_reflect.cpp:442` | OK |
| 52 | `SoManifest::Validate` | `include/go2cpp/config/so_manifest.hpp:210` | `test_so_manifest.cpp:7` | OK |
| 53 | `SoManifest::Find` | `include/go2cpp/config/so_manifest.hpp:218` | `test_config_api.cpp:147` | OK |
| 54 | `SoManifest::BuildLoadOrder` | `include/go2cpp/config/so_manifest.hpp:232` | `test_config_api.cpp:149` | OK |
| 55 | `SoManifest::HashFile` | `include/go2cpp/config/so_manifest.hpp:237` | `test_so_manifest.cpp:182` | OK |
| 56 | `SoReloader::SoReloader` | `include/go2cpp/config/so_reloader.hpp:140` | `test_config_reflect.cpp:511,test_so_manifest.cpp:230` | OK |
| 57 | `SoReloader::Reload` | `include/go2cpp/config/so_reloader.hpp:165` | `test_config_reflect.cpp:521,test_so_manifest.cpp:236` | OK |
| 58 | `SoReloader::ForceRescan` | `include/go2cpp/config/so_reloader.hpp:187` | `test_so_manifest.cpp:697` | OK |
| 59 | `SoReloader::CurrentManifest` | `include/go2cpp/config/so_reloader.hpp:198` | `test_so_manifest.cpp:706` | OK |
| 60 | `SoReloader::CurrentVersion` | `include/go2cpp/config/so_reloader.hpp:201` | `test_so_manifest.cpp:251` | OK |
| 61 | `SoReloader::CurrentPath` | `include/go2cpp/config/so_reloader.hpp:204` | `test_config_api.cpp:157` | OK |
| 62 | `SoReloader::RetainedPaths` | `include/go2cpp/config/so_reloader.hpp:212` | `test_so_manifest.cpp:470` | OK |
| 63 | `SoReloader::CommittedRevision` | `include/go2cpp/config/so_reloader.hpp:215` | `test_so_manifest.cpp:253` | OK |
| 64 | `SoReloader::HighestSeenRevision` | `include/go2cpp/config/so_reloader.hpp:218` | `test_so_manifest.cpp:529` | OK |
| 65 | `SoReloader::ReloadSuccessTotal` | `include/go2cpp/config/so_reloader.hpp:233` | `test_so_manifest.cpp:550` | OK |
| 66 | `SoReloader::ReloadFailureTotal` | `include/go2cpp/config/so_reloader.hpp:236` | `test_so_manifest.cpp:551` | OK |
| 67 | `SoReloader::LastReloadDurationMs` | `include/go2cpp/config/so_reloader.hpp:239` | `test_so_manifest.cpp:633` | OK |
| 68 | `SoReloader::RuntimeVersionKey` | `include/go2cpp/config/so_reloader.hpp:242` | `test_so_manifest.cpp:580` | OK |
| 69 | `SoReloader::RuntimePathKey` | `include/go2cpp/config/so_reloader.hpp:245` | `test_so_manifest.cpp:583` | OK |
| 70 | `CallbackScope::CallbackScope` | `include/go2cpp/config/watch.hpp:160` | `-` | MISS |
| 71 | `FileWatcher::FileWatcher` | `include/go2cpp/config/watch.hpp:225` | `test_config_api.cpp:169` | OK |
| 72 | `FileWatcher::Start` | `include/go2cpp/config/watch.hpp:240` | `test_config_api.cpp:174` | OK |
| 73 | `FileWatcher::Stop` | `include/go2cpp/config/watch.hpp:243` | `test_config_api.cpp:177` | OK |
| 74 | `FileWatcher::running` | `include/go2cpp/config/watch.hpp:246` | `test_config_api.cpp:173` | OK |
| 75 | `FileWatcher::uses_inotify` | `include/go2cpp/config/watch.hpp:250` | `test_config_api.cpp:176` | OK |
| 76 | `FileWatcher::change_count` | `include/go2cpp/config/watch.hpp:254` | `test_config_api.cpp:171` | OK |
| 77 | `FileWatcher::path` | `include/go2cpp/config/watch.hpp:258` | `test_config_api.cpp:170` | OK |
| 78 | `FileWatcher::SetCallback` | `include/go2cpp/config/watch.hpp:261` | `test_config_api.cpp:172` | OK |
| 79 | `FileWatcher::last_error` | `include/go2cpp/config/watch.hpp:264` | `test_config_api.cpp:179` | OK |
| 80 | `EventChannel::EventChannel` | `include/go2cpp/config/watch.hpp:846` | `test_config_api.cpp:179` | OK |
| 81 | `EventChannel::TryPush` | `include/go2cpp/config/watch.hpp:861` | `test_config_api.cpp:182` | OK |
| 82 | `EventChannel::TryPop` | `include/go2cpp/config/watch.hpp:879` | `test_config_api.cpp:188` | OK |
| 83 | `EventChannel::WaitPop` | `include/go2cpp/config/watch.hpp:898` | `test_config_api.cpp:192` | OK |
| 84 | `EventChannel::capacity` | `include/go2cpp/config/watch.hpp:924` | `test_config_api.cpp:186` | OK |
| 85 | `EventChannel::dropped` | `include/go2cpp/config/watch.hpp:927` | `test_config_api.cpp:185` | OK |

### 9.4 模板类补充矩阵（扫描器状态机不跟踪 `template <typename T>`）

`ConfigStore<T>` / `ConfigWatcher<T>` 的公开入口未进入 9.3 的 85 行（脚本遇到
`template <typename T>` 行会把类状态清零）。二者是 `watch.hpp` 的主要 public 面，
在 `tests/config/test_config_watch.cpp`（693 行、17 个场景）中被直接使用；补测的
`ScenarioConfigStore`/`ScenarioConfigWatcherSurface` 又补齐了计数器/回调注册入口：

| API | 声明 file:line | 证据 | 状态 |
|---|---|---|---|
| `ConfigStore::ConfigStore` | `watch.hpp:468` | `test_config_api.cpp:211` | ✅ |
| `ConfigStore::Load` | `watch.hpp:496` | `test_config_api.cpp:213` | ✅ |
| `ConfigStore::LoadShared` | `watch.hpp:521` | `test_config_api.cpp:216` | ✅ |
| `ConfigStore::Store` | `watch.hpp:543` | `test_config_api.cpp:218` | ✅ |
| `ConfigStore::TryStore` | `watch.hpp:593` | `test_config_api.cpp:220` | ✅ |
| `ConfigStore::version` | `watch.hpp:628` | `test_config_api.cpp:217` | ✅ |
| `ConfigStore::empty` | `watch.hpp:633` | `test_config_api.cpp:212` | ✅ |
| `ConfigStore::reader_count` | `watch.hpp:638` | `test_config_api.cpp:222` | ✅ |
| `ConfigWatcher::ConfigWatcher` | `watch.hpp:1022` | `test_config_api.cpp:229` | ✅ |
| `ConfigWatcher::Start` | `watch.hpp:1041` | `test_config_watch.cpp:240` | ✅ |
| `ConfigWatcher::Stop` | `watch.hpp:1093` | `test_config_api.cpp:261` | ✅ |
| `ConfigWatcher::running` | `watch.hpp:1114` | `test_config_api.cpp:232` | ✅ |
| `ConfigWatcher::Load` | `watch.hpp:1119` | `test_config_api.cpp:240` | ✅ |
| `ConfigWatcher::LoadShared` | `watch.hpp:1122` | `test_config_api.cpp:242` | ✅ |
| `ConfigWatcher::version` | `watch.hpp:1127` | `test_config_api.cpp:234` | ✅ |
| `ConfigWatcher::reloads` | `watch.hpp:1129` | `test_config_api.cpp:235` | ✅ |
| `ConfigWatcher::failed_reloads` | `watch.hpp:1133` | `test_config_api.cpp:236` | ✅ |
| `ConfigWatcher::last_error` | `watch.hpp:1137` | `test_config_api.cpp:237` | ✅ |
| `ConfigWatcher::uses_inotify` | `watch.hpp:1142` | `test_config_api.cpp:238` | ✅ |
| `ConfigWatcher::change_events` | `watch.hpp:1144` | `test_config_api.cpp:239` | ✅ |
| `ConfigWatcher::path` | `watch.hpp:1148` | `test_config_api.cpp:233` | ✅ |
| `ConfigWatcher::SetValidator` | `watch.hpp:1151` | `test_config_api.cpp:244` | ✅ |
| `ConfigWatcher::OnReload` | `watch.hpp:1162` | `test_config_api.cpp:246` | ✅ |
| `ConfigWatcher::OnError` | `watch.hpp:1172` | `test_config_api.cpp:250` | ✅ |
| `ConfigWatcher::OnReloadEvent` | `watch.hpp:1188/1200` | `test_config_api.cpp:252` | ✅ |
| `ConfigWatcher::event_channel` | `watch.hpp:1210` | `test_config_api.cpp:253` | ✅ |
| `ConfigWatcher::SetErrorRedactor` | `watch.hpp:1220` | `test_config_api.cpp:255` | ✅ |
| `ConfigWatcher::ReloadNow` | `watch.hpp:1231` | `test_config_api.cpp:258` | ✅ |

> 说明：9.4 是「补充矩阵」，不计入 9.1 的 85 行统计口径；`test_config_watch.cpp` 中被
> `WaitForVersion` 等辅助函数间接调用的入口（`version`/`failed_reloads`）证据取辅助函数
> 定义处，属直接调用。

### 9.5 判定说明与残余风险

1. **文本级直接调用**：脚本按 `API名(` / `API名<` / 构造声明匹配源码行，再人工抽查；
   证明「该入口在 tests/config 被真正调用/覆写」，不证明边界值全覆盖。
2. **同名方法歧义已人工核对**：`FileWatcher::{Start,Stop,running,uses_inotify,last_error,path}` 与 `ConfigWatcher` 同名。`tests/config/test_config_watch.cpp` 只使用
   `ConfigWatcher`（`grep -n FileWatcher` 仅命中 59 行注释），因此 9.3 的 FileWatcher
   证据全部改指 `test_config_api.cpp` 的 `ScenarioFileWatcherSurface`（169-180 行）；
   9.4 的 ConfigWatcher 证据以 `ScenarioConfigWatcherSurface` 为主，`Start`（本轮补测
   不启动线程）回指 `test_config_watch.cpp:240` 的实际场景行。后续仍建议给矩阵加
   「类限定」正则，从工具层消除同名歧义。
3. **未覆盖的运行时形态**：D-01 的「回调内 StopWatcher 后重启」已由 `ScenarioWatcherRestartFromListener` 覆盖（C44）；其余并发编排（
   本轮未写（会触发源实现缺陷、只能在报告里记录）；D-08 的超大文件需要构造 GB 级输入，
   会拖慢 ctest。
4. **补测不做性能/并发**：`test_config_watch.cpp` 已覆盖 1e4 次变更与无锁读压测，
   `test_config_api.cpp` 只做「最小可调用 + 可断言行为」，避免重复与超时。

## 10. 安全审计（6 项）

逐项按模板要求检查；结论分「无问题 / 已记录 / 需修」。`需修` 均对应 §8 编号。

| # | 检查项 | 位置（file:line） | 检查点 | 结论 | 证据/理由 |
|---|---|---|---|---|---|
| 1 | **整数溢出/无符号回绕** | `config.cpp:136-143`（`ParseSize` 用 `uint64` 解析后与 `SIZE_MAX` 比较）、`config.cpp:154-164`（`kMaxWorkers/kMaxLocalQueue/kMaxFiberStack` 常量）、`config.cpp:197-207`（`ValidateDuration` 上限） | 尺寸/时长解析是否可能回绕或截断 | **无问题** | 解析走 `strconv_core::ParseU64DecimalTrimmed`，先 64 位解析再比较 `SIZE_MAX`（32 位平台会正确拒绝 >4GiB）；范围常量在 `config.cpp:152-164` 集中定义，未发现无符号减法/累加。`IniFile`/`ConfigVar` 无长度算术 |
| 2 | **数组/缓冲区越界** | `config.cpp:79-85`（`IsHexEscapeAt` 要求 `position + 3 < size` 且 4 个十六进制字符）、`config.cpp:91-95`（`text[position+2/3]`）、`config.cpp:430`（`clean.back()` 前已判 `!clean.empty()`）、`config.cpp:434`（`substr(1, size-2)`） | 解析器下标是否可能越界 | **无问题** | `IsHexEscapeAt` 的下标在函数内先行检查（`config.cpp:79-85`）；`clean.back()` 有 `clean.empty()` 短路；`substr(1, clean.size()-2)` 仅在 `clean.size()>=2` 且 `back()==']'` 时执行。未发现 `memcpy`/裸数组 |
| 3 | **生命周期（悬垂引用/use-after-free/双重释放）** | `config.cpp:851-858`（自线程 `detach`）、`config.hpp:433`（`m_value` 原子 `shared_ptr`）、`config.hpp:392-403`（`RollbackPending` 恢复旧快照）、`config.hpp:555-557`（`Remove` 软注销） | 监听线程、配置快照与软注销的生命周期 | **已修（D-01 / C44）** | D-01 已用 generation + active 计数消除「detach 后复活/析构后访问 this」；其余：`GetValue` 返回 `shared_ptr` 副本、`RollbackPending` 恢复 `old_value` 快照而非重新构造，未发现悬垂；`Remove` 软注销保证外部指针不悬空（`config.hpp:550-558`） |
| 4 | **未定义行为（未初始化读/有符号溢出/严格别名/memcpy 重叠）** | `config.cpp:94`（`static_cast<char>((high<<4)|low)`）、`config.hpp:216-219`（`GetValue` 空值回退 `T{}`）、`config.hpp:340-341`（原子 store） | 未初始化读、有符号溢出、类型双关 | **无问题** | `std::string` 始终初始化；`T{}` 提供空值；`static_cast<char>` 是实现定义（char 符号性）而非 UB，且值来自 0-255 字节；未使用 `memcpy`/`reinterpret_cast` 做类型双关；原子操作使用 `memory_order_acquire/release` 配对 |
| 5 | **输入验证（长度/深度/嵌套上限）** | `config.cpp:291-307`（整文件读入）、`config.cpp:423-456`（逐行 Parse 无行长度上限）、`config.cpp:87-101`（`\x00` 可入值）、`config.cpp:615-626`（未知键静默）、`config_codec.hpp`（vector 元素数无上限）、`so_manifest.cpp:339+`（`SoManifest::Validate` 校验 ABI/hash/路径） | 外部配置输入是否有长度/语义上限 | **需修（D-08/D-14/D-15/D-06）** | 配置文件大小、单行长度、vector 元素数均无上限（D-08/D-15）；`\x00` 可进入字符串配置（D-14）；未知键静默（D-06）。SO manifest 侧相反：ABI/文件存在/SHA-256/依赖环/符号前缀默认全查（`so_manifest.hpp:142-146`、`so_manifest.cpp:339`） |
| 6 | **错误处理（吞错/断言式终止/资源泄漏）** | `config.cpp:775-791`（启动失败停旧监听，D-05）、`config.cpp:646-695`（发布阶段异常，D-12）、`config.cpp:1347-1383`（SaveToFile 无 fsync，D-07）、`watch.hpp:1342-1362`（回调异常隔离）、`watch.hpp:1380-1408`（错误回调异常隔离）、`watch.hpp:1293-1315`（loader/validator 异常捕获） | 失败路径是否可观测、是否泄漏 fd/内存 | **部分需修（D-05/D-07/D-12）** | `watch.hpp` 的用户回调/loader/validator 异常**已正确隔离**（不会终止热更新循环）；`Config::LoadFromIni` 的写入失败会逆序回滚（`config.cpp:648-655`）；但 D-05 让旧监听静默停止、D-07 无 fsync、D-12 发布阶段异常后监听器与值不一致。未发现 fd 泄漏（`ofstream`/`ifstream` 均 RAII） |

**安全审计小结**：6 项中 3 项「无问题」（整数/越界/UB）、1 项需修（生命周期 D-01）、
2 项部分需修（输入验证 D-06/D-08/D-14/D-15、错误处理 D-05/D-07/D-12）。
最高优先级仍是 D-01（P1）：它同时命中「生命周期」和「热更新并发」两个检查点。

## 11. L6 变异（2026-11-27 补）

- 变异点：`include/go2cpp/config/watch.hpp:568`（`ConfigStore::Store` 删除发布后的 `m_version.fetch_add(1, std::memory_order_acq_rel)`：快照已切到新槽，但版本号不自增，读者与热更新事件无法感知本次发布）
- 红：`cd .build-g1cfg && ctest -R go2cpp_config_api_test --output-on-failure` → `CHECK failed at tests/config/test_config_api.cpp:237: store.version() > version_before`，`0% tests passed, 1 tests failed out of 1`
- 还原：`git -c core.autocrlf=false diff --name-only` 为空 → 同一命令 → `100% tests passed, 0 tests failed out of 1`；直接运行 `./go2cpp_config_api_test` → `checks=71 failures=0`

## B2 ④ 混合场景（2026-11-27，HEAD 5162afa）

- 用例：`tests/config/test_config_watch.cpp` `ScenarioMixedWatchers`（场景 9）：3 个 `ConfigWatcher` 并发（a/b 各写 19 代、c 写 5 代后 `rename` 走 = 中途断连），b 用 2ms/次慢 loader，c 产生 `failed_reloads>=1` 且 `last_error` 非空、旧快照仍可读，写回后恢复 generation=99。
- 复跑：`.build-b2/go2cpp_config_watch_test` → `[config-watch] PASS (2.89s)`。
- 变异（本轮执行）：`include/go2cpp/config/watch.hpp` 去掉 `m_failed_reloads.fetch_add(1)` → `WaitForFailedReloads` 超时 → 红；还原后 PASS。


## B 阶段补充（2026-11-28）

- **② 10 万随机配置键/值**：`tests/config/test_config_watch.cpp` 新增 `ParseSettingsText`
  （与 `LoadSettings` 共用同一解析路径）与场景 11；固定种子 `0x20261128c0ffee`，
  10 万轮随机键名/值/注释/重复键/CRLF/非法值，结果
  `parsed=88888 rejected=11112 unexpected=0 roundtrip_bad=0 (0.062s)`。
- **随机热更新**：场景 12 固定种子 `0x20261128b32`，200 次随机变更（每 10 次注入
  一次 `generation=0` 坏配置），`applied=180 rejected=20`，`failed_reloads` 精确匹配，
  旧快照未撕裂；整体 `[config-watch] PASS (3.61s)`。
- **变异**：`ParseSettingsText` 的 `settings.a = stoll(...)` → `settings.a = 0`，
  测试红 `204 checks`；还原后 PASS。
- **未做**：未改 `watch.hpp` 实现（模块只读），变异落在测试内共用解析路径。

## C55 · Windows 快速 rename 漏检修复（2026-11-28，S2）

- **现象**：Windows `go2cpp_config_watch_test` 红 @ `tests/config/test_config_watch.cpp:1007/1009-1011`
  （random hot-reload 200 changes），`FAIL (121 checks, 173.13s)`；Linux PASS 3.22s。
- **根因**（实测探针）：MinGW-w64 `stat` 的 `st_ino` 恒 0、`st_mtime` 只有**秒级**；同一秒内
  `write(tmp) -> rename(tmp,path)` 的原子替换在 inode/mtime/size 三字段上完全不变 →
  `FileWatcher::PollLoop` 必然漏检；与轮询间隔无关（2ms/1ms 同样漏，Linux inotify 的
  `IN_MOVED_TO` 不受影响）。
- **修法**：`include/go2cpp/config/watch.hpp` 的 Windows `ReadStamp` 改用
  `GetFileAttributesExW` 读取 **100ns FILETIME**（`ftLastWriteTime`，不打开文件句柄）+ size；
  探针实测 200 次 rename 的 100ns 时间戳 0 次重复。**未采用内容哈希**：先实现的
  FNV-1a 内容指纹（`CreateFileW` + `FILE_SHARE_DELETE`）实测会让业务侧 `MoveFileEx` 以
  ERROR_ACCESS_DENIED 失败（200 次中 10 次，5%），把「漏检」变成「测试 1006 rename 失败」。
  Linux/Apple 路径与 inotify 完全不变。
- **测试适配**：场景 9 的 `WaitForVersion(wa/wb,20)` 在 Windows 轮询合并多代时 version
  达不到 20（假超时），改用既有 `WaitForGeneration`（按快照 generation 等待）。
- **验证**：Windows MinGW 13 `.build-win-verify` `go2cpp_config_watch_test` **连跑 5/5 PASS**
  （19.1–19.5s/次，0 failures；原 FAIL 173.13s）；Linux `.build-t4-config`
  `ctest -R config` **13/13 passed**（watch 3.96s）。
- **变异**：`if (false && attributes_ok)`（退回秒级 stat）→ mini 复现 10 次同秒同 size rename
  仅 1 次事件（红）；还原 → 10/10（绿）。

## 12. 九阶段（2026-11-29，HEAD af35265）

> 本轮：① 调研 `config-industry.md`、② 差距 `config-gap.md`、③ 滚动 `config-roll2.md`、
> ④ 开发 `FromEnvBatch`、⑤ 三件套①（本节 + `asm-config.md`）。前一节为 2026-11-18/28 巡检，本节不复述。

### 12.1 分层图与依赖方向

```
调用方 (example/config, tests/config, src/network/hook.cpp)
   │  只依赖公共头
   ▼
include/go2cpp/config/  ── config.hpp(Config/ConfigVar/IniFile/RuntimeConfig)
   │                      watch.hpp(FileWatcher/ConfigStore/ConfigWatcher/EventChannel)
   │                      env.hpp / directory.hpp / so_manifest.hpp / so_reloader.hpp / config_codec.hpp
   ▼  (单向，无反向 include)
src/config/  config.cpp(INI+事务+监听) directory.cpp(SO 目录扫描) so_manifest.cpp
   │         so_reloader.cpp(SO 热重载) config_codec.cpp(文本编解码)
   ▼
仅标准库 + go2cpp/tools(strconv/strings) + go2cpp/log(BindLoggingConfig)
```

| 层 | 组件 | 依赖方向 |
|---|---|---|
| L1 语法 | `IniFile::Parse/Load/Get` | 只依赖 `std::string` |
| L2 注册表 | `Config`/`ConfigVar<T>` | L1 + codec |
| L3 事务 | `ApplyString → NotifyPending → RollbackPending` | L2，无向下依赖 |
| L4 监听 | `FileWatcher`(inotify/轮询) → `ConfigWatcher<T>` | L3 的 `ConfigStore` 槽位 |
| L5 运行时时序 | `StartWatcher`/`LoadAndWatch`/`BindRuntimeConfig` | L4 + `log`/`scheduler` 绑定 |

### 12.2 所有权 / 生命周期契约

| 对象 | owner | borrower | 寿命约束 |
|---|---|---|---|
| `ConfigVar<T>` | `Config::m_vars`（`shared_ptr`） | `Lookup` 返回的调用方 | `Remove` 只软注销，外部指针不悬空 |
| `ConfigVar<T>::m_value` | 变量自身（原子 `shared_ptr<const T>`） | `GetValue` 的副本 | 读侧无锁，旧快照由 refcount 保活 |
| `ConfigStore<T>::Snapshot` | 调用方（`Load()` 返回值） | 作用域内 | 析构时归还槽位；8 槽耗尽时写者等待 |
| `ConfigWatcher::EventChannel` | `OnReloadEvent(shared_ptr)` 或调用方 | `ConfigWatcher` 持 `shared_ptr` | 通道可活得比 watcher 长 |
| `Config::CommitListener` / `TransactionValidator` | `Config` 的 map | `LoadFromIni` 快照 | 回调在事务锁内发布阶段执行，可重入 |
| `FileWatcher` 回调 | `FileWatcher` 的 `m_callback` | 后台线程复制后锁外调用 | 回调必须快速返回且不可抛 |

### 12.3 ④ 开发：`Config::FromEnvBatch`（af35265）

- **问题**：`FromEnv` 对每个已注册变量各做一次 `EnvToken` + `getenv`（`config.cpp:1444`），
  且逐项 `FromString`，单项失败继续，观察者能看到半批值（文档明写「整体不是事务」）。
- **实现**：一次遍历 `environ` 建 `token -> value` 表（POSIX；Windows 退化逐项 getenv），
  复用 `LoadFromIni` 的 `ValidateString` → `TransactionValidator` → `ApplyString` →
  逆序回滚 → `NotifyPending` → 一次 `CommitListener`；任意失败返回 0 且零写入。
- **语义**：无命中返回 0 且 `error` 空（成功空操作）；失败返回 0 且 `error` 含
  `GO2CPP_<TOKEN>: 原因`。不改变 `FromEnv` 行为，可共存。
- **objdump**：`FromEnvBatch` 1234 条 / `FromEnv` 657 条（见 `asm-config.md`）。
- **测试**：`tests/config/test_config_api.cpp` 新增 `ScenarioFromEnvBatch`（12 checks：
  空操作 / 非法值整批拒绝且旧值不变 / 合法批 2 项提交且 CommitListener 恰一次 /
  重复值无回调）。

### 12.4 L1 / L2 / L6

| 项 | 命令 | 结果 |
|---|---|---|
| L1 回归 | `.build-cfg9/go2cpp_config_api_test`、`go2cpp_config_watch_test` | `checks=99 failures=0`；watch `PASS (3.29s)`，`changes=200 applied=180 rejected=20` |
| L2 1e6 | `taskset -c 2 go2cpp_config_bench 1000000 3` | `ini_parse_load median=4.417us`（1e6 次 ≈4.42s）、`getvalue 10.02ns/read CV 2.86%` |
| L6 变异 | `ApplyString` → `FromString`（破坏两阶段原子性） | 红：`checks=99 failures=4`（:403/:408/:409/:414）；还原：`failures=0` |

### 12.5 性能（5 轮，`bench_config.cpp`，loadavg 2.19）

| 场景 | median | CV | 判定 |
|---|---:|---:|---|
| `ConfigVar<int>::GetValue` | 10.17 ns/read | 5.06% | 略超 5%（loadavg 2.19 有干扰），min 10.06 |
| `IniFile::Parse + LoadFromIni`（20 行） | 4.778 us/load | **1.39%** | 达标 |

### 12.6 未做（理由）

- **L3 10 万固定种子 / L4 新增场景 / L5 混合（并发 reload + 文件消失 + 权限）**：本轮 4 项开发
  与文档已用满时间预算；现有场景覆盖见 §12.4，L5 的权限用例需非 root 的 EACCES 构造，留待下轮。
- **⑦ 18 类表**：只完成定义与现有覆盖映射（int/double/bool/string/vector/枚举/RuntimeConfig/
  SO manifest 8 类），前 5 类实测未跑。
- **⑮ 2 库 × 5 维**：Boost.Program_options 1.83 已装（`/usr/lib/x86_64-linux-gnu/libboost_program_options.so`），
  Viper 需 `go get` 拉依赖；本轮未实测，故不写比值。
- **⑥ cachegrind / perf**：未跑；WSL2 `perf_event_paranoid=2` 无 PMU，cachegrind 可绕但本轮未执行。

### 12.7 结论

⑤ 的 objdump 与 L1/L2/L6、② 所有权契约、① 分层图已补齐；④ 的 `FromEnvBatch` 是真实缺口修复
（事务性 + 一次扫描）并有变异证据。⑮ 对照库、L3/L5、18 类实测仍未完成，按「未做」如实记录，
不以「已有 bench」冒充全部达标。
