# 14 · 验证手册：如何证明「语义等价」

> **覆盖**：静态检查 / 单元测试 / **对照测试** / 真实场景 / demo 规范 / 断言设计 / 常见陷阱
> **判定标准**：见 [`00-method.md`](00-method.md)
> **一句话**：**「编译通过」不是验证，「两边跑出相同结果」才是验证。**

---

## 0. 验证的四层（**缺一层就不算验证过**）

| 层 | 手段 | 能发现什么 | **不能**发现什么 | 成本 |
|---|---|---|---|---|
| **L1 静态** | `dumpbin /imports`、`nm -u`、`ldd`、编译期 `static_assert` | 静态导入了 Win8+ API（**Win7 上启动即崩**）、符号缺失、布局不符 | 任何运行时语义 | 极低 |
| **L2 单测** | 每个原语一个用例 | 基本正确性、边界、死锁 | **跨平台差异**（两边都过但结果不同） | 低 |
| **L3 对照** | **同一用例两边跑、比结构化输出** | **语义差异**（返回值/边界/内容） | 性能差异 | 中 |
| **L4 场景** | ≥5 个真实场景 | 集成问题 | 极端边界 | 高 |

> **最常见的错误是只做 L2**：单测在两边都通过，于是认为「等价」——但两边的**输出可能不同**，
> 单测断言不够严就发现不了。L3 才是核心。

---

## 1. L1 静态检查（**没有 Win7 机器时唯一手段**）

### 1.1 `dumpbin /imports`（MSVC）

```cmd
dumpbin /imports Release\go2cpp_network.dll | findstr /i "WaitOnAddress GetSystemTimePrecise CreateWaitableTimerEx"
```

**判读**：
- 出现 `WaitOnAddress` → **有人在静态链接它** → Win7 上 `STATUS_ENTRYPOINT_NOT_FOUND`；
- 出现 `GetSystemTimePreciseAsFileTime` → 同上（Win8+）；
- 出现 `CreateWaitableTimerExW` → 同上（Vista+，Win7 可用，但要确认参数用的是 `HIGH_RESOLUTION`，那是 Win10 1607+）。

**这是 CI 里必须跑的**：一条 `dumpbin` 就能拦住「Win7 必崩」的提交。

### 1.2 Linux 侧 `ldd` / `nm -u`

```bash
# 未定义符号（该由谁提供）
nm -u libgo2cpp_network.so | grep -E 'pthread|epoll|io_uring'

# 动态依赖（不该出现的库）
ldd libgo2cpp_network.so | grep -vE 'linux-vdso|libc|libstdc++|libm|libgcc'
```

**用途**：确认裁剪后的模块**没有**拖入不该有的依赖（对齐项目的 `check_build_freshness.sh` 规则）。

### 1.3 编译期检查

```cpp
// 布局断言（iovec vs WSABUF 的首字段相反）
static_assert(sizeof(iovec) == sizeof(WSABUF));
static_assert(offsetof(iovec, iov_base) != offsetof(WSABUF, buf), "首字段顺序不同，禁止 reinterpret_cast");

// 类型宽度
static_assert(sizeof(SOCKET) == sizeof(std::uintptr_t), "SOCKET 是 64 位");
```

---

## 2. L2 单测：每个原语一个，**且能抓 bug**

### 2.1 好的单测长什么样

| 原语 | 测试形态 | 为什么这样设计 |
|---|---|---|
| **futex** | **死锁门禁**：单 OS 线程 + 2 个 Fiber，A 阻塞、B 唤醒，**100 ms 门禁** | 用 `std::mutex` 实现会让 A 永远无法恢复 → 超时失败；**唯一能区分真 futex 与 mutex 假装**的形态 |
| **`sendmsg` 族** | 一次发 32 包 / 一次收 32 包，**逐包逐字节校验** | 消息边界是 UDP 的核心语义 |
| **`pread`** | 并发 8 线程 × 1 万次**随机偏移**读写，结果逐字节比对 | 非原子实现会串位 |
| **睡眠** | 断言**上界**（如 50 ms 请求必须 < 60 ms 返回），**不断言精确值** | OS 调度不可控，断言精确值必然 flaky |
| **进程** | 子进程尝试读父进程的**全局变量** → 必须失败 | 证明「地址空间不共享」是设计边界 |
| **`mprotect`** | 对 `MEM_RESERVE` 内存调 `VirtualProtect` → 必须失败（`ERROR_INVALID_ADDRESS`） | 证明「必须先 COMMIT」 |

### 2.2 用「旧实现对照」证明测试有牙

**最有说服力的做法**：把**旧实现**（错误的那个）也编一份，跑同一个测试，**必须失败**。

本项目实证：
- futex 死锁门禁：新版 2000 轮零丢失；**复刻的 `std::mutex + condition_variable` 版本第 4 轮即永久挂起**。

