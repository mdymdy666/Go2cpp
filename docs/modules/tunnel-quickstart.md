# tunnel 快速上手（一条命令跑通）

一条命令把本地服务发布成公网 HTTP URL；模块全貌/协议/性能见 [tunnel.md](tunnel.md)，上生产（systemd / 容器 / 反向代理 / 多租户）见 [tunnel-deploy.md](tunnel-deploy.md)。

## 1. 一条命令（零参数）

在仓库根执行（自动找构建目录、自动选端口、起 server+client、curl 验证、清理）：

```bash
python3 tests/tunnel/run_pair.py        # Linux / WSL
python  tests\tunnel\run_pair.py         # Windows（MinGW，自动加 DLL 路径）
```

首次先构建：`cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target tunnel-server tunnel-client -j`（已有 `.build-*` 构建目录可跳过）。

真实输出（节选，路径/端口因机器而异）：

```text
[tunnel-pair] 构建目录 : .build-p204（自动发现）
[tunnel-pair] online       : GET http://127.0.0.1:39989/shop/ -> 200（curl，0.01s）
 PASS  tunnel 端到端成功（0.07s）
   公网 URL : http://127.0.0.1:39989/shop/
   curl 验证: HTTP 200（tunnel-pair-ok）
```

## 2. 发布你自己的服务

```bash
python3 tests/tunnel/run_pair.py --local 8080   # 换成你的端口或 host:port（200/302 都算通）
```

## 3. 公网部署（与 ngrok / frp 对照；完整步骤见 [tunnel-deploy.md](tunnel-deploy.md)）

| 方案 | 公网侧 | 本地侧 |
|---|---|---|
| ngrok | 官方托管 | `ngrok http 8080` |
| frp | VPS 跑 `frps` | `frpc -l 8080 -r shop` |
| **tunnel** | VPS：`tunnel-server --public-port 8443 --control-port 7443 --token <token>` | `tunnel-client --server <vps-ip>:7443 --local 8080 --subdomain shop --token <token>` |

VPS 放行 7443（控制）与 8443（公网）；浏览器打开 `http://<vps-ip>:8443/shop/`。
**必须显式设 `--token`**，且两端一致。

## 4. 常用参数

| 参数 | 作用 |
|---|---|
| `--local <port\|host:port>` | 发布已运行的本地服务；缺省用内置演示目标 |
| `--build-dir <目录>` | 指定构建目录；缺省自动发现 `build/`、`.build-*` |
| `--mingw-bin <目录>` | Windows DLL 目录（默认 `D:\mingw64-13\mingw64\bin`） |
| `--subdomain <名字>` / `--keep-logs` | 子域名（默认 `shop`）/ 保留两端日志 |

## 5. 常见错误与排查

| 现象 | 处理 |
|---|---|
| `FAIL 没找到可用的构建目录` | 按上文构建，或 `--build-dir <目录>` |
| `FAIL server 控制端口 … 未就绪` | 端口占用（换 `--control-port`）；二进制与系统不匹配 |
| `FAIL GET … -> None` / 超时 | server 未起、token 不一致、防火墙拦 7443；看日志尾部 |
| `Connection refused` | 目标地址/端口错，或 server 未监听；错误文本已含 errno 语义 |
| 访问 404 | 路径模式带 `/<子域名>/`；后端绝对路径需 `<base href="/shop/">` |
