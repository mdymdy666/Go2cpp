# Go2Cpp GMP 并发能力视频（H62）

> 视频：`docs/demos/go2cpp-gmp-concurrency.mp4`　抽帧：`go2cpp-gmp-concurrency-frame-1.png` / `-frame-2.png`
> 真树：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
> 基线：`feat/isolated` @ `4f1a0be8`（≥ `9aa48886`）　验证时间：2026-12-04 20:5x（WSL2）
> 服务：H59 独立 `gmp_demo`，业务 `127.0.0.1:30200`、debug `127.0.0.1:30201`（pid 10851）；
> **未触碰** 30080 / 39115 / 生产 DB，未重启、未 kill 任何服务。

## 1. 视频信息（ffprobe 实测）

| 项 | 值 |
|---|---|
| 容器 / 编码 | MP4 / H.264（libx264，`yuv420p`，`+faststart`） |
| 分辨率 | **1920x1080** |
| 帧率 | **25/1**（源 webm 就是 25fps，转码 `-r 25`，不补帧） |
| 码率 | **3,386,284 bps ≈ 3.39 Mbps**（两遍 ABR 4M + `preset medium`） |
| 时长 | **54.64 s**（要求 45–75 s） |
| 大小 | 23,128,326 B ≈ **22.1 MiB**（< 40 MB，故未降 CRF） |

## 2. 时间轴（录制脚本 mark，秒）

| 时间 | 阶段 | 画面内容 |
|---|---|---|
| 0.4–3.0 | **A1 空载** | `/debug/scheduler`，`page.reload()` ×3（每 500ms） |
| 3.0–7.4 | A1 停住 | 点原生 Pretty-print，停 4.3s 看清 `processor_count` / `worker_count` / `runqueue` / `event_seq` |
| 7.4–15.5 | **A2 100 并发** | Python 100 线程真发 `/work?n=200000`，边压边 reload scheduler ×6 |
| 15.5–24.5 | **A2 重载** | 切 `/work?n=5000000`（100 并发），reload ×4；17.1s 停在 `runnable_total` 峰值帧；18.8–22.0s 慢滚 `processors` / `machines` / `tasks`（每屏停 1.4s） |
| 24.5–27.0 | **A2 park** | 20 并发 `/park?ms=100`，切 `/debug/events` reload ×2，停在 `totals` |
| 28.2–34.4 | **A3 事件计数** | `/debug/events` 的 `park_total` / `wake_total` / `steal_ok_total`，中间再 reload 一次看增长 |
| 34.4–40.0 | **A4 锁可监控** | `/debug/sync` 空载 `held=false` → `/hold?ms=400&contenders=3` → 35.85s reload 抓 `held=true` |
| 40.0–53.3 | **B 源码** | `file:///.../src/concurrency/scheduler.cpp`：`Scheduler::park` L4617（3.0s）→ `Scheduler::wake` L4800（3.0s）→ `runqput` 等价路径 L4043（3.0s）→ `Processor::steal` L572（2.6s） |
| 53.3–54.6 | 收尾 | 停在 steal 处 |

## 3. 空载 vs 100 并发：真实指标对比

全部数字来自 `GET /debug/scheduler`、`/debug/events`、`/debug/sync` 的真实响应；
并发侧同时记录业务请求的发出/成功/失败数。

| 指标 | 空载 | 100 并发（真实峰值） | 证据 |
|---|---|---|---|
| `processor_count` / `worker_count` | 4 / 4 | 4 / 4 | A1 与 A2 帧 |
| `runnable_total` | **0** | **56**（`n=5000000` 重载；`n=200000` 时为 0） | A2 heavy reload 采样 |
| `runqueue.local_total` | **0** | **56** | 同上 |
| `runqueue.global` | 0 | 0（积压都在 P 本地环） | 同上 |
| 每 P `queued` | `[0,0,0,0]` | **`[15,14,14,13]`**，4 P 全 `kRunning` | A2 heavy reload 23.77s |
| `tasks`（G 列表长度） | **2** | **102**（100 个连接 G + 2 常驻） | 6 次 reload 均 100–102 |
| `park_total` | **84,522** | **100,521**（+15,999） | idle → A2 结束 |
| `wake_total` | **84,520** | **100,519**（+15,999） | idle → A2 结束 |
| `steal_ok_total` | **1,647** | **2,071**（+424） | idle → A3 结束 |
| `enqueue_total` | 326 | 362（+36） | idle → A3 |
| `event_seq`（`seq_at_end`） | 860,790 | 962,174（单次 dump 内 `changed_during_dump=true`） | A2 峰值帧 |
| `demo-hold` | `held=false / waiters=0` | **`held=true / waiters=3 / fiber_waiters=3`** | A4 空载 vs hold |

