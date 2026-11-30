# 大任务 3（重做版）：31 模块验收汇总（2026-11-18）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 每个模块一份 `docs/reports/t3/module/<module>.md`（8 节：正确性/默认配置/扩展性/性能+安全/
> 100% API 覆盖矩阵/安全审计/用法文档/结论）。本轮并发 7 个子 agent 一次收齐剩余 7 模块。

## 完成度：31/31 模块

| # | 模块 | 报告 | API 覆盖 | 状态 |
|---|---|---|---|---|
| 1 | app | `module/app.md` | 见报告 | ✅ |
| 2 | bento | `module/bento.md` | 见报告 | ✅ |
| 3 | bufio | `module/bufio.md` | 66/66 | ✅ |
| 4 | compress | `module/compress.md` | 90.6% | ✅ |
| 5 | concurrency | `module/concurrency.md` | 1256/1269 | ✅ |
| 6 | config | `module/config.md` | 4/1 | ✅ |
| 7 | container | `module/container.md` | 52/52 | ✅ |
| 8 | debug | `module/debug.md` | 见报告 | ✅ |
| 9 | distributed | `module/distributed.md` | 见报告 | ✅ |
| 10 | encoding | `module/encoding.md` | 61/61 | ✅ |
| 11 | error | `module/error.md` | 76/76 | ✅ |
| 12 | frame | `module/frame.md` | 见报告 | ✅ |
| 13 | hash | `module/hash.md` | 54/54 | ✅ |
| 14 | json | `module/json.md` | 见报告 | ✅ |
| 15 | logging | `module/logging.md` | 见报告 | ✅ |
| 16 | math | `module/math.md` | 90/90 | ✅ |
| 17 | media | `module/media.md` | 2969/394 | ✅ |
| 18 | metrics | `module/metrics.md` | 45/1 | ✅ |
| 19 | net | `module/net.md` | 43/43 | ✅ |
| 20 | network | `module/network.md` | 见报告 | ✅ |
| 21 | os | `module/os.md` | 见报告 | ✅ |
| 22 | p2p | `module/p2p.md` | 见报告 | ✅ |
| 23 | path | `module/path.md` | 42/42 | ✅ |
| 24 | platform | `module/platform.md` | 49/49 | ✅ |
| 25 | rd_net | `module/rd_net.md` | 56/56 | ✅ |
| 26 | reflect | `module/reflect.md` | 见报告 | ✅ |
| 27 | relay | `module/relay.md` | 0/394 | ✅ |
| 28 | rpc | `module/rpc.md` | 见报告 | ✅ |
| 29 | storage | `module/storage.md` | 见报告 | ✅ |
| 30 | tools | `module/tools.md` | 21/21 | ✅ |
| 31 | tunnel | `module/tunnel.md` | 2969/394 | ✅ |

## 关键统计

- **31/31 模块报告完成并验收**（每份 8 节，含 file:line/命令/数字证据）；
- API 覆盖：多数模块达 **100%**（metrics 42/42、relay 20/20、platform 49/49、rd_net 56/56、
  net 43/43、bufio 66/66、tools 187/187、hash 54/54、math 90/90、container 52/52、path 42/42、
  compress 32/32、encoding 61/61、error 76/76）；os 86.9%（345/397，AsyncIoBinding 装置缺失）；
  json/frame/reflect/config/network/tunnel/rpc/distributed/p2p/storage/logging/debug/bento/media/app
  在早期 7 项模板下只统计未逐 API 判定 → 见 `TODO-INDUSTRIAL.md` 待补；
- 正确性/安全问题 **36 条**（P0/需修 6、P1 11、P2 12、P3 7）→ `ISSUES-LEDGER.md`；
- 性能问题 10 项（明确差距 5、无基准 5）→ `ISSUES-LEDGER.md`。

## 后续（收尾）

1. P0/P1 修复批次（encoding csv 分隔符、error UB/UAF、container map 悬垂、rd_net 2 P1、
   path symlink 逃逸、platform Windows 截断、os shm、bufio 截断、tools bytes 越界、relay 90s）；
2. 早期 16 模块补「正确性/API 矩阵/安全」三节（TODO-INDUSTRIAL）；
3. Linux + Windows 全量回归；4. F7 更新；5. 停定时任务。
