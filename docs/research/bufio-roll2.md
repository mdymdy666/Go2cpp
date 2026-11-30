# bufio 二次滚动：逐项回代码复核（③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `2e06105`。目的：把 rest24 的「未达标」按代码重判，
> 并确定阶段④的最小开发集。只读 `include/go2cpp/bufio/**`、`tests/bufio/**`、`module/bufio.md`，未改代码。

## 1. 逐项复核（8 个未达标项）

| 项 | rest24 判定 | 复核证据（file:line） | 重判 | 说明 |
|---|---|---|---|---|
| ① 分层图 | ❌ A | `docs/modules/bufio.md` 不存在；`module/bufio.md` 只有 API/测试节 | ❌ A 成立 | 本轮补 4 层图 + 依赖表 |
| ② 所有权 | 🟡 D | `reader.hpp:750` source 非拥有；`reader.hpp:218` 缓冲拥有；`writer.hpp:176-180` 析构不 flush；`writer.hpp:477-487` Reset 丢数据 | 🟡 B（实现有、契约缺） | 补 8 行表即可消 |
| ③ 拷贝次数 | 🟡 B | `Read` 快路径 0 拷贝 `reader.hpp:250-256`；缓冲路径 1 memcpy `:274`；`Peek` 0 `:606`；`ReadLine` 每行 1 分配 + 1 append `:418-441` | 🟡 B 成立 | ④ 批量行 API 直接消「每行一次分配」 |
| ⑤ objdump | 🟡 D（旧档） | `ls docs/reports/t3/asm-bufio.md` → 不存在；全仓 objdump × bufio 0 命中 | ❌ A（不是旧档，是缺失） | rest24 判宽；⑤ 补 Read/Peek 两组 |
| ⑥ perf/IPC | 🟡 C | `module/bufio.md:181` 明写无 perf；`valgrind 3.22.0` 可用 | 🟡 E→cachegrind | 本轮用 Ir/Dr/Dw 兜底 |
| ⑦ 18 类 | ❌ A | 全仓「18 类」0 命中 | ❌ A 成立 | ⑤ 前 5 类实测 |
| ⑩ 10 万种子 | 🟡 | `test_bufio.cpp:2366` 固定种子 `20261127`、10 万轮 | ✅（rest24 旧结论） | 无需动作 |
| ⑮ 2 库×5 维 | ❌ A | 无 Go/Rust 产物；`rustc` 未安装（`command -v rustc` 空） | ❌ A 成立 | Go + glibc stdio 替代 Rust，报告注明 |

## 2. 代码级发现（决定阶段④做什么）

1. **Peek 已零拷贝**：`Peek` 返回 `ByteSpan(m_buffer.data()+m_r, n)`（`reader.hpp:606`），不拷贝、不消费；
   与 Go `Peek` 的差异只有「n > Size 不预读」（有意，已文档化）。**不重复造 Peek API**，⑤ 用 objdump 证明。
2. **批量行是真空缺**：`ReadLine`（`:411-470`）每行一次 `std::string` 构造 + 一次 `append`；10 万行日志场景
   10 万次堆分配。Rust `read_until`/folly `IOBufQueue` 都支持批量取。新增：
   - `ReadLinesView(std::vector<ByteSpan>&, max_lines)`：一次 `memchr` 扫多行、返回内部缓冲视图、零拷贝；
   - `ReadLines(std::vector<std::string>&, max_lines)`：批量交付（跨缓冲行走 `ReadLine` 兜底）。
3. **缓冲池是第二空缺**：`Reader`/`Writer` 构造各自 `std::vector` 一次堆分配（`reader.hpp:218`、`writer.hpp:165`）；
   Go/Rust/folly 也按连接分配，但服务端可复用。新增 `BufferPool`（固定块、互斥保护、上限、统计），
   `Reader`/`Writer` 增加池构造重载，析构归还。
4. **ReadLinesView 的失效边界**：视图指向 `m_buffer`，下一次任何读操作（`fill` 压缩）后失效；文档写死
   「同 `ReadSlice`/`Peek` 契约」，调用方必须在下一读前处理完。

## 3. 二次滚动决策

1. **D1（S）**：`ReadLinesView` + `ReadLines`，批量行路径；测试覆盖空行/CRLF/末行无换行/跨缓冲/上限/视图失效。
2. **D2（S）**：`BufferPool` + `Reader`/`Writer` 池构造；测试覆盖复用计数、线程安全、超限丢弃、统计。
3. **D3（证据）**：objdump Read/Peek、cachegrind、18 类前 5、Go/glibc 5 维、变异。
4. **不做**：链式 IOBuf（改 Reader 连续假设，风险 > 收益）；`BorrowedBuf` 式未初始化读（vector 限制）；
   真 Rust 对照（无工具链，已记）。

## 4. 验收口径

- `go2cpp_bufio_test`：新增断言全绿，总 checks **> 252,801**（新增 ≥20 条），failures=0；
- 批量行 1e6 行吞吐 ≥ 单行 `ReadLine` 的 1.1×（同窗口 5 轮中位）；池化后 1e6 次构造/析构分配次数下降 ≥90%（计数器）；
- 变异：`ReadLinesView` 的 `\r` 剥离改坏 → 红；还原 → 绿；
- ①–⑤ 证据落到 `docs/reports/t3/module/bufio.md` 与矩阵 bufio 行。
