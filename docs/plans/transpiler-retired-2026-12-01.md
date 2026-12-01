# 转译器退役 · 归档决策（2026-12-01）

> 决策：**Go→C++ 转译器方向正式退役（终止，不是「完成」）**。
> `tools/go2cpp-transpile/` 的代码与 `testdata/` **保留不删**，不再开发；
> 278 golden checks（退役时实测；205 为早期基线）作为**历史成果**保留，可跑但不再扩展。
> 依据：`transpiler-retire-prompt-2026-12-01.md`（用户退役执行提示词）、
> `gc-abandoned-2026-12-01.md`（放弃 GC 的决策）。

## 一、决策

1. **退役**：Go→C++ 转译器不再作为独立子项目推进，不再新增 lowering、不修 missing、
   不扩测试范围；`tools/go2cpp-transpile/README.md` 顶部加「已退役（2026-12-01）」状态段。
2. **代码保留**：`tools/go2cpp-transpile/`（`main.go`/`loader.go`/`ir.go`/`lower.go`/`emit.go`）、
   `run_golden.sh`、`testdata/` 全部保留，**不删一行代码、不删一个用例**；本次提交只含文档。
3. **定性**：退役是**终止**该方向，不是「达成目标」；汇报与文档一律写「退役」，不写「完成」。
4. **归档位置**：本文为退役记录；根 `README.md` 中相关宣传降级为「历史实验（已退役）」，
   并指向本文。

## 二、理由（4 条，带证据）

| # | 证据 | 结论 |
|---|---|---|
| 1 | 工业界无「GC→非 GC」完备实现：J2ObjC 换 ARC，GraalVM/Kotlin Native/Scala Native/TinyGo 均保留 GC | 消除 GC 不可行 |
| 2 | 大型 Go 程序几乎不「放弃 GC」：要么调优，要么换语言（如 Discord→Rust） | 转译动机不成立 |
| 3 | 保留语义 → 带 GC 的 C++ 性能≈Go（无收益）；去掉 GC → 只能转值语义子集（大型程序转不了） | 价值主张不成立 |
| 4 | GC 运行时（根集/Fiber 栈/保守扫描）工程量大、收益不确定 | 投入产出比不划算 |

- 第 1–3 条的证据与论证见 [`gc-transpilation-decision-2026-12-01.md`](gc-transpilation-decision-2026-12-01.md)
  （§一 工业界现状、§二 三个根本原因）；第 4 条及「放弃什么/保留什么」的边界见
  [`gc-abandoned-2026-12-01.md`](gc-abandoned-2026-12-01.md)（§一 放弃、§二 保留）。
- **一句话**：**「把大型 Go 程序转成更快的 C++」是伪命题**；值语义子集转译虽可行，
  但不足以支撑一条独立子线。

## 三、保留物（历史成果，不扩展）

| 项 | 状态 |
|---|---|
| 278 golden checks（退役时实测；`cd tools/go2cpp-transpile && bash run_golden.sh`） | **保留可跑**，仅作历史记录；本次**不需要跑**、不再扩展 |
| `testdata/`（`mvp`/`chan2`/`select_doc`/`multipkg`/`neg_*`） | **保留**，含负向用例 |
| 代码与技术描述 | **保留**：单包 Go → Typed IR → C++20，goroutine/channel/select，多包 Phase B；根 README 保留技术描述但标注「不再开发」 |
| `run_golden.sh` 与 `*.go` | **零改动**（`git diff HEAD -- tools/go2cpp-transpile/*.go run_golden.sh` 为空） |

## 四、不再承诺（❌）

- ❌ **大型 Go 项目迁移**：只覆盖「Go 值语义子集 → C++」，指针逃逸/闭包捕获指针/
  跨 goroutine 共享指针/接口动态分派/`reflect`/`unsafe` 一律 `unsupported`。
- ❌ **自动消除 GC**：所有权推断不可判定，误判 = UAF；GC 运行时与三档标注协议已放弃。
- ❌ **任意 Go 程序可转**：import/标准库/多包/方法/泛型等仍受限，拒绝项显式报 `unsupported`。
- ❌ **继续开发**：不加新 lowering、不修 missing、不扩 278 checks。

## 五、资源回流

| 去向 | 内容 |
|---|---|
| **运行时库（33 模块）** | 维护、性能对照、文档与测试补齐 |
| **抖音应用**（`user/modules/app/douyin/`） | bug 修复、功能迭代、稳定性与 E2E |

人力从「转译器新开发」回到**库 + 抖音**两条主线；转译器仅保留历史归档，
不再占用开发资源，也不再对外承诺迁移能力。
