# config 九阶段差距矩阵（②，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `25b399a`（① 提交后），分支 `feat/isolated`。
> 口径：15 项 × 判定/现状(file:line)/目标/差距/本轮动作/量；✅ 达标、🟡 半缺、❌ 全缺。
> 输入：`three-piece-why-rest24-2026-11-29.md:75`（config 7/8）、`docs/reports/t3/module/config.md`（基线 8d89d50 + C55）、当前代码复核。

## 1. 15 项差距

| 项 | 判定 | 现状（file:line） | 目标 | 差距 | 本轮动作 | 量 |
|---|---|---|---|---|---|---|
| ① 分层图 | ❌ | `docs/modules/config.md` 11 节全为 API/用法，无图 | 分层图 + 依赖方向 | 全缺 | 报告侧补图（include/src/tests 三层 8 组件） | S |
| ② 所有权 | 🟡 | `ConfigVar` 用 `shared_ptr` 共享（config.hpp:236）；`ConfigStore` 槽位 refcount（watch.hpp:368-720）；无契约表 | owner/borrower/寿命表 | 文档缺 | 补 6 行契约表 | S |
| ③ 拷贝/IO 次数 | ❌ | 未量化：`LoadFromFile` 稳定快照读盘（config.cpp:698 起）、`LoadFromIni` 逐键 decode | 解析/加载各路径拷贝与 syscall 计数 | 0 计数 | 打点 + 表（INI parse 1 次拷贝/值、文件路径 2 次 open+read） | M |
| ④ 扩展点 | ✅ | 加配置项 1 行（config.hpp:793）、加类型 0 处（config_codec.hpp:79）、换格式 2 处 + 解析器 | ≤3 处 | 0 | 复核 `config.md:17-29` 表 | — |
| ⑤ objdump | ❌ | `docs/reports/t3/asm-config.md` 不存在；全仓 objdump config 0 命中 | watch 轮询/解析两路径指令数 | 全缺 | `objdump -d` 统计 `IniFile::Parse`/`FromString`/`ReloadOnce` 指令数与字节数 | M |
| ⑥ perf/IPC | ❌ | 无 cachegrind / perf 记录（`config.md:33` 只有自测微基准） | Ir/D1/LL + IPC | 全缺 | cachegrind 跑解析 1e5，取 Ir/D1/LL，IPC=Ir/指令估算 | M |
| ⑦ 18 类 | ❌ | 全仓无 18 类表；现有测试覆盖 8 种值类型 | 18 类解析/编码对照 + 物理下限 | 全缺 | 建 18 类表，前 5 类实测 ns/op + 下限公式 | L |
| ⑧ L1 | ✅ | `ctest -R config` 13 项（C55 记录）；`tests/config` 8 文件 4,471 行 | 全过 | 0 | 复跑 | — |
| ⑨ L2 1e6 | 🟡 | 1e6 只覆盖 `ConfigStore::Load` 无锁读（test_config_watch.cpp:600-620）；1e6 次 INI 解析/`FromString` 未跑 | 1e6 解析路径 | 解析侧缺 | 独立 1e6 Parse+Load 循环 | M |
| ⑩ L3 10 万 | 🟡 | 随机热更新 200 次（test_config_watch.cpp:1007）、无 10 万固定种子解析 | 10 万固定种子 | 量级差 | 10 万随机 INI 文本（seed 固定）parse→load 校验 | M |
| ⑪ L4 场景 | ✅ | `test_config_transaction.cpp`（事务/回滚）、`test_config_directory.cpp`（SO 目录）、`test_config_watch.cpp` 9 场景 | ≥3 | 0 | 复跑 | — |
| ⑫ L5 混合 | 🟡 | watch 测试有并发读+发布；无「并发 reload + 文件消失 + 权限拒绝」同轮 | 3 类故障混合 | 缺权限/消失同轮 | 新增混合用例（chmod 0000/删除/重建 × 并发 reload） | M |
| ⑬ L6 变异 | ✅ | C55 记录 `if (false && attributes_ok)` 红/绿；B2 `ParseSettingsText` 变异 | 本轮再变异 1 处 | 0 | 变异 `IniFile::Parse` 键值切分 | S |
| ⑭ CV+同窗口 | 🟡 | `bench_config.cpp` 2 场景×5 轮 median/min/CV（CMake:1797） | 全场景 CV≤5% + 同窗口对照 | 缺解析 1e6 与对照库同窗口 | 扩 bench 至 4 场景，与 Viper/Boost.PO 同窗口 | M |
| ⑮ 2 库×5 维 | ❌ | 无 config 对照库实测（`config.md` 工业关键词 0） | Viper/Boost.Program_options × 5 维 | 全缺 | 2 库 × 5 维矩阵（吞吐/CV/RSS/Ir/正确性）+ ≤1.1× | L |

## 2. 本轮（阶段 1–4 + ⑤）执行子集

1. ① 调研：`docs/research/config-industry.md` ✅（25b399a）。
2. ② 本文件。
3. ③ 二次滚动：`docs/research/config-roll2.md`（修 rest24 的 4 处误判）。
4. ④ 开发（1 项 1 commit）：
   - D1 `Config::FromEnvBatch`：一次 `environ` 扫描 + 前缀匹配 + 全成功才提交（现有 `FromEnv` 每变量一次 getenv、逐项非事务）。
   - D2 `FileWatcher` 批量事件合并窗口：窗口内同 inode 的 Modified/Replaced 合并为一次回调，暴露 `merged_events()`；避免上层 debounce 前重复 `MarkDirty`。
5. ⑤：架构自检 6 项 + objdump 2 路径 + L1/L2 + L3 10 万 + L4 场景 + L5 混合 + L6 变异 + 18 类前 5 + 2 库×5 维 + ≤1.1×。
6. 报告：`docs/reports/t3/module/config.md` 追加「九阶段」节；矩阵仅 config 行。

## 3. 物理下限与风险

- INI 解析下限：每字节至少 1 次读 + 每键 1 次 `std::string` 构造；1e6 次 20 行 INI 的下限按「解析字节总数 / memchr 吞吐」估算，给公式。
- Viper（Go）与 Boost.PO 口径不同：Viper 的 `ReadInConfig` 含 YAML 解码，Boost.PO 的 `parse_config_file` 只到 `parsed_options`，对照时统一「文本 → 已注册键写入」边界，并在表注说明。
- WSL2 无 PMU（`perf_event_paranoid=2`）：⑥ 用 cachegrind 模拟，标注非真 PMU。
- 文件权限用例需 root 才能造「读失败」：`chmod 0000` 在同用户下仍可被 owner 读取时改用目录 `chmod 0000` 触发 EACCES；非 root 可用。
