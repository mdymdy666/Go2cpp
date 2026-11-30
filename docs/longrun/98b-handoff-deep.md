# 98b · 深度交接（模块 / 流程 / 两个子线）

> 用户要求（2026-11-30）：「加强，让新的 agent 真正了解每一个模块，每一步流程，以及现在的两个子线」。
> 本文件是 `98-handoff.md` 的**深度补充**——**模块地图 + 流程 + 子线状态**，让接棒 agent **不需要猜**。

## 一、模块地图（33 个 `src/<module>/` + 2 个应用）

### 1.1 并发与调度（5）

| 模块 | 职责 | 关键文件 | 测试 |
|---|---|---|---|
| **concurrency** | Scheduler/Fiber/Channel/select/Context/Future/Timer 的**实现层** | `fiber.cpp`、`channel.cpp`、`select.cpp`、`context_*.cpp` | `tests/concurrency/` |
| **scheduler** | GMP 调度器（P 本地队列/全局队列/工作窃取/sysmon） | `src/concurrency/scheduler/` | 同上 |
| **p** | P（processor）本地队列 | `include/go2cpp/concurrency/scheduler/` | — |
| **app** | 应用层流表框架（9B 帧头/流状态机/WFQ/资源分块） | `src/app/` | `tests/app/` |
| **io** | epoll IOManager + Socket Hook + FD generation | `src/io/` | `tests/io/` |

### 1.2 网络与协议（7）

| 模块 | 职责 | 关键文件 | 测试 |
|---|---|---|---|
| **net** | 协议解析（帧/地址/延迟） | `src/net/` | `tests/net/` |
| **network** | HTTP/1.1、WebSocket、socket | `src/network/http.cpp`、`ws.cpp` | `tests/network/` |
| **p2p** | STUN/TURN/ICE/DTLS-SRTP | `src/p2p/` | `tests/p2p/` |
| **tunnel** | relay/mux（eventfd 唤醒） | `src/tunnel/` | `tests/tunnel/` |
| **relay** | 中继核心 | `src/relay/` | `tests/relay/` |
| **rd_net** | 可靠数据报 | `src/rd_net/` | `tests/rd_net/` |
| **bento** | HTTP/WS/BWE（LinkServer/HttpServer/OmniServer） | `src/bento/`、`include/go2cpp/bento/net/http_server.hpp` | `tests/bento/` |

### 1.3 序列化与编解码（5）

| 模块 | 职责 | 关键文件 | 测试 |
|---|---|---|---|
| **json** | DOM/SAX/NDJSON | `src/json/` | `tests/json/` |
| **frame** | 9B 帧编解码（FrameView/SplitFrames/EncodeInto） | `src/frame/` | `tests/frame/` |
| **encoding** | base64/hex/varint/JSON/CSV | `src/encoding/` | `tests/encoding/` |
| **compress** | DEFLATE/gzip/snappy/lz4/zstd | `src/compress/` | `tests/compress/` |
| **hash** | SHA-256（SHA-NI）/CRC32 | `src/hash/` | `tests/hash/` |

### 1.4 存储与缓存（3）

| 模块 | 职责 | 关键文件 | 测试 |
|---|---|---|---|
| **storage** | B+tree/WAL/compaction | `src/storage/` | `tests/storage/` |
| **cache** | LRU/TTL | `src/cache/` | `tests/cache/` |
| **metrics** | counter/gauge/histogram | `src/metrics/` | `tests/metrics/` |

### 1.5 系统与平台（6）

| 模块 | 职责 | 关键文件 | 测试 |
|---|---|---|---|
| **os** | 进程/信号/接口/环境 | `src/os/` | `tests/os/` |
| **path** | Join/Clean/Glob/Match | `src/path/` | `tests/path/` |
| **platform** | 能力位/抽象表 | `src/platform/` | `tests/platform/` |
| **debug** | 事件环/owner/诊断通道 | `src/debug/` | `tests/debug/` |
| **log** | 日志（编译期裁剪） | `src/log/` | `tests/log/` |
| **logging** | 异步日志（192×） | `src/logging/` | `tests/logging/` |

### 1.6 并发原语与工具（8）

| 模块 | 职责 | 关键文件 | 测试 |
|---|---|---|---|
| **sync** | Mutex/RWMutex/Cond/WaitGroup/Once（调度器感知） | `src/concurrency/sync/` | `tests/sync/` |
| **context** | 取消树/WithCancel/WithTimeout/Done | `src/concurrency/context/` | `tests/context/` |
| **future** | Future/Promise | `src/concurrency/` | — |
| **reflect** | 字段索引/紧凑名字 | `src/reflect/` | `tests/reflect/` |
| **error** | Error/Wrap/Is/As/Unwrap/Join | `src/error/` | `tests/error/` |
| **config** | ConfigVar/INI/watch/reload | `src/config/` | `tests/config/` |
| **tools** | CLI/子命令/JSON 值 | `src/tools/`、`tools/cli/` | `tests/tools/` |
| **container** | **`UnifiedMap = std::unordered_map`** + KInline 容器族 | `include/go2cpp/container/` | `tests/container/` |

