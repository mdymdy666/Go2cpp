# p2p 模块 A3 性能基准报告（STUN / TURN / ICE / 打洞 · 对 Pion STUN）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **日期**：2026-11-14（取证 16:12–16:35，Asia/Shanghai）
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2 ext4；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **HEAD**：`b207fc5`（`docs(longrun): 97 彻底收尾计划`）。该提交只新增 `docs/longrun/97-final-plan.md`：
  `git diff --stat 6427d4e..HEAD -- src/p2p include/go2cpp/p2p` 为空，**p2p 生产源码与任务给定基准 `6427d4e` 完全一致**
- **构建**：独立目录 **`.build-f18-p2p`**，`Release`，`-DGO2CPP_P2P_TESTS=ON`（未改任何生产代码）
- **被测对象**：`libgo2cpp_p2p.so` —— `StunClient`/`StunServer`、`RelayClient`/`RelayServer`、
  `IcePairController`、`P2PChannel`、STUN 线格式编解码
- **对照物**：**Pion STUN v3.1.7**（Go，`github.com/pion/stun/v3`，经 goproxy.cn 下载成功）；
  **libwebrtc 的 ICE / coturn / stunserver / aiortc 均不可用**（§5 如实清单）
- **范围**：只跑基准与测量；本报告、`tests/bench/a3_p2p_bench.cpp`、`cmake/Go2CppA3Bench.cmake` 的 p2p 段
  是本次写入。**未 commit**。`cmake/Go2CppA3Bench.cmake` 里另有一段并行 agent 的 `a3_bento_bench` 注册
  （工作区未提交改动，非本次内容）

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 样本窗口 | 0.1–1 s | STUN 每轮 **0.09–0.14 s**（6000 次）；TURN 中继 **0.50–0.53 s**、直连 0.11–0.12 s、Allocate 0.12 s；ICE 每轮 **0.19–0.20 s**；codec 每轮 0.22–0.23 s；punch 为事件型（直连每轮 1.21 s、中继 9 ms，见 §3 注） | ✅ |
| 5 轮 CV | < 5% | STUN **2.347%** / 参照 3.036%；TURN 中继 **1.828%** / 直连 3.785%、Allocate **0.996%**；ICE **0.759%**；punch 直连 0.057% / 中继 3.793%；codec parse 2.637%、build 0.578%；Pion 2.541% / 0.565% | ✅（punch 中继首测 6.880% → 加样本重测 3.793%，见 §4.4） |
| 绑核 | `taskset` | 全部 `taskset -c 2`；实测 `Cpus_allowed_list: 2` | ✅ |
| 同窗口 A/B | 同一次运行内交替 | ①STUN 往返 vs 裸 UDP echo（**同进程**交替，奇偶轮换序）；②TURN 中继 vs 直连（**同进程**交替）；③go2cpp vs Pion（**进程级**交替 5 轮，语言不同无法同进程） | ✅（ICE 无第二实现，不做 A/B） |
| 工业实现对照 | ≤ 1.1× | **STUN 解析 1.229×（对 Pion，未达标）**；STUN 构造 **0.0589×**（达标）；**ICE/TURN 无对照物**（libwebrtc ICE、coturn 不可用）→ 只记录绝对值，**不可判** | **部分不达标 / 部分无对照不可判** |
| RSS / 数据量 | ≤ 1.5 | 进程 RSS **1.0096×**（STUN 基准进程 4220 KB vs 裸 echo 参照进程 4180 KB）；线上数据量 **1.0449×**（TURN 中继 64,200,000 B / 载荷 61,440,000 B） | ✅ |
| 指令数 | 记录 | `libgo2cpp_p2p.so` **97,915** 行（objdump）；解析 **116 Ir/op**、构造 **134.7 Ir/op**、ICE 收敛 **19,616 Ir/建立**、STUN 往返 **15,218 Ir**（callgrind） | ✅ 已记录 |

