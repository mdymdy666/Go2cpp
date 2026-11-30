# media DTLS / 视频编解码 正确性审查（T3 D 维，4 轮）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `5985bbb`（feat/isolated）。只读审查，不改 `src/`。
> 轮次：R1/R2/R3 = DTLS 安全（凭据与指纹、重放/降级、PSK 强度与密钥生命周期）；R4 = 编解码正确性（4 后端 × 边界分辨率/色彩空间）。
> 证据口径：`src/media/dtls_openssl.cpp`（706 行）、`src/media/video_codec.cpp`、`src/media/srtp.cpp` 逐行阅读 + 实测（`tests/media/test_dtls_handshake.cpp` 10,217 checks、`test_video_codec.cpp` 4,707 checks）。

## R1 DTLS 凭据与指纹（P0=0，P1=0，P2=2）

| # | 位置 | 观察 | 结论 |
|---|---|---|---|
| 1 | `dtls_openssl.cpp:564-583` | 握手完成后取对端证书算 SHA-256 指纹，与 `remote_fingerprint_` 逐字节比对；`expected_fingerprint_` 为空或 `FingerprintMatches` 失败 → `kFingerprintMismatch` | ✅ 符合 RFC 8122/5763；空指纹**拒绝**而非放行 |
| 2 | `dtls_openssl.cpp:96`、`:425-429` | 证书模式 `SSL_VERIFY_NONE` + `AcceptAnyCertificate` 回调恒接受任意证书链 | ⚠️ P2（设计内）：信任完全依赖 SDP 指纹，不建 PKI 链。若 `a=fingerprint` 被信令篡改则无第二道防线；文档已声明（`dtls_transport.hpp` 文件头） |
| 3 | `dtls_openssl.cpp:199` | `FingerprintMatches` 先规范化十六进制再比较；格式非法（长度/冒号/非 hex）返回 false | ✅ 无「格式错就跳过比较」路径 |
| 4 | `dtls_openssl.cpp:382`、`:390` | PSK 与证书同时配置 / 都未配置 → `Start` 返回 `kInvalidArgument`，状态保持 `kNew` | ✅ 二选一互斥，配置错误显式失败 |

## R2 DTLS 重放 / 降级 / DoS（P0=0，P1=0，P2=3）

| # | 位置 | 观察 | 结论 |
|---|---|---|---|
| 5 | `dtls_openssl.cpp:406-407` | `SSL_CTX_set_min_proto_version/max = DTLS1_2_VERSION`，上下界同值 | ✅ 无 DTLS 1.0/1.1 降级空间；DTLS 1.3 未启用（`dtls_transport.hpp` 已如实声明） |
| 6 | `dtls_openssl.cpp:436-438` | PSK 只允许 `PSK-AES128-GCM-SHA256`（缺失时回退 CBC），无匿名/空加密套件 | ✅ 不存在 `NULL`/`anon` 套件；CBC 回退是兼容路径（P3 记录） |
| 7 | `dtls_openssl.cpp:43` | 不使用 `DTLSv1_listen` cookie 交换（要求 dgram BIO；本后端是 memory BIO） | ⚠️ P2：无 cookie 的 DTLS 握手可被伪造源地址放大消耗（ICE 打通后点对点场景风险低，但不是零） |
| 8 | `src/media/srtp.cpp:964-1003`、`srtp.hpp:518` | `SrtpSession::Unprotect` 无重放判定；`SrtpReplayWindow`/`SrtpRocState` 在 `src/` 零引用 | ⚠️ P1（既有 D2，`media.md:435`）：媒体包可无限重放；DTLS 记录自身由 OpenSSL 的 DTLS 重放窗口处理，但 SRTP 数据面没有 |
| 9 | 实测 `test_dtls_handshake.cpp` B-1 ② | 1e4 条随机/截断/翻位/重放 ClientHello 投递到 100 个 server：`connected=0`、无法导出密钥 | ✅ 坏记录不误接受（libssl 丢弃坏 MAC，语义为「不建连」而非「立刻 alert」） |

## R3 PSK 强度与密钥生命周期（P0=0，P1=0，P2=2，P3=1）