> **没有「旧实现必须失败」这个对照，单测就可能是「跑通就算过」的空测试。**

---

## 3. L3 对照测试：**核心中的核心**

### 3.1 写法

```
同一份测试代码（不含 #ifdef），两边编译运行
→ 输出「结构化结果」（JSON / CSV / 逐行文本）
→ 对比两份输出：逐字节相同
```

**示例**（UDP 批量收发）：

```cpp
// 两边共用，无平台分支
for (int i = 0; i < 32; ++i) {
    buf[i].seq = i;
    buf[i].payload = MakePayload(i);
}
SendBatch(sock, buf, 32);
RecvBatch(sock, got, 32);
for (int i = 0; i < 32; ++i) {
    printf("pkt %d seq=%u len=%zu crc=%08x\n", i, got[i].seq, got[i].len, Crc32(got[i].data));
}
// 输出到 stdout，两边 diff
```

### 3.2 **必须**比较什么

| 维度 | 比较方式 |
|---|---|
| 返回值 / 错误码 | 相同输入 → 相同返回值（错误码要映射后比） |
| **数据内容** | 逐字节比对 |
| **消息边界** | 包数、每包长度、包序 |
| 计数（唤醒数/字节数） | 精确相等或**落在同一区间** |
| 时序约束 | 只比**上界/下界**（如「100 ms 内」），**不比精确值** |

### 3.3 **不能**比较什么

| 项 | 为什么 |
|---|---|
| 绝对时间 | 性能差异是允许的（但**必须文档化**） |
| 内存地址 / 指针值 | 无意义 |
| 线程调度顺序 | 不确定 |
| 文件系统 inode | Windows 没有等价概念 |

### 3.4 对照测试的**三种运行形态**

| 形态 | 适用 | 缺点 |
|---|---|---|
| **同一台机器（Linux）**：epoll 后端 vs 模拟的完成模型 | 早期验证 | 不能验证真 Windows 行为 |
| **Linux 真机 vs Windows 真机**（同一 commit） | 最终验收 | 需要两台机器 |
| **Linux 真机 vs Windows 交叉编译 + Wine** | 无 Windows 机器时 | Wine 的 API 覆盖不全 |

> 本项目当前：**有 Windows 真机（MSVC 14.44 + Win10）**，可以做真正的 L3。

---

## 4. L4 真实场景（用户要求 ≥5 个）

### 4.1 场景清单模板

| # | 场景 | 输入 | 期望 | 实际 | 结论 |
|---|---|---|---|---|---|
| 1 | UDP 游戏广播 | 64 客户端 × 500 包 | 全部收到、无乱序 | — | — |
| 2 | 遥测突发 | 10000 数据报 | 无丢失（或按丢失率） | — | — |
| 3 | 高并发连接 | 1000 连接（> 轮询容量） | 无饿死 | — | — |
| 4 | 文件并发读 | 8 线程 × 1 万次随机偏移 | 无串位 | — | — |
| 5 | 优雅关闭 | 进程收到终止请求 | 10 s 内退出、无资源泄漏 | — | — |

### 4.2 必须覆盖的三类

- **边界**：0 长度、最大长度、空集合；
- **错误**：连接拒绝、超时、磁盘满、权限不足；
- **并发**：多线程同时操作同一对象。

---

## 5. demo 规范（**可丢弃，不留在项目里**）

### 5.1 什么时候写 demo

**当且仅当**：某个 API 的行为**文档没写清 / 与文档不符 / 参考项目也没结论**。

### 5.2 规范

| 要求 | 说明 |
|---|---|
| **只验证一个点** | 一个 demo 回答一个问题（如「`WaitOnAddress` 比较失败时返回什么」） |
| **可独立编译** | 不依赖项目代码，`cl demo.cpp` 就能跑 |
| **输出可判定** | 打印明确结论（`fast_path_returned=TRUE err=0`） |
| **用完删除** | 结论写进文档，**代码不进仓库** |

### 5.3 本项目实证

**问题**：`WaitOnAddress` 在比较失败时返回什么？
**MSDN 说**：`FALSE` + `ERROR_NOT_FOUND`。
**demo 实测**：**`TRUE` + `err=0`**。
**后果**：实现必须**先用户态比较**，不能依赖返回值。

> 这是「四步法第 4 步（demo 验证）」价值的直接证据——**文档会错，参考项目未必覆盖，只有实测可靠**。

---

## 6. 断言设计

| ❌ 错误写法 | 为什么错 | ✅ 正确写法 |
|---|---|---|
| `assert(!crashed)` | 只能发现崩溃 | `assert(memcmp(got, expected, n) == 0)`——断言**内容** |
| `Sleep(100); assert(done)` | 时序依赖，慢机器必挂 | 用事件/条件变量等待，或**门禁超时**（100 ms 内必须完成） |
| `assert(elapsed < 10ms)` | 精确时间不可控 | `assert(elapsed >= 5ms && elapsed < 60ms)`——只断上下界 |
| `assert(count > 0)` | 太弱 | `assert(count == 32)`——精确值 |
| 只测 happy path | 漏掉错误分支 | 至少覆盖「边界/错误/并发」各一个 |