**一句话**：p2p 的**往返路径**（STUN 14.99 µs、TURN 中继 42.48 µs、ICE 收敛 0.97 µs）5 轮 CV 全部 <4%，
绑核、RSS（1.01×）、数据量（1.04×）均达标；**与 Pion 的工业对照只在 STUN 编解码层面可做**——解析
**慢 22.9%（1.229×，未达 1.1× 门槛）**，构造快 17.0×（0.0589×，含 Pion 的两次分配 + `crypto/rand`）。
**ICE 候选对收敛、TURN 中继/Allocate、打洞成功率没有工业对照物**（环境无 libwebrtc ICE / coturn），
只做代码级与绝对值记录，**不判定**——**没有编造任何对照数字**。

## 1. 环境

| 项 | 值 |
|---|---|
| 内核 | `Linux 6.6.87.2-microsoft-standard-WSL2`（x86_64，PREEMPT_DYNAMIC） |
| CPU | AMD Ryzen 9 8945HX（12 vCPU，Zen4） |
| 频率控制 | 不可用（WSL2 无 `cpufreq`） |
| 负载 | 测量期间 `load average 1.19–1.83`（12 核，低负载） |
| 编译器 | g++ 13.3.0（Ubuntu 24.04）、CMake 3.28.3、valgrind 3.22.0 |
| 对照链 | Go 1.27.1 + `github.com/pion/stun/v3 v3.1.7`（`pion/transport v4.1.0`、`pion/logging v0.2.4`） |
| 绑核 | `taskset -c 2`（实测 `Cpus_allowed_list: 2`）；STUN/TURN 的服务端线程与客户端同进程，共享核 2 |
| 构建 | `.build-f18-p2p`，`Release`，`-DGO2CPP_WITH_MEDIA=OFF -DGO2CPP_WITH_APP=OFF -DGO2CPP_WITH_BENTO=OFF` |

> STUN/TURN 的服务端是**同进程内的线程**（`StunServer`/`RelayServer` 各起 poll 线程），与客户端一起被绑到核 2；
> 一次往返包含两次线程唤醒，因此绝对值（14–42 µs）高于「客户端与 echo 在同线程顺序收发」的直连对照（9.6 µs）。
> 同窗口 A/B 的两侧在同核、同进程、同窗口内交替，比值可抵消这类系统开销。

## 2. 构建与运行命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 配置与构建（A3 独立构建目录，不触碰 .build-a3 等他人目录）
cmake -B .build-f18-p2p -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_MEDIA=OFF -DGO2CPP_WITH_APP=OFF -DGO2CPP_WITH_BENTO=OFF \
      -DGO2CPP_P2P_TESTS=ON
cmake --build .build-f18-p2p --target a3_p2p_bench -j8

# 2) 五个场景（全部绑核 2）
taskset -c 2 .build-f18-p2p/a3_p2p_bench --bench stun  --rounds 5 --iters 6000  --size 128
taskset -c 2 .build-f18-p2p/a3_p2p_bench --ref-echo   --rounds 5 --iters 6000  --size 128
taskset -c 2 .build-f18-p2p/a3_p2p_bench --bench turn  --rounds 5 --iters 12000 --alloc-iters 3000 --size 512
taskset -c 2 .build-f18-p2p/a3_p2p_bench --bench ice   --rounds 5 --iters 200000
taskset -c 2 .build-f18-p2p/a3_p2p_bench --bench punch --rounds 5 --attempts 20
taskset -c 2 .build-f18-p2p/a3_p2p_bench --bench stun-codec --rounds 5 --iters 10000000

# 3) 工业对照：Pion STUN v3（对照程序在 /tmp，不进仓库）
mkdir -p /tmp/pionprobe && cd /tmp/pionprobe
go mod init probe
GOPROXY=https://goproxy.cn,direct go get github.com/pion/stun/v3@latest   # v3.1.7
# 把 pion_bench.go（§10）放进来后：
go build -o pion_bench .
taskset -c 2 ./pion_bench --rounds 5 --iters 10000000 --resp-hex \
  010100182112a4420102030405060708090a0b0c002000080001329a5e12a44300010008000113887f000001