| # | 位置 | 观察 | 结论 |
|---|---|---|---|
| 10 | `dtls_openssl.cpp:355-371` | server PSK 回调要求 identity **完全相等**才返回 key，否则 0（握手失败）；`max_psk_len` 不足返回 0 | ✅ 不会把密钥交给任意 identity（实测错误 identity → `kFailed`） |
| 11 | `include/go2cpp/media/dtls_transport.hpp`（`DtlsPskCredentials`） | key 只校验「非空」，无最小长度（16/32 字节）约束 | ⚠️ P2：调用方可传 1 字节 PSK，库不阻止；建议在 `ValidateDtlsConfig` 增加 ≥16 字节下限（需 API 变更，本轮不改） |
| 12 | `dtls_openssl.cpp:319-321`、`:325-332` | 析构 `OPENSSL_cleanse` PSK；`SSL_free`/`SSL_CTX_free` 释放句柄 | ✅ 密钥不残留在堆上（PSK 副本在 `psk_key_`，随对象清零） |
| 13 | `dtls_openssl.cpp:564-583` | 指纹比对后才置 `kConnected`；失败 `kFailed` 后不可重用 | ✅ 状态机不回到 `kNew`，无「失败后重试复用旧密钥」路径 |
| 14 | 实测 B-1 ① | `ExportSrtpKeys` 1e6 次（4 profile × 25 万）零失败；1e6 次 SRTP Protect+Unprotect 零失败 | ✅ 密钥导出与记录路径在长跑下稳定（5.0 µs/导出、462 ns/包） |

## R4 编解码正确性（4 后端 × 边界分辨率/色彩空间；P0=0，P1=1，P2=2）

| # | 位置 | 观察 | 结论 |
|---|---|---|---|
| 15 | `video_codec.cpp:401` | `Encode` 显式拒绝 `frame.width/height != config_`（不静默裁剪） | ✅ 尺寸不匹配 → false + `LastError()`；变异点已由 `test_video_codec.cpp` 尺寸用例覆盖 |
| 16 | `video_codec.cpp:308`、`:323` | `low_latency` 时 `max_b_frames=0`；GOP/bitrate 来自配置 | ✅ 一帧进一帧出，无 B 帧重排延迟；与 `video_codec.hpp:22-27` 声明一致 |
| 17 | `video_codec.cpp:387-427` | 只接受 `kI420`；`avcodec_send_frame` 失败写 `avcodec_send_frame: <strerror>` 并返回 false | ✅ 方向/格式/错误路径显式失败；但错误文本把 errno 语义当原因（`Operation not permitted` 无上下文），P3 |
| 18 | 实测 B-2 ③ | 4 后端 × {64×48,128×96,320×240} × 20 帧：全部 `ok=20`，最差 PSNR 42.15 dB（MJPEG 64×48）～64.62 dB（H.264 128×96） | ✅ 边界分辨率无崩溃、无尺寸漂移；小分辨率 PSNR 更高符合预期 |
| 19 | 实测 B-2 ② | 4 后端 × 1e3 随机 I420 帧：H.264/VP8 全过（PSNR 16.8–51.5 dB 分布）；**MJPEG/MPEG-4 同一实例从第 2 帧起 `avcodec_send_frame` 返回 EPERM（errno 1）**，每帧重建实例后 1e3/1e3 全过 | ✅ **P1 缺陷 D-2 已修（2026-11-28）**：根因是 `Encode` 把调用方 `frame_id` 直接当 `AVFrame.pts`——B-2 随机帧的 `(i+1)*2654435761` 经 uint32 回绕后非单调，ffmpeg 6.1 的 mjpeg/mpeg4 编码器对非单调 pts 在第 2 帧返回 EPERM；H.264/VP8 不校验 pts 故不受影响。修法：`frame_->pts = next_pts_++`（编码器内部单调计数器）+ send 后循环 `avcodec_receive_packet` 到 EAGAIN/EOF（多包缓存 `pending_`）。回归：`TestContinuousRandomFrames` 同实例连续 10 帧随机内容，MJPEG/MPEG-4 各 1 条全成功，PSNR 33.97/39.42 dB（≥30） |
| 20 | 实测 B-2 ④ | MJPEG `quality=1` PSNR 47.18 dB vs `quality=31` 29.66 dB，δ=17.52 dB（>5 dB） | ✅ 质量参数与 PSNR 度量联动，阈值变异靶有效；色彩空间只支持 I420，`kBGRA` 输入被拒绝（文档已声明） |

## 结论

- **DTLS 安全**：3 轮（R1–R3）P0=0、P1=0（SRTP 重放 P1 属既有账，非 T2 新增 DTLS 引入）、P2=7、P3=1。主要残余风险：无 cookie 的握手 DoS、PSK 无最小长度、信任仅靠 SDP 指纹。
- **编解码**：1 轮（R4）P0=0、**P1=1（D-2，已修）**、P2=2。D-2 为 T2-2 引入的真实缺陷，已在 `video_codec.cpp:415` 修复（单调 pts + drain 全部包）并由 `TestContinuousRandomFrames` 回归覆盖；`TestRandomFrames` 的「每帧重建」保留为历史对照。
- **与 A/B/C 的联动**：D-2 修复后 MJPEG/MPEG-4 可同一实例连续编码（同实例 10 帧随机全过），「长时间连续视频通话」场景恢复可用；`TestRandomFrames` 仍每帧重建以维持 4 后端 × 1e3 帧覆盖，下一轮可评估改为同一实例放大覆盖。
