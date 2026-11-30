# reflect 差距矩阵（阶段 2 + 阶段 3 二次滚动）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `258889f`，分支 `feat/isolated`。口径：**读代码 + 跑产物**，
> 不拿旧报告当证据。输入：`docs/reports/t3/three-piece-why-worst8-2026-11-29.md` §4（缺口 8.5）、
> `docs/reports/t3/module/reflect.md`（2026-11-18 @`ef43dfc`）、`docs/research/reflect-industry.md`。
> 工作量：S ≤半天 / M ≈1 天 / L >1 天。

## 0. 二次滚动：先修盘点/报告的误判与过时（阶段 3）

| # | 盘点/报告说法 | 代码事实（file:line） | 修正 |
|---|---|---|---|
| 1 | ⑤「`asm-reflect.md` 0 次 objdump，归档当证据」 | `docs/reports/asm-reflect.md` 确为 2026-10 归档、无当前 HEAD 前后两组 | 成立；**本轮重编 bench 做前后 objdump**，归档不复用 |
| 2 | ⑬「src 只读，无可变异」 | `module/reflect.md:191` 自认未变异；旧约束是审查期只读 | **本轮已授权 `src/reflect/**`**，变异改实现（字段名比较）而非改断言 |
| 3 | ⑭「bench 存在但报告无 CV」 | `tests/bench/bench_reflect.cpp` 有 samples=5 的 CV 逻辑，但**未注册 cmake**（`cmake/Go2CppTests.cmake:2136` 注释排除） | 本轮直编跑 5 轮，记中位/CV/loadavg；报告写明「未注册」 |
| 4 | ⑮「仅 protobuf 1 库」 | `bench_tools_industry.cpp` 含 reflect JSON vs protobuf，且不进 CMake | 本轮补 **boost.pfr + Go reflect** 两库真链接/真运行 |
| 5 | ⑨ L2「1e6 编解码」 | `test_reflect_crossplatform.cpp:1296` 是 1e6 **随机往返**，不是「字段遍历 1e6」 | 往返成立；**本轮补字段遍历 1e6 + 按名查找 1e6 独立计时** |
| 6 | ⑩ L3「10 万固定种子」 | 同文件 1e6 固定种子随机往返（`kSeed`）已存在 | 成立；本轮再补 10 万固定种子**按名查找**（含不存在名字） |
| 7 | ⑫ L5「b4 混合」 | `tests/reflect/test_reflect_b4.cpp` 存在（4 线程×25k + 慢解码 + 200 坏消息），但**未注册 ctest** | 成立但不可一键复跑；本轮 r9 测试内置混合段并直编运行 |
| 8 | ①/②/③「报告无图/无所有权表/无拷贝计数」 | `module/reflect.md` 确无分层图、无 `FieldOps` 生命周期表、无逐路径拷贝数 | 成立；本轮报告 §10 补齐（读 `field.hpp:81-100`、`serializer_impl.hpp`） |
| 9 | ④ 扩展点「2 处」 | 新增编码形态 = `FieldOps` 9 指针（`field.hpp:81-100`）+ 宏展开（`field.hpp:213`） | 成立；新增**反射类型仍 1 处**（`FieldList` 特化），补 `kFieldCount` 不增加改动点 |
| 10 | ⑥「WSL2 无 perf」 | `/usr/bin/valgrind` 存在、`perf` 存在但 `perf_event_paranoid` 受限 | cachegrind 可做（若时间允许）；IPC 不可得，如实标注 |

## 1. 十五项 × 现状 × 差距 × 本轮最小实现（读代码得出）

