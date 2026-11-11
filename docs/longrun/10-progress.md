# 进度台账（每轮结束必须更新末条）

> 格式：轮次 | 日期 | 做了什么 | 验证命令与结果 | 提交 hash | 下一轮
> **规矩**：数字必须是自己复跑的；agent 的数字只能作为「待验收」。

---

## 已完成（摘要，详细见 git log）

| 阶段 | 内容 | 证据 |
|---|---|---|
| 跨平台·底座 | platform（wake_event 生命周期、dirent 不抛、只读目标快速失败、`SO_LINGER` 污染 accepted 连接） | `d5f2377` |
| 跨平台·network | wsa_poll 事件映射（写方向/HUP 永不唤醒）、注册锁、token 槽表、错误域、MSG 白名单、ABBA | `5bd655a` |
| 跨平台·storage | kv 拆门、GroupSync 的 WAL 生命周期 UAF、rename 后目录 fsync、Get 快路径 epoch UAF | `d0671d5`/`adb83dc` |
| 跨平台·tunnel | RelayBytes 空闲超时、半关闭语义、句柄截断、零长 WriteV/Read | `7f5d906` |
| 跨平台·p2p | 14 TU + mock_nat 迁 platform、CreateSocket 的 WSA 初始化、UDP 的 ICMP 错误、地址族防御、**拆门** | `ab32b0d`/`389e9f8`/`1ca9d9c`/`39f2379` |
| 跨平台·rpc | Winsock 移植（`/Zc:preprocessor` 修 `__VA_ARGS__` 宏展开）、双平台全绿 | `845db09` |
| 跨平台·os | proc/channel/raw_io 补桩 121 符号，Windows `go2cpp_os` 链接通过 | `959f75f` |
| 跨平台·bento | 44/44 TU MSVC 可编译、全量构建；TCP 层五类根因（`::close` 关 SOCKET / errno 域 / **UCRT EAGAIN≠EWOULDBLOCK** / `/proc/self/fd` / 内核行为差异）→ **transport 双平台全绿** | `ee89933`/`8d2a04a`/`fcba74d`/`72b8915`/`4f297a9` |
| 正确性·审查 | platform/tunnel/kv 三个 R3 复查收敛；network/scheduler/os 的 R1+P0/P1 修复 | 见 phase3-plan §9 |

---

## 本轮（L01 · 2026-11-12）

**做了什么**：建立长任务上下文目录（`docs/longrun/`），写出总纲、进度台账、模块矩阵；把定时任务从 15 分钟改为 25 分钟。

**验证**：文档类，无代码验证；`git status` 确认只新增 `docs/longrun/`。

**提交**：见本条末尾 hash。

**下一轮（L02）**：P0 收尾 —— `bento` 剩余 3 项（`link_server` 2/1468、`ws_server` 7、`omni_server_m1` 1）。等 `link_server+ws_server` 那个 agent 回报后先验收；`omni_server_m1` 用「打印真实计数值」定位（见 phase3-plan §6 的 R34 备注）。

---

## 当前状态

- **HEAD**：见 git log 最新。
- **正在跑的 agent**：`link_server + ws_server` 修复（1 个）。
- **模块矩阵**：见 `30-module-matrix.md`。
- **已知阻塞**：无。
