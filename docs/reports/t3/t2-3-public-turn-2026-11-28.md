# T2-3 公网 TURN 实测：客户端 400 互操作缺陷修复（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 基线：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated` @ `f1edeeb`（验证时；当前 HEAD `5ea2320` 为他人的 webrtc demo 提交，未触及 p2p/turn）；独立构建 `.build-turn`（Release，`GO2CPP_P2P_TESTS=ON`）。
- 服务端：`8.148.80.173:7443`，coturn 4.6.1，realm=`go2cpp.test`，user=`go2cpp`/pass=`testpass2026`（`lt-cred-mech` + `fingerprint`）；**只读使用**，未改配置/装包。
- 服务端自测（已有现场）：`turnutils_uclient -u go2cpp -w testpass2026 -p 7443 -y 127.0.0.1` → 20/20 消息、0 丢包。

## 复现

- `/tmp/turn_probe 8.148.80.173 7443` → `ALLOCATE_FAIL: Allocate 被拒绝: 400 Bad Request`（稳定复现）。
- `strace -e sendto -xx` 抓首包：88 字节 = USERNAME + REALM + REQUESTED-TRANSPORT(17, 4B) + LIFETIME(600) + MESSAGE-INTEGRITY，**无 NONCE**；属性顺序与 M-I HMAC 输入/头长回填均符合 RFC 5389 §15.4，先排除 M-I 计算错误。

## 根因（互操作）

`TurnClient::Allocate` 用 `can_sign = !m_realm.empty()`：配置了 realm 后**首包即带 M-I**，但此时还没有 NONCE。RFC 5766 §4 要求客户端先发无凭据请求，从 401 的 REALM/NONCE 学习后再带 M-I；coturn 4.6.1 对「带 M-I 但缺 NONCE」直接回 **400 Bad Request**（不是 401/438），客户端把 400 当终态失败。

对照实验（Python 独立构包，排除库编码因素）：裸 Allocate → 401；USERNAME+REALM 无 M-I → 401；USERNAME+REALM+LIFETIME+M-I 无 NONCE → **400**（带/不带 LIFETIME 均 400）。即 400 的触发条件就是「M-I 存在但 NONCE 缺失」。

## 修复

- `src/p2p/turn_rfc.cpp:2196`：`can_sign = !m_realm.empty() && !m_nonce.empty()`。未学齐 NONCE 时首包发裸请求（无 USERNAME/REALM/M-I），401 学习后带 M-I 重发，后续每轮同样只在两者齐备时签名。
- `include/go2cpp/p2p/turn_rfc.hpp:490-497` 注释改为「首包总是无凭据」；`tests/p2p/test_turn_permission.cpp:622-624` 注释同步（断言仍 5 次：alice/bob 在该断言之后才发起）。

## 验证（@ f1edeeb + 工作区）

- 公网 probe：`ALLOCATE_OK relayed=8.148.80.173:55792 mapped=211.69.128.42:58076 lifetime=600` → `REFRESH_OK lifetime=600` → `RELEASE_OK`（复跑多次 OK，relay 端口不同）。
- 本机回环：`.build-turn` 下 `ctest -R 'p2p|turn'` → **12/12 100%**（含 turn_allocate、turn_permission、p2p_cross）。
- 变异：① long-term key 少一个冒号 → probe `ALLOCATE_FAIL: 401 Unauthorized`（红）；还原 → `ALLOCATE_OK`（绿）；② `can_sign` 退回旧逻辑 → probe `400 Bad Request`（红，精确复现原缺陷）；还原 → 绿。

## 数据面（CreatePermission + Send/Data indication 回环，2026-11-28 补测 @ ed0f2f5）

- 拓扑：本机 WSL 的 `TurnClient`（UDP transport 绑定 `0.0.0.0:0`——绑定 `127.0.0.1` 时无法发往公网）→ 公网 `8.148.80.173:7443`；peer 为**服务器本机**的临时 UDP echo（`python3 /tmp/turn_echo_server.py 19001`，绑定 `0.0.0.0:19001`，原样回显并写 `/tmp/turn_echo.log`），目标取服务器内网 IP `172.18.0.83:19001`（coturn `relay-ip=172.18.0.83`，同机转发不依赖 NAT hairpin）。
- probe：`/tmp/turn_data_probe.cpp`（链 `.build-p204/libgo2cpp_p2p.so`，`-Iinclude -L.build-p204 -lgo2cpp_p2p`）→ `Allocate` → `CreatePermission(172.18.0.83:19001)` → `SendTo(peer, "TURN-DATA-PROBE-001")` → peer 回显 → `RecvFrom`。
- 结果（绿，两次复跑一致）：
  `ALLOCATE_OK relayed=8.148.80.173:56097 mapped=211.69.128.42:42303 lifetime=600` →
  `PERMISSION_OK target=172.18.0.83:19001` → `SEND_OK bytes=19` →
  `RECV_OK from=8.148.80.173:19001 bytes=19 payload=TURN-DATA-PROBE-001` → `ROUNDTRIP_OK`。
- peer 侧独立证据：`/tmp/turn_echo.log` 记录 `recv from 172.18.0.83:56097 b'TURN-DATA-PROBE-001'`——源端口等于本次 allocation 的 relay 端口，载荷逐字节一致；另一轮为 `172.18.0.83:64395`（对应 `relayed=...:64395`）。
- 变异（红 → 绿）：把 `CreatePermission` 目标改为未授权 IP `172.18.0.99:19001`，`SendTo` 仍发往真实 peer `172.18.0.83:19001` → `RECV_FAIL n=0`（服务端按 permission 静默丢弃，peer 日志无新记录）；还原 `172.18.0.83` → `ROUNDTRIP_OK`。
- 未测：permission 300 s 过期后的静默丢包（按计划本轮不测，太慢）；`BindChannel`/ChannelData 路径未覆盖（本轮走 Send indication / Data indication）。
- 基线：`8818e65` 对 `src/p2p/turn_rfc.cpp` 只改 `can_sign` 一行与注释，未触及数据面；库 mtime 早于该提交，但 `ALLOCATE_OK` 已实测证明其含此修复。

## 未做 / 风险

- 数据面已测公网 UDP 往返（见上节）；**未测** permission 300 s 过期、ChannelBind/ChannelData 路径与 438 nonce 轮换的长期行为；仍只支持 UDP transport。
- 风险：首包多一次 401 往返（+1 RTT），符合 RFC 且与 coturn/pion 行为一致；本机 `unauthorized_requests` 断言不受影响。
- 回滚：还原上述 3 个文件（未提交，工作区改动）；独立构建目录 `.build-turn` 可整目录删除。
