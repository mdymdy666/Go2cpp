# 转译器退役 · 执行提示词（2026-12-01）

> 用户决策：「生成提示词，放弃这个转义」。
> 本提示词用于**归档 Go→C++ 转译器方向**：不删代码，只标记退役、写清理由、把资源回流到库与抖音。

===== 提示词开始 =====

你是 Go2Cpp 项目的收口执行者。任务：**把 Go→C++ 转译器方向正式退役并归档**，不做新开发。

## 一、为什么放弃（背景，写进退役文档）

| 证据 | 结论 |
|---|---|
| 工业界无「GC→非 GC」完备实现（J2ObjC 换 ARC、GraalVM/Kotlin Native/Scala Native/TinyGo 都保留 GC） | 消除 GC 不可行 |
| 大型 Go 程序几乎不「放弃 GC」——要么调优、要么换语言（Discord→Rust 等） | 转译动机不成立 |
| 保留语义 → 带 GC 的 C++ 性能≈Go（无收益）；去掉 GC → 只能转值语义子集（大型程序转不了） | 价值主张不成立 |
| GC 运行时（根集/Fiber 栈/保守扫描）工程量大、收益不确定 | 投入产出比不划算 |

**一句话**：**「把大型 Go 程序转成更快的 C++」是伪命题**；保留值语义子集转译虽可行，但不足以支撑一条独立子线。

## 二、任务（3 个文件 + 1 个提交，不做新开发）

### 2.1 写退役文档
新建 `docs/plans/transpiler-retired-2026-12-01.md`（≤80 行），含：

1. **决策**：转译器方向退役（`tools/go2cpp-transpile/` 保留代码，不再开发）；
2. **理由**：上表 4 条（带链接：`gc-transpilation-decision-2026-12-01.md`、`gc-abandoned-2026-12-01.md`）；
3. **保留物**：205 golden checks 作为**历史成果**保留（可跑，但不再扩展）；`testdata/` 保留；
4. **不再承诺**：❌ 大型 Go 项目迁移、❌ 自动消除 GC、❌ 任意 Go 程序可转；
5. **资源回流**：人力回到 **运行时库**（33 模块维护/性能/文档）+ **抖音应用**（bug/功能/稳定性）。

### 2.2 标记转译器 README
在 `tools/go2cpp-transpile/README.md` **顶部**加一段（≤10 行）：

```markdown
> **状态：已退役（2026-12-01）**
> 本目录是 Go→C++ 转译器的历史实验，**不再开发**。
> 原因：工业界无「GC→非 GC」完备实现；大型 Go 程序不放弃 GC；转译价值主张不成立。
> 详见 `docs/plans/transpiler-retired-2026-12-01.md`。
> 现有 205 golden checks 保留可跑（`bash run_golden.sh`），仅作历史记录。
```

### 2.3 更新主 README
`README.md`（根）里所有「Go→C++ 转译器」的宣传：

- **删除**或**降级**为「历史实验（已退役）」；
- 三子项目表格中，转译器一行改为「已退役（见 docs/plans/transpiler-retired-2026-12-01.md）」；
- **不要**删掉转译器的技术描述（保留作为历史），但要明确「不再开发」。

### 2.4 提交
```bash
git add docs/plans/transpiler-retired-2026-12-01.md \
        tools/go2cpp-transpile/README.md README.md
git commit -m "docs: retire the go-to-cpp transpiler direction" <上述三文件>
```
**推送**（Windows 侧）：`python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py`。

## 三、文件所有权

| 可写 | 只读 |
|---|---|
| `docs/plans/transpiler-retired-2026-12-01.md`（新建） | `src/**`、`include/**` |
| `tools/go2cpp-transpile/README.md`（只加顶部状态段） | `tools/go2cpp-transpile/*.go`（**不改代码**） |
| `README.md`（只改转译器相关段落） | `user/**`、`docs/reports/**` |

**禁止**：删代码、删 `testdata/`、改 `run_golden.sh`、改 `src/include`、动 `user/`。

## 四、验收

1. `docs/plans/transpiler-retired-2026-12-01.md` 存在且 ≥50 行，含「决策/理由/保留物/不再承诺/资源回流」五节；
2. `tools/go2cpp-transpile/README.md` 顶部有「已退役」状态段（含日期与链接）；
3. 根 `README.md` 里不再有「转译器是三大子项目之一」这类宣传，改为「已退役」；
4. `git show --stat <commit>` 只含这 3 个文件；
5. **`run_golden.sh` 仍可跑**（205 checks，证明代码未被破坏）——**不需要跑**，但不要改它。

## 五、禁止

- **不删任何代码/测试**（205 checks 是历史成果）；
- **不继续开发**（不加新 lowering、不修 missing）；
- **不改 `src/include/user`**；
- **不把「退役」写成「完成」**——退役是**终止**，不是达成目标；
- 不承诺迁移能力。

## 六、汇报（按 v3 规范，7 节）

见 `docs/plans/agent-report-spec-v3-2026-12-01.md`。

**「核心判断」**：为什么退役而不是继续（引用证据）；
**「踩坑/发现」**：退役时发现的「之前过度承诺」的点（如有）。

===== 提示词结束 =====

## 补充说明（给用户）

- **代码不删**：`tools/go2cpp-transpile/` 保留（205 checks 是历史成果，且可能作为「Go 语义研究」参考）；
- **资源回流**：库（33 模块）+ 抖音（bug/功能/稳定性）是后续主线；
- 退役是**终止**，汇报时不要写成「完成」——用「退役」+ 理由。
