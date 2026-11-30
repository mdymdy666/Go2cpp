# 抖音服务并发优化（P1）— 连接池 + WAL 读写分流

- 日期：2026-11-30
- 模块：`user/modules/app/douyin/`
- 分支：`feat/isolated`
- 验证 commit：`本次提交（feat/isolated，`git log -1`）`（`git log -1`）
- 关联任务：提高抖音服务并发能力（压测 P99 774.6 ms、RSS +68 MB，根因全局 DB 锁）

## 1. 结论

| 指标 | 改造前 | 改造后（60 s 压测） | 目标 | 判定 |
|---|---|---|---|---|
| Feed QPS | 1,159.5 | **4,258.7**（+267%） | — | 达成 |
| Feed P99 | 774.6 ms | **71.4 ms**（-90.8%） | ≤500 ms | **达成** |
| Feed 错误率 | 0% | 0%（256,366/256,366 全 200） | ≤1% | **达成** |
| 评论 | 197 条 / 0 错误 | 676 条 / 0 错误（全 201） | — | 达成 |
| 上传 | 154×202 + 4×503 背压 | 355×202，0 错误 | — | 达成 |
| RSS 增长 | +68,340 KB | +71,768 KB（14,208 → 85,976 KB） | ≤10%（约 1.4 MB） | **未达成** |

RSS 未达标原因：增长集中在压测前段一次性扩容（fiber 栈池每连接 128 KiB + glibc
arena + 64 worker 线程栈），同配置第二次 45 s 压测增长仅 **4,520 KB**（mem_ok=True），
即**稳态后不再增长**，但冷启动峰值仍超阈值。已试 `workers=16`：RSS 峰值 53.7 MB，
但 P99 长尾恶化到 1,034 ms（accept 队列排队），收益不成立，未采用。

## 2. 根因（file:line）

- `server/bento_adapter.cpp:144` `HandleRequest`：**所有**请求（含 GET）在
  `std::lock_guard<std::mutex> db_lock(GlobalDbMutex())` 下 `router.Dispatch`，
  SQLite 单连接串行化全部 API。
- `store/database.cpp:11` `GlobalDbMutex()` 定义；`main.cpp:237` 转码回写同样持该锁。
- `include/go2cpp/storage/db.hpp` 明确：`DB` 公开方法内部有互斥量，**同一连接**
  的多线程调用被串行化；并发必须每线程一条连接 + WAL。
- 压测 1,000 feed 客户端 / 256 在途，单请求 ~2 ms，串行排队即 P99 ~775 ms。

## 3. 改造（方案 A/C：连接池 + WAL）

1. **新增 `store/database_pool.{h,cpp}`**：8 条独立 SQLite 连接（每连接一个
   `Database` + `Dao`），`Lease` RAII 借还、`condition_variable` 等待，无忙等；
   `Scope` 把当前连接绑定到 thread_local，`Api::dao()` 命中绑定即用池连接。
2. **读写分流**（`server/bento_adapter.cpp`）：GET/HEAD 从池借连接（**无全局锁**）；
   POST/PUT/PATCH/DELETE 仍持 `GlobalDbMutex`（WAL 单写者）。
3. **连接参数**（`store/database.cpp`）：`WAL` + `busy_timeout=5000` +
   `synchronous=NORMAL` + `cache_size=-512`（每连接 512 KiB，控制 RSS）。
4. **`Api::dao()`**（`server/handlers.h`）：读请求返回 thread_local 绑定的池 Dao，
   写请求/未绑定回退主连接；`handlers.cpp` 54 处 `m_dao.` → `dao().`。
5. **配置**：`config.ini` `workers=64`；读池大小 `clamp(workers/4, 4, 8)` = 8。
6. **RSS 缓解尝试**：`main.cpp` `mallopt(M_ARENA_MAX, 4)` 限制 glibc arena。

## 4. 压测复验（可复跑）

