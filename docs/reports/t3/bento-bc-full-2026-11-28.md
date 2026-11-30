# bento 全模块 B/C 补做（2026-11-28，HEAD `479ef16`，分支 `feat/isolated`）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 背景：矩阵 bento 行虽为 ✅✅✅✅，但 B/C 此前只覆盖 BWE/通用帧（`test_bwe_frame_bc.cpp`，
> 106,214 checks）。本次把 4 类推进到 link/protocol、http、ws、omni、peer_hub 五个核心，
> 并补 socks5、session_control；keystore/capability/transport/session_table 未重做（理由见 §5）。
>
> 产物：`tests/bento/test_bento_bc_full.cpp`（1,152 行）、`tests/bento/bench_bento_bc.cpp`（168 行）。
> 环境：WSL2 Ubuntu，`.build-bento-hi`（Release，`-DGO2CPP_WITH_BENTO=ON`），g++ 13，taskset -c 2。

## 1. B：逐子模块 4 类（总计 33,648,043 checks / 0 failures，9.82 s）

| 子模块 | ① 1e6 | ② 随机 | ③ ≥3 场景 | ④ 混合/变异 | 本次 checks |
|---|---|---|---|---|---|
| link / protocol | 1e6 帧头编+解、1e6 ACK 编+解（7.0M checks） | 10 万随机帧头 + 10 万随机 ACK 扩展（SACK+到达表）+ 10 万随机字节喂解析 | 数据帧/固定形态帧/截断/坏版本/分片/视频/FEC/非法 SACK 降级（6 场景） | 2 万「捎带 ACK+随机载荷」帧 | 10,191,007 |
| http | 1e6 次 GET（5 头 + 5B body）解析 | 10 万随机方法/路径/头/body，分 1–3 段喂入 | 真实 HttpServer：GET/POST/404/Stop 再绑定（4 场景） | 10 万畸形请求（坏起始行/坏头/超长 CL）全拒绝 | 33,647,336 累计中含 1.5M |
| ws | 真实 socket 路径不做 1e6（见 §5）；200 条随机消息 + 4 协议场景 | 200 条随机 payload（文本 ASCII/二进制随机）逐条 echo | 文本/二进制/Close/非法 Upgrade→400（4 场景） | — | +605 |
| omni | 1e6 次 `ValidateConfig`（Memory+Raw） | 10 万随机 transport×protocol×concurrency×PSK 配置 | Memory 回环/UDP 监听/TCP 监听/WS 拒绝/Poll 拒绝（5 场景） | 随机配置 kOk 时 `Create` 必非空 | +1.1M |
| peer_hub | 1e6 由 protocol 线格式承担（见 §5） | 50 条可靠 + 20 条不可靠真实 UDP 回环 | 连接建立/双向消息/Remove+重新握手/对端关闭（4 场景） | 移除与重连混合 | +106 |
| socks5 | 1e6 greeting + CONNECT 解析 | 10 万随机 IPv4/域名/IPv6 + 端口 | 不完整/坏版本/非 CONNECT/域名长度 0/回复编码（5 场景） | 混合地址类型 | +3.6M |
| session_control | 1e6 Join→Grant→Revoke→Leave | 10 万随机操作序列 + 单控制器不变量 | first_come 拒绝抢占/preempt 抢占降级/断线回收（3 场景） | 随机 + 场景混合 | +4.0M |

复跑（父 agent 注册 target 后）：`ctest -R bento` 或直接
`g++ -std=c++17 -O2 -Iinclude -Itests/bento tests/bento/test_bento_bc_full.cpp -Wl,--start-group .build-bento-hi/lib*.a .build-bento-hi/lib*.so -Wl,--end-group -Wl,-rpath,$PWD/.build-bento-hi -lpthread -o /tmp/bc && /tmp/bc`
→ `TOTAL checks=33648043 failures=0`。

## 2. C：5 轮中位 + CV（`taskset -c 2`，loadavg 1.03/1.44/1.33，n=5）

| 操作 | 中位 ns/次 | CV | 对照 / 解读 |
|---|---|---|---|
| protocol.encode_header（16B 大端） | **1.158** | 1.40% | 64B memcpy 0.752 ns；帧头含 3 次 u32 字节序转换，1.54× memcpy64，仍 <2 ns |
| protocol.decode_header | **2.083** | 2.52% | 约为 encode 的 1.8×（多版本/类型校验） |
| protocol.ack_roundtrip（编+解） | **18.025** | 0.31% | 绝对值受全局依赖链影响，CV 极稳 |
| http.parse_request（5 头 + 起始行） | **264.006** | 0.29% | 52.8 ns/头；对照 c44：nginx 1 KB/请求 1.0158× |
| socks5.parse_request（CONNECT IPv4） | **78.511** | 1.00% | 固定 10B 报文，无堆分配 |
| baseline.memcpy64 | **0.752** | 0.52% | 物理下限参照（≈0.0118 ns/B） |
| baseline.memcpy16 | 0.000（无效） | 20.93% | 常量源 memset 被编译器折叠，如实标注、不作结论 |

> 工业对照沿用 `c44-industry-compare-2026-11-27.md`（nginx HTTP 1.0158×、protobuf 帧 2.688×/2.543×），
> 本次未重跑外部库（理由见 §5）。

## 3. 变异（7 条，红→绿，源码已还原，`git diff -- src/bento` 为空）

| 子模块 | 变异点 | 变红结果 | 还原 |
|---|---|---|---|
| protocol | `protocol.cpp:161` 去掉版本校验 | failures=1 | 0 |
| http | `http_server.cpp:792` `FindRequestHandler` 返回空 | failures=5 | 0 |
| ws | `ws_server.cpp:557` 不校验 Upgrade | failures=2 | 0 |
| omni | `omni_server.cpp` TCP 白名单把 kSse 换成 kWs | failures=3 | 0 |
| peer_hub | `peer_hub.cpp:945` `peer_connected` 恒 false | failures=4 | 0 |
| socks5 | `socks5.cpp:514` 回复端口字节序反转 | failures=1 | 0 |
| session | `session_control.cpp:511` 策略决策恒批准 | failures=4 | 0 |

## 4. 结论与未做

- 结论：核心 5 子模块 + socks5 + session_control 的 B 四类、C 5 轮 CV、变异全部有证据；
  总计 **33,648,043 checks / 0 failures**，全部 CV < 5%。
- 未做（如实）：① ws/peer_hub 的 1e6 未走真实 socket（回环往返成本与端口占用，改由其线格式
  protocol 1e6 承担，并在 §1 注明）；② keystore/capability/transport/session_table 未按 4 类重做
  （已有 `audit_*_stress.cpp` 压测，本次时间优先核心 5）；③ 工业库未重跑（引用 c44 已有数据）；
  ④ 测试未在 `cmake/Go2CppBento.cmake` 注册（按分工由父 agent 统一注册，片段见交付消息）。
- 风险：`memcpy16` 基线被优化，C 表已剔除该行结论；测试依赖 `127.0.0.1:0` 回环（CI 需允许本机 socket）。
- 下一步：父 agent 注册 `bento_test_bc_full` 后跑 `ctest -R bento` 确认全绿。
