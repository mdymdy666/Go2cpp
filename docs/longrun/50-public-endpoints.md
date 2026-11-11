# 公网测试资源（用户提供，2026-11-12）

> 用途：大任务 1（公网相关模块）与大任务 2（WebRTC/公网穿透）的**真实验收环境**。
> 规则：只做本项目自己的测试流量；测试完必须 kill 本地 client 与临时 HTTP 服务；
> 子域名用 `l<时间戳>` 前缀，避免与 `shop` / `douyin` 等常驻隧道冲突。

---

## 1. 端点

| 地址 | 协议/用途 | 实测证据 |
|---|---|---|
| `82.157.147.127:7443` | tunnel **控制端口**（自定义 `TUNL` 协议） | 被动连接收到 `TUNL\x01...` banner |
| `82.157.147.127:8443` | tunnel **公网 HTTP 前端** + 状态页 | `GET /` → 200，`Go2Cpp Tunnel` 状态页 |

- 服务器上运行的是**本项目 tunnel-server**（不是第三方服务）。
- 鉴权 token：`MyShop2026`（来自 `scripts/shop/start-all.sh:19` 的默认值，已实测通过）。
- 访问方式（路径模式，零域名）：
  `http://82.157.147.127:8443/<subdomain>/...`

## 2. 客户端用法（已验证）

```bash
# 本地起一个 HTTP 服务（示例）
python3 -m http.server 18081 --bind 127.0.0.1 &

# 建立隧道
.build-bento-wsl/tunnel-client \
  --server 82.157.147.127:7443 \
  --local 18081 \
  --subdomain lh003011 \
  --token MyShop2026

# 从公网访问（本机 curl 也在公网往返路径上）
curl http://82.157.147.127:8443/lh003011/hello.txt
```

## 3. 实测基线（2026-11-12 00:30，WSL2 出口）

| 对象 | HTTP | 字节 | 耗时 | 速率 |
|---|---|---|---|---|
| `hello.txt` | 200 | 20 | 0.138 s | — |
| `one.bin`（1 MiB） | 200 | 1048576 | 1.787 s | 587 KB/s ≈ 4.7 Mbps |
| `eight.bin`（8 MiB） | 200 | 8388608 | 15.196 s | 552 KB/s ≈ 4.4 Mbps |

- 10 次小请求 `time_total`：0.139 / 0.145 / 0.146 / 0.158 / 0.162 / 0.199 / 0.205 / 0.251 / 0.255 s
  → 中位 **≈0.16 s**（含 tunnel 双跳 + 本机 curl 同路径往返）。
- 状态页在隧道在线时能看到子域名（实测 3 次均出现）。

**口径说明**：curl 与 tunnel-client 在同一台 WSL 上，数据经 `localhost HTTP → tunnel-client
→ 公网 VPS:7443 → 公网 8443 → 本机 curl`，因此该速率是「上行 + 下行」复合值，
不能当作单向带宽；单向上限后续用「VPS 侧 curl 本机」或「两台外部机器」拆开测。

## 4. 用途规划

| 阶段 | 怎么用 |
|---|---|
| A1 跨平台 | tunnel 双平台客户端都连同一公网 server，验证 Windows/Linux 互通 |
| A2 测试增强 | 公网弱网场景（RTT/丢包）用 VPS 作为真实对端，替代纯 loopback |
| A3 性能 | tunnel 吞吐/延迟基线（上表）；与 loopback、直连 TCP 对比 |
| B WebRTC | ICE/TURN 的真实公网候选收集与中继验证（需在 VPS 上再起 STUN/TURN 或复用 tunnel） |

## 5. 已知限制 / 注意事项

- 8443 是 tunnel 的 HTTP 前端，**不是通用反向代理**；WebRTC 的 UDP 中继需要另起服务。
- `tunnel-client` 必须带 `--token`，否则服务端返回 `server requires --token`。
- token 错误时表现为 `wait HELLO_ACK failed`（AUTH 已通过、HELLO 无 ACK），不是连接拒绝。
- 每次测试结束 `pkill -f 'tunnel-client --server 82.157.147.127'`，并用 `ss -ltn` 确认端口释放。
