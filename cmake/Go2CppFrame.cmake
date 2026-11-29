# ---------------------------------------------------------------------------
# 通用帧编解码（include/go2cpp/frame/，JinShan REQ-001 的 FrameCodec）
#
# 目标：把「magic/version 定界 + 变长载荷 + 可插拔校验和 + 半包重组」做成与
# 协议无关的机制。RDRL / RDCH 只是两份不同的 FrameSpec，类型与标志的语义
# 全部由上层解释（见 docs/modules/frame-codec.md）。
#
# 默认 ON：只新增一个静态库和一个测试可执行文件，不改变既有目标的编译/链接
# 面，也不进入 install(EXPORT)（头文件随顶层 install(DIRECTORY include/) 安装）。
# 需要关闭时：-DGO2CPP_WITH_FRAME=OFF。
# ---------------------------------------------------------------------------
option(GO2CPP_WITH_FRAME "Build the generic frame codec (go2cpp::frame)" ON)

if (NOT GO2CPP_WITH_FRAME)
    return()
endif()

# 默认校验和复用 hash 模块的 CRC-32/IEEE（slicing-by-8），不重复实现一份 CRC。
if (NOT TARGET go2cpp_hash)
    message(FATAL_ERROR
        "GO2CPP_WITH_FRAME 需要 go2cpp_hash 目标（默认 CRC-32 校验和）；"
        "该目标由 cmake/Go2CppModules.cmake 定义，请在全量构建中使用。")
endif()

add_library(go2cpp_frame STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/frame/frame_codec.cpp)
add_library(go2cpp::frame ALIAS go2cpp_frame)
target_include_directories(go2cpp_frame PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_features(go2cpp_frame PUBLIC cxx_std_17)
# 新增目标按零警告维护：本模块全部代码都在本次变更范围内。
target_compile_options(go2cpp_frame PRIVATE ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
target_link_libraries(go2cpp_frame PUBLIC go2cpp_hash)

if (GO2CPP_BUILD_TESTS)
    add_executable(go2cpp_frame_codec_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/frame/test_frame_codec.cpp)
    target_link_libraries(go2cpp_frame_codec_test PRIVATE go2cpp_frame)
    target_compile_options(go2cpp_frame_codec_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    add_test(NAME go2cpp_frame_codec_test COMMAND go2cpp_frame_codec_test)
    set_tests_properties(go2cpp_frame_codec_test PROPERTIES TIMEOUT 900)

    # 补充用例（T4 batch 7）：spec 谓词、CRC 入口、长度字段 32 位溢出、
    # 校验和篡改矩阵、逐字节切分。独立可执行文件（自带 main），不并入聚合测试。
    add_executable(go2cpp_frame_extra_test
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/frame/test_frame_extra.cpp)
    target_link_libraries(go2cpp_frame_extra_test PRIVATE go2cpp_frame)
    target_compile_options(go2cpp_frame_extra_test PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
    add_test(NAME go2cpp_frame_extra_test COMMAND go2cpp_frame_extra_test)
    set_tests_properties(go2cpp_frame_extra_test PROPERTIES TIMEOUT 300)
    # 独立 bench（P2 性能基线）：64 B / 4 KiB 载荷的 Encode→Feed 往返，
    # 补 `docs/reports/t3/five-dim-app-bento-frame.md` §2「无独立 bench」。
    # 与 fiber/channel_data_plane 的 bench 一致，不注册 ctest（bench 需独占机器，
    # 手工 taskset 绑核重复 n 轮取中位）；go2cpp_hash 经 go2cpp_frame 传递链接。
    add_executable(go2cpp_frame_bench
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/frame/bench_frame.cpp)
    target_link_libraries(go2cpp_frame_bench PRIVATE go2cpp_frame)
    target_compile_options(go2cpp_frame_bench PRIVATE
        ${GO2CPP_OPT_FLAGS} ${GO2CPP_WARN_FLAGS} ${GO2CPP_WERROR_FLAGS})
endif()
