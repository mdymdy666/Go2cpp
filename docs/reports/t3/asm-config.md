# config 汇编证据（九阶段 ⑤，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`/UserData/CodexWorkSpace/Go2cpp` @ `af35265`，分支 `feat/isolated`。
> 构建：`.build-cfg9`，`CMAKE_BUILD_TYPE=Release`（g++ 13.3，-O2）。
> 方法：`objdump -d --demangle`，**指令数 = 函数体内的机器指令行数**（不含 `.plt` 桩）。
> 复跑：`python3` 解析脚本见 commit 说明；或用
> `objdump -d --demangle .build-cfg9/libgo2cpp_config.so.0.9.0 | awk '/<...>:/{...}'`。

## 1. 解析与事务路径

| 函数 | 指令数 | 说明 |
|---|---:|---|
| `IniFile::Parse` | **1421** | INI 解析主路径；`Trim`/`ParseBool`/`ParseSize`/`EscapeIniValue` 内联 |
| `Config::LoadFromIni` | 781 | 预检 + 跨字段校验 + `ApplyString`/`NotifyPending` 两阶段提交 + 回滚栈 |
| `Config::FromEnvBatch`（本轮新增） | 1234 | 一次 `environ` 扫描 + token 表 + 同一事务骨架 |
| `Config::FromEnv`（旧逐项） | 657 | 每变量 `EnvToken` + `getenv`；无事务 |

## 2. watch 路径（header-only，符号在测试二进制）

| 函数 | 指令数 | 说明 |
|---|---:|---|
| `FileWatcher::InotifyLoop` | 224 | 事件读取 + **同一次 `read` 缓冲内多事件合并**（删除 > 替换 > 修改） |
| `FileWatcher::Notify` | 118 | 计数 + 回调快照 + 异常隔离 |
| `FileWatcher::Start` | 251 | inotify 优先 / 轮询回退分支启动 |

- `PollLoop`/`ReadStamp` 被内联进 `Start()` 创建的线程 lambda，符号表无独立条目
  （`nm -C | grep -c 'IniFile'` = 28 但 `ReadStamp` 0 命中）；轮询循环成本归入 lambda，
  以 `Start` 的 251 条为本路径下界。

## 3. 结论

- 解析热路径 `IniFile::Parse` 1421 条与 `LoadFromIni` 781 条同量级：解析占大头，
  事务骨架（预检/校验/回滚）约 55% 于解析，符合「每键一次 decode + 一次 map 查找」的设计。
- `FromEnvBatch` 比 `FromEnv` 多 577 条（1234 vs 657）：用代码体积换「一次 environ 扫描 +
  事务回滚栈」，且只在启动期调用一次，不进入热路径，性价比成立。
