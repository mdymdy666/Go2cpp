# Windows 本机运行级验证（第十八轮，修复前基线，2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 被测代码：真树 `4fb922c` 同步到 `E:\CodexWorkspace\Go2Cpp-sync`（sync 于 14:47，
> 早于 `75dd351`/`fe7b91e`）；构建 `E:\CodexWorkspace\Go2Cpp-sync-build`，
> MSVC Release，`GO2CPP_WITH_TLS=OFF`（与十七轮一致）。
> **结果：PASS 120 / FAIL 2**：
> - `p2p_test_p2p_interprocess` rc=77 = **SKIP**（与十七轮一致，Windows 上无
>   interprocess 用例，不是回归）；
> - `p2p_test_stun` rc=1：`test_stun.cpp:602 Symmetric 检测结果 PortRestrictedCone`——
>   与 Linux 上 P2-04 审查抓到的**同一个回归**（`dda27d7` 的来源校验 + `StunServer`
>   固定 socket 0 响应），已由 `75dd351` 修复；本轮因此是该回归的**跨平台证据**。
>   修复后重跑见 `windows-test-run18b.md`。
> 原始脚本输出行 `共 122 个测试 exe，PASS 120 / FAIL 2` 保留在下文。

共 122 个测试 exe，**PASS 120 / FAIL 2**

