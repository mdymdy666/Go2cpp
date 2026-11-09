# 代码级等价迁移参考（platform_diff_code）

> **最终验收标准（用户 2026-11-09）**：
> **本项目所有 Linux 相关代码，都必须在开源库（带名字和版本）里找到等价实现，并给出等价迁移方案。**
> **姊妹文档**：`important_docs/platform_diff/`（**API 语义层**：48 类系统调用 × Windows 等价 × 三档判定）；
> 本文档是**代码级**：逐个 `文件:行` → 开源库 `文件:函数` → 迁移方案。
> **增量**：本文档持续增补；`INVENTORY.md` 的「状态」列是覆盖度的唯一依据。

---

## 0. 与 `platform_diff/` 的分工（不要重复）

| 文档 | 粒度 | 回答什么 |
|---|---|---|
| `platform_diff/` | **API 语义** | 「`sendmsg` 在 Windows 有什么等价 API？语义差在哪？」 |
| **`platform_diff_code/`** | **代码点** | 「`socket.cpp:1461` 这行 `sendmsg` 调用，libuv 1.53 的哪个函数做了等价的事？我该怎么改？」 |

---

## 1. 验收标准（每个代码点必须四件齐）

| # | 项 | 要求 | 反例（不合格） |
|---|---|---|---|
| 1 | **代码点定位** | `文件:行` + **原代码片段**（3-5 行） | 「某处调用了 sendmsg」 |
| 2 | **开源库等价实现** | **项目名 + 版本 + `文件:函数`（可 read 到）** | 「libuv 有这个」 |
| 3 | **等价性说明** | 为什么等价（或差在哪 + 补偿） | 「照抄即可」 |
| 4 | **迁移方案** | 改后代码骨架 / 调用层替换点 | 「封装一下」 |

> **三档判定**沿用 `00-method.md`：`等价` / `近似等价（须论证）` / `不可能等价（须论证）`。
> **「开源库必须带版本」**：同一 API 在不同版本行为可能不同（如 libuv 的 AFD 路径）。

---

## 2. 覆盖度目标（分三级，按「产品代码优先」）

| 级别 | 范围 | 代码点数（估） | 目标 | 状态 |
|---|---|---:|---|---|
| **L1 产品代码** | `src/` + `include/` | ~1200 | **100% 覆盖**（每个代码点都有四件） | 增量中 |
| **L2 测试代码** | `tests/` | ~1100 | 覆盖「引用平台 API 的测试」+ 说明为何不需要迁移 | 待开始 |
| **L3 工具/基准/示例** | `benchmarks/` `tools/` `user/` `app/` `mcp/` | ~800 | **抽样 + 分类说明**（工具类可不迁移，但必须标注） | 待开始 |

**总盘**：3302 个代码点 / 452 个文件（`INVENTORY.md` 有逐文件清单）。

---

## 3. 目录结构

```
platform_diff_code/
├── README.md              # 本文（验收标准 + 覆盖度）
├── INVENTORY.md           # 全量清单：452 文件 × 代码点数 × 分类 × 状态
├── by-module/             # 按模块分析（主体）
│   ├── concurrency.md     # futex/channel/sync/parking_condition/fiber
│   ├── network.md         # epoll/socket/io_backend/hook
│   ├── os.md              # proc/file/dir/pty/shm/mq/monitor
│   ├── storage.md         # wal/sstable/rename/fsync
│   ├── time.md            # clock_gettime/nanosleep
│   ├── memory.md          # mmap/mprotect
│   ├── signals.md         # signal/sigaltstack
│   └── ...
└── by-api/                # 按 API 反查（可选）
```

---

## 4. 分析模板（每个代码点一段，**格式固定**）

```markdown
### `src/network/socket.cpp:1461`

**原代码**（Linux 分支）
```cpp
return sendmsg(fd, message, flags);          // 一次提交 iovec 数组
```

**开源库等价实现**：libuv **1.53.0** `src/unix/udp.c:uv__udp_sendmsg` ↔ `src/win/udp.c:uv__udp_send`（`WSASend`）
**等价性**：`近似等价`——libuv 在 Windows 侧**不合并多段**，而是要求调用方已构造 WSABUF 数组；
差异：段数上限（`WSABUF.dwBufferCount` 是 DWORD）、单段 ≤4GiB-1。
**迁移方案**：
1. 用 `WSASendMsg`（`WSAIoctl` 取指针）保持 scatter-gather 语义；
2. 降级路径按序合并成单缓冲（一次拷贝，保边界）；
3. 参考本项目已落地的 `SendMsgOnce`（`socket.cpp:410-492`）。
```

---

## 5. 增量机制

1. 每完成一个模块 → 更新 `INVENTORY.md` 的**状态列**（`TODO` → `DOING` → `DONE`）；
2. 每完成一个模块 → 在本文 §6「进度」加一行（模块 / 代码点数 / 已完成 / commit）；
3. **不允许**把「抽样代表」写成「已覆盖」——INVENTORY 逐文件计数，抽查可对账。

---

## 6. 进度（每完成一个模块更新）

| 模块 | 文件数 | 代码点数 | 已完成 | 状态 | commit |
|---|---:|---:|---:|---|---|
| `src/concurrency` | 8 | 135 | **135** | ✅ DONE | `7586fe7` |
| `src/network` | 22 | 199 | **199** | ✅ DONE | `d7c21d9` |
| `src/os` | 22 | 269 | **269** | ✅ DONE | 本提交 |
| `src/platform` | — | 31 | 0 | TODO | — |
| `src/storage` | — | 29 | 0 | TODO | — |
| `src/path` | 5 | 34 | **34** | ✅ DONE | 本提交 |
| `src/debug` | 10 | 50 | **50** | ✅ DONE | 本提交 |
| `src/bento` | 13 | 119 | **119** | ✅ DONE | 本提交 |
| `src/rd_net` | — | 27 | 0 | TODO | — |
| `src/media` | — | 27 | 0 | TODO | — |
| `include/go2cpp` | 64 | 365 | **365** | ✅ DONE | 本提交 |

---

## 7. 不可迁移的代码点（必须显式标注，不假装）

| 类型 | 例子 | 处理 |
|---|---|---|
| Linux 专属功能 | `bpf/` eBPF 程序、`/proc/sys` 调优 | 标 `不可能等价` + 给能力位/显式拒绝方案 |
| 测试代码里的 Linux 专属断言 | `tests/os/monitor/` 读 `/proc` | 标 `测试不迁移` + Windows 侧 SKIP 理由 |
| 工具/基准 | `tools/startup_cost/` 用 futex 测 park 延迟 | 标 `工具不迁移` + 给 Windows 替代测法 |
