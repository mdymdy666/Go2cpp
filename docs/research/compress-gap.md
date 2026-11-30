# compress 模块 · 差距矩阵与二次滚动（九阶段 ②③）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `2c6b4f9`（2026-11-29），分支 `feat/isolated`。
> 读代码来源：`include/go2cpp/compress/**`（8 头 + detail 3）、`src/compress/*`（6 文件 3,432 行）、
> `tests/compress/*`（12 文件 3,771 行）。判据沿用 `96-task3-plan.md` 与
> `docs/reports/t3/three-piece-audit-2026-11-29.md`（compress 缺口 8，最差 ⑤⑥⑦）。

## 1. 现状（逐项核实，全部 file:line）

| 能力 | 现状 | 证据 |
|---|---|---|
| 三格式 | raw/zlib/gzip 读写，windowBits -15/15/31 单开关 | `constants.hpp:60-68`、`flate.hpp:139-205` |
| 压缩器 | 自研 LZ77 哈希链 + **固定 Huffman**，每块 fixed vs stored 择优 | `deflate_writer.hpp:17-27`、`:544` |
| 解码器 | 自研 stored/fixed/dynamic，**单级 `1<<max_bits` 查表** | `deflate_reader.hpp:230-236`、`:380-406` |
| 固定表 | **每个 `InflateDecoder` 构造重建** lit(512)+dist(32) 两表 | `deflate_reader.hpp:78`、`:412-431` |
| 窗口 | `std::array<uint8_t,32768> m_window{}` —— **每实例清零 32 KiB** | `deflate_reader.hpp:1229` |
| 输出路径 | `ReaderEngine::Read` 把用户 buffer 直交 `Inflater`，**已零拷贝**（无中间缓冲） | `reader_engine.hpp:12-15`、`:216` |
| 批量 API | 无；`test_support` 里的 `CompressBytes` 是测试辅助（循环流式） | `tests/compress/compress_test_support.cpp` |
| 测试 | 12 文件 3,771 行；`go2cpp_compress_test` 历史 **checks=304,572** | `docs/reports/t3/b-phase-gap-matrix.md:15` |
| L5 混合 | 4 线程 + 逐字节慢消费 + 截断/位翻转 + 4 MiB，已有 | `test_random.cpp:358-468` |
| 哨兵覆盖 | `ErrHeader/ErrUnexpectedEof/ErrDictionary` 已有直接断言 | `test_errors_sentinels.cpp:25-35` |

## 2. 差距矩阵（8 项 = 盘点「缺 8 项」）

| # | 九阶段条目 | 现状 | 差距 | 最小实现 | 本轮 |
|---|---|---|---|---|---|
| 1 | ① 架构分层图 / ③ 拷贝计数（文字） | 旧报告 §3 只有扩展点表，无 Reader→Engine→Decoder 分层图与拷贝计数 | 第二件「架构自检 6 项」缺 ①③ | `compress.md` §10：分层图 + 所有权表 + 每字节拷贝数 | **做** |
| 2 | ⑤ 汇编证据（指令数） | 无任何 objdump 数字（`asm-compress` 0 次） | 第二件缺 | `objdump -d` 数 `InflateDecoder::Inflate`/`StepHuffman`/`EmitMatch` 与 writer `EmitBlock` 指令数，给 before/after | **做** |
| 3 | ⑥ 工具证据（cachegrind/perf） | 无 | WSL2 无 `perf_event`；cachegrind 可跑 | `valgrind --tool=cachegrind` 跑 1 MiB 解压，给 Ir/D1/LL；不可得则只给 objdump 并标 L2 | **做（cachegrind）** |
| 4 | ⑦ 18 类优化对照 | 只有零散「热点 4 条」 | 第二件最大缺口（0/18 类） | `compress.md` §13：18 类逐项「用了/没用 + 理由 + 证据」，前 5 类给物理下限 | **做** |
| 5 | ⑬ L6 变异 | 历史一次（`deflate_reader.hpp:987` 红 1） | 本轮需对应**新代码**重做 | 改坏固定表复用（如把 dist 表指向 lit 表）→ 全测试红 → 还原绿 | **做** |
| 6 | ⑭ 5 轮中位 + CV + 同窗 A/B | 只有 1 轮（C4.2 的 5 轮是旧 bench_gzip_crc，非本轮改动） | 缺改动前后同窗口 A/B | `bench/compress/bench_cmp_fixed_table.cpp`：1e6 次 16 B 解压 + 1 MiB 吞吐，5 轮中位+CV | **做** |
| 7 | ⑮ 2 库 × 5 维 + ≤1.1× | 无真库对照（旧「zlib 306/285 MiB/s」是自研 vs 自研口径） | 缺 zlib/zstd 真库 | 直编 bench 链接 `-lz -lzstd`：压缩比/压缩速度/解压速度/1e6 小块/内存 5 维 | **做** |
| 8 | ⑫ L5 混合（盘点列为差） | **已有** 4 线程+慢+截断+翻转+4 MiB | 盘点过时 | 复验数字 | **复验** |

