# 「死代码」盘点记录（2026-11-10）

> **用户规则（最高优先级）**：「**除了明确了新旧替换的，都不删**」+「replay 是其他项目需要的，不要删」。
> **结论**：本文件是**盘点记录**，**A 类删除数 = 0**——**盘点 ≠ 删除**。

---

## 0. 允许删除的（唯一条件：**明确的新旧替换**）

| 文件 | 新实现 | 状态 |
|---|---|---|
| `include/go2cpp/tools/error.hpp`（353 行） | `include/go2cpp/error/legacy.hpp`（26 个调用方已全部迁移） | ✅ 已删（`649f74e`） |
| `include/go2cpp/error/compat.hpp`（158 行） | 旧体系删除后**桥接层失去意义**，2 个调用方已改 | ✅ 已删（`649f74e`） |
| `include/go2cpp/core/status.hpp`（22 行） | **用户明确说「status 删掉」** | ✅ 已删（`0bdd31c`） |
| `include/go2cpp/tools/json.hpp`（1193 行） | `include/go2cpp/json/`（`Document`/`Parser`，**arena + 扁平池**） | ⏳ 迁移中（`go2cpp::Json` 已 110 → 16 处） |

---

## 1. 误删事故（**已全部恢复**）

`e1cfab5a`**[subagent id，非 commit]** 用「`git grep` 0 引用」判定 9 个头为死代码并删除，**但它的 grep 只覆盖 `src/`**，
**漏了 `include/`/`tests/`/`user/`/`benchmarks/`，以及子目录 `CMakeLists.txt`**（`tests/error/CMakeLists.txt`
注册的 `error_enhanced_test` 就是活引用）。**删掉后编译直接失败**。

| 文件 | 行数 | 恢复 |
|---|---:|---|
| `include/go2cpp/bento/error/bridge.hpp` | 359 | ✅ |
| `include/go2cpp/error/legacy_code.hpp` | 296 | ✅ |
| `include/go2cpp/json/stream.hpp` | 441 | ✅ |
| `include/go2cpp/logging/redact.hpp` | 261 | ✅ |
| `include/go2cpp/media/avi.hpp` | 454 | ✅ |
| `include/go2cpp/rd_net/reliability.hpp` | 179 | ✅ |
| `include/go2cpp/rpc/rpc.hpp` | 22 | ✅ |
| `include/go2cpp/concurrency/singleflight.hpp` | 286 | ✅ |
| `include/go2cpp/concurrency/sync.hpp` | 21 | ✅ |

**教训（写进死代码清理规范）**：
1. **`git grep` 必须覆盖五个目录**（`include/ src/ tests/ user/ benchmarks/`），**不能只查 `src/`**；
2. **必须查三种写法**：`"go2cpp/x/y.hpp"`、`<go2cpp/x/y.hpp>`、裸 `y.hpp`；
3. **必须查子目录 `CMakeLists.txt`**（`tests/*/CMakeLists.txt` 可能注册了独立测试工程）；
4. **「只在文档里被引用」不算死**——文档描述的 API 是公开契约；
5. **删之前先 `cl.exe`/`g++` 编一次确认**，不能只靠 grep。

---

## 2. 重扫结果（**五目录 + 三写法 + 子目录 CMake**）

### 2.1 三写法全 0 命中 = **3 个**

| 文件 | 行数 | 说明 |
|---|---:|---|
| `include/go2cpp/encoding/encoding.hpp` | 38 | 可能是「聚合转发头」 |
| `include/go2cpp/socket_stream.hpp` | 3 | **根转发头** |
| `include/go2cpp/myendian.hpp` | 3 | **根转发头** |

> **按用户规则**：**这 3 个也不删**——「根转发头」是项目目录约定（`include/go2cpp/x.hpp` → `x/y.hpp`），不是死代码。

### 2.2 「`src` + `include` 直接 include 为 0」= **44 个**，其中 **17 个被构建单元间接引用（活）**

