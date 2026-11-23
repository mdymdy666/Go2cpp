# ---------------------------------------------------------------------------
# P2 安全加固：**解析边界 TU** 的定向栈保护 / FORTIFY / CET / CFG
#
# 依据：`docs/reports/t3/security-audit-mingw.md` 的 P2 项（MinGW × MSVC 审计）。
#
# 设计约束（审计原文与实测结论）：
#   1. **只对解析边界 TU** 启用栈保护，不铺全树：
#      - 全树/热路径开启会让每个函数带 canary（审计估算每任务 2-5ns），
#        并发热库已显式 `-fno-stack-protector`（见 Go2CppModules.cmake 的
#        GO2CPP_CONCURRENCY_HOT_FLAGS 段），本文件不得覆盖该决策；
#      - 用 **source 级** `COMPILE_OPTIONS`（而非 target 级）：同一份
#        http2/rpc 源既编进库、也直接编进若干测试可执行文件，source 属性
#        按绝对路径全局生效，两种编译方式得到一致的保护；
#      - source 级选项由 Makefile/Ninja 生成器追加在 target 级 flags 之后，
#        将来若某文件同时被 target 级 `-fno-stack-protector` 命中，仍以
#        本文件的 `-fstack-protector-strong` 为准（顺序决定后者生效）。
#   2. **MinGW 链接必须静态 libssp**：审计实测（本机 GCC 13-posix + binutils
#      2.41 复现）只加 `-fstack-protector-strong` 时，GCC 默认链接
#      `libssp.dll.a`，exe 的导入表新增 `libssp-0.dll`（分发时必须带这个
#      DLL，漏带则启动即「找不到 libssp-0.dll」）。加
#      `-Wl,-Bstatic -lssp -Wl,-Bdynamic` 后 `__stack_chk_fail` 静态进 exe
#      （`objdump -t` 可见 T 符号），`libssp-0.dll` 从导入表消失。
#      副作用（实测）：libssp.a 的 canary 初始化用 `CryptGenRandom`，静态
#      引入后 exe 新增 `ADVAPI32.dll` 导入——这是 Windows 自带核心系统
#      DLL（NT4 起即有），不是需要随包分发的运行库，故可接受。
#      链接项用 INTERFACE 传播给所有链接解析库的可执行文件；对「源码直接
#      编进测试、不链接任何库」的目标（如 go2cpp_http2_stress）用 PRIVATE
#      直接补在它自己的链接行上（DEFER 到目录处理结束再按 SOURCES 检测）。
#   3. **FORTIFY 在 MinGW/msvcrt 下实测无效，默认关闭**：
#      `-O2 -D_FORTIFY_SOURCE=2 -dM -E` 只有 `_FORTIFY_SOURCE 2`，没有
#      `__USE_FORTIFY_LEVEL`；`objdump -dr` 对 memcpy 仍直接调用 `memcpy`，
#      0 处 `__memcpy_chk/__printf_chk`。根因是 mingw-w64 的 msvcrt 头不做
#      glibc 那套 `_FORTIFY_SOURCE` 包装。开关保留（-D_FORTIFY_SOURCE=2）
#      供未来改用 UCRT/其他 C 库后复测，默认 OFF。
#      复现：
#        printf '#include <cstring>\nint f(const char*s){char b[8];std::memcpy(b,s,8);return b[0];}' > f.cpp
#        x86_64-w64-mingw32-g++-posix --sysroot=$HOME/mingw-root -O2 \
#          -D_FORTIFY_SOURCE=2 -dM -E f.cpp | grep -E 'FORTIFY|USE_FORTIFY'
#   4. **CET（MinGW）实测可编、但当前 PE 不生效**：
#      `-fcf-protection=full` 在 GCC 13 + binutils 2.41 下编译链接均成功，
#      `.text` 内生成 `endbr64`；但 PE 头 `DllCharacteristics = 0x160`
#      （HIGH_ENTROPY_VA|DYNAMIC_BASE|NX_COMPAT）不含 CET 兼容位，MinGW ld
#      不写 `.note.gnu.property`，因此 Windows 加载器不会为进程启用 CET。
#      本开关默认 ON 的理由：endbr64 在未启用 CET 的 CPU 上是 4 字节 NOP，
#      只作用于解析 TU（非热路径），代价可忽略；待 ld 支持 PE 标记后无需
#      改代码即可受益。若需要严格零膨胀，`-DGO2CPP_HARDENING_CET=OFF`。
#   5. **MSVC**：x64 默认 `/GS`（审计静态核查，本机无 cl.exe 未实机验证），
#      无需显式写；`/guard:cf`（CFG）编译与链接成对添加，同样受
#      `GO2CPP_HARDENING_CFG` 开关控制。**本次无 MSVC 实机，未验证**，
#      故在 MSVC 分支先做 `check_cxx_compiler_flag`，不被支持时自动跳过。
#
# 关闭方式：`-DGO2CPP_HARDENING_PARSE_BOUNDARY=OFF`（整块关闭）。
# ---------------------------------------------------------------------------

