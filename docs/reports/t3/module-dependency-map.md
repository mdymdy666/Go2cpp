# 模块依赖地图（自动提取，2026-11-24）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 数据来源：`cmake/*.cmake` 的 `add_library(go2cpp_*)` 与 `target_link_libraries(go2cpp_* ...)`。
> 用途：**模块化复用打包**的前提——先看清「谁依赖谁」，才能把「模块 + 依赖闭包」打成独立单元。

## 一、库 target 清单

- `go2cpp_app` → 依赖 5 个：`go2cpp_bento`, `go2cpp_bento_http`, `go2cpp_hash`, `go2cpp_log`, `go2cpp_network`
- `go2cpp_bento` → 依赖 4 个：`go2cpp_fec_controller`, `go2cpp_hash`, `go2cpp_platform`, `go2cpp_reorder_histogram`
- `go2cpp_bento_app` → 依赖 4 个：`go2cpp_bento`, `go2cpp_hash`, `go2cpp_os`, `go2cpp_platform`
- `go2cpp_bento_capability` → 依赖 0 个：（无）
- `go2cpp_bento_error` → 依赖 0 个：（无）
- `go2cpp_bento_http` → 依赖 2 个：`go2cpp_bento`, `go2cpp_network`
- `go2cpp_bento_keystore` → 依赖 2 个：`go2cpp_bento_error`, `go2cpp_encoding`
- `go2cpp_bento_omni` → 依赖 4 个：`go2cpp_bento`, `go2cpp_bento_http`, `go2cpp_bento_transport`, `go2cpp_channel`
- `go2cpp_bento_session` → 依赖 2 个：`go2cpp_bento`, `go2cpp_bento_transport`
- `go2cpp_bento_socks` → 依赖 2 个：`go2cpp_network`, `go2cpp_platform`
- `go2cpp_bento_transport` → 依赖 1 个：`go2cpp_platform`
- `go2cpp_bento_ws` → 依赖 2 个：`go2cpp_bento`, `go2cpp_network`
- `go2cpp_bufio` → 依赖 1 个：`go2cpp_error`
- `go2cpp_bwe_gcc` → 依赖 0 个：（无）
- `go2cpp_cache` → 依赖 0 个：（无）
- `go2cpp_channel` → 依赖 3 个：`go2cpp_context`, `go2cpp_debug_event`, `go2cpp_error`
- `go2cpp_compress` → 依赖 2 个：`go2cpp_error`, `go2cpp_hash`
- `go2cpp_config` → 依赖 5 个：`go2cpp_hash`, `go2cpp_log`, `go2cpp_platform`, `go2cpp_reflect`, `go2cpp_scheduler`
- `go2cpp_container` → 依赖 0 个：（无）
- `go2cpp_context` → 依赖 2 个：`go2cpp_error`, `go2cpp_scheduler`
- `go2cpp_control_flow` → 依赖 0 个：（无）
- `go2cpp_debug` → 依赖 6 个：`go2cpp_debug_event`, `go2cpp_fiber`, `go2cpp_io`, `go2cpp_json`, `go2cpp_scheduler`, `go2cpp_sync`
- `go2cpp_debug_event` → 依赖 0 个：（无）
- `go2cpp_distributed` → 依赖 1 个：`go2cpp_metrics`
- `go2cpp_encoding` → 依赖 1 个：`go2cpp_error`
- `go2cpp_error` → 依赖 0 个：（无）
- `go2cpp_fec_controller` → 依赖 0 个：（无）
- `go2cpp_fiber` → 依赖 3 个：`go2cpp_debug_event`, `go2cpp_log`, `go2cpp_migration_format`
- `go2cpp_frame` → 依赖 1 个：`go2cpp_hash`
- `go2cpp_future` → 依赖 2 个：`go2cpp_context`, `go2cpp_scheduler`
- `go2cpp_go_api` → 依赖 0 个：（无）
- `go2cpp_go_api_channel` → 依赖 1 个：`go2cpp_socket_bufio_standalone`
- `go2cpp_hash` → 依赖 0 个：（无）
- `go2cpp_hook` → 依赖 3 个：`go2cpp_config`, `go2cpp_fiber`, `go2cpp_io`
- `go2cpp_http3_picoquic` → 依赖 1 个：`go2cpp_quic_picoquic`
- `go2cpp_io` → 依赖 4 个：`go2cpp_context`, `go2cpp_debug_event`, `go2cpp_platform`, `go2cpp_scheduler`
- `go2cpp_json` → 依赖 1 个：`go2cpp_error`
- `go2cpp_kv` → 依赖 1 个：`go2cpp_log`
- `go2cpp_leveldb` → 依赖 0 个：（无）
- `go2cpp_log` → 依赖 0 个：（无）
- `go2cpp_math` → 依赖 0 个：（无）
- `go2cpp_media` → 依赖 3 个：`go2cpp_hash`, `go2cpp_media_bento_core`, `go2cpp_p2p`
- `go2cpp_media_bento_core` → 依赖 2 个：`go2cpp_fec_controller`, `go2cpp_reorder_histogram`
- `go2cpp_metrics` → 依赖 1 个：`go2cpp_network`
- `go2cpp_migration_format` → 依赖 0 个：（无）
- `go2cpp_net_addr` → 依赖 0 个：（无）
- `go2cpp_network` → 依赖 7 个：`go2cpp_context`, `go2cpp_hook`, `go2cpp_io`, `go2cpp_net_addr`, `go2cpp_platform`, `go2cpp_scheduler`, `go2cpp_sync`
- `go2cpp_os` → 依赖 2 个：`go2cpp_config`, `go2cpp_io`
- `go2cpp_os_monitor` → 依赖 4 个：`go2cpp_channel`, `go2cpp_json`, `go2cpp_network`, `go2cpp_scheduler`
- `go2cpp_p2p` → 依赖 2 个：`go2cpp_hash`, `go2cpp_platform`
- `go2cpp_path` → 依赖 0 个：（无）
- `go2cpp_platform` → 依赖 0 个：（无）
- `go2cpp_quic_picoquic` → 依赖 1 个：`go2cpp_network`
- `go2cpp_rand` → 依赖 0 个：（无）
- `go2cpp_rd_net` → 依赖 1 个：`go2cpp_network`
- `go2cpp_reflect` → 依赖 0 个：（无）
- `go2cpp_relay` → 依赖 1 个：`go2cpp_context`
- `go2cpp_relay_fake_clock` → 依赖 0 个：（无）
- `go2cpp_relay_pipe` → 依赖 2 个：`go2cpp_context`, `go2cpp_error`
- `go2cpp_reorder_histogram` → 依赖 0 个：（无）
- `go2cpp_replay_core` → 依赖 1 个：`go2cpp_runtime`
- `go2cpp_rpc` → 依赖 4 个：`go2cpp_frame`, `go2cpp_log`, `go2cpp_platform`, `go2cpp_reflect`
- `go2cpp_runtime` → 依赖 25 个：`go2cpp_channel`, `go2cpp_compress`, `go2cpp_config`, `go2cpp_container`, `go2cpp_context`, `go2cpp_control_flow`, `go2cpp_debug`, `go2cpp_encoding`, `go2cpp_error`, `go2cpp_fiber`, `go2cpp_future`, `go2cpp_hash`, `go2cpp_hook`, `go2cpp_io`, `go2cpp_log`, `go2cpp_math`, `go2cpp_metrics`, `go2cpp_network`, `go2cpp_os`, `go2cpp_os_monitor`, `go2cpp_path`, `go2cpp_rand`, `go2cpp_relay_pipe`, `go2cpp_scheduler`, `go2cpp_sync`
- `go2cpp_scheduler` → 依赖 3 个：`go2cpp_debug_event`, `go2cpp_fiber`, `go2cpp_log`
- `go2cpp_storage` → 依赖 1 个：`go2cpp_log`
- `go2cpp_sync` → 依赖 3 个：`go2cpp_context`, `go2cpp_debug_event`, `go2cpp_scheduler`
- `go2cpp_tunnel` → 依赖 6 个：`go2cpp_error`, `go2cpp_frame`, `go2cpp_hash`, `go2cpp_log`, `go2cpp_platform`, `go2cpp_relay_pipe`

