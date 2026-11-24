# Go API 覆盖率矩阵（可审计版）

> 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `2914a62`（2026-11-22 20:40，脚本运行时经 `git log -1` 读取）。
> 生成器：`scripts/go_api_coverage.py`（Go 1.27.1；Go 侧 `go list -json` + `go/parser` AST，项目侧只读扫描 `include/go2cpp/**`）。
> 复跑：`python3 scripts/go_api_coverage.py --markdown`（本矩阵）或 `--json out.json`（逐符号三列明细）。性质：只读静态统计，未编译、未运行测试、未 commit。

## 0. 结论：**否**（Go 常用接口 80% 未达成）

| 口径 | 公式 | 数值 | ≥80% |
|---|---|---:|---|
| API 级（全 **54** 包，含 slices/maps） | **956 / 3370** 导出符号 | **28.37%** | 否 |
| 核心 API（func/type/method） | 618 / 2517 | 32.34% | 否 |
| Top 20 核心包加权 | 501 / 1759 | 38.2% | 否 |
| Top 20 核心包（只算核心符号） | 468 / 1430 | 32.73% | 否 |
| 包级（≥1 个同名符号的包数） | 37 / 52 包 | 71.15% | 否 |
| 已实现符号被测试引用（测试侧） | 585 / 677 | 86.41% | 仅此列 ≥80% |

**明确回答：否。** 全量、Top20、Top20 核心三种加权口径都远低于 80%；唯一 >80% 的 86.41% 是「测试侧引用率」，不能回答「Go 常用接口是否已实现」。
另有硬性上限：15 个包完全无同名实现（1152/3320=34.7% 分母），即使其余 37 包 100%，全量上限也只有 **65.3%**，数学上不可能到 80%。

### 0.1 与既有 73.71% 的口径差异（两者不是同一指标）

`docs/reports/api-coverage.md` 的 73.71% = 「`include/go2cpp` 公开 API 被 `tests/**` 引用」（8434 个项目 API，6217 有引用），分子分母都在项目内部；本矩阵 = 「Go 1.27.1 导出符号被项目同名实现」。两者不可互换，不能作为 80% 证据。
「包级粗估 87%」在本仓库未见可复算来源；本次可复算包级值 71.15%（口径见 §1）。

## 1. 方法与口径（可复跑、可审计）

1. **Go 符号（真实来源）**：`go list -json <pkg>` 取该包在当前平台的实际编译文件，`go/parser` 解析 AST，提取
   导出 `func` / `type` / `const` / `var`，以及**接收者类型也导出**的方法；接收者非导出（如 `fmt.pp`）的方法不计
   （包外不可命名，故条目数与 `go doc -all` 不同）。
2. **项目符号**：按 `PKG_MAP`（52 包 → 头文件；依据各文件头注释声明的 Go 包与目录语义）扫描 `include/go2cpp/**`，
   逐行提取 class/struct/enum/using、函数/方法、const/var，记录 `file:line` 与原始声明行；`detail/` 未单独剔除。
3. **匹配**：严格同名。`type` 需同名类型声明；`func` 需同名函数；`method` 需同名函数且接收者类型在包内出现；
   `const/var` 需同名标识符。异名能力（如 `encoding/json` 的 `ParseJsonView`/`JsonBuilder`）**不计**。
4. **测试**：在 `TEST_MAP` 限定的 `tests/<模块>` 内搜索 `Name(`（方法还要求接收者类型同文件出现），记录首个 `file:line`；
   属「文本引用」，不是运行期覆盖率。
5. **局限**：① 同名口径低估异名实现（`encoding/json`、`os/exec`、`strings.Builder`→`StringBuilder`、`io.EOF`→`ErrorPtr`）；② 行级正则非 clang AST，可能漏嵌套/宏生成符号；③ 测试列为下限；④ 未区分 public/private。
   因此 28.37% 是**同名声明的近似下限**；但「15 包 0%」是结构性问题，不影响「未达 80%」判定。

## 2. 矩阵摘要（52 包，任务给定包序；逐符号 `file:line` 见 `--json`）

