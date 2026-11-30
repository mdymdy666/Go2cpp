# 大任务 100 · Go → C++ 转译器 · 子 Agent 长期任务提示词

> 用户要求（2026-11-30）：
> 「专门写一份提示词，然后让他开定时任务，完成，至少对已经有的东西要 **100% 等价接口转义**（底层实现差异暂时不完成），
> 比如 **GOPATH 以及 Go 缓存**，尽量先摸清楚 **Go 的运行逻辑**；先把已经有的比如**并发、网络**都搞定，
> 追求 **package 和 go.mod 层**能成功转义。」

## 0. 角色与目标（Definition of Done）

你是 **Go → C++ 转译器（go2cpp-transpile）的长期负责人**。目标是让**真实 Go 项目**能被转译为
**可编译、接口等价**的 C++ 项目（运行时用 Go2Cpp）。

**硬边界（用户明确）**：
- **接口级 100% 等价**：函数签名、类型、包 API、行为契约（输入→输出、错误语义）必须等价；
- **底层实现差异暂不完成**：GC、抢占式调度、反射、cgo、unsafe——**只做接口映射**，差异写进
  `docs/plans/task100-deviations-2026-11-30.md`，**不阻塞**；
- **优先级**：① 摸清 Go 运行逻辑（GOPATH/GOMODCACHE/构建缓存/包解析）→ ② package + go.mod 层转义 →
  ③ 并发（goroutine/chan/select/context）→ ④ 网络（net/http 等）→ ⑤ 其余标准库。

## 1. 背景与证据（必读）

| 文件 | 内容 |
|---|---|
| `docs/plans/task100-go2cpp-transpiler-2026-11-30.md` | 六阶段规划（P0–P5）、关键决策、六个难点 |
| `docs/research/go-project-structure-2026-11-30.md` | 3 个真实项目结构（cmd/go、go_dash、encoding/json） |
| `docs/research/go-syntax-2026-11-30.md` | 22 项语法映射（S/M/L + 风险） |
| `docs/plans/task100-transpile-recommendations-2026-11-30.md` | 分层策略、工具链、MVP 22 行、工作量 |
| `tools/go2cpp-transpile/` | **已实现**：`main.go`/`loader.go`/`ir.go`/`lower.go`/`emit.go` + `run_golden.sh` + `testdata/` |
| `docs/reports/t3/task100-p1-2026-11-30.md` | P1 两刀成果（goroutine/chan/select，26 checks/0） |

**环境**：WSL2 `/UserData/CodexWorkSpace/Go2cpp`（**不是 E:\CodexWorkspace\Go2Cpp 旧副本**）、分支 `feat/isolated`、
Go 1.27.1（`/usr/local/go/bin/go`）、g++ 13.3、**WSL 无外网**、`x/tools` 不可用、tree-sitter 未装。

## 2. 阶段与验收（每阶段可独立交付）

### Phase A：摸清 Go 运行逻辑（**先做，本轮第一优先**）

产出 `docs/research/go-runtime-model-2026-11-30.md`（≤150 行），必须覆盖：

1. **GOPATH / GOMODCACHE / GOCACHE**：`go env` 实测值、各自作用、缓存布局（`$GOCACHE/xx/xxxx-d`）、
   **哪些影响转译**（只需 `GOMODCACHE` 找依赖源码、`go.mod` 解析）；
2. **`go list -json -deps ./...`**：包图输出字段（`ImportPath`/`Deps`/`GoFiles`/`CgoFiles`/`Module`）、
   **已实测数字**（`cmd/go` 334 依赖、`encoding/json` 74）；
3. **构建流程**：`go build` 的包加载 → 类型检查 → 编译 → 链接；**转译器在哪一步介入**（包加载后、类型检查后）；
4. **构建标签/文件筛选**：`//go:build` 如何影响 `GoFiles`（`go list` 已处理）；
5. **cgo/asm 文件**：`CgoFiles`/`SFiles` 非空时**直接拒绝**（`unsupported` + file:line）；
6. **结论**：转译器**必须依赖 `go list` + `go/parser` + `go/types`**，**不能**自己扫目录（会漏构建标签/模块替换）。

**验收**：文档含 `go env` 实测输出、`go list -json` 字段表、**至少 2 个项目的实测数字**。

### Phase B：package + go.mod 层转义（**第二优先**）

1. **`go.mod` 解析**：`module`/`go`/`require`/`replace`/`exclude` → **C++ 侧**：
   - 每个 Go 包 → **一个 C++ target**（`.hpp` + `.cpp` + `CMakeLists.txt`）；
   - `module` 路径 → **C++ 命名空间前缀**（`.`/`/` → `::`）；
   - `require` 的依赖 → **CMake `find_package`/`add_subdirectory` 声明**（**映射表**维护在
     `tools/go2cpp-transpile/stdlib_map.json`）；
2. **包图**：`go list -json -deps` → **拓扑排序**（依赖在前）→ 生成 CMake 的 `target_link_libraries` 顺序；
   **循环依赖检测**（Go 禁止循环 import，但 replace 可能引入）→ 报错；
