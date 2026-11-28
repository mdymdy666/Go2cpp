# ---------------------------------------------------------------------------
# WebRTC 媒体端到端最小闭环（M0 采集+编码 / M1 采集→编码→分片→UDP→解码→渲染）
#
# 新增模块，不修改既有库与测试；默认 OFF，打开方式：
#   cmake -S . -B .build-bento-wsl -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MEDIA=ON
#
# 依赖：
#   - go2cpp_bento（VideoChannel 的 1200B 分片/重组，必须已构建）；
#   - X11 + Xext（WSLg 提供，`include/go2cpp/media/capture.hpp` 的 XShm 采集）；
#   - SDL2（可选，窗口渲染；缺失时只用无头渲染器）。
#
# 三者中有缺失时按「能力降级而非静默失败」处理：
#   - Bento 缺失   → 整个模块不构建并打印原因（无 VideoChannel 无法闭环）；
#   - X11 缺失     → 采集层只剩 SyntheticCapture，X11 测试 SKIP；
#   - SDL2 缺失    → 渲染层只剩 HeadlessRenderer，SDL 测试 SKIP。
# ---------------------------------------------------------------------------
option(GO2CPP_WITH_MEDIA "Build go2cpp media (X11 capture -> encode -> Bento -> decode -> render)" OFF)