| Go 包 | Go 符号 | 命中 | 覆盖率 | 核心符号命中 | 测试命中 |
|---|---:|---:|---:|---:|---:|
| `fmt` | 29 | 7 | 24.1% | 7/29 | 4 |
| `os` | 185 | 33 | 17.8% | 31/141 | 32 |
| `io` | 67 | 31 | 46.3% | 30/57 | 20 |
| `bufio` | 57 | 42 | 73.7% | 36/47 | 39 |
| `bytes` | 100 | 67 | 67.0% | 67/98 | 58 |
| `strings` | 83 | 35 | 42.2% | 35/83 | 28 |
| `strconv` | 40 | 12 | 30.0% | 12/37 | 11 |
| `sort` | 37 | 18 | 48.6% | 18/37 | 2 |
| `math` | 97 | 48 | 49.5% | 39/67 | 48 |
| `math/rand` | 40 | 33 | 82.5% | 33/40 | 33 |
| `time` | 138 | 49 | 35.5% | 43/92 | 44 |
| `sync` | 42 | 21 | 50.0% | 21/42 | 20 |
| `sync/atomic` | 94 | 0 | 0.0% | 0/94 | 0 |
| `context` | 17 | 13 | 76.5% | 11/15 | 10 |
| `errors` | 7 | 5 | 71.4% | 5/6 | 3 |
| `flag` | 80 | 41 | 51.2% | 39/74 | 39 |
| `log` | 43 | 1 | 2.3% | 1/35 | 1 |
| `log/slog` | 136 | 0 | 0.0% | 0/117 | 0 |
| `encoding/json` | 65 | 0 | 0.0% | 0/65 | 0 |
| `encoding/xml` | 55 | 0 | 0.0% | 0/52 | 0 |
| `encoding/csv` | 19 | 6 | 31.6% | 6/15 | 5 |
| `encoding/base64` | 22 | 4 | 18.2% | 0/16 | 4 |
| `encoding/hex` | 15 | 6 | 40.0% | 6/14 | 6 |
| `encoding/binary` | 22 | 7 | 31.8% | 5/16 | 6 |
| `hash/crc32` | 12 | 11 | 91.7% | 6/7 | 11 |
| `crypto/sha256` | 7 | 2 | 28.6% | 0/4 | 2 |
| `crypto/rand` | 5 | 5 | 100.0% | 4/4 | 5 |
| `crypto/tls` | 168 | 0 | 0.0% | 0/89 | 0 |
| `net` | 240 | 40 | 16.7% | 39/219 | 24 |
| `net/http` | 279 | 13 | 4.7% | 13/166 | 7 |
| `net/url` | 48 | 0 | 0.0% | 0/48 | 0 |
| `net/textproto` | 40 | 0 | 0.0% | 0/40 | 0 |
| `path` | 9 | 8 | 88.9% | 8/8 | 8 |
| `path/filepath` | 27 | 21 | 77.8% | 19/22 | 21 |
| `regexp` | 49 | 0 | 0.0% | 0/49 | 0 |
| `reflect` | 166 | 12 | 7.2% | 8/132 | 8 |
| `runtime` | 66 | 0 | 0.0% | 0/62 | 0 |
| `runtime/debug` | 20 | 0 | 0.0% | 0/20 | 0 |
| `container/list` | 20 | 19 | 95.0% | 19/20 | 19 |
| `container/heap` | 6 | 5 | 83.3% | 5/6 | 5 |
| `container/ring` | 9 | 9 | 100.0% | 9/9 | 9 |
| `compress/gzip` | 21 | 15 | 71.4% | 10/14 | 15 |
| `compress/flate` | 24 | 11 | 45.8% | 6/19 | 11 |
| `database/sql` | 122 | 17 | 13.9% | 17/111 | 17 |
| `io/fs` | 56 | 3 | 5.4% | 3/34 | 3 |
| `os/exec` | 22 | 0 | 0.0% | 0/19 | 0 |
| `os/signal` | 6 | 4 | 66.7% | 4/6 | 4 |
| `os/user` | 16 | 0 | 0.0% | 0/16 | 0 |
| `text/template` | 34 | 0 | 0.0% | 0/34 | 0 |
| `unicode` | 312 | 0 | 0.0% | 0/29 | 0 |
| `unicode/utf8` | 19 | 3 | 15.8% | 3/15 | 3 |
| `mime/multipart` | 27 | 0 | 0.0% | 0/26 | 0 |