**本轮落地**：④ = 消除「每实例重建固定表 + 32 KiB 窗口清零」（gap #1 的架构图同批写）。

## 3. 二次滚动（5 项误判 / 过时表述修正）

| # | 原表述（来源） | 实际（读代码 / 本轮核实） | 处置 |
|---|---|---|---|
| 1 | 「API 覆盖 90.6%，缺 3 哨兵」（`module/compress.md` §5，`f558473`） | `test_errors_sentinels.cpp:25-35` 已直接断言三哨兵身份+文本；覆盖应为 32/32 | 报告改为 100%，旧结论标注「已过时」 |
| 2 | 「HEAD `f558473`、checks=1,506」（同上头部） | 当前 HEAD `2c6b4f9`，`b-phase-gap-matrix.md:15` 记 checks=304,572（含 B3 补测） | 报告全部数字按本轮实测重写 |
| 3 | 「解码是逐位树遍历，需改查表」（旧性能节隐含） | `deflate_reader.hpp:380` 已是 `bit_buffer & mask` 单级查表；**真正浪费**是 `:78 BuildFixedTables` 每实例重建 + `:1229` 窗口清零 | ④ 改为「固定表静态化 + 窗口惰性初始化」，不做重复的两级表（列 backlog） |
| 4 | 盘点「⑫ L5 混合缺」 | `test_random.cpp:358-468` 已有 4 线程/慢消费/截断/翻转/4 MiB，且断言 `bad_flip==0` | ⑫ 改记「复验」，不算缺口 |
| 5 | 「zlib 依赖」（`zlib.hpp:118` 注释「由 zlib 按 windowBits 生成」） | 实现零 zlib 依赖（`cmake/Go2CppModules.cmake:361-370` 不链 `ZLIB::ZLIB`）；注释是 D4 文档缺陷 | 本轮**不改公开头**（避免 API 面变动），在报告 §1 记为 P3 文档缺陷 |

## 4. 不做清单（附理由）

- **动态 Huffman 编码（BTYPE=10）**：压比唯一追平 zlib 的路（工业三选一），但需 `bitCounts` 受限码长 + codegen 游程 + 头部位数择优，约 400 行；本轮 75 分钟预算内无法「实现+全测试+变异」闭环，列 backlog（下一轮最高优先级）。
- **解码两级表（9+links）**：固定表静态化后，动态块 15 位表仍是 128 KiB；但改表结构会动 `BuildHuffman` 全部路径，与 ④ 同轮做风险叠加，列 backlog。
- **批量/单发 API**：需扩公开 API 面 + `CompressBound` 契约 + API 覆盖矩阵更新；本轮只做内部固定开销消除，不动公开 API。
- **零拷贝解压**：已零拷贝（`reader_engine.hpp:12-15`），无动作；不做「为写报告而再造一层 buffer」的假优化。
- **objdump before 数字**：用 `git stash` 取改动前二进制不现实（会碰他人工作区），改为**编两份源码快照到 `.dsh_tmp`** 后各自 objdump，命令写进报告可复跑。

## 5. 证据边界

- zlib/zstd/lz4 **无源码**、无外网 → ① 的 C 级条目已在 `compress-industry.md` 显式标注，不冒充逐行证据。
- ⑥ 的 cachegrind 若 `valgrind` 未安装且无网则记「不可得」，只交 objdump（标 L2）。
- 性能数字必须带 `loadavg`、5 轮中位、CV、同窗口 A/B；不满足就写「不达标」。
