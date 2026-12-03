# B 类 user 批（H26）—— std::mutex → go2cpp::sync::Mutex

- 基线：`feat/isolated` @ `ed734114`（开工 `c5e48e59`；父提交只动 tunnel cmake/ledger/verify_gmp）；范围：H17 报告 §4 的 `user/` B 类 **47 行**。
- 口径：只换基座原语，锁粒度/顺序/临界区不变；`std::thread`/`std::atomic`/`std::condition_variable` 全部保留。

## 逐文件改动（9 文件，+47/−39）

| 文件 | 改动 | 行 |
|---|---|---|
| `chat_server_full/session.{h,cpp}` | 成员+include；14 处 `lock_guard` | 17 |
| `douyin/server/auth.{h,cpp}` | 成员+include；8 处 `lock_guard` | 11 |
| `douyin/server/router.h` | 4 处 `lock_guard`；成员+include | 7 |
| `web_server_full/router.{h,cpp}` | 成员+include；3 处 `lock_guard` | 5 |
| `web_server_full/sse_hub.{h,cpp}` | 成员+include；5 处 `lock_guard` | 7 |

合计 34 处锁 + 5 个成员声明 + 5 个 include（净 +8 行）；覆盖 H17 的 38 行 B。`douyin/server/router.h:118` 成员定义 H17 归 C，换锁后必须同步改类型。

## 未换项与理由

- `douyin/media/transcode_queue.{cpp:77,147,209,273,285,301,310,h:142,143,144}`（9 行，H17 记 B）：`m_mutex` 与 `std::condition_variable::wait(std::unique_lock<std::mutex>&)` 绑定（`WorkerLoop` 是 native `std::thread`），按规则 cv 与其绑定 mutex 保留；换 `sync::ConditionVariable` 属换运行时耦合，超出本轮。
- 其余 `user/` C 类未动：示例进程（`tunnel/example`、`network/02`、`concurrency/*`）、chat `logger/store/client`、`chat_server_simple`、`douyin/main.cpp` 与 `store/database*`（`GlobalDbMutex` 仅 native 转码）、`web_server_full/logger.cpp`（H16 已换）。
- `std::thread` / `std::atomic` / `std::condition_variable`：0 改动。

## 复核误标

- **B→A：0 处**。34 个锁体逐个体检：仅 map/vector/deque/string/`std::function` 拷贝；`sse_hub` 的 `TrySend/Close`、`LogInfo`、`stream.send`，`auth` 的 HMAC/Base64，`transcode` 的 ffmpeg，均在锁外。
- **B→C 倾向 1 组**：`web_server_full/router` 4 行调用面是 bento HttpServer worker（native），严格应归 C；H17 归 B，本轮按 B 换（`sync::Mutex` 对 native 等待者等价，无行为变化）。反方向 C→B 无。

## 验收（在最终二进制上，HEAD `ed734114`）

- `cmake --build .build-gmp --target douyin go2cpp_web_server_full go2cpp_chat_server_full -j12` → 0 error；重建前后三二进制 sha256 一致（`OK`）。
- `python3 scripts/verify_concurrency_safety.py --skip-soak` → `checks=9 failures=0`。
- `U26_BIN=.build-gmp/user/modules/app/douyin/douyin python3 scripts/verify_live_concurrency.py` → `checks=28 failures=0`。
- 变异：`auth.cpp:124` 回退 `std::lock_guard<std::mutex>` → 9 文件 grep 0→1；恢复 → 1→0。

## 风险 / 未做

- 未跑 600s soak（本轮验收要求 `--skip-soak`）；30080 的 GMP 进程未触碰。
- 回滚：单 commit，`git revert` 即回 std 原语。