# 4) 同窗口交替（进程级）：C++ 一轮 + Pion 一轮 × 5
for i in 1 2 3 4 5; do
  taskset -c 2 .build-f18-p2p/a3_p2p_bench --bench stun-codec --rounds 1 --iters 10000000 | grep ROUND
  taskset -c 2 /tmp/pionprobe/pion_bench --rounds 1 --iters 10000000 --resp-hex <同上 hex> | grep ROUND
done

# 5) 指令数
objdump -d .build-f18-p2p/libgo2cpp_p2p.so | wc -l
objdump -d .build-f18-p2p/a3_p2p_bench | wc -l
valgrind --tool=callgrind --callgrind-out-file=/tmp/a3-p2p/cg.codec \
    .build-f18-p2p/a3_p2p_bench --bench stun-codec --rounds 1 --iters 100000
valgrind --tool=callgrind --callgrind-out-file=/tmp/a3-p2p/cg.ice \
    .build-f18-p2p/a3_p2p_bench --bench ice --rounds 1 --iters 20000
valgrind --tool=callgrind --callgrind-out-file=/tmp/a3-p2p/cg.stun \
    .build-f18-p2p/a3_p2p_bench --bench stun --rounds 1 --iters 300
callgrind_annotate --inclusive=yes /tmp/a3-p2p/cg.codec | grep 'PROGRAM TOTALS'
```

原始输出：`/tmp/a3-p2p/{stun,ref-echo,turn,ice,punch-retest,codec,pion,ab-codec}.log`。

## 3. 场景定义

| 场景 | 负载 | 每轮样本 | 口径 |
|---|---|---|---|
| **P1 STUN 往返** | 自建 `StunServer`（127.0.0.1:0）+ `StunClient::Exchange`（40 B Binding Request → 44 B Success Response），×6000 | 0.09–0.14 s | ns/往返（构造 + sendto + 收包 + 解析 + `GetMappedAddress`） |
| **P1 参照物** | 同 size（128 B）裸 UDP echo 往返（同进程线程 echo、同窗口交替） | 0.09–0.14 s | ns/往返（无 STUN 协议处理） |
| **P1b STUN 编解码** | 44 B 响应 `ParseStunMessageView`+`GetMappedAddress`；40 B 请求 `BuildBindingRequestWire`；各 ×10,000,000 | 0.11–0.12 s/项 | ns/op（纯 CPU、无 socket） |
| **P2 TURN 数据面** | 两个 `RelayClient` 各 Allocate，512 B 载荷 A→B→A（经 `RelayServer` 转发），×12000 | 0.50–0.53 s | ns/往返（含 16 B 中继头 + 端点编码 + 两次用户态转发） |
| **P2 直连参照** | 同 size 512 B，两个裸 UDP socket 直接往返，×12000 | 0.11–0.12 s | ns/往返（无中继） |
| **P2b TURN Allocate** | `RelayClient::Allocate`→`Release` 串行，×3000 | 0.12 s | ns/Allocate（控制面一次请求-响应） |
| **P3 ICE 收敛** | 8 条候选对（4 local × 8 remote，每个 remote 唯一）→ `ActivateChecklist`→逐条 `NextChecklistCheck`/`OnCheckSent`/`OnCheckSucceeded` →`EvaluateNomination`→`Select`，×200,000 | 0.19–0.20 s | ns/建立（纯决策逻辑，无 socket） |
| **P4 打洞建链** | `P2PChannel` 双端 + `LoopbackSignaling`，`GatherCandidates`+双线程`Connect`；直连（host 候选）与中继（TURN 候选）两条路径，每轮 20 次 | 直连 1.21 s / 中继 9 ms | ms/建链（中位）+ 成功率 |

> **punch 的窗口口径**：一次建链就是一个样本（事件型），不是吞吐循环。直连每轮 20×60.7 ms ≈ 1.21 s，中继每轮
> 20×0.45 ms ≈ 9 ms（累计 100 次 45 ms）。中继路径单次仅 ~0.45 ms，**这是候选集差异**（中继只有 1 条候选对、
> 第一轮检查即成功；直连 host 候选多、按 `check_interval=50 ms` 节奏推进），**不代表中继比直连快**。

## 4. 5 轮原始数据

### 4.1 P1 STUN 往返 vs 裸 UDP echo（同进程同窗口交替，6000 次/轮）

| 轮 | go2cpp STUN ns/往返 | 裸 UDP echo ns/往返 |
|---|---|---|
| 1 | 14728.838 | 14251.784 |
| 2 | 15618.646 | 15227.906 |
| 3 | 14994.839 | 14379.255 |
| 4 | 14884.676 | 14291.228 |
| 5 | 15525.348 | 15196.602 |
| **中位** | **14994.839** | **14379.255** |
| **CV** | **2.347%** | **3.036%** |
| **比值（STUN/裸 UDP）** | **1.0428×** | 1.00 |

- 30,000/30,000 次往返全部成功（`ok=30000`，服务端 `requests=30000 / responses=30000`）；
- STUN 协议处理开销 = 14.99 µs − 14.38 µs ≈ **0.62 µs/往返（+4.3%）**，其余是两次线程唤醒 + 两次 syscall。

**独立参照进程（RSS 对照用，6000 次/轮）**：15090.354 / 15449.986 / 16292.208 / 15313.242 / 14330.660；
中位 **15313.242 ns**，CV **4.125%**。

### 4.2 P2 TURN：中继 vs 直连数据面（同进程同窗口交替，512 B × 12000/轮）

| 轮 | 中继 ns/往返 | 直连 ns/往返 |
|---|---|---|
| 1 | 44221.636 | 9922.944 |
| 2 | 42329.810 | 10351.026 |
| 3 | 42483.240 | 9623.649 |
| 4 | 41949.662 | 9390.215 |
| 5 | 42767.427 | 9371.295 |
| **中位** | **42483.240** | **9623.649** |
| **CV** | **1.828%** | **3.785%** |
| **比值（中继/直连）** | **4.4145×** | 1.00 |

- 120,000/120,000 次往返全部成功；
- 中继每往返多出：2 次客户端→服务器、2 次服务器→对端 socket 转发、2 次中继头编解码 + 端点编解码。
  **4.41× 是中继数据面的固有代价**（用户态单线程转发），不是协议 bug。

### 4.3 P2b TURN Allocate 往返（3000 次/轮）与 P3 ICE 收敛（200,000 次/轮）

| 轮 | Allocate ns/次 | ICE 收敛 ns/建立 |
|---|---|---|
| 1 | 40352.479 | 966.275 |
| 2 | 39630.353 | 969.270 |
| 3 | 40634.528 | 969.790 |
| 4 | 40569.726 | 987.230 |
| 5 | 40763.054 | 972.163 |
| **中位** | **40569.726** | **969.790** |
| **CV** | **0.996%** | **0.759%** |

- Allocate 15,000/15,000 次成功；ICE 1,000,000/1,000,000 次「8 对收敛 + 提名 + 选中」成功
  （`ok=200000`/轮，无一次状态机未收敛）；
- ICE 一次「建立」= 8 次 `AddPair` + 8 轮 checklist 检查 + 1 次提名 + 1 次选中，折合 **121 ns/候选对**。

### 4.4 P4 打洞建链：直连 vs 中继（20 次/轮，5 轮 = 100 次/路径）

| 轮 | 直连 中位 ms/建链 | 中继 中位 ms/建链 | 直连成功 | 中继成功 |
|---|---|---|---|---|
| 1 | 60.780 | 0.481 | 20/20 | 20/20 |
| 2 | 60.703 | 0.438 | 20/20 | 20/20 |
| 3 | 60.779 | 0.446 | 20/20 | 20/20 |
| 4 | 60.717 | 0.462 | 20/20 | 20/20 |
| 5 | 60.709 | 0.434 | 20/20 | 20/20 |
| **中位** | **60.717** | **0.446** | **100/100（100.0%）** | **100/100（100.0%）** |
| **CV** | **0.057%** | **3.793%** | — | — |

- **首测（5 次/轮）中继 CV 6.880%**（0.527/0.530/0.605/0.497/0.516），超过 5% → 按 A3 要求**加样本重测**：
  每轮 20 次（100 次/路径），CV 降到 **3.793%**，中位 0.446 ms。重测后直连 CV 0.057%、中继 3.793% 均达标；
- 回环环境**没有 NAT**：成功率 100% 只说明「同机双通道 + 中继转发路径可用」，**不能外推到公网 NAT 打洞**（§9）。

### 4.5 P1b STUN 编解码：go2cpp vs Pion（进程级同窗口交替，10,000,000 次/项）

| 轮 | go2cpp 解析 ns/op | Pion 解析 ns/op | go2cpp 构造 ns/op | Pion 构造 ns/op |
|---|---|---|---|---|
| 1 | 23.093 | 18.466 | 32.553 | 554.290 |
| 2 | 22.558 | 18.349 | 32.643 | 551.429 |
| 3 | 21.848 | 19.001 | 32.234 | 559.333 |
| 4 | 22.319 | 17.868 | 32.788 | 550.341 |
| 5 | 23.563 | 17.908 | 32.679 | 554.648 |
| **中位** | **22.558** | **18.349** | **32.643** | **554.290** |
| **CV** | **2.637%** | **2.541%** | **0.578%** | **0.565%** |
| **比值（go2cpp/Pion）** | **1.229×** ❌ | 1.00 | **0.0589×** ✅ | 1.00 |

- 50,000,000/50,000,000 次解析/构造全部成功；
- **顺序批次复核**（go2cpp 5 轮一批、Pion 5 轮一批，不交替）：go2cpp 解析 23.483 ns（CV 3.558%）、
  Pion 解析 17.940 ns（CV 3.26%）→ **1.309×**；构造 32.218 vs 557.737 ns → 0.0578×。
  两次独立取证的结论一致：**解析 1.23–1.31×（未达标），构造 0.058–0.059×（达标）**。

## 5. 工业对照：Pion 可用，libwebrtc ICE / coturn 不可用

| 对照物 | 可用性 | 处理 |
|---|---|---|
| **Pion STUN v3.1.7**（Go） | ✅ 可用 | `GOPROXY=https://goproxy.cn,direct go get github.com/pion/stun/v3@latest` 成功；用它做 **STUN 编解码**工业对照（§4.5） |
| **libwebrtc 的 ICE** | ❌ 不可用 | 系统只有 `libwebrtc_audio_processing.so.1`（WebRTC 的**音频处理**库，不含 ICE/STUN）；无 `/usr/include/webrtc`、无 `libwebrtc.so`；源码需 depot_tools + 数小时构建，超出时间盒 → **标注不可用，不编数字** |
| **coturn / turnserver** | ❌ 未安装 | `command -v turnserver` 为空 → TURN 无工业对照 |
| **stunserver（RFC 5780 工具）** | ❌ 未安装 | 同上 |
| **aiortc** | ❌ 未安装 | `python3 -m pip show aiortc` → not found |

