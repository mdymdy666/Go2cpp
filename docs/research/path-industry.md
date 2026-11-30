# path 工业源码调研（阶段 1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，写作 HEAD `80cd518`。
> 取证：**读真源码**——Go 1.27.1 本机 `/usr/local/go`；Rust 1.83 `library/std/src/path.rs`；Boost.Filesystem 1.83
> `src/path.cpp` + 本机 `/usr/include/boost/filesystem/path.hpp`。行号对应当次抓取版本。只回答：结构 / 抄什么 / 不抄什么。

## 1. Go `path` + `path/filepath`（本机 go1.27.1）

| 文件:函数 | 机制（读到的源码事实） | URL |
|---|---|---|
| `src/path/path.go:72 Clean` + `:20 lazybuf` + `:33 append` | lazybuf 持有源串视图；首个不同字节出现时才 `make([]byte,len(s))` 并 **只 copy `s[:w]`**（`:41`）；未物化时 `string()` 直接返回 `s[:w]`（`:46-50`）→ 已规范输入零分配 | https://github.com/golang/go/blob/master/src/path/path.go |
| `src/path/path.go:155 Join` | 先累加 `size`，`make([]byte,0,size+n-1)` 后拼非空元素，再 `Clean(string(buf))` → **中间缓冲 + 结果两次分配**；全空返回 `""` | 同上 |
| `src/internal/filepathlite/path.go:65 Clean` | 与 path.Clean 同一 lazybuf 算法，额外处理 volume、`postClean`、`FromSlash`；`ToSlash/FromSlash`（`:169/:177`）在 `Separator=='/'` 时**直接返回原串（零拷贝）** | https://github.com/golang/go/blob/master/src/internal/filepathlite/path.go |
| `src/path/filepath/path_unix.go:32 join` | 跳过前导空元素后 `strings.Join(elem[i:], "/")` + `Clean`；空列表→`""` | https://github.com/golang/go/blob/master/src/path/filepath/path_unix.go |
| `src/path/filepath/path_windows.go:69 join` | `strings.Builder` 增量拼：前元素以分隔符结尾则**剥掉后元素前导分隔符**（防误造 UNC）；`lastChar==':'` 不补分隔符（`C:`+`f`→`C:f`）；`\`+`??` 插 `.\`；保留根/UNC | https://github.com/golang/go/blob/master/src/path/filepath/path_windows.go |
| `src/os/path_windows.go:100 fixLongPath` | **长路径 `\\?\` 前缀属于 os 层**，`filepath` 全部函数不碰它；阈值/UNC/相对路径规则都在 os | https://github.com/golang/go/blob/master/src/os/path_windows.go |

**抄**：① lazybuf 只 copy 前缀、未物化时复用源串（我们的 `LazyBuffer::Append` 目前 `assign(源整串)`，见 `src/path/path.cpp:83`，是明确可修差距）；② Join 先按总长一次预留、跳过前导空元素；③ Unix `ToSlash/FromSlash` 零拷贝；④ Windows Join 的「分隔符/冒号/UNC」规则表。
**不抄**：① `filepath` 里做长路径前缀——上游归 `os.fixLongPath`，本项目 `os` 由另一 agent 负责，path 不越界；② Go 每层 `string` 复制（我们用 `string_view` + 栈缓冲）；③ 平台分支散落 `#ifdef`（我们保留 `filepath.cpp` 集中分支，但不再扩散）。

## 2. Rust `std::path`（1.83）

