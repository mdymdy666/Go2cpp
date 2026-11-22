# tunnel 真实服务集成示例
本地 `go2cpp::http` C++ 服务 → `tunnel-client` → `tunnel-server` → 公网 URL。
示例服务响应 `GET /health`、`GET /hello`、`POST /echo`（原样回显 body）。
## 一条命令
在仓库根执行（Linux / WSL）：
```bash
python3 user/modules/tunnel/example/run_example.py          # 明文
python3 user/modules/tunnel/example/run_example.py --tls    # control/data 走 TLS
```
脚本会：现场编译 `http_server.cpp`（链接构建目录里的 `go2cpp_network`）→ 起本地服务 →
自动选端口 → 起 `tunnel-server`（强制 token）→ 起 `tunnel-client` → 打印公网 URL →
用 curl 验证三个端点 → 清理（client → server → 本地服务）。构建目录自动发现，
需同时含 `tunnel-server`、`tunnel-client` 与 `libgo2cpp_network`（如 `.build-p204`）。

预期输出（节选）：
```text
[tunnel-example] 公网 URL : http://127.0.0.1:59631/example-d9bfd8/
[tunnel-example] verify       : GET  .../health -> 200（curl）
[tunnel-example] verify       : GET  .../hello  -> 200（curl）
[tunnel-example] verify       : POST .../echo   -> 200（curl）
 PASS  tunnel 集成示例成功（3.79s）
```
## 参数
| 参数 | 说明 |
|---|---|
| `--tls` | 自签证书 + control/data TLS（仅 Linux/WSL；public 入口仍为明文 HTTP） |
| `--build-dir <目录>` | 指定含两端与 `libgo2cpp_network` 的构建目录 |
| `--server-bin <文件>` | 用预编译示例服务，跳过现场编译 |
| `--token` / `--subdomain` | 缺省随机 token / `example-<随机>` |
| `--control-port` / `--public-port` | 缺省自动选空闲端口 |
| `--client-timeout` / `--keep-logs` | 上线等待秒数（默认 30）/ 保留日志目录 |

## 常见错误

- `没找到...构建目录`：先构建两端并确保该目录含 network，或传 `--build-dir`。
- `缺少 libgo2cpp_network`：用了 tunnel-only 构建目录；换完整构建目录或用 `--server-bin`。
- `公网 URL 未上线`：token 不一致、端口被占、两端版本不匹配；失败时脚本保留日志目录并打印尾部。
- `--tls 仅...` / Windows 报错：Windows TLS fail-closed，不能静默降级。

## Windows

Windows 上 TLS 未实现（`--tls*` rc=2，env 路径 fail-closed）。构建好两端后执行：

```bat
python tests\tunnel\run_pair.py --build-dir <Windows 构建目录>
python tests\tunnel\run_pair.py --build-dir <Windows 构建目录> --local <端口>
```
`run_example.py` 的示例服务现场编译仅支持 Linux/WSL；Windows 验证请用 `run_pair.py`。

验证于 feat/isolated @ 621f116（含 34b58f8 之后的 T-04）；明文与 --tls 各 1 次 PASS（2.8s / 3.0s）。
