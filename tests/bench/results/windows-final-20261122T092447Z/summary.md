# Windows 绑核复跑 summary

- 时间(UTC)：20261122T092447Z
- 主机：DESKTOP-S3JHU55 / Windows-11-10.0.26200-SP0
- 逻辑 CPU：32，物理核：16
- 单线程绑核：[30]；fast_channel 绑核：[30, 31]；CPU 利用率门禁：25.0%
- 进程轮数：15

| platform | metric | n | median | CV% | p50 | p99 |
|---|---|---:|---:|---:|---:|---:|
| mingw | fast-cap0_ns_per_msg | 15 | 203.5 | 7.68 | 203.5 | 264.07 |
| mingw | fast-cap1024_ns_per_msg | 15 | 5.17 | 11.45 | 5.17 | 7.39 |
| mingw | fast-cap64_ns_per_msg | 15 | 5.26 | 46.41 | 5.26 | 16.65 |
| mingw | fast-try-1T_ns_per_msg | 15 | 4.64 | 0.66 | 4.64 | 4.74 |
| mingw | fiber-fast-cap0_ns_per_msg | 15 | 695.31 | 1.52 | 695.31 | 719.25 |
| mingw | fiber-fast-cap1024_ns_per_msg | 15 | 8.29 | 1.38 | 8.29 | 8.53 |
| mingw | fiber-fast-cap64_ns_per_msg | 15 | 27.64 | 4.07 | 27.64 | 32.16 |
| mingw | fiber-spsc-cap64_ns_per_msg | 15 | 25.44 | 0.9 | 25.44 | 26.01 |
| mingw | hub_single_ns_per_iter | 15 | 144.0 | 1.14 | 144.0 | 148.3 |
| mingw | lease_lateness_p50_ms | 15 | 17.0 | 29.29 | 17.0 | 27.0 |
| mingw | lease_renew_ns_per_op | 15 | 32.5 | 0.6 | 32.5 | 33.0 |
| mingw | spsc-cap1024_ns_per_msg | 15 | 10.65 | 1.84 | 10.65 | 10.99 |
| mingw | spsc-cap16_ns_per_msg | 15 | 11.04 | 21.69 | 11.04 | 21.28 |
| mingw | spsc-cap256_ns_per_msg | 15 | 10.68 | 14.78 | 10.68 | 17.3 |
| mingw | spsc-cap64_ns_per_msg | 15 | 10.56 | 2.11 | 10.56 | 11.12 |
| mingw | spsc-try-1T_ns_per_msg | 15 | 1.01 | 1.96 | 1.01 | 1.07 |
| msvc | fast-cap0_ns_per_msg | 15 | 107.06 | 2.92 | 107.06 | 111.5 |
| msvc | fast-cap1024_ns_per_msg | 15 | 4.5 | 4.5 | 4.5 | 5.21 |
| msvc | fast-cap64_ns_per_msg | 15 | 12.11 | 28.41 | 12.11 | 15.83 |
| msvc | fast-try-1T_ns_per_msg | 15 | 4.62 | 0.51 | 4.62 | 4.68 |
| msvc | fiber-fast-cap0_ns_per_msg | 15 | 223.36 | 1.04 | 223.36 | 227.86 |
| msvc | fiber-fast-cap1024_ns_per_msg | 15 | 7.22 | 3.9 | 7.22 | 8.32 |
| msvc | fiber-fast-cap64_ns_per_msg | 15 | 12.86 | 4.74 | 12.86 | 15.02 |
| msvc | fiber-spsc-cap64_ns_per_msg | 15 | 13.49 | 16.23 | 13.49 | 22.7 |
| msvc | hub_single_ns_per_iter | 15 | 188.6 | 1.79 | 188.6 | 197.1 |
| msvc | lease_lateness_p50_ms | 15 | 14.0 | 45.12 | 14.0 | 19.0 |
| msvc | lease_renew_ns_per_op | 15 | 24.1 | 0.5 | 24.1 | 24.3 |
| msvc | spsc-cap1024_ns_per_msg | 15 | 13.09 | 2.03 | 13.09 | 13.47 |
| msvc | spsc-cap16_ns_per_msg | 15 | 13.49 | 2.21 | 13.49 | 14.39 |
| msvc | spsc-cap256_ns_per_msg | 15 | 13.33 | 3.56 | 13.33 | 14.06 |
| msvc | spsc-cap64_ns_per_msg | 15 | 13.05 | 4.25 | 13.05 | 14.85 |
| msvc | spsc-try-1T_ns_per_msg | 15 | 2.76 | 6.93 | 2.76 | 3.24 |

> math_test / relay 每进程 1 个样本；fast_channel 以 reps=1 运行，每进程 1 个样本。
> p99 为最近秩 ceil(0.99*n)，n=5 时等于最大轮，仅作上界。