**对照结论**：
- **STUN 解析：1.229×（对 Pion），超过 1.1× 门槛 → 未达标**（顺序批次复核 1.309×，同向）；
- **STUN 构造：0.0589×，达标**——但注意这不是同算法对照：go2cpp 用**用户态 CSPRNG**
  （`src/p2p/random.cpp`）+ 栈缓冲**零分配**；Pion 用 `crypto/rand`（`getrandom`）+ `MustBuild` 分配 20 B +
  `Add(SOFTWARE)` 再增长到 40 B。**0.0589× 不能解释为「go2cpp 的编码算法快 17 倍」**，它是两条 API 路径的
  端到端差异；
- **ICE / TURN / 打洞：无工业对照物**，只给代码级与绝对值（§4.2–4.4），**不做 1.1× 判定**。

## 6. 指令数（静态 + callgrind 动态）

| 指标 | 值 | 命令/来源 |
|---|---|---|
| `libgo2cpp_p2p.so` 静态指令行数 | **97,915** | `objdump -d .build-f18-p2p/libgo2cpp_p2p.so \| wc -l` |
| `a3_p2p_bench` 静态指令行数 | **7,734** | `objdump -d .build-f18-p2p/a3_p2p_bench \| wc -l` |
| STUN 解析动态指令数 | **116 Ir/op** | callgrind：`ParseStunMessageView` 11,600,000 ÷ 100,000 |
| STUN 构造动态指令数 | **134.7 Ir/op** | callgrind：`BuildBindingRequestWire` 13,473,159 ÷ 100,000 |
| STUN 往返动态指令数 | **15,218 Ir/往返** | callgrind 总计 4,565,320 ÷ 300（含两次 syscall 模拟） |
| ICE 收敛动态指令数 | **19,616 Ir/建立** | callgrind 总计 392,315,242 ÷ 20,000 |
| 其中 `NextChecklistCheck` | 209,221,098 Ir（**53.33%**） | 含每次调用的 `order` vector 分配 + `stable_sort`（排序三函数合计 ~30%） |
| 其中 `AddPair` | 64,763,416 Ir（16.51%） | 8 个 pair 的注册与优先级计算 |
| 其中 `OnCheckSent` / `OnCheckSucceeded` | 42,560,000 / 45,280,000 Ir（10.85% / 11.54%） | 各 8 次/建立 |
| `Select` + `EvaluateNomination*` | **21,340,000 Ir（5.44%）** | `Select` 7,940,000 + `EvaluateNomination` 7,660,000 + `EvaluateNominationLocked` 5,740,000 |

