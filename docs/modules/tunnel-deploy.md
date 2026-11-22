# tunnel 生产部署（systemd / 容器 / 反向代理 / 多租户）

参数名以 [tunnel.md](tunnel.md) §2 的 server 16 项 + client 10 项为准（本文只列部署用到的），首次接触先跑 [tunnel-quickstart.md](tunnel-quickstart.md) 确认两端能通；行号按当前 HEAD `621f116`（T-04 协程改造已提交，`git status -- src include` 为空）。**先读 §7 再照抄命令。**
## 1. systemd

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_TLS=ON -DGO2CPP_BUILD_TESTS=OFF
cmake --build build --target tunnel_server tunnel_client -j"$(nproc)"
install -d /opt/tunnel && install -m 0755 build/tunnel-server build/tunnel-client /opt/tunnel/
```

`/etc/tunnel/token.env`（`chmod 600`，一行）：`GO2CPP_TUNNEL_TOKEN=<openssl rand -hex 32>`。

```ini
# ---- /etc/systemd/system/tunnel-server.service ----
[Unit]
Description=go2cpp tunnel server
After=network-online.target
[Service]
Type=simple
User=tunnel
EnvironmentFile=/etc/tunnel/token.env
ExecStart=/opt/tunnel/tunnel-server --control-port 7443 --public-host 127.0.0.1 --token ${GO2CPP_TUNNEL_TOKEN} --tls --tls-cert /etc/tunnel/tls/fullchain.pem --tls-key /etc/tunnel/tls/privkey.pem --max-connections 4096 --max-registrations 2
Restart=on-failure
RestartSec=2s
LimitNOFILE=65536
TasksMax=8192
[Install]
WantedBy=multi-user.target

# ---- /etc/systemd/system/tunnel-client@.service（%i = 子域）----
[Unit]
Description=go2cpp tunnel client (%i)
After=network-online.target
[Service]
Type=simple
User=tunnel
EnvironmentFile=/etc/tunnel/%i.env
ExecStart=/opt/tunnel/tunnel-client --server tunnel.example.com:7443 --local 127.0.0.1:8080 --subdomain %i --token ${GO2CPP_TUNNEL_TOKEN} --tls --max-streams 1024
Restart=on-failure
RestartSec=5s
[Install]
WantedBy=multi-user.target
```

- `--token-env-file` **不存在**（`server_main.cpp:253-258` 只有 `--token`），照抄得「未知参数」rc=2；`EnvironmentFile` + `${VAR}` 是等价做法，token 仍进 argv（S-04 未修，`ProtectProc=invisible` 只挡非 root）。
- `--public-host 127.0.0.1` 是硬要求：`--tls` 默认只钉 control 端口（`server_main.cpp:361-375`），public 仍明文、只给反代；**不要**加 `--tls-ports 7443,8443`。`TasksMax` 是硬闸，超限表现为 503 + `spawn_failures_total`（T-03 已修），不是 OOM；`--max-connections 4096` 只是拒绝阈值（§7 T-04），另建议加 `NoNewPrivileges=yes ProtectSystem=strict ProtectHome=yes ProtectProc=invisible`；`--server` 必须写证书里的域名（不是 IP），否则 SNI 校验失败；自签 CA 加 `--tls-ca`。token 错 rc=3 且不重连，配 `StartLimitIntervalSec=300`+`StartLimitBurst=5` 让它停在 failed，不要 `Restart=always`；不要 `--data-conns`（TLS 下未验证）。`systemctl daemon-reload && systemctl enable --now tunnel-server tunnel-client@shop`。
## 2. 容器

```dockerfile
FROM debian:bookworm AS build
RUN apt-get update && apt-get install -y --no-install-recommends build-essential cmake ninja-build libssl-dev && rm -rf /var/lib/apt/lists/*
COPY . /src
RUN cmake -S /src -B /src/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_TLS=ON -DGO2CPP_BUILD_TESTS=OFF && cmake --build /src/build --target tunnel_server tunnel_client -j"$(nproc)"
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends libssl3 ca-certificates && rm -rf /var/lib/apt/lists/* && useradd -r -u 10001 -s /sbin/nologin tunnel
COPY --from=build /src/build/tunnel-server /src/build/tunnel-client /usr/local/bin/
USER 10001:10001
ENTRYPOINT ["/usr/local/bin/tunnel-server"]
```

`--read-only` 下进程不写盘（日志走 stdout）；`.dockerignore` 写 `build/ .build-*/ .git/`；只发布 loopback，不要 `-p 8443:8443` 绑全网卡。

```bash
docker run -d --name tunnel-server --read-only --cap-drop ALL --security-opt no-new-privileges --user 10001:10001 \
  -p 7443:7443 -p 127.0.0.1:8443:8443 -v /etc/tunnel/tls:/etc/tunnel/tls:ro \
  tunnel:latest --control-port 7443 --public-host 127.0.0.1 --token "$(cat /etc/tunnel/token)" --tls --tls-cert /etc/tunnel/tls/fullchain.pem --tls-key /etc/tunnel/tls/privkey.pem --max-connections 4096
