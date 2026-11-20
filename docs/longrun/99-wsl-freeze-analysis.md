# 99 · WSL 突然卡死诊断与修复（2026-11-18 / 11-20）

> 诊断时间 2026-11-20 17:22–17:35 CST，WSL 当时已恢复。全程只读：未 `wsl --shutdown`、未重启 WSL、未删数据、未改仓库 src/include/cmake。

## 1. 结论

- **确定**：两次都不是内核 panic / OOM / Windows 崩溃。卡死时 Linux 日志完全静默（11-20 16:50:18→17:20:41 仅 4 行）；Windows 事件 3 天 0 条 WSL/Lxss/Hyper-V 错误；`blocked for more than`/`oom-kill`/`hung_task`/`soft lockup` 均为 0。
- **确定**：`.wslconfig` 过配——`memory=20GB`＝物理 31.2GiB 的 64%，`swap=24GB`；11-18 单日 **27 次** VM 启动。
- **确定**：systemd 启动 9.5–12.3s > WSL `WaitForBootProcess` 的 10s 阈值；5 天 **63 次** `/sbin/init failed to start within 10000ms`。
- **最可能**：`vmIdleTimeout`(默认 60s) 的空闲关闭与 `/mnt/e` 活跃 9p IO 抢跑，关闭卡在 9p/balloon 回收 → VM 半退出（vmmemWSL 残 609MB），`wsl.exe` 全超时、`\\wsl.localhost` 报 1326。
- **已排除**：9p 服务端持续故障（`p9io.cpp` 无时间相关性）、OOM、Windows 内存耗尽。
- **无法确认**：11-18 22:20 的 journal 已被轮转删除（789MB/2.8h），第一次只能靠 rsyslog 推断。

## 2. 时间线

| 时刻（CST） | 事件 | 证据 |
|---|---|---|
| 11-18 14:03–22:56 | **27 次 VM 启动**（21:13–21:28 每 2–5 分钟一次） | `hv_balloon` ×27 |
| 11-18 22:00:03 / 22:00:31 | 当天最后一次启动；Xorg 崩溃刷屏（22:01–22:24 共 525 行） | `hv_balloon` / `kern.log` |
| 11-18 ~22:20 | **用户观测卡死** | — |
| 11-18 22:24:57 | VM 重启，22:24:59 docker/mysql/xrdp 拉起 | `hv_balloon` / `syslog` |
| 11-20 15:50:40 | 当天第 8 次 VM 启动 | `hv_balloon` |
| 11-20 16:49:56 | `journald: user-1000.journal corrupted or uncleanly shut down` | `syslog` |
| 11-20 16:50:18 | **最后一条日志**；16:50–17:19 仅 4 行 | `syslog` |
| 11-20 ~17:00 | **用户观测卡死**（日志已静默 10 分钟） | — |
| 11-20 17:20:41 | VM 重启；17:20:50 又 init 超时 | `hv_balloon` / `kern.log` |

## 3. 证据

### 3.1 版本与配置
```text
WSL 2.5.10.0 / 内核 6.6.87.2-1 / WSLg 1.0.66 / MSRDC 1.2.6074 / Windows 10.0.26200.9974
uname: 6.6.87.2-microsoft-standard-WSL2 #1 SMP PREEMPT_DYNAMIC 2025-06-05；Ubuntu 24.04
ext4.vhdx 78.68GiB @ D:\Program Files\linux\Ubuntu；free -h: Mem 19Gi/1.2Gi used，Swap 24Gi 全空
物理 31.22GiB，负载 71%；.wslconfig(1261B, 10-12): memory=20GB swap=24GB processors=12
```
### 3.2 卡死窗口日志静默（最关键）
```text
grep -acE "^2026-11-20T(16:5[0-9]|17:0[0-9]|17:1[0-9])" /var/log/syslog → 4
journalctl --list-boots: -1 15:49:54→16:53:50（之后彻底断）；0 从 17:20:40
kern.log 同样 16:50 后无记录，下一条是 17:20:41 重启日志
```
内核日志静默＝内核无法写 kmsg，不只是进程挂死。
### 3.3 启动超时 63 次
```text
grep -ac WaitForBootProcess /var/log/syslog → 63；Startup finished in 9.548s/9.452s/12.338s（阈值 10s）
```
mysql+docker+rabbitmq+xrdp+lightdm 使启动卡在阈值边缘；超时即走失败分支，可能留半初始化状态。
### 3.4 9p：**不支持**为主因
```text
grep -ac "p9io.cpp" /var/log/syslog → 66；11-15 起每天 0–3 次且均匀，11-20 16:45→17:20 之间 0 次
```
`Operation canceled @p9io.cpp:258 (AcceptAsync)` 是 9p 连接关闭常态噪声。`/mnt/c,d,e,f` 全为 `9p rw,noatime,cache=5,msize=65536` 且无调优——**诱发条件**，非触发器。
### 3.5 Windows 侧无崩溃
```text
wevtutil System(Level1/2,3天)：120122 字符，wsl/lxss/hyper-v/vmcompute/hns/bugcheck 命中 0
Hyper-V-{Compute,Worker,Hypervisor} rc=5（需管理员）；6005/6006/6008/1074 仅正常关机/启动
vmmemWSL 当前 2.62GiB；用户观测卡死时 609MB
```
无 Hyper-V/WSL 崩溃、无 dump/蓝屏 → 问题在 `wslservice` 与 VM 生命周期，不在内核或宿主。

