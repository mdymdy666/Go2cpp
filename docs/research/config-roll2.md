# config 二次滚动：回代码复核 rest24 的 5 处判定（③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `25b399a`（① 后）。输入：rest24:75（config 7/8，A+D）、
> `module/config.md`（基线 8d89d50 + C55）、本次代码复核。只读 src/include/tests，未改实现（④ 另提交）。

## 1. 逐项重判

| 项 | rest24 | 复核证据（file:line / 命令） | 重判 | 说明 |
|---|---|---|---|---|
| ⑭ CV | 🟡「仅测试内微基准、无独立 bench/CV」 | `tests/bench/bench_config.cpp`（180 行）已在 `cmake/Go2CppTests.cmake:1797` 注册；2 场景 × 5 轮 median/min/CV；本轮实测 getvalue 10.17 ns/read CV 5.06%、ini_parse_load 4.778 us/load CV 1.39% | 🟡→**B**（bench 在，缺解析 1e6 与对照库同窗口） | rest24 依据 `config.md:33` 的旧巡检，未看到 B2 新增的独立 bench |
| ③ 扩展性 | ❌ | `config.md:17-29` 已有 6 行扩展动作表（加项 1 行 / 加类型 0 处 / 换格式 2 处+解析器）；本轮复核 `Config::Lookup` 与 `GO2CPP_CONFIG_REGISTER` 一致 | ❌→**B**（表在，缺「换格式 2 处」实测与解析器工作量） | 判 ❌ 是口径偏差：不是「没写」，是「没验证」 |
| ② 所有权 | 🟡 | `ConfigVar` 值用 `shared_ptr<const T>` 原子发布（config.hpp:246-256）；`ConfigStore` 8 槽 + refcount CAS（watch.hpp:368-720）；`Snapshot` 析构归还槽位 | 🟡（实现已有契约，缺成表） | 与 rest24 结论一致，类型从 D 改 B：补表即可，不改代码 |
| ⑤ objdump | ❌「无 asm」 | `ls docs/reports/t3/asm-config.md` → 不存在；全仓 `objdump` + config 0 命中 | ❌ A（不是旧档，是根本没有） | 本轮补 `asm-config.md` |
| ⑦ 18 类 | ❌ | 全仓无 18 类表；`tests/config` 现有覆盖 int/double/bool/string/vector/枚举/RuntimeConfig/SO manifest 8 类 | ❌ A | 本轮建表 + 前 5 类实测 |

## 2. 重判汇总与工作量

- 5 项 → **B 类 2**（③⑭）、**A 类 2**（⑤⑦）、**维持 🟡 1**（②）。rest24 记 A+D 为主，实际「有实现/有 bench，缺证据组织」占 2/5。
- 对 ④ 的影响：不新增「重做 bench」任务，改为扩场景（L2/L3/L5）+ 对照库；节省约 1 轮。

## 3. 本轮决策

1. **④ 选 FromEnvBatch 而非另两项**：`LoadFromIni` 已是完整两阶段事务（config.cpp:702-798），再写「配置合并事务」是重复；`ConfigWatcher` 的 debounce 已合并窗口内事件（watch.hpp:1261-1271），`InotifyLoop` 也已做「一次 read 缓冲内只上报一次」（watch.hpp:1630-1645）——watch 批量合并只剩「跨 read 合并」增量，收益小。`FromEnv` 是唯一「逐项非事务 + 每变量一次 getenv」的真实缺口（config.cpp:1440-1458），且同时命中「env 前缀批量解析 + 事务性」两个任务点。
2. **不碰 `Config::StartWatcher` 私有轮询**：与 header-only `FileWatcher` 两套并存是已知扩展性问题（`config.md:29`），改动面大，本轮不做。
3. **2 库×5 维**：Boost.Program_options 1.83 已装（`/usr/lib/x86_64-linux-gnu/libboost_program_options.so`）；Viper 需 Go 拉依赖（GOPROXY=goproxy.cn），本轮时间不足，若无法拉取则如实标注单库。