if (GO2CPP_WITH_MEDIA)
    # --- Windows：不再整目标跳过（2026-11-11 收口）---
    # 采集/音频/渲染的 Linux 专属实现已各自带 `#if defined(_WIN32)` 桩，
    # 返回 kPlatformUnsupported + 文档指引；实测 16 个 media TU 在
    # MSVC 19.44 下全部可编译。X11/SDL2 在 Windows 上找不到，因此
    # MEDIA_HAVE_X11/SDL2=false：capture_x11.cpp（无 #if 保护）不进源列表，
    # 其余走桩。这样 Windows 侧有真实可链接的 go2cpp_media，测试可断言
    # 「不支持时返回明确错误」而不是「模块不存在」。
    if (WIN32)
        message(STATUS "media: Windows subset（采集/音频/渲染走 kPlatformUnsupported 桩；X11/SDL2 不参与）")
    endif()

    # media 只用到 Bento 的「帧编解码 + VideoChannel 分片/重组」这一条最小链路
    # （protocol/relation/congestion/bandwidth/channel 五个 TU），因此单独组一个
    # 子集目标而不是链接完整的 go2cpp_bento：
    #   ① 不把 link/peer_hub/server 等无关 TU 拖进 media 的构建与链接面；
    #   ② 其他模块并行开发期间（例如正在改 link.cpp），media 仍能独立构建。
    # 头文件仍复用 include/go2cpp/bento/net/*，线格式与 VideoChannel 行为完全一致。
    set(MEDIA_BENTO_CORE_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/protocol.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/relation.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/congestion.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/bandwidth.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/fec.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/channel.cpp
        # G14：GCC 延迟梯度估计器（bwe_gcc.cpp 原本只被 tests/net 单测使用，
        # 这里进 media 的 bento 子集供 gcc_controller.cpp 接线；无额外依赖）。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/bento/net/bwe_gcc.cpp)
    foreach(media_bento_source ${MEDIA_BENTO_CORE_SOURCES})
        if (NOT EXISTS ${media_bento_source})
            message(STATUS "Media pipeline: OFF (bento source missing: ${media_bento_source})")
            return()
        endif()
    endforeach()

    find_package(Threads REQUIRED)

    add_library(go2cpp_media_bento_core STATIC ${MEDIA_BENTO_CORE_SOURCES})
    target_include_directories(go2cpp_media_bento_core
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(go2cpp_media_bento_core PUBLIC cxx_std_17)
    target_compile_options(go2cpp_media_bento_core PRIVATE
        ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS} ${GO2CPP_OPT_FLAGS})
    target_link_libraries(go2cpp_media_bento_core PUBLIC Threads::Threads)
    set_target_properties(go2cpp_media_bento_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

    # --- libavcodec（真实视频编解码：H.264 / MJPEG / MPEG-4 / VP8）---
    # 只链 libavcodec + libavutil；范围转换（limited↔full）是 video_codec.cpp 里的
    # 自包含整数运算，不需要 libswscale。探测失败时 video_codec.cpp 编译成桩
    # （Create* 返回 nullptr），测试 SKIP，其余 media 目标不受影响。
    find_package(PkgConfig QUIET)
    set(MEDIA_HAVE_FFMPEG FALSE)
    if (PkgConfig_FOUND)
        pkg_check_modules(MEDIA_FFMPEG QUIET libavcodec libavutil)
        if (MEDIA_FFMPEG_FOUND)
            set(MEDIA_HAVE_FFMPEG TRUE)
        endif()
    endif()
    if (MEDIA_HAVE_FFMPEG)
        message(STATUS "Media video codec: libavcodec ON (${MEDIA_FFMPEG_LIBRARIES})")
    else()
        message(STATUS "Media video codec: libavcodec OFF (video_codec.cpp is a stub; test SKIP)")
    endif()

    # --- X11（采集）---
    find_path(MEDIA_X11_INCLUDE_DIR X11/Xlib.h)
    find_library(MEDIA_X11_LIBRARY X11)
    find_library(MEDIA_XEXT_LIBRARY Xext)
    find_path(MEDIA_XSHM_INCLUDE_DIR X11/extensions/XShm.h)
    if (MEDIA_X11_INCLUDE_DIR AND MEDIA_X11_LIBRARY AND MEDIA_XEXT_LIBRARY AND
        MEDIA_XSHM_INCLUDE_DIR)
        set(MEDIA_HAVE_X11 TRUE)
    else()
        set(MEDIA_HAVE_X11 FALSE)
    endif()

    # --- SDL2（渲染）---
    find_path(MEDIA_SDL2_INCLUDE_DIR SDL.h PATH_SUFFIXES SDL2)
    find_library(MEDIA_SDL2_LIBRARY SDL2)
    if (MEDIA_SDL2_INCLUDE_DIR AND MEDIA_SDL2_LIBRARY)
        set(MEDIA_HAVE_SDL2 TRUE)
    else()
        set(MEDIA_HAVE_SDL2 FALSE)
    endif()

    add_library(go2cpp_media STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/frame.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/pixel.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/stats.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/codec.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/codec_delta.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/ffmpeg_codec.cpp
        # T2-2：libavcodec 真实编解码（H.264/MJPEG/MPEG-4/VP8 的 send_frame 路径）。
        # 与上面的 ffmpeg_codec.cpp（子进程 H.264 桩）互不影响。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/video_codec.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/capture_synthetic.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/transport.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/render.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/pipeline.cpp
        # SFU（多房间选择性转发）与 SDP 风格信令；不修改既有媒体链路。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/sfu.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/signaling.cpp
        # 弱网收尾：包级抖动缓冲（重排/去重/丢包检测/自适应深度）与
        # 降级策略（分辨率/帧率/码率/断线重连）。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/jitter_buffer.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/degradation.cpp
        # 音频链路：PulseAudio/ALSA 子进程采集与播放、G.711/PCM/Opus（dlopen）、
        # RTP 风格分片/重组、抖动缓冲；不修改既有视频链路。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/audio.cpp
        # RTP 固定头零拷贝视图（扩展/CSRC 支持）；audio.cpp 的 DecodeRtpHeader 保留兼容。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/rtp_packet.cpp
        # G6：DTLS 传输骨架（状态机/null 后端）+ DTLS-SRTP 密钥导出与 use_srtp 解析。
        # 不链接 OpenSSL：密钥导出用自包含 SHA-256/HMAC/P_SHA256。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/dtls_srtp.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/dtls_transport.cpp
        # G8：SRTP 包保护（RFC 3711 的 AES-CM + HMAC-SHA1-80/32、KDF、重放窗口）。
        # SHA-1 复用 go2cpp_hash；AES/HMAC/AES-CM 自包含，不链接 OpenSSL。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/srtp.cpp
        # G5：RTP RTX + NACK（RFC 4585 Generic NACK、RFC 4588 RTX、发送端重传缓存、
        # 接收端 NACK 生成器）；复用 rtp_packet.hpp 的 12B 头解析，不依赖 bento FEC。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/rtx.cpp
        # G7/G9：RTCP 复合包（SR/RR/SDES/BYE + NACK 块）、SRTCP（E + 31 位 index +
        # HMAC-SHA1-80/32）、RTT 估计与 NACK 调度。密钥派生/认证原语复用 G8 的
        # srtp.hpp（SRTCP 用 label 0x03/0x04/0x05，不重复实现 AES/HMAC）。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/rtcp_packet.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/srtcp.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/rtcp_scheduler.cpp
        # G14：TWCC（transport-wide 头扩展 + RTCP 反馈生成/解析）、GCC 接线适配层、
        # 5ms 预算 Pacer。只依赖 bwe_gcc.hpp 与 rtp_packet.hpp，不碰 jitter buffer。
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/twcc.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/gcc_controller.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/media/pacer.cpp)

    # T2-1：libssl DTLS 1.2 后端（真实握手 + RFC 5764 导出）。只在 OpenSSL
    # 可用时编译；没有 OpenSSL 的构建保留 dtls_transport.cpp 的 null 后端，
    # `DtlsBackendAvailable()` 返回 false，调用方无需条件编译。
    if (OpenSSL_FOUND AND TARGET OpenSSL::SSL AND TARGET OpenSSL::Crypto)
        target_sources(go2cpp_media PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/media/dtls_openssl.cpp)
        target_link_libraries(go2cpp_media PUBLIC OpenSSL::SSL OpenSSL::Crypto)
        target_compile_definitions(go2cpp_media PUBLIC GO2CPP_MEDIA_HAVE_OPENSSL_DTLS=1)
        message(STATUS "Media DTLS: libssl backend ON")
    else()
        message(STATUS "Media DTLS: libssl backend OFF (null backend)")
    endif()

    target_include_directories(go2cpp_media
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_include_directories(go2cpp_media PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/media)
    target_compile_features(go2cpp_media PUBLIC cxx_std_17)
    # 零警告是验收条件：与 Bento 一致，-Werror 把回归挡在构建期。
    target_compile_options(go2cpp_media PRIVATE ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    # G8：SRTP 的 HMAC-SHA1 复用 hash 模块的 FIPS 180-4 SHA-1（go2cpp_hash 无
    # error/IO 依赖，不会把 OpenSSL 带进 media 的链接面）。
    target_link_libraries(go2cpp_media PUBLIC go2cpp_media_bento_core go2cpp_hash
        Threads::Threads)

    # T2-2：libavcodec 只在探测成功时链接/定义宏；PUBLIC 宏让测试能用
    # `#if GO2CPP_WITH_FFMPEG` 决定「执行」还是 SKIP。
    if (MEDIA_HAVE_FFMPEG)
        target_include_directories(go2cpp_media PRIVATE ${MEDIA_FFMPEG_INCLUDE_DIRS})
        target_link_libraries(go2cpp_media PUBLIC ${MEDIA_FFMPEG_LIBRARIES})
        target_compile_definitions(go2cpp_media PUBLIC GO2CPP_WITH_FFMPEG=1)
    endif()

    # 信令的 ICE 候选与 P2P 模块互转（candidate.hpp）。P2P 默认 ON；显式关掉时
    # 仍保留纯 SDP/候选逻辑，只是不提供 ToP2PCandidate/FromP2PCandidate。
    if (TARGET go2cpp_p2p)
        target_link_libraries(go2cpp_media PUBLIC go2cpp_p2p)
        target_compile_definitions(go2cpp_media PUBLIC GO2CPP_MEDIA_HAVE_P2P=1)
        message(STATUS "Media signaling: P2P ICE interop ON")
    else()
        message(STATUS "Media signaling: P2P ICE interop OFF (GO2CPP_WITH_P2P=OFF)")
    endif()

    # capture_x11.cpp 有两条编译路径：
    #   - POSIX：直接 #include <X11/Xlib.h>（无 #if 保护），只有找到 X11 头/库才能进源列表；
    #   - Windows：`#if defined(_WIN32)` 桩（X11Available=false +
    #     CreateX11Capture 返回 nullptr + 错误串），完全不碰 X11 头。
    # 所以 Windows 必须无条件加入：test_media_cross 的 Windows 分支就调用这两个
    # 符号来断言「不支持时是显式错误」，漏了就 LNK2019（2026-11-11 实测）。
    if (MEDIA_HAVE_X11 OR WIN32)
        target_sources(go2cpp_media PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/media/capture_x11.cpp)
    endif()
    if (MEDIA_HAVE_X11)
        target_include_directories(go2cpp_media PRIVATE ${MEDIA_X11_INCLUDE_DIR})
        target_link_libraries(go2cpp_media PUBLIC ${MEDIA_X11_LIBRARY} ${MEDIA_XEXT_LIBRARY})
        target_compile_definitions(go2cpp_media PUBLIC GO2CPP_MEDIA_HAVE_X11=1)
        message(STATUS "Media pipeline: X11 capture ON (${MEDIA_X11_LIBRARY})")
    else()
        message(STATUS "Media pipeline: X11 capture OFF (headers/libs missing)")
    endif()

    if (MEDIA_HAVE_SDL2)
        target_include_directories(go2cpp_media PRIVATE ${MEDIA_SDL2_INCLUDE_DIR})
        target_link_libraries(go2cpp_media PUBLIC ${MEDIA_SDL2_LIBRARY})
        target_compile_definitions(go2cpp_media PUBLIC GO2CPP_MEDIA_HAVE_SDL2=1)
        message(STATUS "Media pipeline: SDL2 render ON (${MEDIA_SDL2_LIBRARY})")
    else()
        message(STATUS "Media pipeline: SDL2 render OFF (headers/libs missing)")
    endif()

    set_target_properties(go2cpp_media PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(go2cpp::media ALIAS go2cpp_media)

    option(GO2CPP_MEDIA_TESTS "Build go2cpp media tests" ON)
    if (GO2CPP_MEDIA_TESTS)
        enable_testing()

        # 平台裁剪（2026-11-12，A1 修复）：媒体测试里有三个源文件**无条件**依赖
        # Linux 专属头与运行时，Windows 下无法编译或必然链接失败。按 WIN32 在
        # CMake 层排除，而不是在测试源里散写 `#ifdef _WIN32`（原则见
        # docs/longrun/80-platform-a1-principles.md：平台分支只允许出现在 platform
        # 层与平台后端）：
        #   - test_capture.cpp：无条件 `#include <X11/Xlib.h>`（Windows 无 X11 头）；
        #   - test_h264.cpp   ：无条件 `#include <sys/wait.h>`，且依赖 ffmpeg CLI；
        #   - test_audio.cpp  ：整条音频链路在 Windows 下只有能力桩（audio.cpp 的
        #                       `_WIN32` 段返回 kPlatformUnsupported），没有可测
        #                       实现；留在构建里只会产生 55 个 LNK2019。
        # `test_sdl_render.cpp` 需要真实 X11 + SDL2 窗口，本来就不在构建里。
        set(MEDIA_TEST_TARGETS
            media_test_frame
            media_test_codec
            media_test_transport
            media_test_render
            media_test_e2e
            media_test_sfu
            media_test_signaling
            media_test_jitter_buffer
            media_test_degradation
            media_test_dtls
            media_test_srtp
            media_test_rtx
            media_test_rtcp
            media_test_pacer
            media_test_t4_audit
            # T2-2：真实视频编解码（libavcodec；无 ffmpeg 时测试自身 SKIP）。
            media_test_video_codec)

        add_executable(media_test_frame ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_frame.cpp)
        add_executable(media_test_codec ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_codec.cpp)
        add_executable(media_test_transport ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_transport.cpp)
        add_executable(media_test_render ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_render.cpp)
        add_executable(media_test_e2e ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_e2e.cpp)
        add_executable(media_test_sfu ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_sfu.cpp)
        add_executable(media_test_signaling ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_signaling.cpp)
        # 弱网收尾：抖动缓冲（功能/随机/1e6 帧压测）与降级策略（阶梯/重连/BBR/下采样）。
        add_executable(media_test_jitter_buffer
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_jitter_buffer.cpp)
        add_executable(media_test_degradation
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_degradation.cpp)
        # G6：SRTP 导出（RFC 5764 向量 + 雪崩）、use_srtp 解析、null DTLS 后端。
        add_executable(media_test_dtls
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_dtls.cpp)
        # T2-1：libssl DTLS 1.2 真实握手（PSK/证书）+ 双端 RFC 5764 密钥导出对拍。
        # 没有 OpenSSL 时不注册（null 后端路径仍由 media_test_dtls 覆盖）。
        if (OpenSSL_FOUND AND TARGET OpenSSL::SSL)
            add_executable(media_test_dtls_handshake
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_dtls_handshake.cpp)
            list(APPEND MEDIA_TEST_TARGETS media_test_dtls_handshake)
        endif()
        # G8：SRTP 包保护（RFC 3711 附录 B 向量、篡改拒绝、重放窗口/ROC、1e5 压测）。
        add_executable(media_test_srtp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_srtp.cpp)
        # G5：RTP RTX + NACK（PID+BLP 位图、OSN 往返、缓存老化/容量、NACK 限速、1e5 压测）。
        add_executable(media_test_rtx
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_rtx.cpp)
        # G7/G9：RTCP 复合包（SR/RR/SDES/BYE/NACK）往返、长度校验、SRTCP
        # 加密/E=0/篡改拒绝、RTT（LSR/DLSR）与 NACK 调度的 RTT 内不重复。
        add_executable(media_test_rtcp
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_rtcp.cpp)
        # G14：TWCC 扩展/反馈 round-trip（丢包/乱序/run-length 压缩）、GCC 升降速与
        # 丢包兜底、Pacer 5ms 预算/欠债/空队列不空转。
        add_executable(media_test_pacer
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_pacer.cpp)
        # T4 audit: defect characterization + safety invariants (SRTP replay/ROC, jitter reanchor/truncation, SFU lifecycle, DTLS).
        add_executable(media_test_t4_audit
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_t4_media_audit.cpp)
        # T2-2：H.264/MJPEG/MPEG-4/VP8 的 10 帧往返 + PSNR + 拒绝路径。
        add_executable(media_test_video_codec
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_video_codec.cpp)

        if (WIN32)
            message(STATUS "Media pipeline: tests exclude capture/h264/audio on Windows (X11/sys-wait/audio runtime unavailable)")
        else()
            add_executable(media_test_capture ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_capture.cpp)
            add_executable(media_test_h264 ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_h264.cpp)
            # 音频：1e5 帧 PCM 一致、G.711 穷举、Opus 往返、RTP 分片/重组、抖动缓冲、
            # UDP 回环、Pulse 采集/播放 smoke、1e7 压测。
            add_executable(media_test_audio ${CMAKE_CURRENT_SOURCE_DIR}/tests/media/test_audio.cpp)
            list(APPEND MEDIA_TEST_TARGETS
                media_test_capture media_test_h264 media_test_audio)
        endif()

        set(MEDIA_TEST_NAMES "")
        foreach(media_test ${MEDIA_TEST_TARGETS})
            target_include_directories(${media_test} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/media)
            target_link_libraries(${media_test} PRIVATE go2cpp_media)
            target_compile_options(${media_test} PRIVATE ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
            string(REPLACE "media_test_" "media_" media_test_name "${media_test}")
            add_test(NAME ${media_test_name} COMMAND ${media_test})
            list(APPEND MEDIA_TEST_NAMES ${media_test_name})
        endforeach()
        set_tests_properties(${MEDIA_TEST_NAMES}
            PROPERTIES TIMEOUT 600 SKIP_RETURN_CODE 77)

        list(LENGTH MEDIA_TEST_TARGETS media_test_count)
        message(STATUS "Media pipeline: tests ON (${media_test_count} targets)")
    endif()

    message(STATUS "Media pipeline: ON")
else()
    message(STATUS "Media pipeline: OFF (set GO2CPP_WITH_MEDIA=ON to enable)")
endif()