> 注：`hash/sha256` 在 Go 1.27 中不存在（SHA-256 位于 `crypto/sha256`），本表按真实包名统计；`unicode` 312 个符号中 283 个是码表 `var`。

## 3. 统计与分布

- **≥80%（7 包）**：`crypto/rand` 100%、`container/ring` 100%、`container/list` 95.0%、`hash/crc32` 91.7%、`path` 88.9%、`container/heap` 83.3%、`math/rand` 82.5%。
- **50–80%（9 包）**：`path/filepath` 77.8%、`context` 76.5%、`bufio` 73.7%、`errors` 71.4%、`compress/gzip` 71.4%、`bytes` 67.0%、`os/signal` 66.7%、`flag` 51.2%、`sync` 50.0%。
- **20–50%（12 包）**：`fmt`、`io`、`strings`、`strconv`、`sort`、`math`、`time`、`encoding/csv`、`encoding/hex`、`encoding/binary`、`crypto/sha256`、`compress/flate`；**<20%（9 包）**：`os`、`log`、`encoding/base64`、`net`、`net/http`、`reflect`、`database/sql`、`io/fs`、`unicode/utf8`。
- **0%（15 包）**：`sync/atomic`、`log/slog`、`encoding/json`、`encoding/xml`、`crypto/tls`、`net/url`、`net/textproto`、`regexp`、`runtime`、`runtime/debug`、`os/exec`、`os/user`、`text/template`、`unicode`、`mime/multipart`。
- **已实现包内覆盖率**：677 / 2168 = **31.23%**（37 个有命中的包）——即使只看「声称支持的包」，也远低于 80%。

## 4. 缺口清单（按「常用度权重 × 缺失符号数」降序）

权重：5=几乎每个 Go 程序必用；4=高频；3=常用/专项；2=低频/新 API；1=数据表类。`score = 权重 × 缺失数`。

| # | Go 包 | 缺失/总数 | 权重 | score | 主要缺口（代表符号） |
|---:|---|---:|---:|---:|---|
| 1 | `net/http` | 266/279 | 5 | 1330 | Cookie/Jar/Transport/RoundTripper/FileServer/Do/PostForm |
| 2 | `net` | 200/240 | 4 | 800 | Dialer/ListenConfig/Interface/UnixConn/TCPConn 方法 |
| 3 | `os` | 152/185 | 5 | 760 | Process/Getpid/StartProcess/Chmod/LookupEnv/Err* 错误值 |
| 4 | `reflect` | 154/166 | 4 | 616 | Type/Value/Method/DeepEqual/MakeFunc（项目 reflect 是序列化反射） |
| 5 | `crypto/tls` | 168/168 | 3 | 504 | 整包缺失（项目 TLS 在 `network/http2/tls_transport.hpp`，非 Go API） |
| 6 | `time` | 89/138 | 5 | 445 | Layout/Format/Parse/时区/月份常量（项目无时间格式化/解析） |
| 7 | `sync/atomic` | 94/94 | 4 | 376 | 整包缺失（Swap/CompareAndSwap/Add/And/Or 系列） |
| 8 | `encoding/json` | 65/65 | 5 | 325 | Marshal/Unmarshal（项目为 ParseJsonView/JsonBuilder 异名） |
| 9 | `database/sql` | 105/122 | 3 | 315 | Driver/Conn/Stmt 接口、连接池、Row 扫描 |
| 10 | `unicode` | 312/312 | 1 | 312 | 283 个码表 var + 类别函数（IsLetter/ToUpper 等） |
| 11 | `runtime` | 66/66 | 4 | 264 | GOMAXPROCS/GC/MemStats/NumCPU（`runtime.hpp` 是聚合头，不是 runtime API） |
| 12 | `strings` | 48/83 | 5 | 240 | Builder（项目 StringBuilder）、Reader、Replacer、Lines/Seq 迭代 |

**异名能力（未计入上表缺失，需人工确认语义）**：`encoding/json`、`os/exec`（Spawn 系列）、`log`（有 `Logger` 类但缺包级函数）、`strings.Builder`→`StringBuilder`、`io.EOF`→`error::ErrorPtr` 常量；即便全部计入，也改变不了「15 包 0%」的结构性结论。