## 二、依赖闭包大小（打包时要带多少库）

| 库 | 直接依赖 | 闭包（含自身） |
|---|---:|---:|
| `go2cpp_app` | 5 | **21** |
| `go2cpp_bento` | 4 | **5** |
| `go2cpp_bento_app` | 4 | **17** |
| `go2cpp_bento_capability` | 0 | **1** |
| `go2cpp_bento_error` | 0 | **1** |
| `go2cpp_bento_http` | 2 | **20** |
| `go2cpp_bento_keystore` | 2 | **4** |
| `go2cpp_bento_omni` | 4 | **23** |
| `go2cpp_bento_session` | 2 | **7** |
| `go2cpp_bento_socks` | 2 | **17** |
| `go2cpp_bento_transport` | 1 | **2** |
| `go2cpp_bento_ws` | 2 | **20** |
| `go2cpp_bufio` | 1 | **2** |
| `go2cpp_bwe_gcc` | 0 | **1** |
| `go2cpp_cache` | 0 | **1** |
| `go2cpp_channel` | 3 | **8** |
| `go2cpp_compress` | 2 | **3** |
| `go2cpp_config` | 5 | **9** |
| `go2cpp_container` | 0 | **1** |
| `go2cpp_context` | 2 | **7** |
| `go2cpp_control_flow` | 0 | **1** |
| `go2cpp_debug` | 6 | **12** |
| `go2cpp_debug_event` | 0 | **1** |
| `go2cpp_distributed` | 1 | **18** |
| `go2cpp_encoding` | 1 | **2** |
| `go2cpp_error` | 0 | **1** |
| `go2cpp_fec_controller` | 0 | **1** |
| `go2cpp_fiber` | 3 | **4** |
| `go2cpp_frame` | 1 | **2** |
| `go2cpp_future` | 2 | **8** |
| `go2cpp_go_api` | 0 | **1** |
| `go2cpp_go_api_channel` | 1 | **1** |
| `go2cpp_hash` | 0 | **1** |
| `go2cpp_hook` | 3 | **13** |
| `go2cpp_http3_picoquic` | 1 | **18** |
| `go2cpp_io` | 4 | **9** |
| `go2cpp_json` | 1 | **2** |
| `go2cpp_kv` | 1 | **2** |
| `go2cpp_leveldb` | 0 | **1** |
| `go2cpp_log` | 0 | **1** |
| `go2cpp_math` | 0 | **1** |
| `go2cpp_media` | 3 | **7** |
| `go2cpp_media_bento_core` | 2 | **3** |
| `go2cpp_metrics` | 1 | **17** |
| `go2cpp_migration_format` | 0 | **1** |
| `go2cpp_net_addr` | 0 | **1** |
| `go2cpp_network` | 7 | **16** |
| `go2cpp_os` | 2 | **13** |
| `go2cpp_os_monitor` | 4 | **19** |
| `go2cpp_p2p` | 2 | **3** |
| `go2cpp_path` | 0 | **1** |
| `go2cpp_platform` | 0 | **1** |
| `go2cpp_quic_picoquic` | 1 | **17** |
| `go2cpp_rand` | 0 | **1** |
| `go2cpp_rd_net` | 1 | **17** |
| `go2cpp_reflect` | 0 | **1** |
| `go2cpp_relay` | 1 | **8** |
| `go2cpp_relay_fake_clock` | 0 | **1** |
| `go2cpp_relay_pipe` | 2 | **8** |
| `go2cpp_reorder_histogram` | 0 | **1** |
| `go2cpp_replay_core` | 1 | **33** |
| `go2cpp_rpc` | 4 | **6** |
| `go2cpp_runtime` | 25 | **32** |
| `go2cpp_scheduler` | 3 | **5** |
| `go2cpp_storage` | 1 | **2** |
| `go2cpp_sync` | 3 | **8** |
| `go2cpp_tunnel` | 6 | **12** |