| exe | 结果 | rc | 耗时 | 失败摘要 |
|---|---|---|---|---|
| app_test_frame_bits.exe | PASS | 0 | 0.1s |  |
| go2cpp_bufio_test.exe | PASS | 0 | 0.8s |  |
| go2cpp_cache_test.exe | PASS | 0 | 0.5s |  |
| go2cpp_compress_cross_test.exe | PASS | 0 | 0.3s |  |
| go2cpp_config_reflect_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_config_registry_macro_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_config_watch_test.exe | PASS | 0 | 12.3s |  |
| go2cpp_connection_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_container_test.exe | PASS | 0 | 2.6s |  |
| go2cpp_debug_platform_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_distributed_concurrent_test.exe | PASS | 0 | 2.6s |  |
| go2cpp_distributed_cross_process_trace_test.exe | PASS | 0 | 1.8s |  |
| go2cpp_distributed_election_test.exe | PASS | 0 | 0.5s |  |
| go2cpp_distributed_lock_test.exe | PASS | 0 | 1.1s |  |
| go2cpp_distributed_node_id_test.exe | PASS | 0 | 0.4s |  |
| go2cpp_distributed_random_test.exe | PASS | 0 | 8.1s |  |
| go2cpp_distributed_registry_test.exe | PASS | 0 | 1.3s |  |
| go2cpp_distributed_scenarios_test.exe | PASS | 0 | 5.8s |  |
| go2cpp_distributed_trace_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_distributed_transport_test.exe | PASS | 0 | 1.3s |  |
| go2cpp_encoding_test.exe | PASS | 0 | 0.6s |  |
| go2cpp_fast_channel_test.exe | PASS | 0 | 0.5s |  |
| go2cpp_fec_controller_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_fiber_select_test.exe | PASS | 0 | 0.2s |  |
| go2cpp_frame_codec_test.exe | PASS | 0 | 0.4s |  |
| go2cpp_frame_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_hash_test.exe | PASS | 0 | 6.1s |  |
| go2cpp_hpack_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_core_conversion.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_core_decimal.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_deep_nesting.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_error_reflect_slim.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_escape.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_integration.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_json_parser.exe | PASS | 0 | 0.2s |  |
| go2cpp_json_test_json_reader.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_json_scan.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_k_inline_stack.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_k_inline_vector.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_number_contract.exe | PASS | 0 | 0.3s |  |
| go2cpp_json_test_number_dense.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_parse_view.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_pointer.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_reflect_cache.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_scenarios.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_stream.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_writer.exe | PASS | 0 | 0.1s |  |
| go2cpp_kv_concurrent_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_kv_recovery_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_kv_test.exe | PASS | 0 | 11.2s |  |
| go2cpp_log_buffer_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_log_rotate_test.exe | PASS | 0 | 5.7s |  |
| go2cpp_math_test.exe | PASS | 0 | 0.2s |  |
| go2cpp_memcache_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_metrics_prometheus_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_metrics_test.exe | PASS | 0 | 2.0s |  |
| go2cpp_network_cross_test.exe | PASS | 0 | 1.6s |  |
| go2cpp_os_dir_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_os_platform_contract_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_os_proc_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_os_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_p2p_cross_test.exe | PASS | 0 | 24.1s |  |
| go2cpp_path_cross_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_path_filepath_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_path_test.exe | PASS | 0 | 0.5s |  |
| go2cpp_platform_cross_test.exe | PASS | 0 | 1.0s |  |
| go2cpp_platform_test.exe | PASS | 0 | 3.6s |  |
| go2cpp_queue_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_rand_test.exe | PASS | 0 | 0.4s |  |
| go2cpp_reflect_codec_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_reflect_crossplatform_test.exe | PASS | 0 | 0.2s |  |
| go2cpp_relay_heartbeat_test.exe | PASS | 0 | 2.5s |  |
| go2cpp_relay_hub_test.exe | PASS | 0 | 0.2s |  |
| go2cpp_relay_lease_90s_test.exe | PASS | 0 | 91.1s |  |
| go2cpp_relay_lease_test.exe | PASS | 0 | 5.5s |  |
| go2cpp_relay_pipe_test.exe | PASS | 0 | 13.0s |  |
| go2cpp_relay_scenarios_test.exe | PASS | 0 | 1.2s |  |
| go2cpp_reorder_histogram_test.exe | PASS | 0 | 0.9s |  |
| go2cpp_resilience_platform_test.exe | PASS | 0 | 1.0s |  |
| go2cpp_resilience_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_resource_history_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_rpc_cross_test.exe | PASS | 0 | 14.8s |  |
| go2cpp_rpc_protocol_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_rpc_stream_test.exe | PASS | 0 | 0.6s |  |
| go2cpp_rpc_test.exe | PASS | 0 | 64.5s |  |
| go2cpp_select_lockorder_test.exe | PASS | 0 | 2.2s |  |
| go2cpp_simulated_network_test.exe | PASS | 0 | 4.5s |  |
| go2cpp_so_manifest_test.exe | PASS | 0 | 0.3s |  |
| go2cpp_socket_debug_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_storage_audit_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_storage_cross_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_stream_state_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_tests.exe | PASS | 0 | 72.3s |  |
| go2cpp_tls_alpn_test.exe | PASS | 0 | 2.1s |  |
| go2cpp_tunnel_test.exe | PASS | 0 | 53.1s |  |
| go2cpp_watch_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_windows_smoke_test.exe | PASS | 0 | 0.1s |  |
| media_test_a2_mixed.exe | PASS | 0 | 0.0s |  |
| media_test_codec.exe | PASS | 0 | 0.2s |  |
| media_test_cross.exe | PASS | 0 | 0.0s |  |
| media_test_degradation.exe | PASS | 0 | 0.0s |  |
| media_test_dtls.exe | PASS | 0 | 0.0s |  |
| media_test_e2e.exe | PASS | 0 | 0.3s |  |
| media_test_frame.exe | PASS | 0 | 0.0s |  |
| media_test_jitter_buffer.exe | PASS | 0 | 0.2s |  |
| media_test_pacer.exe | PASS | 0 | 0.0s |  |
| media_test_render.exe | PASS | 0 | 0.0s |  |
| media_test_rtcp.exe | PASS | 0 | 0.7s |  |
| media_test_rtx.exe | PASS | 0 | 0.3s |  |
| media_test_sfu.exe | PASS | 0 | 0.1s |  |
| media_test_signaling.exe | PASS | 0 | 0.2s |  |
| media_test_srtp.exe | PASS | 0 | 1.9s |  |
| media_test_transport.exe | PASS | 0 | 0.5s |  |
| p2p_test_ice_switchover.exe | PASS | 0 | 1.3s |  |
| p2p_test_p2p.exe | PASS | 0 | 4.5s |  |
| p2p_test_p2p_interprocess.exe | **FAIL** | 77 | 0.0s |  |
| p2p_test_peer_validation.exe | PASS | 0 | 0.5s |  |
| p2p_test_relay_refresh.exe | PASS | 0 | 5.4s |  |
| p2p_test_stun.exe | **FAIL** | 1 | 3.4s | [FAIL] E:\CodexWorkspace\Go2Cpp-sync\tests\p2p\test_stun.cpp:602: Symmetric 检测结果 PortRestrictedCone，期望 Symmetr |
| p2p_test_tcp_punch.exe | PASS | 0 | 6.0s |  |
| p2p_test_turn_allocate.exe | PASS | 0 | 3.2s |  |
| p2p_test_turn_permission.exe | PASS | 0 | 5.7s |  |
