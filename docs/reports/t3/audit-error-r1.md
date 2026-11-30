# error D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。范围：`src/error/legacy.cpp`（415 行）+ `include/go2cpp/error/**`（9 头，3,992 行）。
> 方法：读 `error.hpp` 深链/析构/Message、`code.hpp` 边界函数、`legacy.cpp` 展平；运行 `tests/error` 9 个既有二进制；cppcheck 0 命中。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| R-1 | `include/go2cpp/error/error.hpp:922-928` | `WrappedError::Message()` 展平 32 层后 `append(node->Message())` **仍递归**：10 万层链约 3,125 层递归；Fiber 小栈可溢出 | 小栈线程可能栈溢出（8 MiB 主栈实测不崩，属历史 C-03） | P2 |
| R-2 | `include/go2cpp/error/error.hpp:792-795` | 历史 C-01「DestroyTable 静态析构 UAF」**已修**：`static auto* const table = new ErrorLocal<...>()` 泄漏式单例；`CurrentErrorSlot()` `:1454-1460` 同口径 | 无（static teardown 已安全） | — |
| R-3 | `include/go2cpp/error/error.hpp:993-1026` | 历史 C-02「深 Join 递归」**已修**：显式 `std::vector<const Error*> pending` 先序工作表 | 无（C26 修复，commit `4c17691`） | — |
| R-4 | `include/go2cpp/error/code.hpp:254-258` | 历史 C-04（Win32 有符号溢出）**已修**：`error < 0 || error > kWin32InputMax → kUnknown`；Winsock `:192-196` 同样校验 10004–11004 | 无 | — |
| R-5 | `include/go2cpp/error/code.hpp:145/154`、`:197-201` | `errno=0` / `WSA=base` 往返丢失：`ToXxx` 用 `value > base` 排除 base 本身 | 无法区分「0 非法」与「非本段」，文档已注明 | P3 |
| R-6 | `src/error/legacy.cpp:262` | legacy 层已迭代展开，新层 `JoinError` 同步；两套 `IsWrappedError`（`legacy.hpp` vs `error.hpp:1105`）语义同、命名空间不同 | API 双轨成本 | P3 |

## 已核验（动态）

- `error_p1_regression_test`：`10493 checks passed`，输出 `[atexit] static-teardown probe ok`、`[global-dtor] static-teardown probe ok` → R-2 有运行时证据。
- `error_enhanced_test`：23 tests / 68,799 checks / 0 failures，含 10 万层析构与 registry 200k ops。
- 其余：`api_coverage` all passed、`control_flow_fiber` 7/68、`fiber` 5/58、`local_thread` 11、`platform` 39、`scope` 40、`legacy_add_error` 26，全 0 failures。
- 深 Join 专项 `tests/error/test_error_deep_join.cpp` 已在 `tests/error/CMakeLists.txt` 注册（commit `4c17691` 记录 16 checks、1M 层 6.23 ms）。

## 结论

**P0=0，P1=0，P2=1（R-1），P3=2**。历史两条 P1 均有代码 + 测试证据关闭；与 `module/error.md` §1/§8 的「不修」标注相反，见 r2。
