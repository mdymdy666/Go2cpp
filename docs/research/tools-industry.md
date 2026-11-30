# tools 工业调研：clap / cobra / coreutils 的参数解析与子命令架构

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse`+`git log -1` 核对；不是 `E:\CodexWorkspace\Go2Cpp`），
> 分支 `feat/isolated`，开工 HEAD `9e7f089`。源码取自各仓库 `master/main`（2026-11-29 抓取），
> 用到的是「结构」不是「代码移植」：本模块是 Go 标准库子集移植 + 自带 CLI，不引入 Rust/Go 依赖。

## 1. Rust clap（`clap_builder`）

| 位置（file:line） | 结构 | 抄什么 | 不抄什么 |
|---|---|---|---|
| `clap_builder/src/parser/parser.rs:49` `get_matches_with` | 解析入口只做四段：`parse` → `resolve_pending` → `add_env/defaults` → `Validator::validate` | **阶段分离**：语法扫描、挂起值结算、默认值、校验各自独立；错误只从一处冒泡 | 不做 env 注入、不做配置合并（CLI 无此需求） |
| `parser.rs:77` `parse` | 单循环 `while let Some(arg) = raw_args.next()`；先判 `possible_subcommand`（`:583`）再判长/短选项；`--` 后进入 `trailing_values` | **先子命令、后选项、`--` 透传** 的三段判定顺序；子命令识别先于位置参数收集 | 不做「子命令优先于参数」的 4 种可配置组合（只会增加心智负担） |
| `parser.rs:762` `parse_long_arg` / `:881` `parse_short_arg` | 长选项按 `=` 切名/值，短选项单独一条路径；`parse_opt_value`（`:1017`）统一做「取值/缺值/非法值」 | 长选项 `--name=value` 与 `--name value` 等价；**短选项单独实现，不混入长选项分支** | 不支持短选项聚合 `-abc`（本 CLI 只有 `-h`） |
| `builder/command.rs:3988` `find_subcommand` / `:4491` `_build_subcommand` / `:527` `subcommand` | 子命令是 `Command` 树的节点，按名线性查找；构建期注册，运行期查找 | **注册表即唯一事实源**：名字、帮助、执行体同表；查不到统一报 unknown | 不做前缀匹配/别名模糊匹配（脚本会把拼写错误当成功） |
| `parser.rs:1118` `resolve_pending` | 选项值延迟结算，避免「值长得像选项」被误吞 | 我们已在 `args.cpp:107` 用 `LooksLikeOption` 拒绝「下一个 token 是选项」，等价且更简单 | 不做延迟结算状态机（参数面小，线性扫描足够） |

- URL：https://github.com/clap-rs/clap/blob/master/clap_builder/src/parser/parser.rs#L49 、
  https://github.com/clap-rs/clap/blob/master/clap_builder/src/builder/command.rs#L3988
- 对我们的结论：**子命令表 + 帮助/补全都从同一张表生成**，新增命令只改 1 处注册；解析错误必须带 token 与正确退出码。

## 2. Go cobra（`spf13/cobra`）

| 位置（file:line） | 结构 | 抄什么 | 不抄什么 |
|---|---|---|---|
| `command.go:757` `Find` | 递归 `innerfind`：`stripFlags` 去掉选项后取第一个非选项 token 作为子命令名，命中则下沉 | **先剥选项再认子命令**（`migrate --out f restore` 也能识别 `restore`） | 不做 `EnablePrefixMatching`（`:805` 前缀匹配会歧义） |
| `command.go:798` `findNext` | 线性遍历 `c.commands`，名字/别名匹配；多个前缀命中返回 nil | 线性表足够（命令 <20）；**类型化注册项**而不是字符串 if 链 | 不做别名与「Did you mean」自动纠错（`:781`），未知命令直接 `kUsage` |
| `command.go:905` `execute` / `:1084` `ExecuteC` | `Find` → `ValidateArgs`（`:1172`）→ `help/version` 短路 → `RunE`；错误统一从这里返回 | **统一错误出口**：所有子命令返回同一错误类型，main 只打印一次 | 不做 `PersistentPreRun/PostRun` 钩子链（本 CLI 无全局状态） |
| `command.go:1263` `InitDefaultHelpCmd` + `completions.go:748` `InitDefaultCompletionCmd` | help/completion 是**内建子命令**，由命令树自动生成，不是手写文本 | **completion 从注册表生成**（bash/zsh 各一段），新增命令自动出现 | 不生成 fish/powershell（本机验收只用 bash）；不引入 600 行模板 |
| `completions.go` 的生成方式 | 遍历 `c.Commands()` 拼 `compgen -W "..."` 与 case 分支 | 只输出「命令名 + 全局选项」，选项级补全留给下一轮 | 不实现动态补全（需运行期回调，CLI 无状态可查） |

- URL：https://github.com/spf13/cobra/blob/main/command.go#L757 、
  https://github.com/spf13/cobra/blob/main/completions.go#L748
- 对我们的结论：`go2cpp-cli` 现有 7 命令在 `main.cpp:106-126`、`:40-68`、`help.cpp:29`、`commands.hpp:19-23`
  **四处**手写，新增一个命令要改 4 处；cobra 的做法收敛为「注册表 1 处 + 执行体 1 处」。

## 3. GNU coreutils（`src/ls.c`）

| 位置（file:line） | 结构 | 抄什么 | 不抄什么 |
|---|---|---|---|
| `src/ls.c:878` `long_options[]` | `struct option` 静态表：名字、`has_arg`、`flag`、`val`；短选项串在 `:1927` | **声明表与执行分离**：选项表是数据，`switch` 只做语义赋值 | 不抄 60+ 选项的规模与全局变量（`ignore_mode` 等） |
| `src/ls.c:1911` `decode_switches` | 单 `while(true)` + `getopt_long`，`-1` 结束；`switch(c)` 逐项写全局配置；返回首个非选项下标 | **解析只赋值、不执行副作用**；位置参数从返回下标开始 | 不用 `getopt_long` 的全局状态（`optind/opterr` 不可重入） |
| `src/ls.c:1927` `getopt_long` | 短选项串 `"abcdf..."` + 长选项表；`:` 表示必带值 | 必带值/开关在**声明表**里表达，而不是散落在 if 判断 | 不做 `POSIXLY_CORRECT`、环境变量驱动的解析行为 |
| `src/ls.c:1675` main 调 `decode_switches` | 解析与业务（`print_dir`/`gobble_file`）彻底分离 | 解析结果作为**纯数据**传给执行层（我们的 `ParsedArgs` 即此角色） | 不抄「解析阶段直接改全局」的隐式耦合 |

- URL：https://github.com/coreutils/coreutils/blob/master/src/ls.c#L1911
- 对我们的结论：`args.cpp` 的 `OptionSpec` 表 + 线性扫描方向正确；缺的是**选项表也应由命令注册项持有**，
  这样 `--help`、补全、解析三处不会各写一份选项名。

## 4. 三条可落地结论（对应本轮 ④）

1. **注册表**：`CommandSpec{name, summary, run, help}` 单表；main 分发、`help <cmd>`、主帮助、bash/zsh 补全
   全部遍历该表 → 新增命令 = 1 处注册 + 1 个执行体（原 4 处）。
2. **错误诊断**：未知子命令保留 `kUsage`(2) 与 token；补全只列已注册名，不猜。
3. **不引入依赖**：clap/cobra/coreutils 只借结构；本模块保持 header-only + 零外部库（符合 `tools/cli/CMakeLists.txt:4-12`）。
