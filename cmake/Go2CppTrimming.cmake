# ---------------------------------------------------------------------------
# 模块裁剪开关（GO2CPP_MODULE_<NAME>，默认 ON）
#
# 语义（与既有能力开关的关系）：
#   * GO2CPP_MODULE_X=ON  —— **不额外裁剪**：是否真正构建仍由该模块既有的
#     GO2CPP_WITH_* / GO2CPP_BUILD_* 开关决定（例如 bento/app/media 默认 OFF）。
#   * GO2CPP_MODULE_X=OFF —— 裁剪：不编译该模块源文件、不创建其目标、不注册
#     其测试；若该模块有对应的 GO2CPP_WITH_* 开关，一并强制 OFF。
#   * GO2CPP_CORE_ONLY=ON —— 一键预设：关闭全部「上层」模块，只保留
#     core 依赖链（error/json/platform/并发/runtime/io/log/config/reflect/
#     os/math/rand/path/container/compress/encoding/hash）。
#     显式给出的 -DGO2CPP_MODULE_NET=ON 等仍被尊重（便于 core+net 组合）。
#
# 依赖约束：A 依赖 B 时，若 A=ON 而 B=OFF，配置期直接 FATAL_ERROR 并给出
# 「同时打开 B 或关闭 A」的可执行提示；不做静默降级。
#
# 本文件必须在本仓库任何 GO2CPP_WITH_* option() 之前被 include（目前位于
# cmake/Go2CppOptions.cmake 之后、cmake/Go2CppModules.cmake 之前），这样
# 对 WITH 变量的 FORCE/OFF 会被后续 option() 尊重（CMP0077）。
# ---------------------------------------------------------------------------

# ---- 模块清单 --------------------------------------------------------------
# core：被 runtime / 其它 core 模块直接依赖的闭包，core-only 时保持构建。
set(GO2CPP_TRIM_CORE_MODULES
    error json platform control_flow context channel scheduler fiber sync
    future io log config reflect os math rand path container compress
    encoding hash)

# upper：可整体裁掉的上层能力。
set(GO2CPP_TRIM_UPPER_MODULES
    net bufio metrics debug
    rpc p2p tunnel relay relay_pipe distributed
    storage kv leveldb cache media frame app bento go_api monitor rd_net tools)

set(GO2CPP_TRIM_ALL_MODULES
    ${GO2CPP_TRIM_CORE_MODULES} ${GO2CPP_TRIM_UPPER_MODULES})

# ---- 记录用户在命令行上显式给出的模块开关 --------------------------------
# 必须在 option() 之前判断：option() 一旦执行，变量总是 DEFINED。
set(_go2cpp_trim_explicit "")
foreach(_mod IN LISTS GO2CPP_TRIM_ALL_MODULES)
    string(TOUPPER "${_mod}" _MOD)
    if (DEFINED GO2CPP_MODULE_${_MOD})
        list(APPEND _go2cpp_trim_explicit "${_MOD}")
    endif()
endforeach()

foreach(_mod IN LISTS GO2CPP_TRIM_ALL_MODULES)
    string(TOUPPER "${_mod}" _MOD)
    option(GO2CPP_MODULE_${_MOD}
        "Build the '${_mod}' module (OFF: no sources, no target, no tests)" ON)
endforeach()

option(GO2CPP_CORE_ONLY
    "Preset: turn OFF every upper module and keep only the core dependency chain" OFF)

if (GO2CPP_CORE_ONLY)
    foreach(_mod IN LISTS GO2CPP_TRIM_UPPER_MODULES)
        string(TOUPPER "${_mod}" _MOD)
        list(FIND _go2cpp_trim_explicit "${_MOD}" _go2cpp_trim_idx)
        if (_go2cpp_trim_idx EQUAL -1)
            set(GO2CPP_MODULE_${_MOD} OFF CACHE BOOL
                "core-only preset (GO2CPP_CORE_ONLY=ON)" FORCE)
        endif()
    endforeach()