---

## 7. 常见陷阱

| 陷阱 | 表现 | 对策 |
|---|---|---|
| **flaky** | 偶发失败，重跑就过 | 门禁用时（100 ms 必须完成）；固定随机种子；串行跑共享资源的用例 |
| **假验证** | 「我这边过了」 | 给**完整命令 + 期望输出 + 实际输出**；记录 commit hash |
| **环境差异** | 两边都跑但环境不同 | 记录 OS 版本/内核/编译器版本/commit |
| **时序依赖** | 依赖 `Sleep` 时长 | 用事件/条件变量/门禁 |
| **缓存污染** | 第二次跑更快 | 每次冷启动；或明确标注「热缓存」 |
| **只测一边** | 只在 Linux 测过就提交 | **L3 对照**是必做项，不是可选项 |
| **忽略警告** | 编译通过但有警告 | MSVC `/W4`、GCC `-Wall -Wextra`；逐步收紧到 `/WX`、`-Werror` |

---

## 8. 本项目的验证清单（按章）

| 章 | 必须有的测试 | 形态 |
|---|---|---|
| `01-io-model` | 并发连接数 > 轮询容量时**不饿死** | 场景（1000 连接） |
| `02-socket` | UDP 一次发 32 包 / 收 32 包，逐字节 | L3 对照 |
| `02-socket` | `sendmsg` 多 iovec → 对端收到**一个**数据报 | L2 单测 |
| `03-file-system` | `pread` 并发 8 线程 × 1 万次随机偏移**不串位** | L2 |
| `03-file-system` | `rename` 覆盖已存在目标 + 同卷校验 | L2 |
| `04-threading` | **futex 死锁门禁**（单线程双 Fiber，100 ms） | L2 + **旧实现对照** |
| `04-threading` | `WaitOnAddress` 快速路径 0 系统调用 | demo |
| `05-time` | 睡眠**上界**（50 ms 请求 < 60 ms 返回） | L2 |
| `05-time` | 并发 `SleepNanos` **不互相取消**（静态单例的 bug） | L2 |
| `06-process` | 子进程读父进程全局变量**必须失败** | L2 |
| `07-memory` | `VirtualProtect` 对 `MEM_RESERVE` **必须失败** | L2 |
| `08-signals` | `SIGPIPE` 不杀进程（Linux）/ 无影响（Windows） | L3 |
| `15-win7-compat` | `dumpbin /imports` **无** Win8+ 符号 | L1（CI 必跑） |

---

## 9. 可直接跑的验证模板（R3 补）

> §2–§4 回答「验什么」，本节回答「**抄下去怎么跑**」：`ctest` 骨架、假验证清单、双跑脚本、
> `/proc` 类测试的替代验证。代码在 MinGW-w64 GCC 13（`x86_64-w64-mingw32-g++-posix`）与 WSL g++ 13 上过 `-fsyntax-only`。

### 9.1 `ctest` 模板：跨平台测试的 CMake 写法

三条硬要求：

1. `COMMAND` 用 **`$<TARGET_FILE:...>`**，不写裸可执行名——否则 `ctest` 按 `PATH` 找程序，旧构建产物会抢先命中；
2. 「本平台不具备此能力」必须 **`return 77`** + `SKIP_RETURN_CODE 77`，让 ctest 记 `Skipped`；
   用 `return 0` 假装跳过，会把「未实现」统计成「通过」——这是假验证的第一种形态；
3. 每个用例打 **`LABELS`**（`L1`/`L2`/`L3`/`L4` 对应 §0 四层），CI 才能分层跑、分层卡。

```cmake
# tests/CMakeLists.txt —— 与平台无关，两个平台共用同一份
enable_testing()
add_executable(test_futex_deadlock test_futex_deadlock.cpp)
target_link_libraries(test_futex_deadlock PRIVATE go2cpp_core)

# ① L2 死锁门禁：单 OS 线程 + 2 Fiber，A 阻塞、B 唤醒，100 ms 内必须完成
add_test(NAME futex.deadlock_gate COMMAND $<TARGET_FILE:test_futex_deadlock>)
set_tests_properties(futex.deadlock_gate PROPERTIES
    LABELS           "L2;unit;futex"
    TIMEOUT          10                         # 卡死由 ctest 杀，不留僵尸进程
    SKIP_RETURN_CODE 77                         # 77 = 本平台无此能力，唯一合法跳过方式
    ENVIRONMENT      "GO2CPP_TEST_SEED=12345")  # 固定种子，flaky 可复现

# ② L3 对照测试：同一份代码两边各跑一遍，输出 JSON 供 diff
add_test(NAME l3.udp_batch COMMAND $<TARGET_FILE:test_udp_batch> --emit-json)
set_tests_properties(l3.udp_batch PROPERTIES LABELS "L3;compare;udp" TIMEOUT 30)
```

