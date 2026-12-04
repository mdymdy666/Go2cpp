# ---------------------------------------------------------------------------
# demo 05：分布式能力演示（多节点 / 选主 / 租约 / 分布式锁 / 一致性 / 故障注入）
#
# 既可以作为主构建的子目录（根 CMakeLists 的 GO2CPP_BUILD_DEMOS 列表）：
#   cmake --build .build-gmp --target demo05_distributed -j8
#   ./.build-gmp/demo05_distributed          # 默认 127.0.0.1:30305
#
# 也可以作为 demo/ 独立工程的子目录（demo/CMakeLists.txt）：
#   cmake -S demo -B .build-demo-h74 -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DGO2CPP_SOURCE_DIR=/UserData/CodexWorkSpace/Go2cpp
#   cmake --build .build-demo-h74 --target demo05_distributed -j8
#
# 依赖全部来自基座：
#   go2cpp_distributed（Coordinator / CoordinatorServer / CoordinatorClient /
#                       LeaderElection / DistributedLock / ServiceRegistry /
#                       MetadataStore / ExportSnapshot / InstallSnapshot）
#   go2cpp_network    （http::Server / net::ListenTCP / io::IOManager）
# ---------------------------------------------------------------------------
add_executable(demo05_distributed
    main.cpp
    cluster.cpp
)

target_link_libraries(demo05_distributed PRIVATE
    go2cpp_distributed
    go2cpp_network
)

target_compile_features(demo05_distributed PRIVATE cxx_std_17)

# 主工程由 Go2CppHardening.cmake 提供统一的告警开关；独立 demo 工程里没有
# 这个变量，退回到显式的 -Wall -Wextra（不能因为变量为空就静默关掉告警）。
if (DEFINED GO2CPP_WARN_FLAGS)
    target_compile_options(demo05_distributed PRIVATE ${GO2CPP_WARN_FLAGS})
else()
    target_compile_options(demo05_distributed PRIVATE -Wall -Wextra)
endif()