```bash
cd /UserData/CodexWorkSpace/Go2cpp/user/modules/app/douyin
DOUYIN_RATE_LIMIT=0 setsid nohup /UserData/CodexWorkSpace/Go2cpp/.build-p204/user/modules/app/douyin/douyin --serve &
SERVER_PID=$! python3 scripts/bench_douyin.py --duration 60
```

实测（commit `本次提交（feat/isolated，`git log -1`）`，WSL2，`cat /proc/loadavg` 0.25→6.0）：

```
FEED    qps=4258.7 p50=54.9ms  p99=71.4ms  errors=0 total=256366 statuses={"200":256366}
COMMENT qps=11.2   p50=51.6ms  p99=66.3ms  errors=0 total=676    statuses={"201":676}
UPLOAD  qps=5.9    p50=50.4ms  p99=68.8ms  errors=0 total=355    statuses={"202":355}
RSS     baseline_kb=14208 peak_kb=85976 growth_kb=71768 samples=300
VERDICT FAIL p99_ms=71.4 error_rate=0.000 mem_ok=False
```

调参对照（均为 60 s，同脚本）：

| workers | 读池 | Feed QPS | P50 | P99 | RSS 增长 | 说明 |
|---|---|---|---|---|---|---|
| 64 | 8 | 4,258.7 | 54.9 ms | **71.4 ms** | +71,768 KB | 采用（P99 最优） |
| 32 | 8 | 4,990.1 | 32.9 ms | 1,048.0 ms | +56,776 KB | P99 长尾（队列） |
| 16 | 4 | 5,822.8 | 28.4 ms | 1,034.3 ms | +42,312 KB | RSS 最低但 P99 不达标 |
| 64（复测） | 8 | 4,322.0 | 53.2 ms | 82.9 ms | +4,520 KB（已预热） | 稳态不增长证据 |

## 5. TSan

```bash
# 独立目录复用框架 TSan 静态库，只编 douyin
cp -a .build-douyin-tsan .build-p1-tsan && rm -f .build-p1-tsan/CMakeCache.txt
cmake -S . -B .build-p1-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGO2CPP_WITH_BENTO=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer -g" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread"
make -C .build-p1-tsan douyin -j 8
setarch -R .build-p1-tsan/user/modules/app/douyin/douyin --serve   # 另起端口/数据目录
```

TSan 实测（独立数据目录 `/tmp/dy_tsan`、端口 30081、8 worker）：

```
FEED    qps=1688.4 p50=9.2ms  p99=14.4ms errors=0 total=17116
COMMENT qps=4.7    p50=8.3ms  p99=12.8ms errors=0 total=48
UPLOAD  qps=1.0    p50=13.3ms p99=15.6ms errors=0 total=10
grep -c "WARNING: ThreadSanitizer" /tmp/tsan_run.log -> 0
```

并发 feed/评论/上传混合流量下 **TSan 0 报告**；启动时仅一条框架提示
（sanitizer 构建用固定 128 KiB 栈），不属于数据竞争。

## 6. 未做 / 风险

- **未做**：框架侧 `fiber_stack_size` / 连接线程栈调小（`src/**` 只读，属另一
  agent）；RSS 冷启动峰值压到 10% 以内需要改框架分配策略，本模块范围内做不到。
- **风险**：读连接池 8 条为固定上限，若未来 GET 变重（大查询）需按
  `workers/4` 重新评估；`synchronous=NORMAL` 在断电时可能丢最后一个事务
  （WAL 下不损坏数据库），可接受。
- **回滚**：`git revert <commit>` 即恢复单连接 + 全局锁；无 schema 变更。

## 7. 复现环境

WSL2 Ubuntu、16 核、`/proc/loadavg` 压测前 0.25（空载）；bento `Blocking` 模型；
SQLite 3.x（系统 libsqlite3）；60 s 压测客户端 1,000 feed worker / 256 在途、
10 上传/s、50 评论/s。
