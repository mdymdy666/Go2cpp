# reflect 审计 R1（缺陷猎手，浅审）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/reflect`（codec 361、compress 152、json 805、type 146）、`include/go2cpp/reflect`（13 hpp，约 4.3k 行）。
- **本轮为浅审**：只做风险模式 grep，未逐文件读实现。

## 观察

| ID | P | file:line | 观察 | 影响 |
|---|---|---|---|---|
| F1 | P3 | `src/reflect/codec.cpp:108,144,304,310-311` | 多处 `reinterpret_cast<const char*>` 后按长度构造 string_view/string；长度均来自已解析的 frame 字段 | 若上游未校验字段长度 ≤ 剩余字节，会越界读；本轮未读校验点，**未确认** |
| F2 | P3 | `include/go2cpp/reflect/serializer_impl.hpp:271` | `value.assign(cursor, static_cast<size_t>(length))`；length 的类型/来源未读 | 同 F1 |
| F3 | P3 | `include/go2cpp/reflect/buffer.hpp:237,258` | `out.assign(m_data.data()+m_read, ...)` 依赖 `m_read <= size` 不变量 | 未读边界检查 |

## 已知（报告）

- `module/reflect.md:76` 称 P0/P1 未发现，P2/P3 均未修，补测 `test_reflect_audit.cpp` 5139 checks 固化现状。

## 未覆盖

- 4 个 cpp + 13 hpp 均未逐行读；JSON 浮点/递归深度/压缩解压长度校验未核；
- 未跑 reflect 测试。

## R1 结论

**本轮未完成缺陷猎手**：仅 grep 出 3 处待核的边界转换，无 P0/P1 证据，也无「无缺陷」结论。按验收口径应标「浅审」。
