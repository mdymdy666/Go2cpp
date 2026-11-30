# config 工业调研（九阶段①，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：真树 `/UserData/CodexWorkSpace/Go2cpp` @ `da6be70`，分支 `feat/isolated`。
> 目的：为 config 的三项候选架构改动（watch 批量事件合并 / 配置合并事务性 / env 前缀批量解析）
> 找工业参照，只记录「文件:函数 + 抄什么/不抄什么」。

## 1. Viper（spf13/viper，Go）

- 监听：`viper.go:func (v *Viper) WatchConfig()`——fsnotify 监听**父目录**，回调里 `ReadInConfig()` 重建
  整棵 `v.config`；`MergeConfig(in io.Reader)` / `MergeInConfig()` 是**深合并**（`mergeMaps`：map 递归、
  标量覆盖、切片整体替换），并不区分来源层级。
- env：`AutomaticEnv()` / `BindEnv()` / `mergeWithEnvPrefix()`——**每取一个 key 现拼一次环境变量名**，
  不做 environ 预扫描；优先级为显式 Set > flag > env > config > default。
- 快照：`AllSettings()` 返回深拷贝，但 `v.config` 本身**无锁**，WatchConfig 与 Get 并发是已知 data race。
- 抄：深合并覆盖语义（文件 < env）、`BindEnv` 式显式绑定优先级。
- 不抄：无锁共享 map；每次 Get 现拼变量名（O(k) 次 getenv）。

URL: https://github.com/spf13/viper/blob/master/viper.go

## 2. Boost.Program_options（C++）

- 声明：`include/boost/program_options/options_description.hpp:class options_description`、
  `add_options()`；三种来源入口在 `src/program_options/parsers.cpp:parse_command_line /
  parse_config_file / parse_environment`，各自产出 `parsed_options`。
- 提交：`src/program_options/variables_map.cpp:variables_map::store(parsed_options)` 只暂存原始值，
  `notify()` 才按 option 的 `semantic()->notify` 逐项写入用户变量（`boost::any` 类型擦除）。
- 抄：store / notify 两段式——先收齐全部候选，再统一提交；这是事务性的骨架。
- 不抄：`notify()` 中途失败不回滚（已写变量留下半更新）；无批量事件/watch；
  `boost::any` 每个值一次堆分配，热路径不友好。

URL: https://github.com/boostorg/program_options/blob/develop/src/program_options/variables_map.cpp

## 3. Rust config crate（config-rs）

- 合并：`config/src/lib.rs:Config::merge(&mut self, source)` 逐层 `self.cache.merge(source.collect()?)`；
  `ConfigBuilder` 链式叠加（File → Environment → …）；`try_deserialize` 对合并后的整表一次性解码。
- 来源抽象：`config/src/source/mod.rs:trait Source { fn collect(&self) -> Result<Map<String, Value>>; }`
  ——**每层先收成全量 map 再合并**，合并只发生在内存表上。
- env：`config/src/env.rs:Environment::prefix("APP")`、`separator`、`try_parsing(true)`（值自动类型推断）；
  `collect()` **只扫一次 `std::env::vars()`**，按前缀过滤后整表返回。
- 抄：env 一次 environ 扫描 + 前缀过滤（本模块 `FromEnv` 现在对每个已注册变量各 `getenv` 一次）；
  「先 collect 后 merge」的分层。
- 不抄：`clone_into_box` 每层深拷贝（C++ 热路径额外分配）；无 watch（调用方重建 Config）。

URL: https://docs.rs/config/latest/config/struct.Environment.html
URL: https://github.com/rust-lang-nursery/config/blob/master/src/env.rs

## 4. etcd clientv3 watch（Go）

- 入口：`clientv3/watch.go:func (w *watcher) Watch(ctx, key, opts...) WatchChan` → `watchGrpcStream.run()`；
  `WatchResponse{Events []*Event, Revision, CompactRevision, Canceled, Created}`——**一个响应可携带同一
  revision 的多个事件**（同一个 txn 改的多个 key 合并在一次响应里）。
- 恢复：断线 `resume` 用 `WithRev(lastRev+1)` 从上次 revision 重放，事件至少一次不丢；`Watch` 返回
  `Cancel` 关闭子流并回收。
- 过滤选项：`clientv3/op.go:WithPrefix / WithRev / WithProgressNotify / WithCreatedNotify / WithPrevKV`。
- 抄：**同一批变更合并成一次发布** + 单调 revision（对应本模块 `ConfigStore::version()` + debounce 窗口）；
  取消/回收语义对应 `ConfigWatcher::Stop()`。
- 不抄：gRPC 流、重连退避、revision 压缩状态机（本地文件既无网络分区也无历史压缩）。

URL: https://github.com/etcd-io/etcd/blob/main/client/v3/watch.go（v3.4 及以前为 `clientv3/watch.go`）

## 5. 对 config 的可落地结论

| 工业做法 | config 现状（file:line） | 本轮动作 |
|---|---|---|
| env 一次 environ 扫描（Rust config） | `config.cpp:1444-1445` 每变量一次 `EnvToken` + `GetEnv` | 新增 `FromEnvBatch`：一次 `environ` 建表 + 前缀过滤 |
| store/notify 分离（Boost） | `config.cpp:1450` 逐项 `FromString`，失败继续，文档明写「整体不是事务」 | 批量路径预检全部候选，全成功才写 + 一次提交 |
| 批量事件一次发布（etcd） | `watch.hpp:1261-1271` debounce 只丢中间事件，无事件种类聚合/合并计数 | `FileWatcher` 增可选合并窗口，窗口内多事件合并为一次回调 |
| 深合并覆盖（Viper/Rust config） | `LoadFromIni` 只写 INI 出现的键，天然 overlay | 无需改动；文档写清「未出现的键保留当前值」 |