- 解析 116 Ir vs Pion 的 18.3 ns：go2cpp 单位 op 指令数不高，但 **22.6 ns/op 对应约 26 条指令/ns** 的 IPC
  水平并不算差——差距更可能来自分支/内存访问模式；本次只测不改，未做指令级根因定位；
- ICE 收敛的 **53% 指令花在 `NextChecklistCheck` 的临时 vector + `stable_sort`**（每次调用重新排序 8 条 pair），
  这是「A3 只测不改」清单里最明确的一个优化点（§9）。

## 7. RSS 与数据量

RSS 口径：`/proc/self/smaps_rollup` 的 `Rss:`（进程退出前读取）。每个场景独立进程、独立 5 轮。

| 进程 | VmHWM | smaps Rss | 比值 |
|---|---|---|---|
| STUN 基准（含 `StunServer` 线程 + echo 线程 + 客户端） | 4224 KB | **4220 KB** | **1.0096×** |
| 裸 UDP echo 参照（`--ref-echo`，同二进制、无 p2p 协议逻辑） | 4224 KB | 4180 KB | 1.00 |
| TURN 基准（3 个 RelayClient + 5 个 UdpTransport） | 4736 KB | 4784 KB | —（无同语义对照进程） |
| ICE 基准 | 4224 KB | 4300 KB | — |
| punch 基准（含 RelayServer + 200 次通道建链） | 5120 KB | 4996 KB | — |
| codec 基准 | 4096 KB | 4164 KB | — |