option(GO2CPP_HARDENING_PARSE_BOUNDARY
    "Harden external-input parsing TUs (json/encoding/http2/rpc) only" ON)
option(GO2CPP_HARDENING_STACK_PROTECTOR
    "Enable -fstack-protector-strong on parsing TUs (GCC/MinGW)" ON)
option(GO2CPP_HARDENING_CET
    "Enable -fcf-protection=full on parsing TUs (MinGW; PE CET flag not emitted yet)" ON)
option(GO2CPP_HARDENING_FORTIFY
    "Enable -D_FORTIFY_SOURCE=2 on parsing TUs (ineffective with MinGW msvcrt; see header)" OFF)
option(GO2CPP_HARDENING_CFG
    "Enable MSVC /guard:cf on parsing libraries (not verified on a real MSVC host)" ON)

if (NOT GO2CPP_HARDENING_PARSE_BOUNDARY)
    message(STATUS "hardening: parsing-boundary hardening disabled")
    return()
endif()

# ---------------------------------------------------------------------------
# 解析边界源清单。
#
# 纳入标准：**直接解析外部字节流**（JSON 文本、base64/hex/binary/csv、
# HTTP/2 帧/HPACK/Huffman、RPC 帧与请求）。不纳入：纯序列化输出
# （json/writer.cpp）、状态码/注册表（rpc/status.cpp、registry.cpp）等
# 不含输入解析的 TU——它们没有解析循环与长度运算，栈溢出面不同。
# ---------------------------------------------------------------------------
set(GO2CPP_HARDENING_PARSE_SOURCES
    # JSON 解析：scanner/reader/unescape 是 parser 的调用链，均直接消费外部文本。
    src/json/parser.cpp
    src/json/scan.cpp
    src/json/reader.cpp
    src/json/escape.cpp
    # encoding：base64/hex 解码、binary 变长整数、csv 分列，全部按外部长度驱动。
    src/encoding/base64.cpp
    src/encoding/hex.cpp
    src/encoding/binary.cpp
    src/encoding/csv.cpp
    # HTTP/2：帧头/长度、HPACK 动态表、Huffman 解码、流状态、连接级解析。
    src/network/http2/frame.cpp
    src/network/http2/hpack.cpp
    src/network/http2/huffman.cpp
    src/network/http2/stream_state.cpp
    src/network/http2/connection.cpp
    src/network/http2/tls_transport.cpp
    # RPC：帧编解码、客户端响应解析、服务端请求解析、传输层读帧。
    src/rpc/protocol.cpp
    # 2026-11-23 扩展：p2p/tunnel/relay/media 的解析边界（审计 P2 建议）
    src/p2p/relay_protocol.cpp
    src/p2p/signaling.cpp
    src/tunnel/protocol.cpp
    src/relay/relay_pipe.cpp
    src/media/frame.cpp
    src/media/signaling.cpp
    src/rpc/client.cpp
    src/rpc/server.cpp
    src/rpc/transport.cpp)

set(GO2CPP_HARDENING_PARSE_ABS_SOURCES)
foreach(_rel IN LISTS GO2CPP_HARDENING_PARSE_SOURCES)
    set(_abs "${CMAKE_SOURCE_DIR}/${_rel}")
    if (EXISTS "${_abs}")
        list(APPEND GO2CPP_HARDENING_PARSE_ABS_SOURCES "${_abs}")
    else()
        message(WARNING "hardening: parsing source not found: ${_abs}")
    endif()
endforeach()

