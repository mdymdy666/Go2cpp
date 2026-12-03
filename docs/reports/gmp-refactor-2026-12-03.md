# GMP HTTP 连接层重构（Stage 1 PoC）— 2026-12-03

## 结论
douyin 连接层已可切换为 GMP：`--gmp` / `DOUYIN_GMP=1` 时 1 个 accept G + 每连接 1 个 G，同步 `Socket::recv/send` 由 hook 自动 park；handler/router/静态文件零改动，默认仍走 bento。验收 `checks=19 failures=0`。

## 改造点
- 新增 `server/gmp_http_server.{h,cpp}`：`IOManager`（内部 Scheduler，P=min(4,hardware)，`DOUYIN_GMP_P` 可覆盖，`collect_metrics=true`）+ `ListenTCP`（带 SO_REUSEADDR）+ accept G + 每连接 G + keep-alive/`Connection: close`/HEAD/404/静态 `StaticFiles`（sendfile+Range）。
- `main.cpp` 加 `--gmp` 与 `DOUYIN_GMP=1` 分支；未启用 GMP 的构建明确报错，bento 分支保持原样。
- `CMakeLists.txt` 仅在 `go2cpp_network`/`go2cpp_runtime` 存在时编 GMP 源并定义 `DOUYIN_HAVE_GMP_HTTP`；`runtime` 带入 hook 与 `--no-as-needed`，否则拦截符号会被链接器丢弃。
- `scripts/verify_gmp.py`：独立 30199 + `/var/tmp/douyin-gmp` DB 副本；A 结构一致 / B 100 并发 / C 线程数 / D `/debug/scheduler` / E 无 5xx。

## 硬证据 1：/debug/scheduler（100 条 keep-alive 连接）
```json
{"available":true,"processor_count":4,"worker_count":4,"runqueue":{"local_total":0,"global":0},"tasks":101,"waiting":101,"metrics":{"task_runs":517,"task_completions":108,"fiber_resume_ns":262318940,"local_queue_pops":122,"steal_pops":71}}
```
- `tasks=101, waiting=101`：1 accept G + 100 个连接 G 全部 park 在 `recv` 等下一请求；`fiber_resume_ns=2.8e8` 证明 park/wake 真发生，不是空转。
- 空载对照：`M=kParked ×4`、`tasks=1`，说明线程在等 G 而不是每连接占线程。

## 硬证据 2：线程数（`/proc/<pid>/status`）
| 场景 | GMP 30199 | bento 30080 |
|---|---|---|
| 空载 | 12 | 14 |
| 10 条 keep-alive | 12 | — |
| 100 条 keep-alive | 12 | — |
| 100 并发请求峰值 | 12 | — |

## 硬证据 3：100 并发 P99
`gmp=53.4ms` / `bento=57.2ms`，比值 `0.93`（门槛 1.5）；100 个请求全部 200。
`curl '.../api/feed?limit=3'` 两端口输出 `cmp` 结果 `IDENTICAL`（同 DB 副本、同字段）。

## 变异（accept 改每连接 std::thread）
- 红：`C1 peak=52`、`C2 threads_10=22→threads_100=112`、`C3 gmp=112 > base=14`、`D3 tasks=1 waiting=1`；`checks=19 failures=4`。
- 还原后重建：`checks=19 failures=0`，线程回到 12、tasks 回到 101。

## 未做 / 边界
- SSE：现有 108 条路由无 `/api/live/:id/events`；若命中该形状先返回 501 并标 `not_implemented`（Stage 1 不挂长连接）。
- TLS、HTTP/2、WebSocket 未接入；转码队列仍是 4 个 std::thread（非连接路径）；P 默认固定 4，未做长跑/内存压测。