| 数据量口径 | wire 字节 | 载荷字节 | 比值（≤1.5） |
|---|---|---|---|
| **TURN 中继往返**（512 B 载荷，120,000 次往返） | **64,200,000**（每包 16+3+4+512 = 535 B，双向） | **61,440,000**（每往返 1024 B） | **1.0449×** ✅ |
| STUN Binding Request | 40 B（20 B 头 + 4 B TLV 头 + 20 B SOFTWARE 含填充） | 20 B（最小 STUN 头） | 2.0×（协议必需头为分母，仅记录） |
| STUN Binding Success Response | 44 B（20 头 + 12 XOR-MAPPED + 12 MAPPED） | 20 B | 2.2×（同上，仅记录） |

- **RSS 比 1.0096×**：p2p STUN 进程只比「裸 UDP echo 参照进程」多 40 KB（协议栈 + STUN 服务器线程），达标；
- **数据量比 1.0449×**：中继只多 4.49% 线上字节（16 B 头 + 7 B 端点编码），达标；STUN 的 40/44 B 是协议本身
  的绝对字节，没有同语义对照物，**不作为 1.5× 判定的分子**（如实列出）。

## 8. 未达标项与原因（如实清单）

| # | 项 | 数据 | 原因 / 下一步 |
|---|---|---|---|
| 1 | **STUN 解析 1.229×（对 Pion）** | 22.558 vs 18.349 ns/op（顺序批次 23.483 vs 17.940 = 1.309×） | 未达标（>1.1×）。callgrind：`ParseStunMessageView` 116 Ir/op；Pion 的 `Decode` 只扫描一遍属性并复用切片。**A3 只测不改**，建议下一步用 perf 看分支/缓存未命中，再决定是否减少逐字节校验或属性二次扫描 |
| 2 | **ICE / TURN / 打洞无工业对照** | — | 环境无 libwebrtc ICE、无 coturn/stunserver/aiortc（§5）；只做代码级（中继 vs 直连 4.41×）与绝对值记录，**不判定**，未编造对照数字 |
| 3 | **punch 中继首测 CV 6.880%** | 0.527/0.530/0.605/0.497/0.516 ms | 单次建链是事件型样本，5 次/轮太少 → **已重测**（20 次/轮 ×5 轮 = 100 次），CV **3.793%**、中位 0.446 ms；重测数据入表（§4.4），首测数据保留在此 |
| 4 | **回环无 NAT，打洞成功率不可外推** | 直连/中继均 100/100 | 本机回环上双方都无 NAT，成功率只证明「建链路径可用」；公网 NAT 场景需要 `network namespace + nftables` 模拟（本次未做，见 §10 限制） |
| 5 | **ICE 收敛 53% 指令用于每次重排** | `NextChecklistCheck` 209,221,098 Ir | 每次调用分配 `order` vector 并 `stable_sort` 8 条 pair。**A3 只测不改**；建议把排序结果缓存到 pair 集合变更时（`AddPair`/状态变化）再失效 |
| 6 | **Pion 对照是进程级交替** | — | 语言不同无法同进程交替；已用「C++ 1 轮 + Pion 1 轮 ×5」与「各 5 轮整批」两次取证，结论同向（1.229× / 1.309×） |