endif()

# ---- 模块开关 -> 既有能力开关 -------------------------------------------
# 只做「关闭」方向的映射：模块 OFF 必须让对应 WITH_* 失效；模块 ON 不改变
# 该能力原有的默认值（避免默认构建被模块开关悄悄放大）。
#
# 数据组 8 模块（json / math / container / compress / encoding / hash /
# metrics / debug）**没有独立的 GO2CPP_WITH_* 能力开关**，因此不在此映射表内：
# 它们的生效方式是 Go2CppModules.cmake 里的 `if (GO2CPP_MODULE_<NAME>)` 直接
# 包裹 add_library 与安装/别名/运行时聚合；OFF 时既不建 target，也不进
# install(EXPORT)。storage 一行映射的是 SQLite 存储层（go2cpp_storage），
# 与本仓库的 KV 引擎（GO2CPP_WITH_KV）是两套独立开关，不要混用。
set(_go2cpp_trim_with_map
    "rpc=GO2CPP_WITH_RPC"
    "frame=GO2CPP_WITH_FRAME"
    "tunnel=GO2CPP_WITH_TUNNEL"
    "relay=GO2CPP_WITH_RELAY"
    "relay_pipe=GO2CPP_WITH_RELAY_PIPE"
    "distributed=GO2CPP_WITH_DISTRIBUTED"
    "storage=GO2CPP_WITH_SQLITE"
    "kv=GO2CPP_WITH_KV"
    "leveldb=GO2CPP_WITH_LEVELDB"
    "media=GO2CPP_WITH_MEDIA"
    "app=GO2CPP_WITH_APP"
    "bento=GO2CPP_WITH_BENTO"
    "p2p=GO2CPP_WITH_P2P"
    "go_api=GO2CPP_WITH_GO_API"
    "rd_net=GO2CPP_WITH_RD_NET")

foreach(_pair IN LISTS _go2cpp_trim_with_map)
    string(REPLACE "=" ";" _kv "${_pair}")
    list(GET _kv 0 _mod)
    list(GET _kv 1 _var)
    string(TOUPPER "${_mod}" _MOD)
    if (NOT GO2CPP_MODULE_${_MOD})
        set(${_var} OFF CACHE BOOL
            "Disabled by GO2CPP_MODULE_${_MOD}=OFF" FORCE)
    endif()
endforeach()

if (NOT GO2CPP_MODULE_TOOLS)
    set(GO2CPP_WITH_CLI OFF CACHE BOOL "Disabled by GO2CPP_MODULE_TOOLS=OFF" FORCE)
    set(GO2CPP_WITH_MCP OFF CACHE BOOL "Disabled by GO2CPP_MODULE_TOOLS=OFF" FORCE)
endif()

# ---- 依赖校验 --------------------------------------------------------------
# 参数 1 = 模块名；其余为它依赖的模块。任一依赖被裁剪则配置期失败。
function(go2cpp_trim_require module)
    string(TOUPPER "${module}" _M)
    if (NOT GO2CPP_MODULE_${_M})
        return()
    endif()
    foreach(_dep IN LISTS ARGN)
        string(TOUPPER "${_dep}" _D)
        if (NOT GO2CPP_MODULE_${_D})
            message(FATAL_ERROR
                "模块依赖冲突：GO2CPP_MODULE_${_M}=ON 需要 GO2CPP_MODULE_${_D}=ON。"
                "请同时打开 ${_dep}（-DGO2CPP_MODULE_${_D}=ON），"
                "或关闭 ${module}（-DGO2CPP_MODULE_${_M}=OFF）。")
        endif()
    endforeach()
endfunction()