并发请求本身（真发出，非模拟）：

| 负载 | 并发 | 发出 | 成功 | 失败 | 备注 |
|---|---|---|---|---|---|
| `/work?n=200000` | 100 | **9,526** | 9,526 | **0** | 4 P 可吸收，`runnable` 恒 0，但 `tasks` 2→102 |
| `/work?n=5000000` | 100 | **5,515** | 5,515 | **0** | 单请求约 60ms，P 本地队列真实积压 |
| `/park?ms=100` | 20 | **240** | 240 | **0** | park 阶段 `park_total` 99,994→100,521（+527） |

## 4. 哪几个指标最能证明 GMP 真在调度

1. **`runqueue.local_total` + 每 P `queued`**：100 并发重载下 `runnable_total=56`、
   四个 P 的 `queued=[15,14,14,13]`——G 真的在各 P 的**本地环**排队，不是单线程串行；
2. **4 个 P 同时 `kRunning`**：`processors[*].state` 同时为 `kRunning`，4 个 worker 真并行；
3. **`tasks` 2→102**：一连接一 G，G 的数量与 100 并发吻合；
4. **`park_total` / `wake_total` 各 +15,999**：`std::this_thread::sleep_for` 被 hook 成
   `Fiber park`，park/wake 成对增长，证明协作式阻塞真的发生；
5. **`steal_ok_total` +424**：空闲 P 真的从别的 P 偷到了 G，work stealing 不是注释；
6. **`/debug/sync` 的 `held=true / waiters=3 / fiber_waiters=3`**：3 个竞争者是
   **fiber** 在锁上 park（`native_waiters=0`），锁可被外部观测。

> 反例（同样重要）：`/work?n=200000` 100 并发时 `runnable_total` 恒 0——每个请求约 2ms，
> 4 个 P 直接吸收，**队列空不代表没在调度**；此时 `tasks=102` 与 `processor_states=kRunning`
> 才是证据。要看排队必须加大单请求工作量。

## 5. 源码行号（`src/concurrency/scheduler.cpp`）

| 符号 | 行号 | 内容 |
|---|---|---|
| `runqput` 等价路径 | **L4043** | `// ---- 外部生产者直投 P 队列（Go runqput 的等价路径）`，其下为无锁直投本地环、环满回退 |
| `Scheduler::park` | **L4617** | `bool Scheduler::park(const std::shared_ptr<Task>& task)` |
| `Scheduler::park_wait` | L4621 | park 的实际状态机（`kParkEnter` / `kParkRejected` / `WaitNode`） |
| `Scheduler::wake` | **L4800** | `bool Scheduler::wake(const std::shared_ptr<Task>& task)` |
| `Scheduler::wake_or_cancel` | L5183 | 唤醒/取消统一入口 |
| `Processor::steal` | **L572** | `std::size_t steal(std::shared_ptr<Task>* out, std::size_t max)`（Go `runqgrab` 一次偷一半） |
| worker 侧窃取 | L6104 | `// Finally steal from another P. 照抄 Go runqgrab` |

视频里每处停 2.6–3.0s，滚动由 `window.scrollTo` 完成（**只滚动，不改内容**）。

## 6. 复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 完整录制（约 55s 录制 + 2 遍转码）
python3 scripts/record_demo_gmp_hd.py

# 只重转码/抽帧/自检（复用已录 webm）
python3 scripts/record_demo_gmp_hd.py \
  --from-webm /var/tmp/demo-recv-gmp/raw/page@<hash>.webm