include(CheckCXXCompilerFlag)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    set(GO2CPP_HARDENING_GCC_FLAGS)
    if (GO2CPP_HARDENING_STACK_PROTECTOR)
        check_cxx_compiler_flag(-fstack-protector-strong
            GO2CPP_HARDENING_HAVE_STACK_PROTECTOR)
        if (GO2CPP_HARDENING_HAVE_STACK_PROTECTOR)
            list(APPEND GO2CPP_HARDENING_GCC_FLAGS -fstack-protector-strong)
        else()
            message(WARNING "hardening: -fstack-protector-strong unsupported, skipped")
        endif()
    endif()
    if (GO2CPP_HARDENING_CET AND MINGW)
        check_cxx_compiler_flag(-fcf-protection=full GO2CPP_HARDENING_HAVE_CET)
        if (GO2CPP_HARDENING_HAVE_CET)
            list(APPEND GO2CPP_HARDENING_GCC_FLAGS -fcf-protection=full)
        else()
            message(WARNING "hardening: -fcf-protection=full unsupported, skipped")
        endif()
    endif()
    if (GO2CPP_HARDENING_FORTIFY)
        # 实测无效（见文件头第 3 条）；保留开关仅用于复测/其他 C 库。
        list(APPEND GO2CPP_HARDENING_GCC_FLAGS -D_FORTIFY_SOURCE=2)
    endif()

    if (GO2CPP_HARDENING_GCC_FLAGS)
        foreach(_src IN LISTS GO2CPP_HARDENING_PARSE_ABS_SOURCES)
            set_property(SOURCE "${_src}" APPEND PROPERTY COMPILE_OPTIONS
                ${GO2CPP_HARDENING_GCC_FLAGS})
        endforeach()
        list(LENGTH GO2CPP_HARDENING_PARSE_ABS_SOURCES _n)
        message(STATUS "hardening: ${_n} parsing TUs -> ${GO2CPP_HARDENING_GCC_FLAGS}")
    endif()
endif()

if (MSVC AND GO2CPP_HARDENING_CFG)
    check_cxx_compiler_flag(/guard:cf GO2CPP_HARDENING_HAVE_CFG)
    if (GO2CPP_HARDENING_HAVE_CFG)
        # 编译侧：解析库整体 /guard:cf（MSVC 无 per-TU 的等价最小集合，
        # 相关 target 只有 json/encoding/network/rpc 四个）。链接侧：/guard:cf
        # 必须出现在最终 exe 的 link 行才会生成 CFG 表，用 INTERFACE 传播。
        foreach(_lib IN ITEMS go2cpp_json go2cpp_encoding go2cpp_network go2cpp_rpc)
            if (TARGET ${_lib})
                target_compile_options(${_lib} PRIVATE /guard:cf)
                target_link_options(${_lib} INTERFACE /guard:cf)
            endif()
        endforeach()
        message(STATUS "hardening: MSVC /guard:cf on json/encoding/network/rpc")
    else()
        message(WARNING "hardening: /guard:cf unsupported by this MSVC toolset, skipped")
    endif()
endif()

# ---------------------------------------------------------------------------
# MinGW 链接闭环：给「含解析源」的目标补静态 libssp。
#
# 为什么不用全局 link_libraries/add_link_options：这两者生成的参数位于
# <OBJECTS> **之前**，GNU ld 从左到右扫描 archive，`-lssp` 先于引用它的
# 对象出现时不会拉入 libssp.a，`__stack_chk_fail` 立刻变成 undefined。
# 因此必须挂在具体 target 的 LINK_LIBRARIES 上（位于 objects 之后）。
#
# 静态库用 INTERFACE 传播给最终 exe；可执行文件用 PRIVATE 直接落到自己的
# 链接行。用 DEFER 推迟到目录处理结束，此时 Go2CppTests.cmake 等文件定义
# 的测试目标（含直接编入 http2 源码、不链接任何库的目标）都已存在。
# ---------------------------------------------------------------------------
function(go2cpp_hardening_finalize_link)
    if (NOT MINGW OR NOT GO2CPP_HARDENING_STACK_PROTECTOR
            OR NOT GO2CPP_HARDENING_HAVE_STACK_PROTECTOR)
        return()
    endif()
    get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    set(_applied 0)
    foreach(_tgt IN LISTS _targets)
        get_target_property(_type ${_tgt} TYPE)
        if (NOT _type OR _type STREQUAL "INTERFACE_LIBRARY")
            continue()
        endif()
        get_target_property(_srcs ${_tgt} SOURCES)
        if (NOT _srcs)
            continue()
        endif()
        set(_hit FALSE)
        foreach(_s IN LISTS _srcs)
            if (_s IN_LIST GO2CPP_HARDENING_PARSE_ABS_SOURCES)
                set(_hit TRUE)
                break()
            endif()
        endforeach()
        if (NOT _hit)
            continue()
        endif()
        if (_type STREQUAL "STATIC_LIBRARY")
            # 静态库自身不链接；INTERFACE 让每个使用方 exe 都静态链入 libssp。
            target_link_libraries(${_tgt} INTERFACE -Wl,-Bstatic ssp -Wl,-Bdynamic)
        else()
            target_link_libraries(${_tgt} PRIVATE -Wl,-Bstatic ssp -Wl,-Bdynamic)
        endif()
        math(EXPR _applied "${_applied} + 1")
    endforeach()
    message(STATUS "hardening: -Wl,-Bstatic -lssp -Wl,-Bdynamic on ${_applied} target(s)")
endfunction()
cmake_language(DEFER CALL go2cpp_hardening_finalize_link)