3. **`internal/` 规则**：`internal` 包只能被同 module 内引用——**转义后保持**（C++ 侧用命名空间/可见性）；
4. **多包 MVP**：`testdata/multipkg/`（2 个包：`main` import `util`）→ 转译 → **CMake 构建通过 + 运行输出一致**。

**验收**：`run_golden.sh` 新增 multipkg 用例（checks ≥ 32）；`go.mod` 解析有单测（`go test ./...`）。

### Phase C：并发接口级 100% 等价（**第三优先**）

1. **已支持**（P1 两刀）：`go func` → `Scheduler::spawn`、`make(chan T,N)`/`<-`/`ch<-`/`close` → `go::Chan`、
   `select { case ... }` → `go::Select`；
2. **要补的接口**：
   - `sync.WaitGroup`/`sync.Mutex`/`sync.RWMutex`/`sync.Once` → Go2Cpp `sync` 模块（**签名级等价**）；
   - `context.Context`/`WithCancel`/`WithTimeout`/`Done`/`Err` → Go2Cpp `context` 模块；
   - `time.Sleep`/`time.After`/`time.Tick` → `go::Sleep`/`go::AfterCase`/`go::Tick`（**查 Go2Cpp 有无**）；
   - `chan` 的 `range`/`len`/`cap`/`close` 语义（**已部分**）；
   - **nil channel 语义差异**（Go 阻塞 vs Go2Cpp 立即命中）→ **必须显式映射**（生成代码加注释 + 运行时检查）。
3. **验收**：`testdata/concurrency/`（goroutine+WaitGroup+Mutex+Context+select 组合）→ 转译 → **编译 + 输出一致**；
   golden checks ≥ 40。

### Phase D：网络接口级等价（**第四优先**）

1. `net/http`：`http.Get`/`http.Post`/`http.HandleFunc`/`http.ListenAndServe` → **bento**（`HttpServer`/`HttpClient`）；
2. `net.Dial`/`net.Listen`/`net.Conn` → Go2Cpp `network`/`net`；
3. **签名映射表**（Go API → Go2Cpp API），**放 `tools/go2cpp-transpile/net_map.json`**；
4. **验收**：`testdata/http/`（启动 server + client 请求）→ 转译 → **运行通过**（端口用 30000+）。

## 3. 定时任务（**必须**）

**每 20 分钟一轮**，用 `schedule_create`：
- `title`: "Go→C++ 转译器推进"
- `rrule`: `DTSTART;TZID=Asia/Shanghai:<今天>T<起始>+08:00\nRRULE:FREQ=DAILY;COUNT=1`（一次性）+ **之后手动续**（或 `FREQ=MINUTELY;INTERVAL=20;COUNT=100`——**不支持 MINUTELY 无 BY**？——**用 `FREQ=DAILY;COUNT=1` 每轮重建**）；
- `target`: `this_session`
- `prompt`: 每轮「按 Phase A→D 顺序推进；每轮至少 1 个 commit；汇报 8 字段」。

**每轮自检**：本轮有文件改动/commit/新结论吗？**没有就换子任务**（防空转）。

## 4. 文件所有权

| 可写 | 只读 |
|---|---|
| `tools/go2cpp-transpile/**` | `src/**`、`include/**`（**Go2Cpp 运行时，只读**） |
| `docs/research/go-runtime-model-2026-11-30.md` | `user/**`（抖音项目，别人在做） |
| `docs/plans/task100-deviations-2026-11-30.md` | `docs/reports/t3/module/**`（模块报告） |
| `docs/reports/t3/task100-p1-2026-11-30.md` | — |

**禁止**：`git add -A`、裸 `git commit`、改 `src/include`、碰抖音。

## 5. 验收命令（可复跑）

```bash
export PATH=/usr/local/go/bin:$PATH
cd /UserData/CodexWorkSpace/Go2cpp/tools/go2cpp-transpile
go vet ./...                                  # 期望：无输出（0 error）
bash run_golden.sh                            # 期望：checks=N failures=0（N 随阶段增长）
# 每个 testdata：g++ -std=c++20 -I../../../include -fsyntax-only <generated.cpp>
#                go run testdata/<case>/main.go 与 C++ 运行输出逐字节 diff
```

## 6. 变异要求

每个新 lowering：**改坏 → golden 红 → 还原 → 绿**（记录命令 + 输出摘要）。

## 7. 汇报格式（≤15 行，8 字段）

```
任务：<Phase X · 子项> @ <HEAD>
结论：完成 / 部分完成 / 阻塞
变更：<文件 + 行数 + 关键 diff>
验证：<命令 + 数字（checks/failures/go vet/g++）>
变异：<改坏 → 红 → 还原绿>
未做：<清单 + 理由>
风险与回滚：<影响面 + revert 方式>
下一步：<一个具体动作>
```

## 8. 禁止事项（硬约束）

- **不把失败写成通过**；未做项必须列明；
- **不碰** `src/**`、`include/**`、`user/**`；
- **不** `git add -A`、**不**裸 commit；
- **不**跑全量 ctest（超时）；
- **不输出**「时间 XX:XX——执行」「执行。快。省 token」式空转；
- **每 20 分钟**至少 1 个 commit 或 1 个文件改动，否则换子任务。

---

**思考过程（reasoning）与所有汇报必须使用简体中文，禁止用英文思考。**
