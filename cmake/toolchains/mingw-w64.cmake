# MinGW-w64 交叉编译工具链（Windows 目标）
#
# 用途：在 Linux/WSL 上真正编译 `#if defined(_WIN32)` 分支。本机没有 MSVC，
# 也没有 sudo，工具链由 `scripts/windows/install_mingw_cross.py` 解包到
# `~/mingw-root`（apt-get download + dpkg -x，不需要 root）。
#
# 用法：
#   cmake -S . -B .build-win -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64.cmake \
#         -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_BENTO=OFF -DGO2CPP_WITH_MCP=OFF
#
# 注意：
#   1. 必须走 `--sysroot`：deb 里的头文件路径是绝对的 `/usr/x86_64-w64-mingw32/...`，
#      解包到 `~/mingw-root` 后只有 sysroot 能让编译器找到它们。
#   2. 运行验证不可行（本机无 wine、无 Windows 机器），交叉编译只证明「能编」，
#      不证明「能跑」——见 `docs/plans/windows-autopilot.md` 的「无法实现清单」。

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

if(NOT DEFINED MINGW_ROOT)
    if(DEFINED ENV{MINGW_ROOT})
        set(MINGW_ROOT "$ENV{MINGW_ROOT}")
    else()
        set(MINGW_ROOT "$ENV{HOME}/mingw-root")
    endif()
endif()
set(MINGW_ROOT "${MINGW_ROOT}" CACHE PATH "MinGW-w64 解包根目录（sysroot）")

set(CMAKE_C_COMPILER "${MINGW_ROOT}/usr/bin/x86_64-w64-mingw32-gcc-posix")
set(CMAKE_CXX_COMPILER "${MINGW_ROOT}/usr/bin/x86_64-w64-mingw32-g++-posix")
set(CMAKE_RC_COMPILER "${MINGW_ROOT}/usr/bin/x86_64-w64-mingw32-windres")
set(CMAKE_AR "${MINGW_ROOT}/usr/bin/x86_64-w64-mingw32-ar")
set(CMAKE_RANLIB "${MINGW_ROOT}/usr/bin/x86_64-w64-mingw32-ranlib")

set(CMAKE_FIND_ROOT_PATH "${MINGW_ROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(CMAKE_C_FLAGS_INIT "--sysroot=${MINGW_ROOT}")
set(CMAKE_CXX_FLAGS_INIT "--sysroot=${MINGW_ROOT}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "--sysroot=${MINGW_ROOT}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "--sysroot=${MINGW_ROOT}")

if(NOT EXISTS "${CMAKE_CXX_COMPILER}")
    message(FATAL_ERROR
        "找不到 MinGW 编译器 ${CMAKE_CXX_COMPILER}。"
        "先跑 `python3 scripts/windows/install_mingw_cross.py`（不需要 root），"
        "或用 -DMINGW_ROOT=<path> 指定已解包的根目录。")
endif()