## 9. 复现清单与已知限制

| 文件/命令 | 说明 |
|---|---|
| `tests/bench/a3_p2p_bench.cpp` | 唯一基准源码（`--bench stun\|stun-codec\|turn\|ice\|punch`、`--ref-echo`） |
| `cmake/Go2CppA3Bench.cmake` | 目标注册（p2p 段；同文件另有并行 agent 的 bento 段，未提交） |
| `/tmp/a3-p2p/*.log` | 各场景原始输出（stun/ref-echo/turn/ice/punch-retest/codec/pion/ab-codec） |
| `/tmp/pionprobe/pion_bench.go` | Pion 对照程序（不进仓库；`go build` 产出 `pion_bench`） |
| `/tmp/a3-p2p/cg.*` | callgrind 数据 |

限制：
1. WSL2 无锁频；所有场景单线程（除服务端 poll 线程与 punch 的双 Connect 线程），CV 反映调度与回环噪声。
2. STUN/TURN 的服务端与客户端同进程、同核（`taskset -c 2`），往返包含两次线程唤醒；绝对值不能与
   「独立进程 server + 客户端」直接比，同窗口 A/B 的比值才是有效结论。
3. 回环无 NAT：打洞成功率 100% 不代表公网 NAT 穿透率；未做 `network namespace + nftables` 的受限锥形/
   对称 NAT 模拟（需要 root 与额外脚本，超出本次时间盒）。
4. Pion 只对照了 **STUN 编解码**（纯 CPU、同一份 44 B 响应字节），没有对照 ICE agent / TURN 服务器；
   Pion 的 `pion/ice` 是完整 agent（含 socket 与定时器），与本模块的「决策层」不是同一抽象层。
5. TURN 对照用的是本仓库的**简化中继协议**（`relay_protocol.hpp`），不是 RFC 5766 的完整 TURN；
   `turn_rfc.cpp` 的标准 TURN 路径未纳入本次基准。
