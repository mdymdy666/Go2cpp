# Go 项目结构调研（大任务 100 · P0）

> 调研时间 2026-11-30；真树 `/UserData/CodexWorkSpace/Go2cpp` @ `401b357`。
> 环境：`go version go1.27.1 linux/amd64`（任务书写 Go 1.23，实测 GOROOT 为 **1.27.1**）、`g++ 13.3.0`。
> 方法：GOROOT 真实源码 + 本机真实项目；构建命令全部实跑；行号对应当前 GOROOT/仓库版本。

## 1. CLI 项目：`cmd/go`（Go 官方工具链，GOROOT）

- **位置/规模**：`/usr/local/go/src/cmd/go`；`main.go` 411 行；`go list` → `files=3 imports=37`；`internal/` 下 **45** 个目录（`go list ./...` 共 **52** 个包）。
- **目录结构**：`main.go`（入口 + 命令注册）+ `internal/{base,load,modload,work,test,vet,...}`；命令实现按子命令分包，`internal/base` 提供 `Command` 元数据。
- **入口**：`main.go:98 func main()`；`main.go:50 func init()` 在 `main.go:51` 把 40+ 个 `*base.Command` 填入 `base.Go.Commands`。`Command` 定义见 `GOROOT/src/cmd/go/internal/base/base.go:28`，命令表 `base.go:53`，可运行判定 `base.go:120`。
- **包划分**：`cmd/go` 是 `package main`，其余为 `internal/*`（Go 的 internal 可见性：仅 `cmd/go` 子树可 import）。依赖方向：`main → internal/{work,modload,...} → internal/base/cfg/...`。
- **依赖管理**：`/usr/local/go/src/cmd/go.mod`（`module cmd`，`go 1.27`）+ 9 个直接依赖（`golang.org/x/{mod,sync,sys,telemetry,term,tools,arch,build}` 等）；`cmd/vendor` 提供构建时 vendor。
- **构建**：`cd /usr/local/go/src && go build -o /tmp/go-research/bin/go cmd/go` → **成功**，产物 23 MB；`/tmp/go-research/bin/go version` → `go1.27.1`。
- **工程特征（转译相关）**：① 52 个包、334 个传递依赖（`go list -deps cmd/go | wc -l`）；② **81** 个文件含 `//go:build`，另有 `*_windows.go` 等平台文件；③ 命令表靠包级 `init()` 注册，存在跨包初始化顺序；④ import cycle 由加载器拒绝（`GOROOT/src/cmd/go/internal/load/pkg.go:1461`，`"import cycle not allowed"`）。

## 2. HTTP 服务：`go_dash/concurrence/live/server`（本机真实项目）

- **位置/形态**：`/UserData/Go/go_dash/concurrence/live/server/main.go`，**179 行单文件服务**；模块 `dqq/go/advanced`（`go.mod`: `go 1.25.1`），但该包 **只用标准库**（`crypto/sha256`、`encoding/json`、`net/http`、`os`、`strconv`…）。
- **父项目结构**：`go_dash` 是教学型多主题仓库——**16 个顶层目录、28 个 `main.go`**，按 `algorithm/`、`concurrence/`、`micro_service/`、`distributed_transaction/` 等主题组织，没有统一 `cmd/`；每个子目录可独立 `go run`。这是转译器要支持的「非标准项目形态」。
- **目录/包划分**：单 `package main`，无 `cmd/`、`internal/`、`pkg/`；handler、路由、哈希工具同文件。
- **入口/路由**：`main.go:142 func main()`；`main.go:144-146` 用 Go 1.22+ 的 `mux.HandleFunc("GET /file_size/{file_name}", ...)` 注册 3 条路由；handler 在 `main.go:16`（文件大小）、`main.go:42`（下载）、`main.go:83`（分段下载）；`main.go:153 Hash4File` 是包内工具。
- **依赖管理**：包级零三方依赖；所在 module 的 `go.mod` 有 100+ 条 `require`（含 indirect），但本包不 import，故可独立编译。
- **构建**：把 `main.go` 抽到 `/tmp/go-research/httpsvc`（独立 `go.mod`）后 `go build` + `go vet` **均通过**；原 module 整包构建因本机模块缓存不全未验证（见 §4 注）。
- **工程特征（转译相关）**：入口 + 路由表 + handler 签名（`func(w http.ResponseWriter, r *http.Request)`）是最小 HTTP 转译单元；`defer file.Close()`、`io.EOF`、`r.PathValue`、`http.Error` 是 P5 标准库映射的直接输入。

## 3. 库项目：`encoding/json`（GOROOT 标准库）

- **位置/规模**：`/usr/local/go/src/encoding/json`；**同一 import path 有两套构建变体**：
  - 默认（Go 1.27 的 `jsonv2` 实验开启）：`go list` → `files=7`，`v2_*.go` 共 1777 行；API `v2_encode.go:185 Marshal`、`v2_decode.go:110 Unmarshal`、`v2_stream.go:38 NewDecoder`、`v2_stream.go:124 NewEncoder`；
  - 经典：`GOEXPERIMENT=nojsonv2` 时 `files=8`，`encode.go` 1344、`decode.go` 1302、`stream.go` 526、`tags.go` 40（8 文件合计 4278 行）；API `encode.go:204 Marshal`、`decode.go:103 Unmarshal`、`stream.go:33 NewDecoder`、`stream.go:206 NewEncoder`。
