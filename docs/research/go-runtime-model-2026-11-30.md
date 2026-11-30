# Go 运行逻辑实测（Task 100 · Phase A）

> 环境：WSL2 `/UserData/CodexWorkSpace/Go2cpp`，`go1.27.1 linux/amd64`，
> `GOROOT=/usr/local/go`，**无外网**（`GOPROXY=https://goproxy.cn,direct` 但实际不可达），
> g++ 13.3。所有数字均为本机实测（2026-11-30），命令见各节。
> 目的：确定 go2cpp-transpile **必须依赖哪些 Go 工具链事实**，以及哪些事**不能自己做**。

## 1. `go env` 实测

| 变量 | 实测值 | 对转译的作用 |
|---|---|---|
| `GOROOT` | `/usr/local/go` | 标准库源码根（`$GOROOT/src`）；`go list` 的 `Goroot=true` 标记 |
| `GOPATH` | `/home/ubunturoot/go` | module 模式下仅剩 `bin/`、`pkg/`；**不参与源码定位** |
| `GOMODCACHE` | `/home/ubunturoot/go/pkg/mod` | 第三方依赖**解压后源码**的位置（`<module>@<version>/`） |
| `GOCACHE` | `/home/ubunturoot/.cache/go-build` | 构建缓存（`go list`/`go build` 写入）；转译器**不读** |
| `GOFLAGS` | 空 | 无全局 `-tags`；转译器需自建 `--tags` 透传 |
| `CGO_ENABLED` | `1`（有 gcc） | **必须显式设为 1**，否则 cgo 文件从 `CgoFiles` 静默消失（见 §6） |
| `GOOS`/`GOARCH` | `linux`/`amd64` | 决定 `GoFiles` 的构建约束筛选结果 |

`GOCACHE` 布局实测：256 个两位十六进制前缀目录（`00`…`ff`），每个缓存项是
`<xx>/<62位十六进制>-d` 目录（如 `2b/2bb58dd6…-d/`，内容为编译产物与 action 元数据），
当前体积 266 MB。`GOCACHE` 只影响增量构建速度，**不影响转译正确性**。
`GOMODCACHE` 布局：`<module-path>@<version>/`（大写字母转义为 `!小写`，如 `github.com/!burnt!sushi`），
外加 `cache/download/<module>/@v/{.info,.mod,.zip,.ziphash}`。转译器**不要自己拼这个路径**，
一律用 `go list` 输出的 `Module.Dir`（见 §3）。

## 2. `go list -json -deps`：唯一的包图来源

命令：`CGO_ENABLED=1 go list -json -deps ./...`（`loader.go:184` 已如此实现）。
输出是**流式 JSON**（一个包一个对象），不是 JSON 数组——解析必须用 `json.Decoder` 循环。

### 2.1 字段表（`cmd/go` 实测：334 个包的全部出现字段）

| 字段 | 出现包数 | 转译器用途 |
|---|---|---|
| `ImportPath`/`Dir`/`Name` | 334 | 包标识、源码目录、包名 |
| `Standard`/`Goroot` | 334 | 区分标准库（Phase D 映射）与项目包 |
| `GoFiles` | 334 | **要解析的 .go 文件清单**（已按构建标签筛选） |
| `CgoFiles` | 2 | 非空 → **拒绝**（`runtime/cgo`、`net`） |
| `SFiles` | 36 | 非空 → **拒绝**（汇编，如 `internal/bytealg`） |
| `IgnoredGoFiles` | 107 | 被构建标签/cgo 排除的文件（**证明不能自己扫目录**） |
| `IgnoredOtherFiles` | 33 | 非 .go 的忽略文件 |
| `Imports`/`Deps` | 308 | 直接/传递依赖（`Deps` 仅 `-deps` 时存在） |
| `ImportMap` | 47 | vendor / `replace` 的 import 重映射，**解析 import 路径必须过它** |
| `Module` | 0（纯标准库） | 主模块 `Main=true`+`Dir`；依赖 `Dir` 指向 `GOMODCACHE` |
| `Error`/`DepsErrors` | 0/0 | 包加载错误（含 `Pos`），转译器应直接失败 |
| `TestGoFiles`/`XTestGoFiles` | 167/136 | **测试文件，不参与转译** |
| `EmbedFiles`/`CFiles`/`HFiles` | 0/1/3 | `//go:embed`、C 源码/头（cgo 伴随物） |
| `DepOnly` | 333 | `true` = 只是依赖、不是 `./...` 匹配到的根包 |

### 2.2 两个项目的实测数字（验收要求）

| 项目 | 包数 | 根包 `Deps` | `CgoFiles` 非空 | `SFiles` 非空 | `IgnoredGoFiles` 非空包 | 根包 GoFiles |
|---|---|---|---|---|---|---|
| `cmd/go`（`$GOROOT/src`） | **334** | **333**（含自身共 334） | 2 | 36 | 107 | 3（`alldocs.go`/`go11.go`/`main.go`） |
| `encoding/json` | **74** | **73** | 0 | 15 | 32 | 7（`v2_*.go`） |

第三方模块实测（`GOPROXY=off GOSUMDB=off`，模块已在本机 `GOMODCACHE`）：
临时模块 `example.com/modapp` require `golang.org/x/text v0.23.0` → `go list -deps` 共 **67 包**，
其中 `x/text` 4 个包，`Module.Dir=/home/ubunturoot/go/pkg/mod/golang.org/x/text@v0.23.0`，
根包 `Module.Main=true`。**结论：依赖源码位置只需读 `Module.Dir`，无需拼 `GOMODCACHE` 规则。**

