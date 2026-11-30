# bufio 工业实现调研（①，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，HEAD `da6be70`。
> 只读调研，未改代码。对象：Go `bufio`、Rust `BufReader`、folly `IOBuf`；对照本模块
> `include/go2cpp/bufio/{reader,writer,scanner}.hpp` + `src/bufio/bufio.cpp`（2628 行）。

## 1. Go bufio（语义基准）

| 文件:函数 | 要点 | URL |
|---|---|---|
| `src/bufio/bufio.go:NewReaderSize/fill` | 缓冲固定容量；`fill` 先把未消费前缀 `copy` 到头部再读；读满即压缩，游标归零 | https://github.com/golang/go/blob/master/src/bufio/bufio.go |
| `src/bufio/bufio.go:Read` | 快路径：缓冲空且 `len(p) >= len(buf)` 直接读进调用方缓冲，省一次拷贝 | 同上 |
| `src/bufio/bufio.go:ReadSlice/ReadLine/collectFragments` | `ReadSlice` 返回内部切片（零拷贝，遇 ErrBufferFull 消费）；`ReadLine` 用 isPrefix 逐段拼接、超长行丢弃到行尾 | 同上 |
| `src/bufio/bufio.go:Peek/Discard` | `Peek(n)` 先 `fill` 再判断，n 超过容量时**已预读**；`Discard` 只推游标 | 同上 |
| `src/bufio/scan.go:Scanner.Scan/ScanLines/advance` | 增量切分：`SplitFunc` 拿 ByteSpan + atEOF，返回 advance/token；缓冲按需翻倍到 `MaxScanTokenSize` | https://github.com/golang/go/blob/master/src/bufio/scan.go |

**抄**：① `fill` 的「压缩前缀 + 一次底层读」；② `Read` 大块直读快路径（本模块 `reader.hpp:243-256` 已同款）；
③ `ReadSlice` 返回内部视图的零拷贝语义（本模块 `Peek`/`ReadSlice` 已返回 `ByteSpan`）；④ `ReadLine` 超长行「丢弃到行尾再报错」的流恢复（本模块 `DiscardLineRemainder` 已实现）。
**不抄**：① `Peek` 预读（本模块 `n > Size()` 直接 `ErrBufferFull`，避免把源数据吞进缓冲后调用方却拿不到，已文档化 `reader.hpp:36-41`）；
② `ReadLine` 的 `(line, isPrefix, err)` 三返回值（C++ 用 `Result<std::string>` + 有界 `ErrTooLong`，避免调用方漏判前缀）；
③ `Scanner` 的全局 `MaxScanTokenSize=64KiB` 常量（本模块 `limits.hpp:56` 可配，且测试可注入更小上限）。
**差距**：Go 无批量行 API，也没有缓冲池；它的 `bufio.Reader` 每连接一次 `make([]byte)`。这正是本模块可超越点（阶段④）。

## 2. Rust BufReader（借用协议）

| 文件:函数 | 要点 | URL |
|---|---|---|
| `library/std/src/io/buffered/bufreader.rs:BufReader::new/with_capacity` | 固定容量 `Box<[u8]>`；`capacity()/buffer()` 暴露容量与未消费视图 | https://github.com/rust-lang/rust/blob/master/library/std/src/io/buffered/bufreader.rs |
| `.../bufreader.rs:fill_buf/consume` | 显式「借出未消费区 → 处理 → consume(n)」协议，生命周期由借用检查器保证 | 同上 |
| `.../bufreader.rs:read_until/read_line` | `read_until` 用 `memchr` 找分隔符；跨缓冲时把已读段追加进目标 Vec；`read_line` 走同一路径并做 UTF-8 校验 | 同上 |
| `.../bufreader.rs:seek` | `SeekFrom::Current` 在缓冲内时只改游标；超出则丢弃缓冲后下沉 | 同上 |
| `library/core/src/io/borrowed_buf.rs:BorrowedBuf/BorrowedCursor` | `read_buf` 直接读进**未初始化**内存，省掉清零（`Read::read_buf` 稳定化路径） | https://github.com/rust-lang/rust/blob/master/library/core/src/io/borrowed_buf.rs |