```bash
ctest --test-dir build -N                              # 只列不跑：确认 77 的用例真的注册了
ctest --test-dir build --output-on-failure -L L3       # 只跑对照层
ctest --test-dir build --repeat until-fail:5 -R futex  # 连跑 5 次抓 flaky
```

### 9.2 假验证检测清单（10 条「什么不算验证」）

| # | 不算验证的写法 | 为什么不算 | 改成什么 |
|---|---|---|---|
| 1 | 只跑 happy path | 错误分支零覆盖，`errno` 映射写错也发现不了 | 每条 API 至少「边界 + 错误 + 并发」各一（§4.2） |
| 2 | 只看状态码不看内容 | 返回 32 但字节是乱的；HTTP 200 但页面是错误页 | `memcmp` 逐字节 + 消息边界（§3.2） |
| 3 | 用 Windows 上恒真的断言 | `assert(errno == EAGAIN)` 在 Windows 上永不成立（错误在 `WSAGetLastError`） | 断言**归一化后的错误码**，或断言能力位为 false |
| 4 | 断言「请求发出去了」 | 本端发送计数 ≠ 对端收到 ≠ 内容正确 | 断言**对端读到的字节**，不是本端统计 |
| 5 | 只在一台机器上跑 | 单边通过说明不了跨平台语义 | L3 对照是必做项（§3.4） |
| 6 | 跳过等于通过 | `return 0` 假跳过 → 报告全绿但什么都没验 | `SKIP_RETURN_CODE 77` + `ctest -N` 核对 |
| 7 | 重跑三次都过就宣布稳定 | 没记录次数与失败率，flaky 被平均掉 | `--repeat until-fail:N`，失败率写进报告 |
| 8 | 用 `Sleep(100)` 代替同步 | 慢机器必挂、快机器假过 | 事件/条件变量等待，或门禁超时（§6） |
| 9 | 拿旧构建产物当结果 | 源码改了但 `build/` 没重编 | 先跑 `check_build_freshness.sh`，报告里记 commit hash |
| 10 | 「我这边过了」 | 命令/输出/环境都没有，别人无法复现 | 完整命令 + 期望输出 + 实际输出 + OS/编译器/commit |

### 9.3 双跑脚本骨架：Linux 真脚本 + Windows 五个等价要点

**为什么不能共用一份**：WSL 侧能直接 `cmake && ctest`；Windows 侧没有 bash（Git Bash 的路径与编码又和
MSYS 不同），且本环境**禁止 PowerShell 实现**，所以 Windows 侧只规定「必须做的五件事」，由流水线用任意宿主语言实现。

```bash
#!/usr/bin/env bash
# tools/run_verification.sh —— WSL 侧唯一入口（set -euo pipefail 是硬要求）
set -euo pipefail
BUILD_DIR="${BUILD_DIR:-build-verify}"
COMMIT="$(git -C "$(dirname "$0")/.." rev-parse --short HEAD)"

# ① 干净配置：每次新 build 目录，杜绝半新半旧的目标文件
cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGO2CPP_BUILD_TESTS=ON
# ② 编译：失败即停（不吞编译警告）
cmake --build "$BUILD_DIR" -j"$(nproc)"
# ③ 分层跑：L1 静态 → L2 单测 → L3 对照，任一层失败不再往下
ctest --test-dir "$BUILD_DIR" --output-on-failure -L L1
ctest --test-dir "$BUILD_DIR" --output-on-failure -L L2
ctest --test-dir "$BUILD_DIR" --output-on-failure -L L3 --output-junit l3-linux.xml
# ④ 归档对照基线：结构化输出按 commit 落到固定目录，供 Windows 侧 diff
mkdir -p "artifacts/l3/$COMMIT/linux"
cp "$BUILD_DIR"/tests/*.json "artifacts/l3/$COMMIT/linux/" 2>/dev/null || true
# ⑤ 环境指纹：缺一项，报告就不可复现
{ echo "commit=$COMMIT"; uname -srm; ${CXX:-g++} --version | head -1; cmake --version | head -1; } | tee artifacts/env-linux.txt
```

**`run_verification.ps1` 的等价要点**（不给代码，只给契约）：

