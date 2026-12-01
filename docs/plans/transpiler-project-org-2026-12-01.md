# 转译器项目组织（线 B · 阶段 1）

> 基线 `feat/org @ e866b95b`。本轮落地：go.work 多 module、internal 可见性、循环依赖负向用例。
> 每项按「Go 规则 → C++ 映射 → 转译器改动点」写；标「已落地」的有 `run_org.sh` 证据。
> vendor/ 与构建标签本轮只给设计与现状（任务要求至少 2 项落地，选了 go.work + internal）。

## 1. go.work / 嵌套 go.mod（已落地）

**Go 规则**：workspace 根目录没有 go.mod，`go list ./...` 在根目录报
`directory prefix . does not contain modules listed in go.work`；必须按 `use` 目录逐个列包。
嵌套 go.mod 的目录不进入外层 `./...`，要被转译就必须写进 go.work 的 use。

**C++ 映射**：一个 Go 包一个 CMake target；跨 module import 用 `target_link_libraries` 串。
两个 module 的根包都叫 `root`，target 名加 module 基名消歧：
`go2cpp_pkg_app_root`（executable）/ `go2cpp_pkg_lib_root`（static）。

**转译器改动点**：
- `workspace.go:29` ParseGoWork：use 单行/块、引号、注释；`replace` 显式拒绝；
- `workspace.go:121` PackagePatterns：`./<use-dir>/...` 多模式，拒绝 use 越出 workspace 根；
- `loader.go:72` 每包 module 归属取 go list 的 `Module.Path`，不再假设单一 module；
- `main.go:111` 命名空间按包自己的 module 算；`emit.go:162` 多 module target 命名；
- `loader.go:88` EvalSymlinks：worktree 经符号链接访问时 go list 返回真实路径，
  不解析会把所有包判成「目录外」而过滤掉。

**验证**：`testdata/multimodule`（2 个 go.mod、3 个包）→ 3 个 target，`cmake --build` 通过，运行输出 `6`。

## 2. internal/ 可见性（已落地）

**Go 规则**：import 路径含 `internal` 段时，引用方必须位于该段父目录的目录树内。
判定是目录树（cmd/go 实现），通常与 module 边界重合，但嵌套 module 时会分叉。

**C++ 映射**：不用 C++ 访问控制表达（namespace 挡不住 include），在转译入口直接拒绝；
错误信息带 `file:line`，且不生成任何输出（负向用例不留半成品）。

**转译器改动点**：
- `graph.go:212` CheckInternalRules：有 Dir 时按目录树判定（能识别 workspace 嵌套 module），
  无 Dir 时退回 import 路径前缀（纯图单测可用）；
- `loader.go:160` 在图构建后、类型检查前检查；`loader.go:344` findImportPos 补 `file:line`；
- `loader.go:182` 跳过 go list -e 的同类 internal 错误，避免同一问题出现两条不一致诊断。

**验证**：`testdata/internal_ok`（同 module）转译+构建+运行 `42`；
`testdata/internal_violation`（跨 module）exit≠0，stderr 含 `app/main.go:3` 与 `internal`。

## 3. vendor/（设计，未落地）

**Go 规则**：go≥1.14 且存在 vendor/modules.txt 时默认 `-mod=vendor`，import 优先解析到 vendor，
go list 用 `ImportMap` 给出「原路径 → vendor 副本」映射。

**C++ 映射**：vendor 包与项目包同等对待——同样生成 `<pkg>.hpp/.cpp`，include 用映射后的包名，
不引入额外 CMake 概念；第三方库若带 cgo 仍在 loader 阶段拒绝。

**转译器改动点（待做）**：ImportMap 已被收集并用于建边（`graph.go` NewPkgGraph 内），
但 vendor 目录在 srcDir 内的包还需过 `isWithin` 过滤与命名空间计算；`modfile.go` 的 replace
解析可复用。验收：`testdata/vendor_mod` 的产物 include 指向 vendor 副本而非 module cache。

**风险**：vendor 是否生效取决于 go 版本与 GOFLAGS，不能一律覆盖，需读 `go env` 或 `go list` 结果。

## 4. 构建标签 //go:build（依赖 go list，未单独落地）

**Go 规则**：按 GOOS/GOARCH/自定义 tag 选文件，未选中的文件不参与编译。

**C++ 映射**：两条路——① 转译期只输出当前平台文件（现状，最省事）；
② 生成 CMake 条件编译（`$<PLATFORM_ID>` / option）保留多平台产物。

**转译器改动点**：文件清单已只信 go list 的 `GoFiles`（`loader.go` 顶部注释），
等于天然按当前 tag 过滤；要多平台则 loader 按 tag 多次 go list、emit 合并并生成
`target_compile_definitions`。验收：同一包 linux/windows 两套文件，产物只含当前平台函数。

**风险**：不同 tag 下包级函数集合不同，CMake target 必须按平台裁剪，不能简单并集。

## 5. 循环依赖（已落地负向用例）

**Go 规则**：编译器禁止 import 环；replace/go.work 拼装可能在跨 module 处引入环。

**C++ 映射**：C++ 允许头文件互 include（前置声明可破环），但转译器不能放弃检测——
环会让初始化顺序与链接顺序不确定，宁可在转译期报错。

**转译器改动点**：`graph.go:77` TopoOrder（Kahn），失败走 `graph.go:116` cycleError
（三色 DFS 给完整环路径）；loader 在类型检查前返回。`go list -e` 保证环上包仍带 `Imports`，
才能由转译器给出包级环路径，而不是只看到工具链的 `import cycle not allowed`。

**验证**：`testdata/cycle_import` exit≠0，stderr 含 `循环 import: example.com/cy/... -> ...`，不落盘。

## 6. 验收与已知限制

- `cd tools/go2cpp-transpile && bash run_org.sh` → `checks=18 failures=0`
  （multimodule 转译 + CMake 构建 + 运行、internal_ok、internal_violation、cycle_import）。
- `go vet ./...` 无输出；`go test ./...` ok。
- 限制：go.work 的 replace 未支持（显式报错）；use 目录必须在 workspace 根内；
  workspace 下 net/http 模式化转译仍按单 module（`main.go` 注释）；不同 module 同名包
  仍会因输出文件同名被拒。
- **单点闸门风险**：internal 检查是唯一闸门（go list -e 的同类错误被跳过），
  检查若被误删会静默放行；`run_org.sh` 的负向用例 + 变异红绿专门守这一点。
