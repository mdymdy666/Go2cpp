# Windows 本机运行级验证（2026-11-12）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

共 162 个测试 exe，**PASS 139 / FAIL 23**

| exe | 结果 | rc | 耗时 | 失败摘要 |
|---|---|---|---|---|
| app_test_connection.exe | PASS | 0 | 0.0s |  |
| app_test_frame.exe | PASS | 0 | 0.6s |  |
| app_test_frame_bits.exe | PASS | 0 | 0.1s |  |
| app_test_kv.exe | PASS | 0 | 0.0s |  |
| app_test_load.exe | PASS | 0 | 7.0s |  |
| app_test_realtime_resume.exe | PASS | 0 | 0.0s |  |
| app_test_realtime_room.exe | PASS | 0 | 0.7s |  |
| app_test_stream_table.exe | PASS | 0 | 0.0s |  |
| bento_test_backoff.exe | PASS | 0 | 0.0s |  |
| bento_test_bandwidth.exe | PASS | 0 | 0.1s |  |
| bento_test_bwe_gcc.exe | PASS | 0 | 0.0s |  |
| bento_test_coap.exe | PASS | 0 | 0.3s |  |
| bento_test_concurrent_send.exe | PASS | 0 | 0.0s |  |
| bento_test_congestion.exe | PASS | 0 | 0.1s |  |
| bento_test_conn_migration.exe | PASS | 0 | 0.0s |  |
| bento_test_crypto.exe | PASS | 0 | 0.2s |  |
| bento_test_error.exe | PASS | 0 | 0.1s |  |
| bento_test_fast_retransmit.exe | PASS | 0 | 0.1s |  |
| bento_test_fec.exe | PASS | 0 | 0.0s |  |
| bento_test_fec_adaptive.exe | PASS | 0 | 0.0s |  |
| bento_test_fec_codec.exe | PASS | 0 | 0.1s |  |
| bento_test_flow_control.exe | PASS | 0 | 0.1s |  |
| bento_test_frame.exe | PASS | 0 | 0.3s |  |
| bento_test_heartbeat.exe | PASS | 0 | 0.0s |  |
| bento_test_ipv6.exe | PASS | 0 | 0.0s |  |
| bento_test_link_loopback.exe | PASS | 0 | 0.1s |  |
| bento_test_log_hook.exe | PASS | 0 | 4.0s |  |
| bento_test_mqtt.exe | PASS | 0 | 0.1s |  |
| bento_test_pairing.exe | PASS | 0 | 0.0s |  |
| bento_test_pmtud.exe | **FAIL** | 77 | 0.0s |  |
| bento_test_protocol_ack_time.exe | PASS | 0 | 0.0s |  |
| bento_test_reflect.exe | PASS | 0 | 0.0s |  |
| bento_test_rtt_pto.exe | PASS | 0 | 0.0s |  |
| bento_test_secure_injection.exe | PASS | 0 | 0.2s |  |
| bento_test_secure_link.exe | PASS | 0 | 2.5s |  |
| bento_test_session.exe | PASS | 0 | 1.7s |  |
| bento_test_session_control.exe | PASS | 0 | 0.1s |  |
| bento_test_session_table.exe | PASS | 0 | 0.1s |  |
| bento_test_stats_json.exe | PASS | 0 | 0.0s |  |
| bento_test_stream_fragment.exe | PASS | 0 | 0.0s |  |
| bento_test_token_pairing.exe | PASS | 0 | 0.4s |  |
| bento_test_transport.exe | PASS | 0 | 6.1s |  |
| bento_test_udp_batch.exe | **FAIL** | 77 | 0.0s |  |
| bento_test_unreliable_dropstale.exe | PASS | 0 | 0.0s |  |
| bento_test_video_fragment.exe | PASS | 0 | 0.0s |  |
| bento_test_x25519.exe | PASS | 0 | 1.3s |  |
| bento_test_x25519_handshake.exe | PASS | 0 | 2.1s |  |
| bento_test_zero_rtt.exe | PASS | 0 | 0.3s |  |
| go2cpp_bufio_test.exe | **FAIL** | 1 | 0.8s | [bufio] FAILED E:\CodexWorkspace\Go2Cpp-sync\tests\bufio\test_bufio.cpp:1552: descriptor >= 0 |
| go2cpp_cache_test.exe | PASS | 0 | 0.5s |  |
| go2cpp_compress_cross_test.exe | PASS | 0 | 0.3s |  |
| go2cpp_config_reflect_test.exe | **FAIL** | 1 | 0.5s | [cfgreflect] FAILED: 写初始配置 |
| go2cpp_config_registry_macro_test.exe | **FAIL** | 1 | 0.0s | [cfgmacro] FAILED: SaveToFile failed |
| go2cpp_config_watch_test.exe | **FAIL** | 3221225477 | 0.0s | [config-watch] FAILED E:\CodexWorkspace\Go2Cpp-sync\tests\config\test_config_watch.cpp:235: WriteSettings(path, 1) |
| go2cpp_connection_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_container_test.exe | PASS | 0 | 2.5s |  |
| go2cpp_debug_platform_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_distributed_concurrent_test.exe | PASS | 0 | 2.6s |  |
| go2cpp_distributed_cross_process_trace_test.exe | **FAIL** | 3221226505 | 0.2s |  |
| go2cpp_distributed_election_test.exe | PASS | 0 | 0.5s |  |
| go2cpp_distributed_lock_test.exe | PASS | 0 | 1.1s |  |
| go2cpp_distributed_node_id_test.exe | PASS | 0 | 0.3s |  |
| go2cpp_distributed_random_test.exe | PASS | 0 | 8.1s |  |
| go2cpp_distributed_registry_test.exe | PASS | 0 | 1.3s |  |
| go2cpp_distributed_scenarios_test.exe | PASS | 0 | 6.0s |  |
| go2cpp_distributed_trace_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_distributed_transport_test.exe | PASS | 0 | 1.3s |  |
| go2cpp_encoding_test.exe | **FAIL** | 3221226505 | 0.3s |  |
| go2cpp_fast_channel_test.exe | PASS | 0 | 0.6s |  |
| go2cpp_fec_controller_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_fiber_select_test.exe | PASS | 0 | 0.2s |  |
| go2cpp_frame_codec_test.exe | PASS | 0 | 0.4s |  |
| go2cpp_frame_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_hash_test.exe | **FAIL** | 3221226505 | 0.7s |  |
| go2cpp_hpack_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_core_conversion.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_core_decimal.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_deep_nesting.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_error_reflect_slim.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_escape.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_integration.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_json_parser.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_json_reader.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_json_scan.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_k_inline_stack.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_k_inline_vector.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_number_contract.exe | PASS | 0 | 0.3s |  |
| go2cpp_json_test_number_dense.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_parse_view.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_pointer.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_reflect_cache.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_scenarios.exe | PASS | 0 | 0.0s |  |
| go2cpp_json_test_stream.exe | PASS | 0 | 0.1s |  |
| go2cpp_json_test_writer.exe | PASS | 0 | 0.0s |  |
| go2cpp_kv_concurrent_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_kv_recovery_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_kv_test.exe | **FAIL** | 3221225477 | 0.0s |  |
| go2cpp_log_buffer_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_log_rotate_test.exe | **FAIL** | 3221226505 | 0.2s | [log-rotate] FAILED E:\CodexWorkspace\Go2Cpp-sync\tests\logging\test_log_rotate.cpp:272: file.Flush() |
| go2cpp_math_test.exe | PASS | 0 | 0.2s |  |
| go2cpp_memcache_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_metrics_endpoint_test.exe | PASS | 0 | 0.2s |  |
| go2cpp_metrics_prometheus_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_metrics_test.exe | PASS | 0 | 2.2s |  |
| go2cpp_network_cross_test.exe | PASS | 0 | 1.7s |  |
| go2cpp_os_dir_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_os_platform_contract_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_os_proc_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_os_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_p2p_cross_test.exe | **FAIL** | 1 | 22.4s | [FAIL] E:\CodexWorkspace\Go2Cpp-sync\tests\p2p\a2_p2p_stress.hpp:1358: 15% 丢包下到达率低于 70%（丢包率异常） |
| go2cpp_path_cross_test.exe | **FAIL** | 1 | 0.0s |  |
| go2cpp_path_filepath_test.exe | **FAIL** | 1 | 0.0s | [filepath] FAILED: 创建目录失败: C:\Users\m\AppData\Local\Temp\go2cpp_path_test_16176 |
| go2cpp_path_test.exe | PASS | 0 | 0.5s |  |
| go2cpp_platform_cross_test.exe | **FAIL** | 1 | 0.7s |  |
| go2cpp_platform_test.exe | **FAIL** | 1 | 3.2s |  |
| go2cpp_queue_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_rand_test.exe | PASS | 0 | 0.5s |  |
| go2cpp_reflect_codec_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_reflect_crossplatform_test.exe | PASS | 0 | 0.2s |  |
| go2cpp_relay_heartbeat_test.exe | PASS | 0 | 2.6s |  |
| go2cpp_relay_hub_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_relay_lease_90s_test.exe | PASS | 0 | 91.3s |  |
| go2cpp_relay_lease_test.exe | PASS | 0 | 5.6s |  |
| go2cpp_relay_pipe_test.exe | PASS | 0 | 13.0s |  |
| go2cpp_relay_scenarios_test.exe | PASS | 0 | 1.2s |  |
| go2cpp_reorder_histogram_test.exe | PASS | 0 | 0.8s |  |
| go2cpp_resilience_platform_test.exe | PASS | 0 | 1.0s |  |
| go2cpp_resilience_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_resource_history_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_rpc_cross_test.exe | PASS | 0 | 14.3s |  |
| go2cpp_rpc_protocol_test.exe | PASS | 0 | 0.1s |  |
| go2cpp_rpc_stream_test.exe | PASS | 0 | 0.6s |  |
| go2cpp_rpc_test.exe | PASS | 0 | 49.3s |  |
| go2cpp_select_lockorder_test.exe | PASS | 0 | 1.6s |  |
| go2cpp_simulated_network_test.exe | PASS | 0 | 4.5s |  |
| go2cpp_so_manifest_test.exe | **FAIL** | 1 | 5.1s | [so_manifest] FAILED line 242: first.ok |
| go2cpp_socket_debug_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_storage_audit_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_storage_cross_test.exe | **FAIL** | 1 | 0.0s |  |
| go2cpp_stream_state_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_tests.exe | **FAIL** | 1 | 76.5s |  |
| go2cpp_tls_alpn_test.exe | PASS | 0 | 2.1s |  |
| go2cpp_tunnel_test.exe | PASS | 0 | 52.6s |  |
| go2cpp_watch_test.exe | PASS | 0 | 0.0s |  |
| go2cpp_windows_smoke_test.exe | PASS | 0 | 0.1s |  |
| media_test_codec.exe | PASS | 0 | 0.2s |  |
| media_test_cross.exe | PASS | 0 | 0.0s |  |
| media_test_degradation.exe | PASS | 0 | 0.0s |  |
| media_test_e2e.exe | **FAIL** | 1 | 0.1s | [FAIL] receiver create: socket(AF_INET, SOCK_DGRAM) failed |
| media_test_frame.exe | PASS | 0 | 0.0s |  |
| media_test_jitter_buffer.exe | PASS | 0 | 0.1s |  |
| media_test_render.exe | PASS | 0 | 0.0s |  |
| media_test_sfu.exe | PASS | 0 | 0.1s |  |
| media_test_signaling.exe | PASS | 0 | 0.1s |  |
| media_test_transport.exe | **FAIL** | 3221225477 | 0.0s | [FAIL] E:\CodexWorkspace\Go2Cpp-sync\tests\media\test_transport.cpp:34: endpoint.Open(&error) |
| p2p_test_ice_switchover.exe | **FAIL** | 1 | 1.3s | [FAIL] E:\CodexWorkspace\Go2Cpp-sync\tests\p2p\test_ice_switchover.cpp:714: 重建后 Send 立刻不可用 |
| p2p_test_p2p.exe | PASS | 0 | 4.2s |  |
| p2p_test_p2p_interprocess.exe | **FAIL** | 77 | 0.0s |  |
| p2p_test_peer_validation.exe | PASS | 0 | 0.4s |  |
| p2p_test_relay_refresh.exe | PASS | 0 | 5.3s |  |
| p2p_test_stun.exe | PASS | 0 | 2.6s |  |
| p2p_test_tcp_punch.exe | PASS | 0 | 6.0s |  |
