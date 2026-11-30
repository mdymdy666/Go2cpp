# json D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。范围：`src/json/**`（8 cpp + 2 core，2,364 行）+ `include/go2cpp/json/**`（18 头，6,661 行）。
> 方法：读 `src/json/parser.cpp` 数字段、`document.hpp` GrowPools、`config.hpp` 默认值、`parser.hpp` 深度守卫；cppcheck 命中 4 类告警（逐条判定）；运行 20 个 json 测试二进制。
> **2026-11-28 补记**：D1/D2 恢复模式已实测判定，见文末「判定」节；判定后 J-1 关闭（P2 → 0）。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| J-1 | `include/go2cpp/json/parser.hpp:170-181`（`IsRecoverableFailure` 含 `kTrailingComma`）vs `:1779-1786`（`try_recover` 要求 `recovery.active`） | 报告 §8.1 的 D1/D2：分隔符态错误在上一标量提交时已清恢复边界，`kCollect/kSkipValue` 下 `{"a":[1,],"b":2}` 整篇失败 | 一条尾逗号丢全部数据 | P2（**已修，见「判定」**） |
| J-2 | `include/go2cpp/json/document.hpp:298-303` | `PushNode` 用 `static_cast<uint32_t>(m_node_count++)`，只查容量不查 `> UINT32_MAX` | >4G 节点时索引回绕（理论，需 >10 GB 输入） | P3 |
| J-3 | `include/go2cpp/json/parser.hpp:2159` | `if (stack.size() >= max_depth)`：`max_depth=1` 时**任何**容器首层即报错，语义比「最多 1 层」严 | 仅非默认配置语义偏差 | P3 |
| J-4 | `include/go2cpp/json/document.hpp:630-636` | cppcheck `memsetClass`：对含 `std::string_view` 的 `Node/Member` 做 `memcpy` | `Node/Member` 是 trivially copyable，标准允许；**判定误报**（但缺 static_assert 固化） | P3 |
| J-5 | `include/go2cpp/json/document.hpp:195` | `Document() noexcept = default`，`m_inline_arena` 未初始化（cppcheck `uninitMemberVar`） | 指向该区的指针只在 `AllocatePools` 写后使用，**无未初始化读**；属误报 | P3 |
| J-6 | `include/go2cpp/json/row_view.hpp:42` | 报告 D6：全库唯一 `throw std::out_of_range`，与 `Value::At` 空句柄风格不一致 | `-fno-exceptions` 工程不可用 | P3（报告称已修，未复核） |

## 已核验（正面）

- 深度上限：`config.hpp:93 max_depth=1024`；`parser.hpp:1860-1866` 支持 0=按输入长度自动；`:2159` 强制拦截。
- 数字边界：`parser.cpp:407-424` double 失败 → `Decimal::Parse` → `1e400` 退化为 Decimal；`:428` 用 `kNumberOutOfRange` 区分语法错误（D5 已修痕迹）。
- 扩容：`document.hpp:592-646` 先 `std::move(m_arena)` 保旧区、`AllocatePools(...,false)` 禁内联迁移，再逐池 `memcpy`，无自覆盖。
- 动态：20 个 `.build-t4-jsonfix/go2cpp_json_test_*` 全部通过（pass=20 fail=0），含 `test_deep_nesting`、`test_error_paths`、`test_number_contract`。
- cppcheck 其余命中仅 `config/env.hpp:63`（非本模块）、`k_inline_vector.hpp` 未初始化 `m_inline`（文档明示「内联槽未构造对象」，误报）。

## 判定（D1/D2 恢复模式，2026-11-28 @ `f16e4dd`）

**结论：D1/D2 已修复**（J-1 由 P2 → 关闭）。`kCollect`/`kSkipValue` 下 `{"a":[1,],"b":2}` 与
`{"a":[1 2],"b":3}` 均整体解析成功：坏分隔符只记 1 条错误，数组与兄弟成员 `b` 全部保留。

- **代码依据**：分隔符态错误不依赖 `recovery.active`，走独立入口 `RecoverSeparator`
  （`include/go2cpp/json/parser.hpp:1715-1765`）：`kObjectKey`/`kArrayFirst`/`kArrayValue` 的
  `kTrailingComma` 直接消费 `]`/`}` 并关容器；缺逗号按 `kContinued` 重读当前字节。
  修复提交 `d707dc3 fix(json): RecoverSeparator - kCollect/kSkipValue recover comma-level errors`。
  J-1 原分析（`try_recover` 要求 `recovery.active`）只适用于「值内部」失败，不适用于分隔符态。
- **实测命令**（`.build-d56`，探针在 build 目录、不入库）：
  ```bash
  cd /UserData/CodexWorkSpace/Go2cpp/.build-d56
  g++ -std=c++17 -O1 -I../include json_probe.cpp -o json_probe \
      -L. -lgo2cpp_json -lgo2cpp_error
  LD_LIBRARY_PATH=. ./json_probe
  ```
- **实测输出**（`policy`：0=kAbort 1=kSkipValue 2=kCollect）：
  ```text
  == D1 trailing comma: {"a":[1,],"b":2}
  [D1/abort]   policy=0 ok=0 errors=0 kind=TrailingComma offset=8 root.type=other size=0
  [D1/skip]    policy=1 ok=1 errors=1 root.type=object size=2 a.is_array=1 a.size=1 a[0]=1 b=2
  [D1/collect] policy=2 ok=1 errors=1 root.type=object size=2 a.is_array=1 a.size=1 a[0]=1 b=2
  == D2 missing comma: {"a":[1 2],"b":3}
  [D2/abort]   policy=0 ok=0 errors=0 kind=UnexpectedChar offset=8 root.type=other size=0
  [D2/skip]    policy=1 ok=1 errors=1 root.type=object size=2 a.is_array=1 a.size=2 a[0]=1 b=3
  [D2/collect] policy=2 ok=1 errors=1 root.type=object size=2 a.is_array=1 a.size=2 a[0]=1 b=3
  ```
- **测试证据**：`./go2cpp_json_test_error_paths` → `ALL TESTS PASSED (236 checks)`；其中
  `[6] recovery mode (kCollect)` 断言 kind=`kTrailingComma`、offset=8、`a.size()==1`、`b==2`
  （`tests/json/test_error_paths.cpp:406-421`；D2 在 `:423-435`）。
- **契约注意**：恢复成功时 `Parse` 的出参 `ErrorPtr` 为空（`kind=-`），错误改从
  `Document::Errors()`/`ErrorCount()` 读取（`test_error_paths.cpp:368-380` 的 `CHECK_ERROR_AT`）。
  这是既有契约，不是 D1/D2 缺陷。

## 结论

**P0=0，P1=0，P2=0（J-1 已实测关闭，见「判定」），P3=5**。D1/D2 恢复模式在 `f16e4dd` 上
已修复并有回归用例，无需再修；剩余 P3 均为误报或理论边界，`src` 只读不修。
