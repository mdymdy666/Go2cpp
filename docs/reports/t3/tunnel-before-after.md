# tunnel 修复前后对比（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`；
> `git log -1` = **0ad8c14**（2026-11-22 19:22，≥ d7d1725；写作期间 HEAD 从 d7d1725 前进两次）。只读核对 src/include，只写本文件，未 commit。
> **证据边界**：A/B/C 压测绑定 `64c1cd5` + 工作树快照 `8afe70`（构建 19:11:46，结果 JSON 19:15）；HEAD 在 19:20/19:22 追加
> 安全批 1（`ee7117b`：T-01 + 强制 token + 禁顶替 + 连接/注册上限）与 Linux TLS（`0ad8c14`），**未在 0ad8c14 上复跑 A/B/C**。
> 172/172 复测用 19:11 二进制，`client.cpp` 自 `64c1cd5` 起未变，结论对 HEAD 仍成立。`00-OVERVIEW` 无 tunnel 段（grep 0 命中）。

## 1. 一页对比表

| # | 项 | 修复前 | 修复后 | 证据 |
|---|---|---|---|---|
| 1 | HEAD/304 流泄漏（T-01） | 50 个 HEAD 保持连接：t=10/30/60/100s **closed=0/50**，server 恒定 **307 线程/57 fd**，100s 零释放 | streams **恒 0**（0/10/30/60/90/120s 与 +2s 全 0）；fd/线程 **7/7**；50/50 200，EOF 中位 **0.0s** | 前：`tunnel-audit.md` T-01；后：`tunnel-stress.md` §2；修复已提交 **ee7117b**（server.cpp +477）；A 场景实测于 8afe70 |
| 2 | 1000 并发（T-02） | 214×200 + 121×503 + 665 重置 = **21.4%**（300/500 并发 42.7%/25.6%） | **2999/3000 = 99.97%**（300/500 均 100%）；唯一 1×503 为 `max_connections=1000` 边界，0 重置/超时 | 前：`tunnel-audit.md` §2/T-02；后：`tunnel-stress.md` §3；commit **64c1cd5** |
| 3 | max-streams 默认 | client **128** / server **256**（不一致，客户端先拒） | 两端统一 **1024**（`kDefaultMaxStreams`：protocol.hpp:93、server.hpp:97、client.hpp:80） | commit **64c1cd5**；`--help` 已同步（server_main.cpp:98，ee7117b） |
| 4 | 超限行为 | 超 `limit+32` 直接 `stream->Close()`（RST、无 503）；300 并发 **172 个超限仅 19 个拿到 503** | 一律 **503** + `go2cpp_tunnel_client_streams_rejected_total` 指标 + 限速 WARN；CLOSE 前等 peer_closed ≤200ms 防 overtake | HEAD client.cpp:683-751（64c1cd5）；172/19 见 client.cpp:724；**本轮复测（19:2x，`.build-stress` 19:11，client.cpp 与 HEAD 相同，300 并发/上限 128）：200×128 + 503×172，0 重置/异常 = 172/172** |
| 5 | 易用性 | 两个裸二进制 + **8 个必填参数**（audit §4）+ 无 launcher，门禁单跑必红 | **一条命令** `python3 tests/tunnel/run_pair.py`（自动发现 build/端口、内置 target、curl 验证、清理）；Linux 2/2、MinGW 2/2、MSVC 6/6 launcher rc=0 | commit **0891cb9**；`tunnel-quickstart.md` §1；`tunnel-pair.md` §3；HEAD 版 `run_pair --tls` PASS（0ad8c14） |
| 6 | 文档矛盾 | flags(2/4)、队列 256/512 KiB、90s「自动释放」、max-streams 256/128、quickstart 无入口、C21 错记 | **6 条逐条核实**；修正 **4 文件**（tunnel.md、mingw-remaining-6.md、task4-phase3-report.md、tunnel-doc-fixes.md）**+103/−13**；tunnel.md 顶部/§4.1 链 quickstart | commit **10c2cc8**；`tunnel-doc-fixes.md` |
| 7 | 安全（4 P0） | S-01 控制/数据/公网全明文；S-02 默认 token 空=无鉴权；S-03 同名子域可顶替；S-04 HELLO 明文 token | **部分修（已进 HEAD）**：S-02 空 token 拒绝启动、S-03 同名注册拒绝 + `session_id` 绑定数据连接（**ee7117b**）；S-01 Linux 控制/数据链路 TLS 透明层已 PASS（net.cpp +784，TLSv1.3，明文探测被拒，**0ad8c14**）。**未修**：Windows TLS 未实现；public 端口仍明文 http；S-04 协议仍明文 token（仅 Linux TLS 链路保护） | `tunnel-security.md`（b56ed59）；`tunnel-tls.md` §5（d8f6574）；commit **ee7117b**/**0ad8c14**；最小闭环 **6–9 人日** |
| 8 | 仍未修 | T-03 `Spawn()` catch 静默丢 task；T-04 每流 ~6 线程；T-08 client RSS 不归还；T-05 Windows raw 无 idle 看门狗 | 同左：T-04 1000 并发峰值 **4633 线程/518.2MB**（基线 4705/497），client **4659 线程/478.6MB**；T-08 client RSS 停 **135.5MB**；T-05 本轮未覆盖；T-03 未改 | `tunnel-stress.md` §1/§3/§6；`tunnel-audit.md` T-03/T-04/T-05/T-08 |

**计数**：8 个对比项 = **6 项已修/已落地**（#1–#6，均已在 HEAD）+ **1 项部分修**（#7 安全：S-02/S-03 已修、S-01 Linux 已修、Windows/public/S-04 未修）+ **4 个未修子项**（#8）。

## 2. 给其他项目的答复模板（4 句）

> ① 现在能用在低并发演示/内网：一条 `python3 tests/tunnel/run_pair.py` 即可（Linux/MinGW/MSVC 均 PASS），HEAD/304 流泄漏已归零，1000 并发 99.97%。
> ② 我们修了流泄漏、并发、max-streams 不一致、超限静默断流和「一条命令」入口，文档矛盾也逐条核过。
> ③ 生产还差安全：4 个 P0 中 token 必填、禁顶替已修，Linux TLS 已落地并 PASS；Windows TLS、public 明文、协议层明文 token 未修，最小闭环 6–9 人日。
> ④ 建议集成方式：先用「一条命令 + 显式 `--token`」做内网/演示，TLS 落地前不要暴露公网；安全 P0 合并进主干后按 quickstart §3 上 VPS。

## 3. 复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp                 # 不是 E:\... 旧副本
cmake -S . -B .build-stress -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C .build-stress tunnel-server tunnel-client bench_tunnel
python3 tests/tunnel/run_pair.py --build-dir .build-stress   # 一条命令：200 + 404 透传
./.build-stress/bench_tunnel 5 4                             # 数据面 1472 请求 / 0 失败 / 1.25×
# A/B/C 压测：临时脚本 .dsh_tmp/tunnel_stress.py（验证后已按约定清理；重建规则见 tunnel-stress.md §1/§6）
python3 .dsh_tmp/tunnel_stress.py --scenario all
```

- 报告：`docs/reports/t3/tunnel-audit.md`（前）、`tunnel-stress.md`（后）、`tunnel-security.md`、`tunnel-doc-fixes.md`、`tunnel-tls.md`（已提交 d8f6574）。