**抄**：① `fill_buf`+`consume` 的借用协议（本模块 `Peek`+`Discard` 等价，且 `ReadSlice`/`Peek` 已零拷贝）；
② `read_until` 用 `memchr`（本模块 `ReadLine`/`ReadSlice` 已用；新增批量行 API 继续用 `memchr` 一次扫多行）；③ 容量自适应与 `seek` 快路径（本模块无 seek，不适用）。
**不抄**：① `BorrowedBuf` 的未初始化读取（`std::vector<uint8_t>` 值初始化会 memset 4 KiB；改用裸分配需自管生命周期，收益 <2%，本轮记为优化点不落地）；
② `BufRead` trait 层级与生命周期参数（本模块 `Reader<ReaderT>` 模板已等价，且不引入 trait 分发）；
③ UTF-8 校验（Go `ReadLine` 不做，保持字节语义；`ReadRune` 另走解码）。

## 3. folly IOBuf（链式零拷贝）

| 文件:函数 | 要点 | URL |
|---|---|---|
| `folly/io/IOBuf.h:create/createCombined` | 单块 `IOBuf` 带 headroom/tailroom；`createCombined` 把 struct 与数据放同一分配 | https://github.com/facebook/folly/blob/main/folly/io/IOBuf.h |
| `folly/io/IOBuf.h:wrapBuffer/copyBuffer` | `wrapBuffer` 零拷贝接管外部内存（所有权回调）；`copyBuffer` 显式拷贝 | 同上 |
| `folly/io/IOBuf.h:clone/unshare/coalesce` | 引用计数共享 + 写时 `unshare`；`coalesce` 惰性把链合并成连续块 | 同上 |
| `folly/io/IOBuf.h:appendChain/trimStart/advance/pull` | 链式拼接只改链指针；`trimStart/advance` 只推游标；`pull` 从头部摘数据 | 同上 |
| `folly/io/IOBufQueue.h:append/appendChain/move` | 队列批量 append，避免逐条拷贝；`move` 交出整条链 | https://github.com/facebook/folly/blob/main/folly/io/IOBufQueue.h |

**抄**：① headroom/tailroom 预留（本模块 `Writer` 的 `Available()`/批量水位已等价）；② `coalesce` 的「惰性合并」思想——批量行视图不复制，调用方按需处理；③ `IOBufQueue` 的批量 append 形状（对应本模块批量 `ReadLines`/`ReadLinesView`）。
**不抄**：① 链式 buffer + 原子引用计数（本模块 `Reader` 假设连续缓冲，改链式要重写 fill/Peek/ReadLine，收益低于风险；`Peek` 已是零拷贝视图）；
② `wrapBuffer` 的所有权回调（C++ 回调生命周期复杂，且本模块源用模板引用，无需接管内存）；
③ `IOBuf` 的 64 位长度/容量打包与 `SharedInfo` 布局（平台/ABI 耦合，不适用）。

## 4. 对本模块的结论

1. **Peek 零拷贝已达标**：`reader.hpp:593-611` 返回指向 `m_buffer` 的 `ByteSpan`，无拷贝；本轮用 objdump 记录路径指令数，不再重复造 API。
2. **真缺口是「批量行」**：`ReadLine` 每行一次 `std::string` 分配 + 一次 `memchr`；高 QPS 日志/RPC 场景应提供 `ReadLinesView`（零拷贝多行视图）+ `ReadLines`（一次批量交付），形状取自 Rust `read_until` + folly `IOBufQueue`。
3. **第二缺口是「缓冲池」**：Go/Rust/folly 都按连接分配缓冲；本模块 `Reader`/`Writer` 每实例 `std::vector` 一次堆分配。加 `BufferPool` 后可复用，直接降低 accept 路径分配次数。
4. **不追链式 IOBuf**：连续缓冲 + 视图已满足零拷贝读；链式化会破坏 `ReadSlice`/`Peek` 的连续语义，投入产出比低。
5. **对照基准**：⑤ 需要 ≥2 库×5 维。Go `bufio` 与 Rust `BufReader` 均可在本机跑（工具链版本见 ⑤ 证据），以 1e6 行读/写为同一工作负载。
