# Go API A 类别名第一批（T3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E 旧副本），分支 `feat/isolated`，验证 HEAD `f095185`（`git log -1`，≥cd22027）。产物：`include/go2cpp/go/aliases.hpp`、`tests/go_api/test_go_aliases.cpp`、`cmake/Go2CppGoApi.cmake`（注册 `go_api_aliases`）。

## 1. 结论

1. 覆盖 **170 个 A 类 Go 符号**（>150 目标），全部 inline 别名/薄封装，**未改任何既有符号**；每条声明注释「Go 符号 → 项目文件:行」。
2. 测试 `checks=185 failures=0`；`.build-alias`（Release、`-Werror`）构建通过，`ctest -R go_api_aliases` 1/1。
3. 变异：`strings::ContainsFunc` 恒返回 false → 2 failures 红；还原 → 185/0 绿。
4. 覆盖率：官方脚本（未改）仍 **677/3320=20.39%**（`go/aliases.hpp` 不在其 `PKG_MAP`）；把该头追加进 9 个包扫描集合的**临时副本**复算 → **848/3320=25.54%**（+171 计数，真实 170，多 1 为 `bytes.NewReader` 被 strings 跨包同名计数）。核心 618→722（24.55%→28.61%），Top20 加权 501→672（28.48%→38.2%），包级 37/52 不变。

## 2. 清单（Go 符号 → 项目实现，括号 = 命中数）

| 包 | 数 | 别名 → 项目符号 |
|---|---:|---|
| fmt | 6 | Fprint/Fprintf/Fprintln/Append/Appendf/Appendln → `Sprint*`+`streams::Writer`（tools/fmt.hpp:736-754） |
| strings | 23 | Builder（+9 方法）→`StringBuilder`；ContainsFunc/FieldsFunc/Map/Title/ToTitle/ToValidUTF8/Trim{Func,LeftFunc,RightFunc}/Index{Func}/LastIndex{Func,Any}/CutLast → DecodeRune+Fields/Trim 组合（tools/strings.hpp） |
| bytes | 22 | NewBuffer/NewBufferString/NewReader →`bytes::Buffer/Reader`；Clone/Cut/CutPrefix/CutSuffix/CutLast/Runes/ContainsFunc/FieldsFunc/Map/Title/ToTitle/ToValidUTF8/Trim*Func/Index*Func；MinRead/ErrTooLarge（tools/bytes.hpp） |
| strconv | 13 | IntSize/ErrRange/ErrSyntax/Append{Bool,Uint,Float,Quote,QuoteRune,QuoteRuneToASCII}/QuoteToASCII/QuoteRune/QuoteRuneToASCII/CanBackquote → Format*/Quote/detail::QuoteRune（tools/strconv.hpp、fmt.hpp:206） |
| sort | 19 | Interface/IntSlice/Float64Slice/StringSlice + Len/Less/Swap/Sort/Search → `std::sort`/`lower_bound` 薄封装（tools/sort.hpp） |
| errors | 2 | AsType → `go2cpp::As<T>`（errors/wrap.go:167 签名）；ErrUnsupported → `New("unsupported operation")`（errors.go:90） |
| time | 42 | Month/Weekday（String 方法）+12 月+7 星期+19 Layout 常量 → tools/time.hpp 时间层 |
| os | 34 | FileMode+15 Mode* 位、DevNull/PathSeparator/PathListSeparator、Getpid/Getppid/Getuid/Geteuid/Getgid/Getegid/Getpagesize/Clearenv/Hostname/Getwd/TempDir/IsPathSeparator/LookupEnv/ExpandEnv/Expand |
| io | 9 | SeekStart/Current/End、Err{ShortWrite,ShortBuffer,UnexpectedEOF,NoProgress}、NewSectionReader、NopCloser → streams.hpp |

## 3. 语义差异（按 Go 1.27.1 源码核对，**已在 aliases.hpp 注释标注**）

- `strings.Builder`：项目 Write* 返回 void（Go `(int,error)`）、Len/Cap 为 size_t；追加与「String 后禁写」一致。
- `bytes.NewBuffer` 拷贝入参（Go 接管切片不拷贝）；`NewBufferString` 返回值类型（Go `*Buffer`）。
- `strings.Reader` 缺 UnreadByte/ReadRune/UnreadRune/WriteTo/Reset 5 方法 → **不提供别名**；`bytes.Buffer.Bytes/AvailableBuffer/Peek` 因 final 类+类型名冲突无法补。
- `ToTitle/Title`（strings+bytes）为 ASCII 子集（Go 用 `unicode.ToTitle` 与 Unicode 词边界）。
- `sort.IntSlice` 等是持 `values` 的 struct（Go 是 `[]int` 命名类型，可索引/len）。
- `time.Month/Weekday` 是聚合 struct（Go `type Month int`），`String()` 为成员函数。
- `os.Getwd/Hostname` 返回 `pair<..., ErrorPtr>`（Go error）；`Getuid/Geteuid/Getgid/Getegid/Getpagesize/Clearenv/Hostname` 仅 POSIX 声明。
- `io.Err*` 哨兵文本带 `io: ` 前缀（Go 是 `short write` 等）；`fmt.Fprintf` 的 n 为 size_t；`strconv.Append*` 值传递 std::string（Go 是 []byte 追加）。

## 4. 未覆盖的 A 类（原因）

1. **宏冲突**：`os.O_*`（8）、`os.SEEK_*`（3）、`io.EOF` —— 与 `<fcntl.h>`/`<cstdio>` 宏同名，`#undef` 会污染下游。
2. **接口组合**：`io.ReadWriter` 等 13 个类型 —— Go 结构化接口，C++ 需重排继承层次（B 类）。
3. **final 类无同名方法**：`bytes.Buffer.Bytes/AvailableBuffer/Peek`、`strings.Reader` 5 方法。
4. **项目无等价实现（B 类）**：`fmt` Scan/Sscan/Fscan 共 12 个；`strconv` Unquote/UnquoteChar/QuotedPrefix/IsPrint/IsGraphic/NumError；`strings` Replacer/NewReplacer/ToUpperSpecial 等 6 个；`bytes.Buffer` 方法族；`context` AfterFunc/WithoutCancel/With*Cause 4 个；`time` Format/Parse/LoadLocation。
5. **签名/语义差异过大不掩盖**：`strings.Builder` 方法签名（已标注，保留别名因 roadmap 将其列为 A 类典型）。

## 5. 验证与权威核对

- 构建：`cmake -S . -B .build-alias -DGO2CPP_WITH_GO_API=ON -DCMAKE_BUILD_TYPE=Release -G Ninja && cmake --build .build-alias --target go_api_aliases -j8` → 0 warning；`ctest --test-dir .build-alias -R go_api_aliases` → 1/1 Passed。
- 核对源码（Go 1.27.1 `/usr/local/go/src/`）：`fmt/print.go`、`strings/{strings,builder,reader}.go`、`bytes/{bytes,buffer,reader}.go`、`strconv/{number,quote}.go`、`sort/{sort,search}.go`、`errors/{errors,wrap}.go`、`time/{time,format}.go`、`os/{types,env,exec,file,getwd,proc,sys,path_unix,path_windows,file_unix}.go`、`io/io.go`、`io/fs/fs.go`。
- 复算仍用只读脚本 `scripts/go_api_coverage.py`（未修改）；25.54% 的取得方式见 §1.4，若需官方口径须改其 `PKG_MAP`（本批无权）。
