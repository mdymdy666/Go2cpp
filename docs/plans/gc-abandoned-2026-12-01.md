# 放弃 GC 方向 · 收口决策（2026-12-01）

> 用户决策：「太难了，放弃」。
> 本文记录**放弃什么、保留什么、边界在哪**，并把此前三份 GC 文档标记为历史。

## 一、放弃

| 项 | 状态 |
|---|---|
| **GC 运行时**（自研保守标记-清除、`g2c_gc` 模块） | ❌ **放弃** |
| **所有权推断**（全自动 GC→非 GC） | ❌ **放弃** |
| **三档分类器 + 标注协议**（`//go2cpp:rc/weak/move`） | ❌ **放弃** |
| **Boehm GC 对照实验** | ❌ 不做 |
| **`Scheduler::ForEachFiber`**（为 GC 根集而加） | ❌ 不因 GC 而加 |

**理由**（已在 `gc-transpilation-decision-2026-12-01.md` 论证）：
1. 工业界无「GC→非 GC」完备实现；
2. 所有权推断不可判定，误判 = UAF；
3. GC 运行时工程量大（根集/Fiber 栈/保守扫描/调优），收益不确定；
4. 投入产出比不划算。

## 二、保留（转译器的真实定位）

**定位**：**「Go 值语义子集 → C++」**——只转译**不需要 GC** 的代码。

| 能转（值语义） | 不能转（拒绝，`unsupported`） |
|---|---|
| 基本类型、string、切片、map（**按值**） | **裸指针 `*T`**（含 `&x` 逃逸） |
| struct（值、字段、方法，值接收者） | **闭包捕获指针**（捕获值可以） |
| goroutine + chan（**传值**） | **跨 goroutine 共享指针** |
| select、sync、context、time | **接口动态分派**（`interface` 方法）、`reflect` |
| 标准库（fmt/strings/strconv/errors/math/url/filepath/os） | `unsafe`、`cgo`、`plugin` |
| http/tcp（值语义 handler） | `new(T)` 返回的裸指针、`&T{}` 逃逸 |

**判定原则**：**能证明「不需要堆分配或堆对象生命周期可静态确定」就转；否则拒绝。**

## 三、对现有 205 checks 的影响

| 项 | 影响 |
|---|---|
| 现有 205 checks | **不变**（它们本就是值语义/chan 传值/无指针逃逸） |
| 新增负向测试 | `testdata/neg_pointer/`（`p := &T{}; use(p)`）→ 必须报 `unsupported: pointer escape` |
| `testdata/neg_closure_ptr/` | 闭包捕获指针 → `unsupported` |
| 文档 | `README.md` 的「已支持」表去掉「GC/所有权」，加「值语义子集 + 指针拒绝」 |

## 四、历史文档状态

| 文档 | 状态 |
|---|---|
| `gc-memory-model-spec-2026-12-01.md` | **作废**（分类表保留作参考，标注「已放弃」） |
| `gc-transpilation-decision-2026-12-01.md` | **保留**（记录「为什么工业界做不到」的证据） |
| `embrace-gc-decision-2026-12-01.md` | **作废**（保留作「曾评估过」的记录） |
| 本文件 | **生效** |

## 五、后续（线 B 的收口任务）

1. **实现「指针拒绝」**：在 `lower.go` 的 `UnaryExpr(&)`、`StarExpr(*T)` 处报 `unsupported: pointer`（带 `file:line`）；
2. **补负向测试**：`testdata/neg_pointer/`、`neg_closure_ptr/`、`neg_iface_method/`；
3. **更新 `README.md`** 的支持矩阵（值语义子集 + 明确拒绝项）；
4. **跑 `run_golden.sh`**（应仍 205+，新增负向用例）；
5. **不做**任何 GC/所有权相关工作。

## 六、一句话

**转译器定位收口为「Go 值语义子集 → C++」：能证明不需要堆生命周期管理的就转，指针/逃逸/接口动态/reflect 一律 `unsupported`。GC 方向正式放弃。**