- **目录/包划分**：扁平 `package json`，无 `internal/`；实现与 `*_test.go` 同目录；经典实现按编解码/流式/标签/扫描器切文件，v2 另有 `v2_inject.go`、`v2_options.go` 等；v2 文件头是 `v2_encode.go:5` 的 `//go:build goexperiment.jsonv2`。
- **依赖管理**：仅标准库（15 个 import），`go list -deps encoding/json | wc -l` = **74**；构建标签不仅存在于项目，**标准库自身就用它切换 API**（`tags.go:5` 的 `//go:build !goexperiment.jsonv2`，v2 文件反之）。
- **构建**：默认 `cd /usr/local/go/src && go build encoding/json && go vet encoding/json` ✅；`GOEXPERIMENT=nojsonv2 go build encoding/json` ✅（两套均实测）。
- **工程特征（转译相关）**：① 经典版 struct tag 解析在 `tags.go:14 parseTag`；② 字段模型由 **反射** 构建：经典 `encode.go:1092 typeFields`、`encode.go:1328 fieldCache`、`encode.go:1331 cachedTypeFields`，v2 也持有 `reflect.Type/Value`（`v2_encode.go:211/221`）；③ 因此 `encoding/json` 是「反射 + 代码生成」而非纯语法转译的典型难点；④ **同一 import path 因构建标签产生不同文件集/API**，是转译器必须处理的 P2 级问题。

## 4. 横向对比

| 维度 | cmd/go（CLI） | live/server（HTTP 服务） | encoding/json（库） |
|---|---|---|---|
| 入口 | `main.go:98` | `main.go:142` | 无（库） |
| 包数/规模 | 52 包、334 依赖 | 1 包、179 行 | 1 包、默认 7 个 v2 文件（1777 行） |
| 目录约定 | `cmd/` + `internal/` | 单文件 | 扁平 package |
| 依赖 | `cmd/go.mod` + vendor | 标准库 | 标准库 |
| 构建 | `go build cmd/go` ✅ | 独立 module `go build/vet` ✅ | `go build/vet` ✅ |
| 关键难点 | 命令注册/init/build tags | handler/HTTP 库 | reflect/struct tag |

> 注：本机 `GOMODCACHE` 只缓存了少数三方模块（`fatih/color`、`stretchr/testify` 等），`go_dash`/`go_frame` 的 gin、viper、etcd、gorm 等未缓存，**整模块构建不做假验证**；服务包本身已用独立 module 证明可编译。

## 5. 结论：转译器必须处理的「项目级」要素

1. **包图（package graph）**：Go 编译单元是包而非文件；import path = module path + 目录。转译器先 `go list -json -deps` 得到包图与文件集，再按拓扑序生成 C++（一个 Go 包 → 一个 C++ namespace/静态库 target）。
2. **循环依赖**：Go 语言禁止 import cycle（加载器 `GOROOT/src/cmd/go/internal/load/pkg.go:1461`）；转译器应在生成前用 `go list`/`go/types` 检测并报错，**不要指望 C++ 前置声明兜底**（跨包类型/方法集会被破坏）。
3. **init 顺序**：Go 规范 `doc/go_spec.html:8229`「Package initialization」规定：包级变量按声明顺序 + 依赖关系初始化，多文件按编译器收到的文件顺序（建议字典序）；`init()` 在变量之后、按包依赖拓扑执行。C++ 跨 TU 静态初始化顺序未定义 → 转译器应生成显式 `Init()` 注册表，按包拓扑调用。
4. **构建标签**：`//go:build` 决定「哪些文件属于本包」；解析入口 `go/build/build.go:1496`、常量 `build.go:1534`。`cmd/go` 有 81 个带标签文件；`encoding/json` 更直接：默认选 7 个 `v2_*.go`，`GOEXPERIMENT=nojsonv2` 选 8 个经典文件，**API 行号都不同**。转译前必须固定 `GOOS/GOARCH/GOEXPERIMENT` 并做文件筛选，否则包 API 都可能不同。
5. **目录约定**：`cmd/<tool>/main.go`（可执行）、`internal/`（私有，不可跨模块）、`pkg/`（公开库）、`api/`（IDL/生成代码）。转译器应按约定推断「可执行入口 vs 库」，并保留 `internal` 可见性检查。
6. **依赖管理**：`go.mod`/`go.sum` 的 module path 是 import 解析根；`replace`/`vendor` 影响实际源码位置。转译器需维护「Go import → C++ target/头文件」映射表，三方包按 P5 逐个适配。
7. **测试/生成文件**：`*_test.go` 不参与 `go build`；`*.pb.go`、`wire_gen.go` 等生成文件应识别并跳过或按其生成器规则处理。

## 6. 对 P1–P5 的输入

- **P1/P2**：以包为单元，先支持「单包 → 单 C++ target」，包图用 `go list -deps` 驱动；init 生成显式调用。
- **P3**：并发原语集中在 runtime 层，项目结构不增加额外复杂度。
- **P5**：标准库按「包 → C++ 模块」映射；`encoding/json` 这类反射型库优先用代码生成/受限子集，不硬啃通用反射。
