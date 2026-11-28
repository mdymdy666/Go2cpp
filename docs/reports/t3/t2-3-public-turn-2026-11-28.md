# T2-3 公网 TURN 实测：客户端 400 互操作缺陷修复（2026-11-28）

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

## 未做 / 风险

- 未验证公网数据面（CreatePermission/Send-Data）与 438 nonce 轮换的长期行为；仍只支持 UDP transport。
- 风险：首包多一次 401 往返（+1 RTT），符合 RFC 且与 coturn/pion 行为一致；本机 `unauthorized_requests` 断言不受影响。
- 回滚：还原上述 3 个文件（未提交，工作区改动）；独立构建目录 `.build-turn` 可整目录删除。
