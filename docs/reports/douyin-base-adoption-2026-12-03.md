# douyin 基座采用度审计（2026-12-03）

> 只读审计：真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `de148b36`，分支 `feat/isolated`；未改代码，未停 30080（pid 714037，`.build-gmp`）。
> 口径：①文件数=层内 `.cpp/.h/.hpp` 源文件数（括号内为其中 include 基座的文件数）；②已接=直接 `#include "go2cpp/*"` 且该层调用，`◐`=经本项目封装间接；③候选=基座有现行模块文档、且与该层职责相关者。

## 表 1 · 逐层采用

| 层次 | 基座模块（✓已接 / ✗未接 / ◐间接） | 文件数 | 状态（已接/候选） |
|---|---|---|---|
| 入口 | debug✓ scheduler◐ config✗ logging✗ | 1（1） | 2/4 = 50% |
| HTTP | network✓ scheduler✓ bento✓ sync✓ debug✓ | 6（2） | 5/5 = 100% |
| 路由 | sync✓ | 1（1） | 1/1 = 100% |
| handler | network✓ bento✓ sync✓ json✗ hash✗ encoding✗ | 10（2） | 3/6 = 50% |
| store | storage✓ sync✓ | 8（3） | 2/2 = 100% |
| 媒体 | scheduler✗ os✗ | 4（0） | 0/2（判不该接） |
| 直播 | network✓ sync◐ sse✗ | 0（宿主 4） | 2/3 = 67% |
| 前端 | bento StaticFiles◐ | 3 | 1/1 = 100% |

## 表 2 · 基座模块 → douyin 使用处（抽样）

| 基座模块 | file:line 证据 | 所在层 |
|---|---|---|
| sync | `server/router.h:26`、`server/auth.cpp:61`、`server/gmp_http_server.cpp:283`、`store/database_pool.h:21`、`store/dao_social.cpp:919` | 路由/handler/HTTP/store |
| storage | `store/database.h:18`、`store/database.cpp:32`（`DB::Open`）、`store/dao.cpp:68`（`raw()->Query`） | store |
| scheduler | `server/gmp_http_server.cpp:47,329`（`spawn`）、`:511`（P=4） | HTTP/入口 |
| network | `server/gmp_http_server.cpp:43-46,361`（`Parser`）、`server/handlers.cpp:28,1455`（`http::Client`） | HTTP/handler/直播 |
| bento | `server/bento_adapter.cpp:27`、`server/gmp_http_server.cpp:162-176`（`StaticFiles`） | HTTP/前端 |
| debug | `main.cpp:181`、`server/gmp_http_server.cpp:526`（`RegisterScheduler`） | 入口/HTTP |

## 结论

**采用度 72.7%（16/22 模块加权）／81.0%（7 层平均，媒体层不计）。** 算法：层内「已接候选模块数 ÷ 候选模块数」，层平均=各层百分比算术平均；媒体层 2 个候选均判「不该接」，分母记 0、不进平均。复算：50+100+100+50+100+67+100=567，567/7=81.0；模块加权 16/22=72.7%。

- **主链路已 100% 基座化**：HTTP=GMP（`network`+`scheduler`+`bento`）、store=`storage::DB`、锁=`sync`、静态=`bento::StaticFiles`；证据为 17 条 include / 9 个文件（表 2）。
- **未接项（成本 / 收益 / 判断）**：

| 未接项 | 成本 | 收益 | 判断 |
|---|---|---|---|
| 转码 4×`std::thread`（`media/transcode_queue.h:142-151`） | 低（改 `Scheduler::spawn`） | 负：H22 实测 M churn 使 RSS +20.9→+407.7MB | **不该接**；补 AGENTS 6.2 豁免注释 |
| SSE（`server/gmp_http_server.cpp:218-226,266-272` 返回 501） | 中高（GMP 无 chunked 写出，需流式接口 +150~250 行） | 0（`static/app.js` EventSource=0，弹幕/私信轮询） | 不接 |
| TLS | 高（基座只有客户端 TLS，无服务端） | 0（127.0.0.1:30080） | 不该接；公网由 nginx/MediaMTX 终结 |
| WS | 中 | 0（`static/app.js` WebSocket=0） | 不接 |
| 手写 JSON（`server/handlers.cpp` 71 处 `JsonEscape`） | 高（3900 行 handler 重构） | 中（转义/可读性） | 暂不接 |
| 自写 SHA-256/base64url（`server/security.cpp:33-230`） | 低（2 个函数换 `hash/sha256`+`encoding/base64`） | 高（不重造安全原语） | **值得接** |
| config/logging（`main.cpp:60-100` LoadConfig、`std::cerr`） | 低 | 中（统一配置/日志） | 可选，低优先 |
| os::proc / tunnel / relay / media | 中高 | 0（单进程本机；ffmpeg 与 WebRTC 领域不同） | 不接 |

## 与 bento 线程池对比（GMP 后）

| 指标 | bento | GMP |
|---|---|---|
| 空载线程 | 14 | 12 |
| 100 keep-alive 线程 | 每连接 1 线程 | 12 |
| 100 并发峰值线程 | — | 12（变异每连接 thread → 112） |
| 100 并发 P99 | 57.2ms | 53.4ms（0.93×） |
| 30min soak RSS | — | 15.6→16.7MB（+4.0%），P99 2.7–3.8ms |
| 100 并发 60s RSS | H20 +424MB / VmSize +32.4GB | 修复后 +20.9MB / +1082MB |

> 数字来源：`docs/reports/gmp-soak-2026-12-03.md`（30min soak、12 线程、P99 2.7–3.8ms）、`docs/reports/memory-leak-fix-2026-12-03.md`（+424MB→+20.9MB、+32.4GB→+1082MB）、`docs/reports/gmp-refactor-2026-12-03.md`（53.4/57.2ms、14/12 线程、变异 112）。

## 证据与边界

- 聚合命令：`grep -rE '^#include "go2cpp/' user/modules/app/douyin` → 17 行 / 9 文件；宽匹配 `go2cpp/[a-z_]+/` 的 19 条含注释与重复，已剔除。
- 边界：直播层无独立源文件（宿主 `handlers.cpp`/`dao.cpp`/`media_pipeline.cpp`/`gmp_http_server.cpp`）；前端为 3 个静态文件（`app.js`/`index.html`/`styles.css`），无 C++ 基座依赖；`model/models.h` 为共享 DTO，未单列。
