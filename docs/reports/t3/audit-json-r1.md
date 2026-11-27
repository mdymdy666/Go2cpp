# json D 阶段审查 r1（缺陷猎手）

> 基线：`9b78edb`。范围：`src/json/**`（8 cpp + 2 core，2,364 行）+ `include/go2cpp/json/**`（18 头，6,661 行）。
> 方法：读 `src/json/parser.cpp` 数字段、`document.hpp` GrowPools、`config.hpp` 默认值、`parser.hpp` 深度守卫；cppcheck 命中 4 类告警（逐条判定）；运行 20 个 json 测试二进制。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| J-1 | `include/go2cpp/json/parser.hpp:170-181`（`IsRecoverableFailure` 含 `kTrailingComma`）vs `:1779-1786`（`try_recover` 要求 `recovery.active`） | 报告 §8.1 的 D1/D2：分隔符态错误在上一标量提交时已清恢复边界，`kCollect/kSkipValue` 下 `{"a":[1,],"b":2}` 整篇失败 | 一条尾逗号丢全部数据 | P2（**状态待复核**） |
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

## 结论

**P0=0，P1=0，P2=1（J-1，恢复模式，状态待复核），P3=5**。已知「恢复模式 P2 已修」的声称与报告 §8.5 未列 D1/D2 存在冲突，见 r2/r3。
