# encoding D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `9b78edb`。范围：`src/encoding/**`（4 cpp，1,276 行）+ 7 头。
> 方法：通读 `csv.cpp`、`base64.cpp` 解码段、`hex.cpp`；cppcheck 全模块 0 命中。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| E-1 | `src/encoding/csv.cpp:251/283/303` | 历史 D1「自定义分隔符失效」**已修**，三处均用 `m_comma`；writer 默认 `:337` 的 `','` 正确 | 历史 P1 已关闭 | — |
| E-2 | `src/encoding/csv.cpp:296-305` | 非引号字段行尾**孤立 `\r`** 被当字段内容（`:302` 仅在 `\r\n` 时跳出，`:305` 注释自认） | Windows 末字段多 `\r`，与 Go 不一致 | P2 |
| E-3 | `src/encoding/base64.cpp:278-283` | `"Zg==Zm9v"` 在 `while (i+4<len)` 先解首 quantum，`v2='='` → `CorruptAt(2)`；Go 报 byte 4 | 错误偏移偏差，仍拒绝 | P2 |
| E-4 | `src/encoding/base64.cpp:248-255` | `static thread_local std::string*` 永不自毁、容量只增不减 | 线程池内存常驻 | P3 |
| E-5 | `src/encoding/binary.cpp:58-64/136-155` | `noexcept` 函数失败路径 `std::string`+`make_shared` 可分配，OOM → terminate | 极端 OOM 终止 | P3 |
| E-6 | `include/go2cpp/encoding/hex.hpp:112`、`base64.cpp:111` | `EncodedLen` 无符号回绕未检查 | 需 ≥2^63 B，不可达 | P3 |
| E-7 | `src/encoding/csv.cpp:96-100` | 非法分隔符抛 `std::invalid_argument`，与错误值返回风格不一（`csv.hpp:166` 已声明） | 调用方多 catch | P3 |

## 正面

- `base64.cpp:257` scratch `resize(decoded+4)` 覆盖末尾 4 字节 store；`:257-277` 先查表后移位。
- `hex.cpp:60-117` 拒奇数长度并定位首个非法字节。
- 动态：`.build-t4-encoding/go2cpp_encoding_test` → `all checks passed`；hex 202.30 MiB/s；stress 173,015,130 B。

## 结论

**P0=0，P1=0，P2=2，P3=5**。D1 实际已修，与 `module/encoding.md:28`「P1 未修」相反（详见 r2）。
