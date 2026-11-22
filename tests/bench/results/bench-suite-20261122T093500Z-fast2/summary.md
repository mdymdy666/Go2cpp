# bench suite summary

- 时间(UTC)：20261122T092255Z
- 主机/内核：DESKTOP-S3JHU55 / Linux 6.6.87.2-microsoft-standard-WSL2 x86_64
- CPU：AMD Ryzen 9 8945HX with Radeon Graphics（nproc=12）
- 绑核：CPU=10，CPU_PAIR=10,11
- 轮数：15（进程级，另有 1 轮预热不计入）
- loadavg 门禁：1.5
- 起始 loadavg：0.42 0.77 1.28 1/473 1288
- 编译器：g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0

| bench | metric | unit | n | median | CV% | p50 | p99 | valid |
|---|---|---|---:|---:|---:|---:|---:|---|
| fast_channel | fast-cap0_ns_per_msg | ns/msg | 15 | 151.12 | 24.03 | 151.12 | 233.43 | True |
| fast_channel | fast-cap1024_ns_per_msg | ns/msg | 15 | 15.31 | 11.53 | 15.31 | 20.27 | True |
| fast_channel | fast-cap64_ns_per_msg | ns/msg | 15 | 8.57 | 41.0 | 8.57 | 23.52 | True |
| fast_channel | fast-try-1T_ns_per_msg | ns/msg | 15 | 4.49 | 3.37 | 4.49 | 4.63 | True |
| fast_channel | fiber-fast-cap0_ns_per_msg | ns/msg | 15 | 143.56 | 2.51 | 143.56 | 149.55 | True |
| fast_channel | fiber-fast-cap1024_ns_per_msg | ns/msg | 15 | 6.77 | 13.93 | 6.77 | 9.29 | True |
| fast_channel | fiber-fast-cap64_ns_per_msg | ns/msg | 15 | 11.01 | 9.71 | 11.01 | 13.1 | True |
| fast_channel | fiber-spsc-cap64_ns_per_msg | ns/msg | 15 | 9.13 | 8.32 | 9.13 | 11.26 | True |
| fast_channel | spsc-cap1024_ns_per_msg | ns/msg | 15 | 16.99 | 38.24 | 16.99 | 45.7 | True |
| fast_channel | spsc-cap16_ns_per_msg | ns/msg | 15 | 21.21 | 11.44 | 21.21 | 30.45 | True |
| fast_channel | spsc-cap256_ns_per_msg | ns/msg | 15 | 20.0 | 25.45 | 20.0 | 36.14 | True |
| fast_channel | spsc-cap64_ns_per_msg | ns/msg | 15 | 18.4 | 27.3 | 18.4 | 39.3 | True |
| fast_channel | spsc-try-1T_ns_per_msg | ns/msg | 15 | 1.23 | 5.1 | 1.23 | 1.34 | True |

> p99 为最近秩 `ceil(0.99*n)`；n=5 时等于最大轮，仅作上界。
> json/math 的 n=25 来自 5 进程 × 每进程 5 轮（轮内交替）。
> fast_channel 以 `reps=1` 运行，每进程 1 个样本，n=5。
