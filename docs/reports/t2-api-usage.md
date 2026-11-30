# T2.2 public 接口用法演示（2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 用户要求：「所有筛选后的 public 测试并且演示全部的使用方法，example 也要同步更新」。
> 现实规模：2,969 个 public 方法（`scripts/scan_public_api.py`），不可能为每个方法写独立示例。
> 本报告给出**可执行的演示策略**与**已落地的演示**，并明确「未演示」的自动化追踪方式。

## 1. 策略：三层演示

| 层 | 载体 | 覆盖 | 验证方式 |
|---|---|---|---|
| L1 可运行示例 | `examples/<module>/`（main + README + build_and_run.sh） | 模块核心用法 | 编译 + 运行输出逐行核对 |
| L2 测试用例 | `tests/<module>/*.cpp`（已存在，2,969 方法中 394 tests-only） | 边界/并发/错误路径 | ctest / 直接运行 |
| L3 文档代码块 | `docs/modules/<module>.md` 的用法段 | 接口签名与语义 | 与 L1/L2 交叉引用（防漂移） |

## 2. 已落地演示（L1）

| 示例 | 覆盖 API | 验证证据 |
|---|---|---|
| `examples/kv/` | `KV::Open/Put/Get/Delete/NewIterator`（Iterator: `Valid/key/value/Next/SeekToFirst`） | 编译 rc=0；运行输出 `get hello = world` / `iter hello -> world` / `iter lang -> cpp` / `lang exists after delete = 0`（814d851） |
| `examples/logging/` | `LoggerManager::Configure/Get/ConfigureLogger/Flush`、`GO2CPP_LOG_INFO/WARN`、`LogItemWorker`、`MinimumLevelFilter`、`PatternFormatter`、`StdoutSink` | 编译 rc=0；输出 `[INFO] demo hello logging` / `[custom] [WARN] custom warn line`（5b957df） |
| `examples/bounded_queue/` | Channel/有界队列（既有） | 既有脚本 |
| `examples/file_transfer/`、`media_e2e/`、`audio_e2e/`、`sdl_render/`、`minimal/` | network/media/基础（既有） | 既有脚本（部分需 X11/音频设备） |

## 3. 未演示（诚实清单）

- **rpc**：`Server::Register/Listen/Stop`、`Client::Call/TryCall`、`GO2CPP_RPC_SERVICE`、`CallContext`
  ——用法在 `tests/rpc/test_rpc.cpp`（L2）有完整覆盖，L1 示例待补（需反射消息类型定义，下一轮）；
- **tunnel**：`TunnelServer/TunnelClient`、`MuxSession`——L2 有 `tests/tunnel/test_tunnel.cpp`，
  L1 待补；
- **p2p / distributed / debug / bento**：L2 有测试，L1 缺失（按 examples 审计的优先级）；
- 其余 300+ tests-only 方法：L2 覆盖，L1 不逐个演示（记录理由：示例按「模块核心路径」而非
  「每方法」）。

## 4. 自动化追踪（防遗漏）

- `scripts/scan_public_api.py`：每次输出 `public_methods / tests_only`，新增未演示 API 会进入
  tests-only 列表（需人工判定是用户 API 还是内部）；
- `scripts/check_doc_links.py`：文档与示例链接零失效；
- 建议 CI 增加：`scan_public_api.py --max 0` 的 tests_only 数量不增长（防止新增「只测不用」API）。

## 5. 下一步

1. 补 `examples/rpc/`（需先定义可反射的 Echo 消息类型，参考 `tests/rpc/rpc_test_support.hpp`）；
2. 补 `examples/tunnel/`（本地回环）；
3. 把 L1 示例链接写进对应 `docs/modules/*.md` 的用法段（防文档漂移）。