| # | 必须做的事 | 与 `.sh` 对应 |
|---|---|---|
| 1 | 新建独立构建目录并**完整 configure**（不复用旧 `CMakeCache.txt`） | ① |
| 2 | 调 `cmake --build`，**编译失败必须当失败**（不吞 `$LASTEXITCODE`） | ② |
| 3 | 按 `L1`/`L2`/`L3` **分层**跑 `ctest`，失败即止，导出 JUnit | ③ |
| 4 | 同一批 JSON 输出按 `<commit>` 归档到 `artifacts/l3/<commit>/windows/` | ④ |
| 5 | 打印 `OS 版本 / 编译器版本 / cmake 版本 / commit` 四项指纹 | ⑤ |

> 两侧的 `<commit>` 目录名必须相同，否则 diff 会拿错基线——这是双跑最常见的假阴性来源。

### 9.4 `/proc` 类测试的替代验证：句柄不泄漏怎么验

Linux 用 `/proc/self/fd` 数目录条目；Windows 的等价观测点是 **`GetProcessHandleCount`**
（kernel32，Win2000+，进程自身句柄数快照）：

```cpp
// 句柄泄漏门禁（Windows）。Linux 侧同一用例改用 /proc/self/fd 计数
#include <windows.h>

DWORD CountMyHandles() {
    DWORD n = 0;
    if (!::GetProcessHandleCount(::GetCurrentProcess(), &n)) return 0;  // 0 = 调用失败，不是「零句柄」
    return n;
}

const DWORD before = CountMyHandles();      // 基线：必须在被测操作之前采
for (int i = 0; i < 1000; ++i) { SOCKET s = OpenLoopback(); CloseSocket(s); }
const DWORD after = CountMyHandles();
assert(after <= before + 8);                // 容差覆盖 CRT/线程池的一次性惰性句柄
```

三条必须写进用例注释的约束：**① 容差不是放水**（`+8` 是一次性惰性句柄，`+100` 等于没测）；
**② 两侧同用例**（Linux 数 `/proc/self/fd`，两边都断言「增量 ≤ 8」）；**③ 不能只看峰值**（N=100/500/1000 各采一次拟合斜率，斜率 ≈ 0 才算过）。

---

## 10. 本章状态

| 节 | 状态 |
|---|---|
| §0 四层验证 | ✅ |
| §1 静态检查 | ✅（`dumpbin /imports` 是 Win7 的唯一静态手段） |
| §2 单测 | ✅（含「旧实现必须失败」的对照法） |
| §3 对照测试 | ✅（写什么/比什么/不比什么/三种形态） |
| §4 真实场景 | ✅（5 个场景模板 + 三类覆盖） |
| §5 demo 规范 | ✅（含 `WaitOnAddress` 的实证） |
| §6 断言设计 | ✅（五组正反例） |
| §7 常见陷阱 | ✅（七条） |
| §8 本项目清单 | ✅（按章列出必测项） |
| §9 可跑模板 | ✅（`ctest` 骨架 + 10 条假验证清单 + 双跑脚本 + 句柄泄漏门禁） |
| §11 现有测试盘点 | ✅（208 个 ctest 用例 + 484 个测试源文件实测扫描；缺口 11 个目录） |

---

## 11. 本项目现有测试盘点（R4 实测扫描）

> **扫描在 `84b980b` 上执行**（2026-11-09；`.build-pa/CTestTestfile.cmake` 生成于 15:34，HEAD 那次提交只改文档）。
> 环境：WSL Linux + GCC 13，配置 `-DGO2CPP_BUILD_TESTS=ON`。
> **口径**：「已进根 ctest」= 该目录的用例出现在 `ctest -N` 的 208 条清单里；**模块开关关闭**与**独立工程**都算「否」并注明原因——不把「代码存在」当「测试在跑」。