| 文件:函数 | 机制 | URL |
|---|---|---|
| `library/std/src/path.rs:2665 Path::join` → `:2669 _join` → `:1296 PathBuf::push` → `:1300 _push` | `join` = `to_path_buf` + `push`；`push` 的规则：右侧**绝对路径直接 truncate(0) 替换**（`:1316-1317`）；左侧 verbatim 前缀时逐 component 归一（`..` 弹栈，`:1320-1336`）；仅在末字节非分隔符且非 `C:` 时补分隔符（`:1301-1313`） | https://github.com/rust-lang/rust/blob/1.83.0/library/std/src/path.rs |
| `:746 Components::parse_next_component` + `:732 parse_single_component` | **惰性组件解析器**：返回借用切片 + 消耗字节数；`.`/空组件归一，`..` 保留；`trim_left/right` 用同一解析器跳重复分隔符 → 解析零分配、可复用 | 同上 |
| `:2809 Path::components` | 返回 `Components<'_>` 迭代器，后续 `normalize`/`join` 都消费它，不在每次调用重扫模式 | 同上 |

**抄**：① 「解析一次、借用视图复用」——对应本模块 **Match 模式预编译**（`ScanChunk` 结果缓存，常见 `*.ext` 直接降为后缀比较）；② push 的绝对路径替换语义**写进文档**（我们不采用，但必须显式声明与 Go 一致而非与 Rust 一致）；③ component 迭代器零分配。
**不抄**：① `OsStr`/WTF-8 平台编码（我们按字节、不校验 UTF-8）；② `join` 替换语义（会破坏 Go `Join("a","/b")=="a/b"` 兼容）；③ verbatim 前缀归一（Windows 长路径归 os 层）。

## 3. Boost.Filesystem 1.83

| 文件:函数 | 机制 | URL |
|---|---|---|
| `src/path.cpp:169 lexically_normal_v3` / `:267 lexically_normal_v4` | 原地写 `normal.m_pathname`：先写 root-name/root-dir，再逐元素 append；`..` 时 `find_filename_size` 定位后 **`erase(pos,end)` 从尾部删除**（`:221-233`）；尾随 `.` 保留为 `a/.`（`:256-261`）——**与 Go `Clean` 删除尾随 `.` 不同** | https://github.com/boostorg/filesystem/blob/boost-1.83.0/src/path.cpp |
| `src/path.cpp:370 append_v3` / `:389 append_v4` | 追加前检测 `begin` 是否落在 `p.m_pathname` 自身缓冲（`:374`）——重叠时先拷 `rhs` 再递归，防自追加失效；v4 额外按 root-name 决定是否替换 | 同上 |
| `include/boost/filesystem/path.hpp:1628 operator/=` / `:1751 lexically_normal` / `:1103` | 运算符内联转发 `append`；`lexically_normal()` 转发到 `path_algorithms::lexically_normal` 的版本化符号（v3/v4 行为分叉） | 同上 |

**抄**：① 追加的 self-overlap 防护（我们的 `Join` 用 `string_view` 指向临时缓冲时必须保证不重叠；预编译 pattern 也存视图）；② 原地写 + 尾部 `erase` 的 O(1) 回退思路（我们已用 `Rewind` 写指针，等价且更省）；③ 版本化语义注释（v3/v4 差异写清，避免静默行为变更）。
**不抄**：① root-name/UNC 进通用词法层（本项目平台差异集中在 `filepath.cpp`）；② 尾随 `.` 保留（Go 语义删 `.`，本项目以 Go 为准）；③ `path` 对象迭代器/`path_algorithms` 符号分叉（我们返回 `std::string`，不为 ABI 增复杂度）。

## 4. 对本模块的直接结论（进入阶段 2/4）

1. `Clean` 的 lazybuf 物化只应 copy `s[:w]`，并加 **512B 栈缓冲**：输出 ≤512 时中间层零堆分配；`Join` 的拼接缓冲同样走栈，消除「拼接串 + Clean 物化 + 结果串」3 次分配（目标 1 次，SSO 结果 0 次）。
2. `Match` 增加**预编译 Pattern**：一次 `ScanChunk` 解析 + 纯字面量/`*.ext` 快路径；`Match()` 原 API 语义不变。
3. **不做 Windows 长路径前缀**：上游归 `os.fixLongPath`，本项目 `src/os/**` 只读且由他人负责；在 `path-gap.md` 记为跨模块项（理由 + 归属），不在 path 层造假抽象。