```
## 3. 反向代理（TLS 卸载）

```nginx
server {
    listen 443 ssl;
    server_name *.tunnel.example.com;
    ssl_certificate     /etc/letsencrypt/live/tunnel.example.com/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/tunnel.example.com/privkey.pem;
    location / {
        proxy_pass http://127.0.0.1:8443;
        proxy_set_header Host              $host;   # domain 模式按 Host 路由，必须原样传
        proxy_set_header X-Forwarded-For   $proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto $scheme; # tunnel 检测到已存在就不覆盖
        proxy_set_header Connection        close;
    }
}
```

配套 `--domain tunnel.example.com`；按需加 `client_max_body_size 100m;` 与 `proxy_read_timeout 300s;`；必须加 `location = /__tunnel__/status { return 404; }`（无鉴权，见 §5）。**此时 tunnel 内部明文仅限 loopback/私网**：8443 不得绑 `0.0.0.0`、不得进安全组；跨机反代走私网 + 主机防火墙限源。`Host` 必须原样传；`X-Forwarded-Proto` 已存在时不覆盖（`server.cpp:384`），但直连对端会追加到 XFF 末尾（`server.cpp:372-382`），真实 IP 在首段；status 的 `url` 是内部视角，对外以 `https://<sub>.<domain>/` 为准。Caddy 等价：`*.tunnel.example.com { reverse_proxy 127.0.0.1:8443 { header_up Host {host} } }`。
## 4. 多租户隔离

单实例单 token：per-token ACL/配额/子域归属**均未实现**（`tunnel.md` §4、`tunnel-security.md` S-05/S-11），只能一租户一实例：

| 维度 | 做法 |
|---|---|
| 凭据/端口/子域 | 每租户独立 token + 独立 `EnvironmentFile` + 独立 `--control-port`/`--public-port`（17443/18443、27443/28443）+ 独立 `--domain`，nginx 按 `server_name` 分流；泄露只影响该实例 |
| 上限配比 | `--max-registrations` = 该租户 client 数（滚动升级 ≥2）；`--max-connections` ≈ 峰值在途请求 + 控制连接；T-04 已改协程（`621f116`），按内存/fd 与新模型实测规划，不再按「~6 线程/流」反推 |
| cgroup | 模板单元加 `Slice=tunnel-<租户>.slice`、`MemoryMax=1G`、`CPUQuota=200%`、`TasksMax=4096`；超限先 503，不拖垮整机 |
## 5. 健康检查与监控

- **`/__tunnel__/status`**（存在，`server.cpp:1713`）：无鉴权 JSON，含 `connections_total/active`、`registrations`、`tunnels[]{subdomain,url,peer,local,streams,bytes_in/out,online_ms}`；路由之前返回、不受 Host 限制——public 谁能连谁就能读，反代层必须 `return 404` 或 IP allowlist，健康检查走 `127.0.0.1`。
- **指标与日志**：`go2cpp_tunnel_spawn_failures_total`（`server.cpp:875`）、`auth_failures_total`（`:873`）、client 侧 `go2cpp_tunnel_client_streams_rejected_total`（`client.cpp:216`）只注册在 `metrics::Registry::Default()`，**两个二进制都不暴露 `/metrics`**（嵌入库可用 `PrometheusEndpoint`，`include/go2cpp/metrics/endpoint.hpp:88`），否则用 status JSON + journald；日志 stdout/stderr → journald（`server_main.cpp:40-76`），轮转交给 `SystemMaxUse`，改成 `StandardOutput=append:` 才需 logrotate。告警词：`thread spawn failed`、`stream limit reached`、`数据连接使用明文 token 兼容路径`。
## 6. 升级顺序：先 server 后 client

session-id 绑定（`protocol.hpp:176-185`）：新 server 同时认 session-id 与旧明文 token，新 client 只发 session-id、旧 server 会拒。

```bash
systemctl stop tunnel-server && install -m 0755 build/tunnel-server /opt/tunnel/tunnel-server && systemctl start tunnel-server
systemctl restart tunnel-client@shop                              # 逐台；旧 client 仍可连新 server
```

升级后用 `curl -fsS http://127.0.0.1:8443/__tunnel__/status` 确认 `tunnels[]` 非空。反序会注册失败；必须反序时在 **client** 设 `GO2CPP_TUNNEL_LEGACY_DATA_TOKEN=1` 回退明文 token（`client.cpp:170-185`），代价是子域顶替旁路重开，只作过渡。回滚 server 时若新 client 已上线，需同时回滚 client 或加该变量。
## 7. 已知限制（如实）

| 项 | 事实 | 部署含义 |
|---|---|---|
| Windows TLS | 未实现、fail-closed：CLI `--tls*` → rc=2（`server_main.cpp:333-340`、`client_main.cpp:283-289`）；设 env 则 Accept 关连接 / Dial 报错 | Windows 不能直连公网，须 Linux server 或前置反代 |
| T-04 每流线程 | **已修**（`621f116`）：协程模型，据提交说明 1000 并发 11-12 线程 / 70.3 MB（旧 4633 线程 / 518.2 MB）；TLS/Windows 自动回退线程模型 | 4096 仍是拒绝阈值；线程不再随流数线性增长，但仍按 `TasksMax` 兜底并按新模型压测 |
| T-05 / Windows 验证面 | Windows `RelayBytes` 无 idle 看门狗、server raw splice 无超时；Windows 只验证 fail-closed + 冒烟，路径模式压测未覆盖 | 半开连接会长期占线程+fd；Windows 客户端只用于内网/演示 |
| TLS + raw | raw 默认启用（≥1 MiB 走 raw，`protocol.cpp:656-687`），TLS 下 splice 直搬密文（`tunnel-tls.md` §6.3，未修） | **TLS 部署必须 `GO2CPP_TUNNEL_RAW_STREAM=0`**（或 `RAW_THRESHOLD=-1`），否则大响应损坏 |
| public 明文 / 管理面 | `--tls` 只加密 control；status 无鉴权；token 在 argv；无 per-token ACL；无 `/metrics` | 必须反代且 `--public-host 127.0.0.1`；不要多租户共享 token |
| 单实例 / 路径模式 | 路由表在内存、重启即丢、无集群；路径模式强制 `Connection: close` 且不重写绝对路径 | 重启前摘流量；HA 靠 DNS/前置 LB + 粘滞；路径模式需相对路径或 `<base href="/shop/">` |