# 并发驱动单独自检（真实请求）
python3 scripts/drive_gmp_load.py --mode work --n 200000 --workers 100 --seconds 5
python3 scripts/drive_gmp_load.py --mode park --ms 100 --workers 20 --seconds 3
python3 scripts/drive_gmp_load.py --mode hold --ms 400 --contenders 3
python3 scripts/drive_gmp_load.py --mode probe
```

录制参数与转码链路（脚本内固定）：

```text
viewport = record_video_size = 1280x720, device_scale_factor = 3
  → 源 webm 1280x720 @ 25fps（Playwright 固定 25fps）
  → ffmpeg -vf scale=1920:1080:flags=lanczos -r 25 -preset medium
          -b:v 4M -maxrate 4M -bufsize 8M（两遍 ABR）
  → 1920x1080 @ 25fps @ 3.39Mbps
```

## 7. 自检

`checks=26 failures=0`（脚本末尾自动打印）。关键项：

- scheduler：`processor_count=4`、`worker_count=4`、空载 `runnable_total=0`、`runqueue=0/0`、
  P/M/runqueue/tasks 字段齐全；
- 并发：`/work?n=5000000` 下 `runnable_total>0`、`runqueue.local>0`、单 P `queued>0`、
  `tasks>=50`；
- 请求：100 并发发出 15,041（9,526+5,515）、成功 15,041、失败 **0**；park 20 并发 240/240/0；
- events：`park_total` / `wake_total` 各增长 >1,000、`steal_ok_total` 增长 >50；
- sync：空载 `held=false`；hold 抓到 `held=true` 且 `waiters=3 && fiber_waiters=3`；
- 源码：4 处定位全部 `found=true` 且 `scrollY>0`；
- mp4：1920x1080、25/1、≥3Mbps、45–75s；两张抽帧 >20KiB。

## 8. 预期 vs 实际（踩坑记录）

| # | 预期 | 实际 | 处理 |
|---|---|---|---|
| 1 | `n=200000` 100 并发能看到 runqueue 排队 | `runnable_total` 恒 0（单请求 ~2ms，4 P 吸收） | 加一轮 `n=5000000`（单请求 ~60ms），`runnable` 峰值 56 |
| 2 | `viewport 1280x720` + `record_video_size 1920x1080` 会自动缩放 | **不缩放**：页面只占左上 1280x720，右侧/下方灰底（v2/v3 复现） | 改 `viewport=record_video_size=1280x720`，ffmpeg `lanczos` 放大到 1920x1080，画面填满 |
| 3 | `keyboard.press("Control+Equal")` 能触发浏览器缩放 | headless 下 `clientWidth` 始终 1920（Playwright 键盘事件不触发 browser-level zoom） | 放弃快捷键，用第 2 条的录制+放大方案 |
| 4 | CRF18 能到 3Mbps | 实测 **1.49Mbps**（文本画面太简单） | 两遍 ABR 4M；1280 源只有 2.27Mbps，放大到 1080p 后达 **3.39Mbps** |
| 5 | `-r 30` 更顺滑 | 源 webm 固定 25fps，`-r 30` 会补帧/丢帧导致卡顿 | 全部改 `-r 25`，`avg_frame_rate=25/1` 已验 |
| 6 | debug reload 每 500ms 一次 | 100 并发下 dump 需 0.9–3s，A2 的 10 次 reload 实际约 17s | 接受真实时延，时间轴按实测 mark 写 |

## 9. 真实性声明

- 所有指标来自 `30200/30201` 的真实 HTTP 响应，**没有一处 `page.evaluate` 改写页面内容/数字**；
- `page.evaluate` 只做两件事：读取 `scrollY` / 执行 `window.scrollTo`（滚动）；
- 画面里的 `Pretty-print` 勾选是 **Chromium 原生 JSON viewer** 的显示选项（鼠标真实点击
  左上角复选框），只把同一份 JSON 换行显示，**不改变任何字段值**；
- 并发脚本 `scripts/drive_gmp_load.py` 用 100 个线程真实发请求，自检输出
  发出数/成功数/失败数，失败数为 0；
- 视频录制期间未启动、重启、kill 任何服务；30200/30201 保持 H59 的 pid 10851。