## 4. 五方向裁决

| # | 方向 | 裁决 | 依据 |
|---|---|---|---|
| 1 | 9p/DrvFs | 诱发条件，非根因 | p9 错误无时间相关性；卡死窗口 0 报错；/mnt 全 9p 无调优 |
| 2 | 内存/vmmem | 共因（过配） | 20GB=64% 物理；卡死时 vmmem 仅 609MB，非 OOM 而是关闭半途 |
| 3 | 进程/僵尸 | 无证据 | 当前 88 进程、僵尸 0、无 cmake/ninja/rsync 残留；卡死时无快照 |
| 4 | 内核/版本 | 高度可疑 | 2.5.10+6.6.87.2；vmIdleTimeout 60s 与 10s 启动阈值不匹配（63 次） |
| 5 | 事件日志 | 已排除 | Windows 3 天 0 相关错误，无 dump |

## 5. 修复 A：`.wslconfig`（已备份 `.wslconfig.bak`，待审核后生效）

```ini
[wsl2]
processors=12
memory=12GB          # 原 20GB→12GB：物理 38%，给 Windows 留 19GB
swap=8GB             # 原 24GB→8GB：编译峰值兜底，别把 IO 压到 ext4.vhdx
vmIdleTimeout=60000  # 显式固定默认值；复现则改 -1
kernelCommandLine=fs.file-max=1048576 net.core.somaxconn=1024
nestedVirtualization=true
localhostForwarding=true
[experimental]
autoMemoryReclaim=gradual
```
不定 8GB 的理由：31.2GiB 物理 + 12 vCPU + `-j8` 编译 + mysqld(393MB)+rabbitmq(140MB)+docker 常驻，8GB 在峰值会 VM 内 OOM；只跑单模块时可降 8GB。

## 6. 修复 B：/mnt 大 IO 规范

1. 构建目录一律放 ext4：`/UserData/CodexWorkSpace/Go2cpp/.build-*`，不在 `/mnt/e` 下 `cmake -B`。
2. 必须写 /mnt 时：`rsync --bwlimit=20M --inplace --whole-file`，单次 <2GB/<5k 文件，不与 `-j8` 并行。
3. 编译与 rsync **串行**；构建日志留 ext4（现 `log/` 已在），不重定向到 `/mnt/e`。

## 7. 修复 C：`\\wsl.localhost`(1326) 替代

```bat
:: 导出（绕过 9p 元数据）
wsl -d Ubuntu -- tar -C /UserData/CodexWorkSpace/Go2cpp -cf - docs | tar -C D:\backup -xf -
:: 导入
tar -C D:\src -cf - . | wsl -d Ubuntu -- tar -C /UserData/CodexWorkSpace/Go2cpp -xf -
```
单文件用 `wsl -d Ubuntu -- cat /path/f > D:\f`。`\\wsl$\Ubuntu` 与 `\\wsl.localhost\Ubuntu` 等价，1326 时都不可用，别反复重试 Explorer。

## 8. 验证

1. `wsl --version` / `wsl -l -v` / `wsl --status` 均 <2s；`wsl bash -lc "grep -E '^(MemTotal|SwapTotal)' /proc/meminfo"` → 12GiB/8GiB；`nproc` → 12；`grep -c drvfs /proc/mounts` → 4。
2. 压测：`dd if=/dev/zero of=/mnt/e/io_test.bin bs=1M count=2048 oflag=direct` 期间 `wsl -l -v` 仍秒回，完事 `rm`。
3. 48h：`grep -c "hv_balloon: Max. dynamic memory" /var/log/syslog` 日增 <3；`grep -c WaitForBootProcess` 趋 0。
4. 复现取证：`dmesg -T | tail -50` → `journalctl -b -1 -n 50` → `wsl -l -v` 计时 → `Get-WinEvent -LogName System -MaxEvents 50`。

## 9. 未做 / 风险 / 回滚

- 未做：未 `wsl --shutdown`（会打断构建）、未改 `/etc/wsl.conf`、systemd 单元、WSLg、挂载参数。
- 风险：新 `.wslconfig` **须 `wsl --shutdown` 才生效**（本次未执行，需你批准）；12GB 下同时 mysqld+rabbitmq+docker+`-j8` 仍可能吃紧。
- 回滚：`copy C:\Users\m\.wslconfig.bak C:\Users\m\.wslconfig` 后 `wsl --shutdown`；复现则 `vmIdleTimeout=-1`，仍复现 `wsl --update`。