| # | 项 | 现状（file:line） | 差距 | 本轮动作 | 量 |
|---|---|---|---|---|---|
| ① | 分层图 | `module/reflect.md` 无图 | 依赖方向未画 | 报告 §10.1：buffer→type→field→serializer/json→codec 五层图 | S |
| ② | 所有权/生命周期 | 仅 `field.hpp:105-112` 字段注释 | `FieldOps` 9 个函数指针/`FieldList` 静态数组/`TypeRegistry` 视图有效期无表 | 报告 §10.2 所有权表 + `string_view` 有效期契约 | S |
| ③ | 热路径拷贝次数 | 无量化 | encode/decode/JSON/按名查找各几次拷贝未知 | 报告 §10.3 逐路径计数（本轮实测） | S |
| ④ | 扩展点 | 新编码 2 处（`field.hpp:81-100,213`）；新类型 1 处 | 可接受 | 补 `kFieldCount` 可选，不增加必改点 | — |
| ⑤ | objdump 前后 | 0（archived `asm-reflect.md` 非当前 HEAD） | 无指令数 | `bench_r9` 编 `-O2`，`objdump -d` 数 `FindFieldLinear` vs `FindFieldFast` | M |
| ⑥ | perf/cachegrind | 无 | 无 Ir/D1 | 视时间：`valgrind --tool=cachegrind` 缩放版；无则如实记 ❌ | M |
| ⑦ | 18 类 + 物理下限 | 0（全模块无表） | 无对照、无下限 | 报告 §13 前 5 类（分支消除/查表/位运算/指令替换/数据布局）+ 遍历/查找物理下限 | M |
| ⑧ | L1 API 覆盖 | 旧报告 8 条候选；新 API 未测 | 新 API 无 file:line 断言 | r9 测试覆盖新增 6 API + 旧核心 API，打印 checks | S |
| ⑨ | L2 ≥1e6 | 1e6 随机往返（`crossplatform:1296`） | 缺字段遍历/查找 1e6 | r9：遍历 1e6 + 查找 1e6，断言 ops/s 下限 | S |
| ⑩ | L3 ≥10 万固定种子 | 1e6 往返固定种子 | 缺按名查找随机 | r9：10 万 seed `0xR9...`，命中/未命中各半 | S |
| ⑪ | L4 ≥3 场景 | `test_reflect_codec.cpp` 6 场景 | 场景偏编解码 | r9：二进制往返/JSON 按名读写/多 registry 稳定 id 三场景 | S |
| ⑫ | L5 混合 | b4 4 线程 + 慢解码 + 坏消息（未注册） | 强度可，复跑难 | r9：4 线程编解码 + 并发注册 + 坏消息拒绝 + 部分失败 | M |
| ⑬ | L6 变异 | 未做 | 无红→绿 | 改坏 `field_index.hpp` 名字比较（`==`→`>=`）→ 红 → 还原绿，留 patch/日志 | S |
| ⑭ | CV + 同窗口 | bench 有 samples 逻辑但未跑 | 无数字 | bench_r9 5 轮、绑核、记 loadavg；A/B 用线性和哈希同进程同窗口 | S |
| ⑮ | 2 库 ×5 维 + ≤1.1× | 仅 protobuf（且非同类） | 无同类库 | boost.pfr（真头文件）+ Go reflect（真 go1.27）5 维对拍；不可比维标 N/A | L |

## 2. 缺口 8.5 的构成与本轮覆盖

- 旧账 8.5 = ①1 + ②0.5 + ③1 + ⑤1 + ⑥1 + ⑦1 + ⑬1 + ⑭0.5 + ⑮1（其中 ⑨/⑩/⑫ 旧报告 ✅，但 ⑫ 产物未注册）。
- 本轮目标：① ② ③ ⑤ ⑦ ⑬ ⑭ ✅；⑮ 做到「2 库×5 维真跑」并给比值，不达标不粉饰；⑥ 视时间（cachegrind 缩放）；⑧⑨⑩⑪⑫ 补强。
- **不做**：全量主库构建（reflect 头影响面大，只编 reflect 独立目标 + 直编 r9）；Windows 侧复跑；perf IPC。

## 3. 本轮 commit 计划（一项一 commit，指名文件）

1. `docs(reflect): industry research and fifteen-item gap matrix`（`reflect-industry.md`/`reflect-gap.md`）
2. `feat(reflect): zero-copy field-name table and hashed lookup`（`field_index.hpp` + `field.hpp` + `serializer_impl.hpp`）
3. `feat(reflect): stable name-hash type ids and isolated registries`（`type.hpp`/`type.cpp`）
4. `feat(reflect): optional compile-time field count`（`field.hpp`）
5. `test(reflect): r9 evidence suite + pfr/Go industry bench`（`tests/reflect/test_reflect_r9.cpp`、`bench/reflect/**`）
6. `docs(reflect): refresh report and matrix row after reroll`