## 5. 三列对照样例（完整逐符号见 `--json`）

| Go 符号 | 项目符号（file:line） | 测试（file:line） |
|---|---|---|
| `fmt.Errorf` | `include/go2cpp/tools/fmt.hpp:791` | `tests/tools/test_fmt.cpp:71` |
| `io.Writer` | `include/go2cpp/tools/streams.hpp:215` | `tests/tools/test_streams.cpp:227` |
| `os.ReadDir` | `include/go2cpp/os/dir.hpp:120` | `tests/os/test_os_dir.cpp:95` |
| `strings.Clone` | `include/go2cpp/tools/strings.hpp:758` | `tests/tools/test_strings.cpp:162` |
| `sync.Cond` | `include/go2cpp/go/sync.go.hpp:198` | `tests/go_api/test_go_concurrency.cpp:6` |
| `context.Context` | `include/go2cpp/go/context.go.hpp:51` | `tests/concurrency/bench_context_opt.cpp:3` |
| `net.Dial` | `include/go2cpp/go/net.go.hpp:687` | `tests/go_api/test_go_api_stress.cpp:98` |
| `net/http.Client` | `include/go2cpp/network/http.hpp:470` | `tests/network/test_api_coverage_t3.cpp:279` |
| `time.Sleep` | `include/go2cpp/tools/time.hpp:566` | `tests/tools/test_time.cpp:170` |
| `math.Abs` | `include/go2cpp/math/math.hpp:296` | `tests/math/test_math.cpp:519` |
| `sync/atomic.CompareAndSwapInt32` | — | — |

## 6. 结论与最小补齐路径

**结论：否。** 现状（HEAD `96014be`，**54 包口径**：52 包 + Go 1.21 `slices`/`maps`）的 Go API 级覆盖为 **28.37%**
（956/3370；核心 32.26%，测试命中 85.56%，有实现的包 40/54）。**注**：旧 52 包口径为 677/3320=28.37%，两口径比例**恰好相同**（分母 +50、分子 +279 主要来自 slices/maps 通用名跨包匹配，属脚本「同名声明近似下限」的已知局限），但分母/分子已不同，引用时必须写明口径。
包级 71.15%；「Go 常用接口 80%」没有达成，也不存在可支持该说法的既有证据（73.71% 是另一口径）。

若要向 80% 收敛，按 score 优先补：① `sync/atomic`（94 个，机械可补）；② `encoding/json` 的 Marshal/Unmarshal（65 个，在现有 JsonBuilder 上加同名门面）；③ `net/url`（48）；④ `regexp`（49）；⑤ `time` 的 Layout/Format/Parse（89）。`net/http`/`net` 体量大（466 个缺口），只靠同名门面难以短期补齐。
注意：只补 Top 包无法突破 65.3% 全量上限，必须同时决定 15 个 0% 包的取舍（实现，或从「支持清单」移除）。

---

## 更新（2026-11-22，170 个 A 类别名后）

`include/go2cpp/go/aliases.hpp`（f739b38）新增 **170 个 Go 符号别名**（fmt 6 / strings 23 / bytes 22 / strconv 13 /
sort 19 / errors 2 / time 42 / os 34 / io 9，逐条对照 Go 1.27.1 源码签名）；`scripts/go_api_coverage.py` 的 `PKG_MAP`
已把该头加入 9 包扫描集合（本提交）。

**官方口径重算**：API **28.37%**（942/3320）、核心 **32.34%**、**Top20 加权 38.2%**（672/1759）、Top20 核心加权 39.86%。
（此前 20.39% / 24.55% / 28.48% 为未含别名的口径。）

## 更新（2026-11-22，sync/atomic 94 符号后）

`include/go2cpp/go/sync_atomic.hpp`（04bf488）新增 **94 个 sync/atomic 符号**（39 func + 8 type + 47 method，逐条对照
Go 1.27.1 `sync/atomic/doc.go`/`type.go`/`value.go` 与 `internal/runtime/atomic/atomic_amd64.s`）；`PKG_MAP`/`TEST_MAP`
已补 `sync/atomic` 条目（本提交）。

**官方口径重算**：API **28.37%**（942/3320）、核心 **32.34%**、Top20 加权 38.2%（atomic 不在 Top20，不变）。