# core 内部依赖（与 Go2CppModules.cmake 的 target_link_libraries 一一对应）
go2cpp_trim_require(json error)
go2cpp_trim_require(context error scheduler)
go2cpp_trim_require(channel context error)
go2cpp_trim_require(scheduler fiber log)
go2cpp_trim_require(fiber log)
go2cpp_trim_require(sync context scheduler)
go2cpp_trim_require(future context scheduler)
go2cpp_trim_require(io context scheduler platform)
go2cpp_trim_require(config scheduler log hash reflect platform)
go2cpp_trim_require(os config io)
go2cpp_trim_require(compress error hash)
go2cpp_trim_require(encoding error)

# 上层依赖
go2cpp_trim_require(net io context scheduler sync platform error)
go2cpp_trim_require(bufio error)
go2cpp_trim_require(debug scheduler fiber sync io json)
go2cpp_trim_require(rpc frame reflect log platform)
go2cpp_trim_require(tunnel frame relay_pipe)
go2cpp_trim_require(distributed relay net)
go2cpp_trim_require(monitor net scheduler channel)
go2cpp_trim_require(rd_net net)
go2cpp_trim_require(go_api net)
go2cpp_trim_require(p2p platform hash)
go2cpp_trim_require(media hash)
go2cpp_trim_require(storage log)
# metrics 的 Prometheus endpoint 链接 go2cpp_network（PUBLIC），没有 net 时
# go2cpp_metrics 无法成立；提前在配置期给出可执行提示，而不是链接期报错。
go2cpp_trim_require(metrics net)

# 能力开关与模块开关的交叉约束（避免「目标没建、能力却开着」的半截配置）
if (GO2CPP_DEBUG_DUMP AND NOT GO2CPP_MODULE_DEBUG)
    message(FATAL_ERROR
        "GO2CPP_DEBUG_DUMP=ON 需要 GO2CPP_MODULE_DEBUG=ON：scheduler/io 会直接"
        "链接 go2cpp_debug_event（-DGO2CPP_MODULE_DEBUG=ON 或 -DGO2CPP_DEBUG_DUMP=OFF）。")
endif()

if (GO2CPP_WITH_PICOQUIC AND NOT GO2CPP_MODULE_NET)
    message(FATAL_ERROR
        "GO2CPP_WITH_PICOQUIC=ON 需要 GO2CPP_MODULE_NET=ON（QUIC transport 链接 go2cpp_network）。")
endif()

# ---- 摘要输出 --------------------------------------------------------------
set(_go2cpp_trim_enabled_upper "")
set(_go2cpp_trim_disabled "")
foreach(_mod IN LISTS GO2CPP_TRIM_ALL_MODULES)
    string(TOUPPER "${_mod}" _MOD)
    if (GO2CPP_MODULE_${_MOD})
        list(APPEND _go2cpp_trim_enabled_upper "${_mod}")
    else()
        list(APPEND _go2cpp_trim_disabled "${_mod}")
    endif()
endforeach()

# 全量测试集（Go2CppTests.cmake 的 go2cpp_tests）链接全部 core 模块库：
# 只要**任一**模块（含 core 模块）被 GO2CPP_MODULE_<X>=OFF 裁掉，全量
# 测试集就无法链接成立。因此 FULL_MODULES 必须覆盖 core + upper 全清单，
# 让裁剪构建统一退化到 Go2CppCoreTests.cmake 的按模块守卫测试集。
set(GO2CPP_FULL_MODULES TRUE)
foreach(_mod IN LISTS GO2CPP_TRIM_ALL_MODULES)
    string(TOUPPER "${_mod}" _MOD)
    if (NOT GO2CPP_MODULE_${_MOD})
        set(GO2CPP_FULL_MODULES FALSE)
    endif()
endforeach()

message(STATUS "module trim: core-only=${GO2CPP_CORE_ONLY} full=${GO2CPP_FULL_MODULES}")
message(STATUS "module trim: ON=${_go2cpp_trim_enabled_upper}")
if (_go2cpp_trim_disabled)
    message(STATUS "module trim: OFF=${_go2cpp_trim_disabled}")
endif()
