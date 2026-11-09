# 调研：错误体系三套并存 + `#44` Json 析构性能（2026-11-10，只读）

> 来源：`deff133e` 的只读调研（`g++13.3 -O2` 绑核实测 + 全仓 grep）。
> **结论摘要**：
> - **A（错误体系）实为三套**：`frame::Error`（struct 值类型，不继承）、
>   `go2cpp::error::Error`+`ErrorPtr`（抽象接口）、`tools/error.hpp` 旧 `ErrorPtr`。
>   推荐 **C（并存 + `inline ToErrorPtr`，约 30 行 / 8 码映射 / 0 改调用点）**。
> - **B（`#44`）实测是 `+25%` 不是 `+44%`**：现状 1809 ns vs 无用户析构 1452 ns；
>   方案 A（`~Json` 移出 header）**反而慢 59% 且破坏 header-only**；
>   真正能修的是 `B-min`（`array_t` 换自定义容器），**收益上限 -20%**。
>   建议 **D 维持现状**（P2 + 非热路径），要动先 `B-min` PoC。

---

# Go2Cpp 前置调研（A 错误体系 / B #44 flat_array_1000）

基线：HEAD cbdb69a9，WSL 真树 /UserData/CodexWorkSpace/Go2cpp，g++ 13.3.0 -O2，taskset -c 2。全程只读，未改仓库。

## A：frame::Error vs error::ErrorPtr

### 事实（grep/源码）
- frame::Error 是 **struct 值类型**（frame_codec.hpp:147-160：ErrorCode + std::string + Ok()/Clear()），**不继承** go2cpp::error::Error，无 vptr。
- 任务里的 grep class Error 在 frame/ 下 0 命中，因为它写的是 struct Error（grep 陷阱）；enum ErrorCode 有 8 个码（:125-135）。
- go2cpp::error::Error 是抽象接口（error.hpp:105-170，5 个纯虚 + 默认实现），ErrorPtr = shared_ptr<const Error>（:89），ErrorCode 16 种语义码。
- 无 to_error_ptr / ToErrorPtr（全仓 grep 0）；头文件 §5 的桥接方式是 go2cpp::NewError(err.message)，**丢掉错误码**。
- 项目实为三套：frame::Error（值）、go2cpp::error::Error+ErrorPtr（类型链）、go2cpp::Error/ErrorPtr（tools/error.hpp 旧 Go 风格，compat.hpp 已有 ToLegacy/FromLegacy）。

### 使用面（实际计数）
- frame::Error 全仓 25 行：src/tunnel/mux.cpp 5、src/rpc/client.cpp 2、src/rpc/server.cpp 2、tests 10、头文件注释 6。
- frame 目录用 ErrorPtr：0 处代码（仅 3 行注释）。
- frame_codec.cpp 里 ErrorCode 23 处；全仓 frame::ErrorCode 5 处；测试断言 .code 共 66 处。

### 方案对比
| 方案 | 做法 | 改动量 | 风险 |
|---|---|---|---|
| A 统一 ErrorPtr | 删 frame::Error，出参改 ErrorPtr | 约 100 处（25 引用 + 23 码 + 66 断言 + 6 私有签名） | 破坏 frame 公开 API；帧层每次错误多一次堆分配 |
| B 继承 Error | 值类型 + vptr，实现 5 个虚函数 | 约 15 处定义，但 Error* 出参无法直接转 ErrorPtr | 伪统一：要么退化成 A，要么保留值语义带 vptr |
| C 并存+桥接 | 加 inline ErrorPtr ToErrorPtr(const frame::Error&) | 1 个文件约 30 行（8 码映射），调用点 0 改 | 两套码需映射（3 个畸形码进 FormatError/CorruptionError） |
| D 维持现状 | 已在头文件 §5 写明 | 0 | 用户要记两套 |

推荐 **C**：项目已有 compat.hpp 先例；frame 是零依赖字节层（连 error.hpp 都不 include），错误不在热路径但值类型零分配是它的定位；A 的 100 处改动和 B 的伪统一都不划算，调用方真正需要的是能并入统一体系，桥接函数正好保住分类。

## B：#44 flat_array_1000 +44%

### 现状
- array_t = std::vector<Json>（json.hpp:112），object_t = std::map（:113）。
- ~Json() 在 :206，GO2CPP_JSON_ALWAYS_INLINE；标量快路径是 index() 比较后 return，容器走 DestroyContainerSlow（:729，NOINLINE，64 层预算，超预算 DrainDeepTree :829）。
- json.hpp 明确 header-only（:31-32），无对应 .cpp；src/json/ 下只有 core + 7 个 .cpp，没有 json.cpp。

### 实测（1000 个 int64 元素的 vector 构造+析构，ns/次，5 轮/3 轮中位）
| 变体 | 做法 | 中位 | 相对现状 |
|---|---|---|---|
| base（现状） | always_inline ~Json | 1809 | — |
| a（方案 A） | ~Json 移到 .cpp（out-of-line） | 2875 | **+59%（更慢）** |
| c（对照） | ~Json() = default（无用户析构） | 1452 | -20% |

即：现状相对无用户析构是 +25%（记录是 +44%，本机已压掉一部分）；**方案 A 不但修不了，还再慢 59%**——因为 out-of-line 变成每个元素一次 call（1000 次），而 base 是内联循环。

header-only 破坏已实测：移出后不链接该 TU 即报 undefined reference to go2cpp::Json::~Json()，出现在 ~vector<Json>、reserve、_M_realloc_insert 三处。

### 方案对比
| 方案 | 做法 | 改动量 | 预估收益 |
|---|---|---|---|
| A 移出 header | 新增 src/json/json.cpp + CMake | 3 处文件，所有 include 者必须链接 | 实测 -59%（负收益），且破坏 header-only → 否决 |
| B 自定义容器 | array_t 换 JsonArray（析构 out-of-line，整数组一次 call） | array_t 30 处 + object_t 35 处 + 新容器类转发 | 可回到 ~1452（-20%），保留深树安全 |
| B-min | 只换 array_t，object_t 不动 | 约 30 处 | 同上（数组是问题场景） |
| C 特化 vector | 标准库不允许 | — | 不可行 |

### 推荐
**现在选 D（维持现状）**：B 是唯一能修的路（out-of-line 粒度从「每元素一次」变成「每数组一次」），但收益上限只有 ~20%，且只影响 JSON DOM 构造/析构（debug/CLI/bench 场景，非热路径）；改动 30 处公开类型别名 + 新容器 + .cpp + CMake，与 P2 不符。
若后续要做，按 B-min 先 PoC，用本报告 bench 作验收：base 1809 → 目标 ≤1500 ns。
不要做 A：实测负收益且破坏 header-only。

## 只读确认
HEAD cbdb69a9 未变；git status 与开工前完全一致（2 个既有 M + 3 个既有 ??，均非本次产生）。
