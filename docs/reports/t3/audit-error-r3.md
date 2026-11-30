# error D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。挑战 r1 结论、复核两条 P1「已修」、找未覆盖分支。

## 挑战

| # | 挑战 | 检验 | 结果 |
|---|---|---|---|
| A1 | C-02 是否只是改了注释？ | `error.hpp:993-1026`：`pending` 逆序压栈 + `while` 弹栈；嵌套 `JoinError` 只压子节点 | **真修复**，非注释；commit `4c17691` +23/−3，未改布局 |
| A2 | 迭代版展平顺序是否与原递归一致？ | 逆序压 `rbegin→rend`，弹栈即先序；空文本跳过逻辑在 `:1018-1026` | 顺序一致（代码级） |
| A3 | C-01 泄漏单例是否引入新泄漏？ | `DestroyTable()` 只泄漏 1 个 `ErrorLocal`（一个 slot id）；表内 `ErrorPtr` 仍由线程/ fiber 排空（`:798-806`） | **无错误对象泄漏**，仅 1 个哨兵 |
| A4 | C-01 修复能否被静态顺序反例证伪？ | `error_p1_regression_test` 输出 `[atexit] static-teardown probe ok` + `[global-dtor] static-teardown probe ok` | **有运行时反例测试**，成立 |
| A5 | R-1（C-03）能否在 8 MiB 栈上复现？ | 10 万层 ÷ 32 = 3,125 层递归；每层 `Message()` 局部含 `std::string result`（SSO ~32 B）+ 栈帧，估算 < 1 MiB | 主栈不崩，**Fiber 小栈（64–128 KiB）风险成立**；无动态复现，P2 不升级 |
| A6 | C-04 边界是否仍漏 `INT_MAX`？ | `code.hpp:255` `error > kWin32InputMax` 提前拒；Winsock `:193` 双向区间 | **无溢出** |

## 未覆盖分支

- `JoinError` 自指/环（构造只收 `vector<ErrorPtr>`，理论上可造环）：`WalkErrors` 地址去重已测，但 `Message()` 未见环防护。
- `Fiber` 栈上深 `WrappedError` 链未做 64 KiB 栈实测。
- `legacy.cpp:262` 迭代展开与新版展平的**逐字节一致性**未做差分测试（仅注释声明）。
- Windows 路径（`FromWin32Error`）未在 WSL 下运行，只有 constexpr 逻辑核对。

## 复核「已修」

- C-01、C-02、C-04 均属真修复；报告 §1/§8 的「不修」是**滞后**而非事实。
- 无新 P1；P2 仅 R-1（继承 C-03），属已知设计取舍（截断后递归），未修。

## 结论

**P1=0（三轮）→ 收敛**；P2=1、P3=2。风险：小栈线程深 `WrappedError` 与报告状态未同步。
