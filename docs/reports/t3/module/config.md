# 模块 config 三阶段审查（T3）

> 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `ef43dfc`（2026-11-18）。
> 所有权：`src/config`、`include/go2cpp/config` 只读；本报告与 `docs/modules/config.md` 可写。
> 未跑全量 CMake；构建产物用 `.build-p204`，性能用单文件直编实测。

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
