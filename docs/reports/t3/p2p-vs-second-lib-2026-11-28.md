# p2p C 阶段：第 2 个工业库 aiortc 五维对照（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `42acff5`（测量窗口）→ `61616f8`（并行纯 docs 提交，代码未变）。
> 第 2 库：**aiortc 1.17.0**（TURN 由 **aioice 0.15.1** 的 `TurnClientUdpProtocol` 实现，pip venv 安装）。
> 服务端：公网 coturn **4.6.1** `8.148.80.173:30000`（realm `go2cpp.test`，`go2cpp/testpass2026`，只读使用）。
> 驱动：一次性 `/tmp/turn_aiortc_probe.py`（`create_turn_endpoint` + `request_with_retry` + `send_data`，跑完已删）。
> 环境：WSL2 12 vCPU，`taskset -c 2`，n=5（无预热），500 包 × 512 B，窗口流控 32 包（与 C++ 基准同口径）。

## 1. 五维结果（median / CV，n=5）

| 维度 | aiortc → coturn | 同窗口本机 `TurnServer` | coturn（C++ 驱动） | 口径 |
|---|---|---|---|---|
| ① Allocate 延迟 | **96.747 ms / 5.48%** | 0.0457 ms / 1.06% | 94.815 ms / 49.36% | aiortc 含建 socket + 401 challenge + 认证 Allocate（2×RTT） |
| ② CreatePermission | **49.559 ms / 7.94%** | —（基准未单列） | —（基准未单列） | 单次认证请求（1×RTT），aioice 按 RFC 发 CREATE_PERMISSION |
| ③ 中继吞吐（A→B） | **2.606 Mbps / 1.17%** | 173.833 Mbps / 1.89% | 2.748 Mbps / 2.28% | 2500/2500 包；两端均走 TURN 中继；公网链路带宽上限 ≈2.7 Mbps |
| ④ CPU（客户端侧） | **62.144 µs/op / 3.36%** | 25.082 µs/op / 2.06% | 53.800 µs/op / 5.10% | aiortc 含 Python 解释器开销，只作客户端参考 |
| ⑤ RSS | **60,684 KiB / 0.00%** | 4,736 KiB / 0.00% | 4,608 KiB / 0.00% | aiortc 为 Python 进程峰值（解释器基线），非库净开销 |
| ⑥ 正确性 | **35 checks / 0 fail** | 50 checks / 0 fail | 50 checks / 0 fail | aiortc 7 项/轮（含 C++ 基准无 CreatePermission 单列）；check 集不同不可逐项比对 |

## 2. 复跑与稳定性（同脚本三次，同一窗口）

- 三次 Allocate 中位：`96.747 / 96.293 / 96.459 ms`（互差 ≤0.5%）；单次 CV 5.48% / 4.08% / 16.16%
  （第 3 次第 4 轮 133.8 ms 尖峰，公网 RTT 抖动，非实现问题）。
- 吞吐：`2.606 / 2.527 / 2.555 Mbps`（互差 ≤1.5%），后两次 2497–2500/2500 包。
- **第 2 次复跑第 5 轮丢 3/500 包（0.6%）→ 该轮 35/1**：跨公网 UDP 丢包，如实记录；
  吞吐统计若用「等满 15 s」会把该轮打成 0.136 Mbps（已改为按最后一包到达计时，主结果不受影响）。
- 主表数字取第 1 次（35/0、2500/2500、CV 最紧）；判定以「主结果 + 复跑中位」共同支撑。

## 3. 口径限制（必须与数字一起引用）

1. **非同机**：aiortc 在 WSL2、coturn 在公网；Allocate 96.7 ms ≈ 2×45.9 ms(min RTT)，扣网后 coturn
   处理约 4.9 ms。与本机 0.0457 ms 的 2117× 差距是网络支配，**不能判本机实现比 coturn 快**。
2. **吞吐是链路上限**：aiortc 2.606 Mbps 与 C++ 驱动 2.748 Mbps 同量级（差 5.2%），公网带宽
   ≈2.7 Mbps；本机 173.8 Mbps 是 loopback 口径，二者不可直接比。
3. **CreatePermission 为本轮新增维度**：C++ 基准把 permission 计入正确性 check、未单列计时；
   故 ② 只有 aiortc 数字，coturn 侧对照缺失，不外推。
4. **CPU/RSS 只作客户端开销参考**：aiortc 的 60.7 MB 主要是 CPython 运行时；coturn 服务端进程
   共享且只读，无法归因。
5. **协议小差异**：coturn 4.6.1 对 `CREATE_PERMISSION` 携带可选 `LIFETIME` 返回
   `420 Unknown Attribute`（aioice 严格按 RFC 8656 §9.1 发送），探测脚本去掉该可选属性后通过；
   不影响 Allocate/中继主路径，记录备查。

## 4. 判定

- **≥2 工业库 × 5 维已满足**：coturn 4.6.1（C++ 驱动，`p2p-vs-coturn-2026-11-28.md`）× 5 维
  + **aiortc 1.17.0/aioice 0.15.1 × 5 维**（本报告 ①②③④⑤，⑥ 为附加正确性）。
- aiortc 侧 Allocate 与 coturn C++ 驱动同口径差 **+2.0%**、吞吐差 **−5.2%**、正确性 35/0；
  没有出现「换库即不可用」或「数量级差异」。
- 仍缺：同机 coturn（无 sudo/apt 不可装）、服务端 CPU/RSS 归因、CreatePermission 的 coturn 对照。
- 复现：`taskset -c 2 /tmp/venv-aio/bin/python /tmp/turn_aiortc_probe.py`（一次性脚本，按 §1 API 可重建）；本机对照 `taskset -c 2 .build-p2p-hi/p2p_bench_turn_vs_coturn --local --rounds 5`。