### 2.3 输出顺序与包图

`-deps` 的输出顺序是**依赖优先**（`cmd/go` 前 8 条：`internal/goarch`、`unsafe`、`internal/abi`、
`internal/unsafeheader`、`internal/cpu`、`internal/bytealg`、`internal/byteorder`、`internal/chacha8rand`），
但 `Deps` 字段本身是**排序后的集合**，不含顺序信息。转译器仍需**显式拓扑排序**（Phase B），
以便生成 `target_link_libraries` 并检测 `replace` 引起的环。

### 2.4 错误包的表现（实测）

```json
{"ImportPath":"example.com/notexist","Incomplete":true,
 "Error":{"Err":"no required module provides package example.com/notexist; to add it:\n\tgo get example.com/notexist"}}
{"ImportPath":"example.com/bad","Incomplete":true,
 "DepsErrors":[{"ImportStack":["example.com/bad"],"Pos":"bad.go:3:8","Err":"..."}]}
```

`go list` 退出码 1，但仍会输出 JSON。转译器应读 `Error`/`DepsErrors` 并转成 `file:line` 错误，
不要只看退出码。

## 3. 构建流程与转译器的介入点

`CGO_ENABLED=0 go build -x` 实测（hello world，50 行 trace）暴露四个阶段：

1. **包加载**：读 `go.mod`/`go.sum` → 构建约束筛选 → 计算 import 图（`go list` 即此阶段输出）；
2. **类型检查**：编译器前端（`go/types` 同源逻辑）；
3. **编译**：`compile -o $WORK/b001/_pkg_.a -p main -lang=go1.27 -pack ./main.go`；
4. **链接**：`link` 读 `importcfg.link`（每个依赖一行 `packagefile <path>=<缓存路径>`）。

**转译器介入点在 1 与 2 之间**：拿到 `go list` 的文件清单与依赖图后，用 `go/parser` 建 AST、
`go/types` 做类型检查，然后 lowering 到 C++。**不需要**也**不应该**调用 `go build`/`go tool compile`。

## 4. 构建标签与文件筛选（实测）

`testdata` 探针（`tagmod`，含 `a_linux.go`、`b_windows.go`、`c.go`、`d_amd64.s`、`e_cgo.go`）：

| `CGO_ENABLED` | `GoFiles` | `CgoFiles` | `SFiles` | `IgnoredGoFiles` |
|---|---|---|---|---|
| `1` | `a_linux.go`, `c.go` | `e_cgo.go` | `d_amd64.s` | `b_windows.go` |
| `0` | `a_linux.go`, `c.go` | **空** | `d_amd64.s` | `b_windows.go`, `e_cgo.go` |

结论：`//go:build` 的筛选**已由 go list 完成**；转译器自己扫目录会把 `b_windows.go` 编进来，
并在 `CGO_ENABLED=0` 时把 cgo 包误判为纯 Go（链接期才爆）。自定义标签用 `go list -tags=...` 透传。

## 5. cgo / 汇编：直接拒绝

- `CgoFiles` 非空 → `unsupported: cgo`（P1 已实现，带 `file:line`）；
- **`SFiles` 非空 → `unsupported: 汇编`**（本轮补上：原 `loader.go` 只查 `CgoFiles`，漏检 36/334 个标准库包）；
- 拒绝理由：cgo 需 C 编译器与 ABI 约定、汇编是平台相关机器码，都不在「接口级等价」范围内（见 deviations 文档）。

## 6. 结论（转译器的硬契约）

1. **必须**：`go list -json -deps` + `go/parser` + `go/types`；类型检查的 `Importer` 在 Phase B 由
   `importer.ForCompiler(fset, "source", nil)` 或自建 `types.Importer` 提供（当前为 `nil`，仅支持无 import 包）。
2. **禁止**：`filepath.Walk` 扫 `.go`（漏构建标签）、自己解析 `//go:build`、自己拼 `GOMODCACHE` 路径、
   自己推断 `replace`/`vendor`（必须用 `ImportMap`）。
3. **过滤规则**：项目包 = `Standard==false && Dir 在源目录下`；`DepOnly==true` 的包属于依赖图，
   Phase B 需要它们但仍不转译标准库（Phase D 按映射表处理）。
4. **失败规则**：`Error`/`DepsErrors`、`CgoFiles`、`SFiles`、`unsafe`/`reflect` import 一律 `unsupported` + `file:line`，
   不落盘半成品。
5. **缓存无关**：转译结果不依赖 `GOCACHE`；同一源码 + 同一 `go list` 输出必须得到逐字节相同的 C++。

## 7. 对 Phase B 的直接输入

- 包图：`Deps` + `DepOnly` 构造 DAG → 拓扑排序（依赖在前）→ CMake 目标顺序；`replace` 可能引入环，需检测并报错。
- 模块：主模块 `Module.Main=true` 的 `Dir` 是项目根；`require` 列表给出「需要映射到 CMake 的依赖」，
  映射表放 `tools/go2cpp-transpile/stdlib_map.json`（Phase B 新建）。
- `internal`：`ImportPath` 含 `/internal/` 的包只允许同前缀（同 module 根）引用，转译时检查 `ImportStack`。
- 多包：`go list -deps ./...` 一次拿到全部项目包，`loader.go:81` 当前直接拒绝 >1 个项目包，Phase B 改为逐包 IR + 跨包调用 lowering。