### 1.7 分布式与服务（4）

| 模块 | 职责 | 关键文件 | 测试 |
|---|---|---|---|
| **rpc** | 帧/解码/连接管理 | `src/rpc/` | `tests/rpc/` |
| **distributed** | Raft/快照/注册发现/租约 | `src/distributed/` | `tests/distributed/` |
| **media** | SRTP/jitter/SFU/编解码 | `src/media/` | `tests/media/` |
| **math/rand/bufio/path** | 数学/随机/缓冲 IO/路径 | 各自 `src/` | 各自 `tests/` |

### 1.8 应用（2）

| 应用 | 路径 | 说明 |
|---|---|---|
| **douyin** | `user/modules/app/douyin/` | 短视频应用（C++ + bento HTTP + SQLite + ffmpeg 外部） |
| **go2cpp-transpile** | `tools/go2cpp-transpile/` | Go→C++ 转译器（**独立 Go 程序**，`go.mod`，**不进 C++ 构建**） |

## 二、流程（5 个，可复制命令）

### 2.1 构建

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 全量（P304 标准）
cmake -S . -B .build-p204 -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=ON
cmake --build .build-p204 --parallel "$(nproc)"
# 只编 douyin
ninja -C .build-p204 -j2 douyin
```

**注意**：**改公共头必须全量重编**（否则 ABI 混合 → `stack smashing`）。

### 2.2 测试

```bash
# 全量 ctest（396）
ctest --test-dir .build-p204 -j2 --output-on-failure
# 只跑某模块
ctest --test-dir .build-p204 -R "douyin|container|json"
# 抖音 E2E
cd user/modules/app/douyin && python3 scripts/e2e_flow.py
# 转译器 golden（195/205 checks）
cd tools/go2cpp-transpile && bash run_golden.sh
```

### 2.3 性能（比值 ≤1.1×）

```bash
taskset -c 2 ./bench/<module>/<bench> 5    # 5 轮中位 + CV
cat /proc/loadavg                          # <1.5 才采信
```

**已达标 9 项**（见 `docs/reports/t3/task1-final-2026-11-30.md`）；**未达标**（select2 1.118×、container 100k）**记录在案**。

### 2.4 部署公网（`8.148.80.173:30001`）

```bash
# 1. 打包（二进制 + 静态 + DB）
tar czf /tmp/douyin-deploy.tar.gz \
  .build-p204/user/modules/app/douyin/douyin \
  user/modules/app/douyin/static/{app.js,styles.css,index.html} \
  user/modules/app/douyin/data/douyin.db

# 2. 传（WSL → 服务器，SSH_ASKPASS 密码）
SSH_ASKPASS=/tmp/askpass.sh SSH_ASKPASS_REQUIRE=force setsid -w \
  scp -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
  /tmp/douyin-deploy.tar.gz root@8.148.80.173:/tmp/

# 3. 解压 + 重启（注意 pkill -x 精确杀，不用 -f 防自杀）
ssh root@8.148.80.173 "pkill -x douyin; sleep 2; cd /opt/douyin && tar xzf /tmp/douyin-deploy.tar.gz; \
  rm -f user/modules/app/douyin/data/douyin.db-wal user/modules/app/douyin/data/douyin.db-shm; \
  cd user/modules/app/douyin; \
  LD_LIBRARY_PATH=/opt/douyin/.build-p204 setsid -f \
  /opt/douyin/.build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin.log 2>&1; \
  sleep 3; pgrep -x douyin; curl -s -o /dev/null -w 'local=%{http_code}\n' http://127.0.0.1:30001/"

