# H20：soak 后 RSS 17MB→2.7GB 只读复现与归因（2026-12-03）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 E:\ 旧副本），分支 `feat/isolated`，HEAD `044f6785`
- 二进制 `.build-gmp/user/modules/app/douyin/douyin`（GMP，P=4，mtime 2026-12-03 17:14）
- 隔离：30197 + `/var/tmp/douyin-h20` DB 副本 + `/debug` 39113；未触碰 30080；实例已停、副本已删
- 负载：Python `http.client` 100 并发；A=keepalive 60s（247,885 请求 / 4129 rps），B=fresh 每请求新连接 60s（119,546 / 1991 rps）

## 增长曲线（每 5s 采样，节选 10 点）

| 时间(s) | RSS(KB) | Threads | tasks | fd | PSS(KB) |
|---|---|---|---|---|---|
| 5 | 20904 | 12 | 1 | 30 | 13546 |
| 20 | 26056 | 12 | 101 | 130 | 18481 |
| 45 | 27052 | 12 | 101 | 130 | 19733 |
| 60 | 27052 | 12 | 101 | 130 | 19862 |
| 75 | 89500 | 14 | 26 | 62 | 82618 |
| 90 | 201772 | 12 | 43 | 72 | 194591 |
| 105 | 291876 | 13 | 39 | 65 | 284745 |
| 125 | 431436 | 12 | 32 | 72 | 424334 |
| 130 | 447308 | 12 | 1 | 30 | 440154 |
| 135 | 451404 | 12 | 1 | 30 | 444306 |

- 阶段 A：RSS 20.9→27.1MB（+6.2MB），VmSize 376MB→1.29GB（100 条长连接各 8MiB 栈预留）。
- 阶段 B：RSS 27.1→451.4MB（+424MB，约 3.55KB/连接），VmSize→35.49GB；结束 VmData 2.38GB、maps 8416 条。
- 停压后 tasks 回落 1、fd 回落 30，RSS/VmSize 不回落（是保留，不是瞬时峰值）。

## 归因结论

主因：**G/连接生命周期资源未回收**（不是 fd、SQLite、malloc 碎片、日志缓冲）。

1. 每连接约 3.0KB **活堆**泄漏：第二实例 79,496 连接后 `malloc_info` in-use 2.7→241.8MB（3.04KB/连接），free 仅 0.8MB、4 个 arena → 活对象而非碎片；纯 connect-close 106,384 次只涨 18.3MB（172B/连接），大头在「新 G 上处理一次请求」。
2. 8MiB/栈预留累积：smaps 有 4049 条 `8064KB ---p, Rss=0` + 4093 条约 128KB `rw-p`（栈已提交窗口），4049×8MiB≈32.4GB，正好解释 VmSize 35.5GB 主体；窗口贡献约 80–120MB RSS。
3. 线程池线索：120s 内 `machines` 的 max id 到 **7938**（worker_count=4，replacement M 补位后 join），而 `fiber.cpp:374`、`fiber.cpp:414` 明写 TLS 栈缓存/FiberBin「线程退出不析构」；按 `scheduler.hpp:304` 每 M 最多缓存 128 个已完成 G，线程退休即永久泄漏。
4. 量化支持：存活线程 TLS 上限约 4×(128+32)+512≈1.2k 个栈，实测 4049 个 → 至少 2.8k 个只能来自已退休线程的 TLS。
5. 连接表干净：`gmp_http_server.cpp:330/351` 每条连接均 `connections.erase`，tasks 回 1、fd 30 稳定，`/debug/fibers` fiber_count 回 1。

## 排除项

- fd 泄漏：全程 30（keepalive 130 = 100 连接），结束后回落。
- SQLite 连接池：8 条固定，cache 仅 8×512KiB，与 424MB 增长无关。
- malloc arena 碎片：mallopt(M_ARENA_MAX,4) 生效，仅 4 个 arena，in-use 与 RSS 同步涨、free≈0。
- 日志/SSE 缓冲：本场景无 SSE；响应总字节 49MB，远小于 424MB 增长。

## 最小修复建议（本任务未实施）

1. 退役 M 线程时在其线程内清空 FiberBin/StackCache（或把缓存挂到可复用 M 结构），别依赖「线程退出不析构」。
2. 给 replacement M 设上限/复用池：120s 创建到 7938 号说明补位过频。
3. 用 massif/heaptrack 定位 3.0KB/连接的活堆分配点（优先查每 G 的 handler/响应上下文）。
4. 栈 arena 保留预算（`fiber.cpp:797/1011` 的 64 槽）需覆盖退役线程持有的槽。

## 证据与清理

- 采样原始值在 `/var/tmp/douyin-h20/samples.csv`（清理前已固化到上表）；代码引用 `fiber.cpp:374/414/797/1011`、`scheduler.hpp:304`、`scheduler.cpp:2321/2387`、`gmp_http_server.cpp:330/351`。
- 测试实例（PID 556071/570168）已停，`/var/tmp/douyin-h20*` 已删，30080 常驻实例未动。