### 11.1 扫描命令（可一键复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ctest --test-dir .build-pa -N | grep -E '^  Test +#[0-9]+:' | wc -l    # 208（注意 <100 的编号是 "Test  #7"，两个空格）
find tests -name '*.cpp' | wc -l                                      # 484
find tests -name '*.cpp' | cut -d/ -f2 | sort | uniq -c | sort -rn    # 每目录文件数
grep -rn 'tests/json' cmake/ CMakeLists.txt                           # 0 行 = 未接线
grep -E '^GO2CPP_(WITH|BUILD)_[A-Z_]+:BOOL' .build-pa/CMakeCache.txt   # 哪些模块被开关关掉
```

### 11.2 目录清单（39 个目录 + 根入口）

| 测试目录 | 文件数 | 已进根 ctest？ | 覆盖什么 |
|---|---:|---|---|
| `tests/app` | 12 | 否（`GO2CPP_WITH_APP=OFF`） | 应用层流表、网关、实时房间、bento/http 适配 |
| `tests/bench` | 23 | 否（`GO2CPP_BUILD_BENCHMARKS=OFF`，且无 `add_test`） | 手工基准：gzip/crc、reflect、fiber vs thread、持久化 |
| `tests/bento` | 89 | 否（`GO2CPP_WITH_BENTO=OFF`） | BWE/SOCKS5/HTTP/WS/MQTT/CoAP/FEC/PMTUD/零 RTT |
| `tests/bufio` | 4 | 是 | 缓冲读写、批量、压力 |
| `tests/cache` | 14 | 是 | LRU / LRU-K / ARC / TinyLFU / 2Q / GDSF / clock |
| `tests/compress` | 9 | 是 | gzip / zlib 压缩解压 |
| `tests/concurrency` | 88 | 是 | Fiber、调度器、channel、sync、futex、timer、锁 |
| `tests/config` | 5 | 是 | 配置事务、registry、watch |
| `tests/container` | 8 | 是 | list / ring / heap / random / groupcache |
| `tests/debug` | 22 | 是 | Fiber 调试器、断点、事件、转储 |
| `tests/distributed` | 14 | 是（12 个用例） | registry / lock / election / transport / snapshot / 多进程 |
| `tests/encoding` | 8 | 是 | base64 / hex / binary / csv |
| `tests/enhanced` | 1 | 否（Python 脚本，`GO2CPP_BUILD_ENHANCED=OFF`） | 增强工具：cli / doctor / 迁移 / 回放（非 C++ 用例） |
| `tests/error` | 6 | 否（**独立工程**，自带 6 个 ctest 用例） | 错误码词表、映射、类型链、`ErrorLocal` Fiber 迁移 |
| `tests/frame` | 1 | 是 | 帧编解码 |
| `tests/go_api` | 7 | 否（`GO2CPP_WITH_GO_API=OFF`） | Go 风格 API 兼容层 |
| `tests/hash` | 6 | 是 | crc32 / md5 / sha |
| `tests/json` | 18 | 否（**未接线**：cmake 零引用） | JSON 解析、流式、数字契约、反射转换 |
| `tests/logging` | 4 | 是 | 日志缓冲、轮转、配置 |
| `tests/math` | 2 | 是 | math + rand |
| `tests/media` | 15 | 否（`GO2CPP_WITH_MEDIA=OFF`） | 音频、采集、编解码、降级、E2E |
| `tests/metrics` | 4 | 是 | metrics 与 Prometheus endpoint |
| `tests/net` | 4 | 是 | FEC controller、reorder、BWE、模拟网络 |
| `tests/network` | 30 | 是 | IO 后端、socket、连接、frame、SSE、hook |
| `tests/os` | 13 | 是 | 目录、进程、hook 冲突、监控采集 |
| `tests/p2p` | 10 | 是（7 个用例） | STUN、打洞、ICE、中继刷新、互进程 |
| `tests/path` | 2 | 是 | 路径词法、filepath |
| `tests/platform` | 1 | 否（**未接线**：cmake 零引用） | last_error / steady_clock / wake_event |
| `tests/rd_net` | 4 | 否（**独立工程**，根工程未 `add_subdirectory`） | socket / event_loop / protocol / reliability |
| `tests/reflect` | 1 | 是 | 反射编解码 |
| `tests/relay` | 10 | 是（8 个用例） | relay 管道、hub、租约、心跳、场景 |
| `tests/replay` | 11 | 是 | 录制回放 v5、资源、定时器、IO |
| `tests/resilience` | 1 | 是 | 容错 |
| `tests/rpc` | 5 | 是（4 个用例） | RPC 协议、流、WebSocket |
| `tests/scenarios` | 4 | 是（1 个用例） | channel 死锁、ctx 回滚、死锁路由、全链路 |
| `tests/storage` | 15 | 是 | KV、leveldb、memcache、队列、ORM、审计 |
| `tests/tools` | 9 | 是 | strings / strconv / fmt / errors / 时间 |
| `tests/tunnel` | 2 | 是 | 隧道 |
| `tests/windows` | 1 | 否（**未接线**：cmake 零引用） | Windows 冒烟 |
| `tests/test_main.cpp`（根） | 1 | 是 | 巨型 `go2cpp_tests` 入口（多模块共用） |

合计：**39 个目录 + 1 个根入口 = 484 个 `*.cpp`**；其中已进根 ctest 的目录占 **307 个**，未进 **177 个**（12+23+89+1+6+7+18+15+1+4+1）。

### 11.3 缺口分析

**（1）测试在仓库里，但根 ctest 完全不跑（未接线）——20 个 cpp**

| 目录 | 文件数 | 证据 |
|---|---:|---|
| `tests/json` | 18 | `grep -rn 'tests/json' cmake/ CMakeLists.txt` 零命中 |
| `tests/platform` | 1 | 同上零命中 |
| `tests/windows` | 1 | 同上零命中 |

风险是「以为有测试，其实 CI 从未执行」——`tests/json` 的 18 个文件覆盖解析、流式、数字契约、反射转换，全部空转。

**（2）模块开关关闭导致整块测试不构建——146 个 cpp**

| 目录 | 文件数 | 关闭它的是 |
|---|---:|---|
| `tests/bento` | 89 | `GO2CPP_WITH_BENTO=OFF` |
| `tests/bench` | 23 | `GO2CPP_BUILD_BENCHMARKS=OFF`（且无 `add_test`） |
| `tests/media` | 15 | `GO2CPP_WITH_MEDIA=OFF` |
| `tests/app` | 12 | `GO2CPP_WITH_APP=OFF` |
| `tests/go_api` | 7 | `GO2CPP_WITH_GO_API=OFF` |

`src/media/audio.cpp` 正是 13 章违规 #14（直调 `::dlopen/::dlsym`）与 #19（SIGPIPE 无守卫）的所在文件；开关关闭意味着这两条**永远不会被测试拦住**。

**（3）独立工程，不在根 ctest——10 个 cpp / 10 个用例**

| 目录 | 文件数 | 自带用例 | 证据 |
|---|---:|---:|---|
| `tests/error` | 6 | 6 | `tests/error/CMakeLists.txt` 注释原文：「本任务的改动边界只允许把测试放在 tests/** 下……因此这里自带一个最小工程」 |
| `tests/rd_net` | 4 | 4 | `tests/rd_net/CMakeLists.txt`：「用法（在根工程里）：`add_subdirectory(tests/rd_net)`」——根 `CMakeLists.txt` 没有这一行 |

CI 只跑根 ctest 时，这两块是盲区，必须单独 `ctest --test-dir`。

**（4）在 ctest 但覆盖薄（按 13 章 P0 对齐）**

| 模块 | 现状 | 缺什么 |
|---|---|---|
| `src/os` 进程/文件/目录层 | `tests/os` 有 13 个 cpp，但 `test_os_dir.cpp` 明确打印 SKIP | `proc.cpp`（P0-2，空 TU + 死代码）、`file.cpp`/`dir.cpp`（空 TU）、`shm.cpp`、`pty.cpp`、`mq.cpp` 无有效用例 |
| `src/network` 的 `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg` | Linux 侧有用例，Windows 路径只有静态判定 | 13 章 §6 记的「运行时仍未知」——没有 Windows demo/CI 记录 |
| `src/platform` | 1 个测试文件，且未接线 | `last_error`（WSA→errno）、`steady_clock`（QPC 单调回退）、`wake_event` 三件全无 ctest 覆盖 |

**（5）`src` 的 30 个顶层目录全部有同名 `tests` 目录**——所以「缺测试」不是缺目录，而是**缺开关、缺接线、缺 Windows 侧执行**。

### 11.4 补测试优先级（Top 5）

| 序 | 模块 | 为什么先补 | 最小动作 |
|---:|---|---|---|
| 1 | `src/platform` | 13 章每一条「近似等价」的补偿（errno 归一、QPC 单调、wake_event）都落在这三个文件，却零 ctest 覆盖 | 把 `tests/platform/test_platform.cpp` 接进 `cmake/Go2CppTests.cmake`；补 WSA→errno 表、QPC 回退、跨版本唤醒三组 |
| 2 | `src/json` | 18 个测试文件已写好，接线即可获得覆盖——投入最小、收益最大 | `add_executable` + `add_test` 接进根 ctest，先在 Linux 跑通 |
| 3 | `src/os`（`proc`/`file`/`dir`） | 13 章 P0-2；`file.cpp`/`dir.cpp` 是空 TU，进程层是死代码 | 补「子进程读父进程全局变量必须失败」「同卷 `rename` 原子」「目录 `fsync` 显式拒绝」三个用例 |
| 4 | `src/network`（`sendmsg` 族） | 13 章 P0-1；Windows 运行时零证据 | L3 对照：32 包逐字节 + `MSG_TRUNC` 归一 + 部分成功语义 |
| 5 | `src/media`（`audio.cpp`） | 违规 #14/#19 都在此文件，开关 OFF 使其永不暴露 | 打开 `GO2CPP_WITH_MEDIA` 的最小构建，或单独给 `audio.cpp` 加编译 + 行为用例 |

### 11.5 未核实项（如实标注）

- 本节只执行了 `ctest -N`（**列清单**），**没有运行** 208 个用例：「进 ctest」只证明注册，不证明通过。
- MSVC/Windows 配置未扫（`.build-p0a-win` 存在，但未确认是否为当前源码的配置）。
- `tests/enhanced` 是 Python 增强脚本（`GO2CPP_BUILD_ENHANCED=OFF`），不计入 C++ 用例统计。

### 11.3 缺口分析

**（1）测试在仓库里，但根 ctest 完全不跑（未接线）——20 个 cpp**

| 目录 | 文件数 | 证据 |
|---|---:|---|
| `tests/json` | 18 | `grep -rn 'tests/json' cmake/ CMakeLists.txt` 零命中 |
| `tests/platform` | 1 | 同上零命中 |
| `tests/windows` | 1 | 同上零命中 |

风险是「以为有测试，其实 CI 从未执行」——`tests/json` 的 18 个文件覆盖解析、流式、数字契约、反射转换，全部空转。

**（2）模块开关关闭导致整块测试不构建——146 个 cpp**

| 目录 | 文件数 | 关闭它的是 |
|---|---:|---|
| `tests/bento` | 89 | `GO2CPP_WITH_BENTO=OFF` |
| `tests/bench` | 23 | `GO2CPP_BUILD_BENCHMARKS=OFF`（且无 `add_test`） |
| `tests/media` | 15 | `GO2CPP_WITH_MEDIA=OFF` |
| `tests/app` | 12 | `GO2CPP_WITH_APP=OFF` |
| `tests/go_api` | 7 | `GO2CPP_WITH_GO_API=OFF` |

`src/media/audio.cpp` 正是 13 章违规 #14（直调 `::dlopen/::dlsym`）与 #19（SIGPIPE 无守卫）的所在文件；开关关闭意味着这两条**永远不会被测试拦住**。

**（3）独立工程，不在根 ctest——10 个 cpp / 10 个用例**

| 目录 | 文件数 | 自带用例 | 证据 |
|---|---:|---:|---|
| `tests/error` | 6 | 6 | `tests/error/CMakeLists.txt` 注释原文：「本任务的改动边界只允许把测试放在 tests/** 下……因此这里自带一个最小工程」 |
| `tests/rd_net` | 4 | 4 | `tests/rd_net/CMakeLists.txt`：「用法（在根工程里）：`add_subdirectory(tests/rd_net)`」——根 `CMakeLists.txt` 没有这一行 |

CI 只跑根 ctest 时，这两块是盲区，必须单独 `ctest --test-dir`。

**（4）在 ctest 但覆盖薄（按 13 章 P0 对齐）**

| 模块 | 现状 | 缺什么 |
|---|---|---|
| `src/os` 进程/文件/目录层 | `tests/os` 有 13 个 cpp，但 `test_os_dir.cpp` 明确打印 SKIP | `proc.cpp`（P0-2，空 TU + 死代码）、`file.cpp`/`dir.cpp`（空 TU）、`shm.cpp`、`pty.cpp`、`mq.cpp` 无有效用例 |
| `src/network` 的 `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg` | Linux 侧有用例，Windows 路径只有静态判定 | 13 章 §6 记的「运行时仍未知」——没有 Windows demo/CI 记录 |
| `src/platform` | 1 个测试文件，且未接线 | `last_error`（WSA→errno）、`steady_clock`（QPC 单调回退）、`wake_event` 三件全无 ctest 覆盖 |

**（5）`src` 的 30 个顶层目录全部有同名 `tests` 目录**——所以「缺测试」不是缺目录，而是**缺开关、缺接线、缺 Windows 侧执行**。

### 11.4 补测试优先级（Top 5）

| 序 | 模块 | 为什么先补 | 最小动作 |
|---:|---|---|---|
| 1 | `src/platform` | 13 章每一条「近似等价」的补偿（errno 归一、QPC 单调、wake_event）都落在这三个文件，却零 ctest 覆盖 | 把 `tests/platform/test_platform.cpp` 接进 `cmake/Go2CppTests.cmake`；补 WSA→errno 表、QPC 回退、跨版本唤醒三组 |
| 2 | `src/json` | 18 个测试文件已写好，接线即可获得覆盖——投入最小、收益最大 | `add_executable` + `add_test` 接进根 ctest，先在 Linux 跑通 |
| 3 | `src/os`（`proc`/`file`/`dir`） | 13 章 P0-2；`file.cpp`/`dir.cpp` 是空 TU，进程层是死代码 | 补「子进程读父进程全局变量必须失败」「同卷 `rename` 原子」「目录 `fsync` 显式拒绝」三个用例 |
| 4 | `src/network`（`sendmsg` 族） | 13 章 P0-1；Windows 运行时零证据 | L3 对照：32 包逐字节 + `MSG_TRUNC` 归一 + 部分成功语义 |
| 5 | `src/media`（`audio.cpp`） | 违规 #14/#19 都在此文件，开关 OFF 使其永不暴露 | 打开 `GO2CPP_WITH_MEDIA` 的最小构建，或单独给 `audio.cpp` 加编译 + 行为用例 |

### 11.5 未核实项（如实标注）

- 本节只执行了 `ctest -N`（**列清单**），**没有运行** 208 个用例：「进 ctest」只证明注册，不证明通过。
- MSVC/Windows 配置未扫（`.build-p0a-win` 存在，但未确认是否为当前源码的配置）。
- `tests/enhanced` 是 Python 增强脚本（`GO2CPP_BUILD_ENHANCED=OFF`），不计入 C++ 用例统计。