`logging/rotate`、`net/simulated_network`、`bento/error/bridge`、`error/legacy_code`、`bento/reflect/bind`、
`rd_net/reliability`、`frame/error_bridge`、**`json/view`**（被根转发头 `json.hpp:9` 引用）、
`network/http2/fiber_transport`、`reflect/frame_codec`、`reflect/reflect`、`time.hpp`、`fd_manager`、
`resilience/resilience`、`debug.hpp`、`fmt.hpp`、`hash/sha512`（经 `hash_test_support.hpp` → 注册的 `go2cpp_hash_test`）。

**其余 27 个**：仅被**未注册测试**引用或仅文档提及——**按用户规则全部不删**。

### 2.3 16 个「文件名在头文件里 0 引用」的 `.cpp`

**9 个「真死」全部在 CMake 构建目标内**（无法在不改 CMake 的前提下删）：
`p2p/{turn_server,turn_client}` → `Go2CppP2P`；`compress/{deflater,inflater}` → `Go2CppModules`；
`network/address_resolve` → `Go2CppModules` + `Go2CppNetAddr`；`media/{codec_delta,capture_x11,capture_synthetic}` → `Go2CppMedia`；
`distributed/coordinator_snapshot` → `Go2CppDistributed`。

**7 个正常**：`os/proc_win.cpp`、`network/io_backend_wsa_poll.cpp`、`network/hook_win32_stub.cpp`、
`concurrency/context_backend_win32.cpp`（**Windows 专用**）+ `tunnel/{client,server}_main.cpp`（**main**）。

### 2.4 TODO / XXX / 未实现

| 标记 | 数量 | 性质 |
|---|---:|---|
| **`TODO`** | **24 行** | **全部是 `TODO(loose-api)` 标记**（tunnel/frame/relay/platform）——**这是设计标记，不是债务** |
| `XXX` | 3 处 | `XXXXXX` 临时文件模板 / `\uXXXX` 文档示例 |
| 「未实现」 | 53 处 | **骨架边界声明**与 `kUnimplemented` 错误码——**不是债务** |

**可改范围内真 TODO = 0 个。**

---

## 3. `os/error_bridge.hpp` 的归宿（**已接线，不删**）

**背景**：我（父 agent）在 `5f1c70c` 提交了这个 613 行的桥接，但**当时 0 引用**——**是我漏了接线**。

**现在已接线**：`include/go2cpp/os/os.hpp:62` 有 `#include "go2cpp/os/error_bridge.hpp"`（工作树改动），
另有 `tests/os/test_os_error_bridge.hpp` 单测（**276 checks / 0 failures**）。

**结论**：**C 类公开 API，保留**。

---

## 4. 最终结论

| 类 | 数量 | 动作 |
|---|---:|---|
| **A 类（真死，可删）** | **0** | **不删**（用户规则：只删新旧替换） |
| **B 类（新旧替换）** | **4** | 3 已删 + 1 迁移中（`tools/json.hpp`） |
| **C 类（公开 API / 根转发头）** | **17 + 3** | **保留** |
| **D 类（未注册测试 / 文档引用）** | 27 | **保留** |
| **E 类（CMake 构建目标内）** | 9 个 `.cpp` | **保留**（删要改 CMake） |
| **误删已恢复** | 9 | ✅ |

**A 类删除数 = 0。本文件是盘点记录，不是删除记录。**


> **2026-11-11 可核实性标注（已更正）**：本页（及 `AUDIT-LOG.md`）引用的
> `e1cfab5a`、`9ab08991` **不是 commit hash，是执行该任务的 subagent session id**
> （对应 `死代码清理 49 头 16 cpp`、`全文档交叉检查` 两个子任务）。
>
> 上一轮我曾误标为「hash 已失效」——那是因为 `git cat-file -t` 对 non-hash 字符串
> 必然返回 `Not a valid object name`，我**把「查不到」当成了「不存在」**。
> 这两个 id 记录的是「哪个 agent 做的」，**无法也无需用 git 核实**；
> 要核实结论本身，请看它们改动的代码，而不是找 commit。