# 4. 验证
curl -s -o /dev/null -w "public=%{http_code}\n" http://8.148.80.173:30001/
```

**注意**：
- **30000 被 coturn 占**（TURN），**抖音用 30001**；
- **`pkill -f "douyin --serve"` 会杀 ssh 自己**（命令行含匹配串）——**用 `pkill -x douyin`**；
- **服务器 DB 损坏时**：用 `data/backup-*/douyin.db` 恢复 + **删 `-wal`/`-shm`**；
- **ffmpeg 已装**（`/usr/bin/ffprobe` 6.1.1）——**上传转码依赖它**。

### 2.5 推送 GitHub

```bash
# WSL 内 GitHub DNS 被劫持 → 必须在 Windows 侧
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py
# 脚本：push feat/isolated + force push main + ls-remote 验证
# 408/502 重试（网络临时故障）
```

## 三、两个子线（当前状态）

### 3.1 子线 A：抖音第三轮 9 bug（agent `9086498d`）

**状态**：🔄 **running**（未提交）

**9 个 bug**（`docs/reports/douyin-user-bugs-3-2026-11-30.md`，201 行）：
| Bug | 严重度 | 内容 | 修复要点 |
|---|---|---|---|
| **P0 发布 100% 失败** | P0 | 上传报 `ffprobe not found` | **服务器已装 ffmpeg 6.1.1**——**agent 验证上传闭环**（v001 → 转码 → 发布 → feed） |
| **无法取消关注** | P1 | 提示「已经关注过该作者」 | 后端 `DELETE /api/users/:id/follow`（**可能不存在**）+ 前端「已关注」点击取消 |
| **回复通知发给回复者** | P1 | 应发**被回复者**（`parent_id` 的 user） | `store/dao_social.cpp` 通知收件人 |
| **点赞/新粉丝不通知作者** | P1 | 点赞→通知视频作者；关注→通知被关注者 | 通知插入点 |
| **普通用户可进审核后台** | P1 | 越权 | 后端 `/api/admin/*` 校验 `IsAdmin`（403/404） |
| **feed 混入坏视频** | P2 | 转码失败/文件缺失 | feed 过滤 `status='published'` + 转码成功 |
| **夜间设置页对比度 1.11:1** | P2 | 白底白字 | CSS 变量 |
| **断网暴露 `127.0.0.1:30080`** | P3 | 错误提示暴露内网 | 改「服务暂时不可用」 |

**截图**：`.dsh_tmp/user-shots3/`（78 张）
**验证**：headless + E2E + **P0 必须闭环**

### 3.2 子线 B：转译器 P5（agent `31612291`）——**已完成**

**状态**：✅ **`1d9b08d2`（205 checks/0）**——**P5 完成**（`interface{}`/类型断言/`errors.Is`）

**转译器总览**（205 checks）：
| 阶段 | 内容 |
|---|---|
| A | Go 运行逻辑（GOPATH/缓存/go list/构建标签/cgo 拒绝） |
| B | 多包 + go.mod + CMake 多 target |
| C | 并发（goroutine/chan/select/sync/Once/context/time/nil chan） |
| D | 网络（http server/client/tcp echo/http.Post） |
| P2 | 8 标准库（fmt/strings/strconv/errors/math/url/filepath/os） |
| P3 | 切片/struct/sort.Ints/bytes.Buffer |
| P4 | 方法/map/sort.Slice/io.ReadAll/Copy/[]byte |
| P5 | `interface{}`/类型断言/`errors.Is` |

**未支持（如实）**：非空接口/方法集（虚基类）、`errors.As`/`Wrap`、`encoding/json`（反射）、`reflect`、`cgo`、`plugin`。

**验证**：`cd tools/go2cpp-transpile && bash run_golden.sh` → **205 checks/0**

## 四、关键约束（硬）

1. **不把失败写成通过**；**未做项必须列明**；
2. **UI 测试 headless**（Playwright `headless=True`）——**不弹窗不抢焦点**；
3. **端口**：只用 **30010–30019**（避开 30000/30001/30080）；
4. **`src/**`/`include/**` 只读**（转译器/抖音 agent 不许改）；
5. **提交指名文件**（禁 `git add -A`、裸 `git commit`）；
6. **改公共头必须全量重编**；
7. **性能比值 ≤1.1×**（5 轮中位 + CV<5% + `taskset` 绑核 + 同窗）；
8. **每轮 ≥1 commit 或文件改动**（防空转）。

## 五、接棒后的最短路径（按序）

1. **读**：本文件 → `98-handoff.md` → `docs/reports/douyin-user-bugs-3-2026-11-30.md`；
2. **查**：`git log -1`（应 ≥ `1d9b08d2`）、`git status --short`（**只应有 `M data/douyin.db` + 截图**）；
3. **等/查 2 个 agent**：
   - 抖音 `9086498d`——若提交 → `run E2E` + **推送** + **部署公网** + **headless 验证 9 bug**；
   - 转译器 `31612291`——**已完成**（`1d9b08d2`）→ **推送**（若未推）；
4. **若 agent 失败** → **自己修 P0 上传闭环**（**优先**）；
5. **推送**：Windows 侧 `python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py`；
6. **部署**：见 §2.4；
7. **建自己的定时任务**（20 分钟）；**父的 `schedule-b5edee0b` 已停**。

---

**交接时间**：2026-11-30 14:00（Asia/Shanghai）
**接棒**：`07d33926`（已在跑）
