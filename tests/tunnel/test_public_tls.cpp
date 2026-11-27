/**
 * @file test_public_tls.cpp
 * @brief `TunnelServer::public_tls()` 与 TLS 环境变量的映射（P2：此前无断言）。
 *
 * @details `public_tls()` 决定对外 URL 用 http 还是 https（以及
 *          `X-Forwarded-Proto`），但只有 `server.cpp` 内部使用，测试从未断言。
 *          这里用最小 Server 启动验证三种组合：
 *            1) 未设置 TLS env → false；
 *            2) `GO2CPP_TUNNEL_TLS=1` + `PORTS` 未设/为空（= 全部端口）→ true；
 *            3) `GO2CPP_TUNNEL_TLS=1` + `PORTS` 不含实际公网端口 → false。
 *
 *          Run: ./go2cpp_tunnel_public_tls_test
 *
 * @date 2026-11-27
 * @copyright MIT License
 */

#include "go2cpp/tunnel/server.hpp"

#include <cstdio>
#include <cstdlib>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(expression)                                                      \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(expression)) {                                                   \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expression);  \
        }                                                                      \
    } while (0)

/// @brief 跨平台设置环境变量（Windows 用 `_putenv_s`，POSIX 用 `setenv`）。
void SetEnv(const char* key, const char* value) {
#if defined(_WIN32)
    _putenv_s(key, value);
#else
    ::setenv(key, value, 1);
#endif
}

/// @brief 跨平台清除环境变量（Windows 用空串，`GetEnv` 侧按空/未设置同样处理）。
void UnsetEnv(const char* key) {
#if defined(_WIN32)
    _putenv_s(key, "");
#else
    ::unsetenv(key);
#endif
}

void UnsetTlsEnv() {
    UnsetEnv("GO2CPP_TUNNEL_TLS");
    UnsetEnv("GO2CPP_TUNNEL_TLS_PORTS");
}

/// @brief 起一个最小 Server，返回 `public_tls()`；`started` 输出是否启动成功。
bool PublicTlsAfterStart(bool* started) {
    go2cpp::tunnel::TunnelServerConfig config;
    config.control_port = 0;
    config.public_port = 0;
    config.display_host = "127.0.0.1";
    config.token = "public-tls-flag-test";
    go2cpp::tunnel::TunnelServer server(config);
    go2cpp::ErrorPtr error;
    *started = server.Start(&error);
    if (!*started) {
        std::printf("start failed: %s\n", go2cpp::ErrorMessage(error).c_str());
        return false;
    }
    return server.public_tls();
}

void TestDefaultOff() {
    UnsetTlsEnv();
    bool started = false;
    CHECK(!PublicTlsAfterStart(&started));
    CHECK(started);
    std::printf("[tunnel-public-tls] case1: TLS env unset -> false\n");
}

void TestEnabledAllPorts() {
    SetEnv("GO2CPP_TUNNEL_TLS", "1");
    UnsetEnv("GO2CPP_TUNNEL_TLS_PORTS");  // 空 = 全部监听端口
    bool started = false;
    const bool tls = PublicTlsAfterStart(&started);
    CHECK(started);
    CHECK(tls);
    UnsetTlsEnv();
    std::printf("[tunnel-public-tls] case2: TLS=1, ports unset -> true\n");
}

void TestPortMismatch() {
    SetEnv("GO2CPP_TUNNEL_TLS", "1");
    SetEnv("GO2CPP_TUNNEL_TLS_PORTS", "1");  // 不含内核分配的公网端口
    bool started = false;
    const bool tls = PublicTlsAfterStart(&started);
    CHECK(started);
    CHECK(!tls);
    UnsetTlsEnv();
    std::printf("[tunnel-public-tls] case3: TLS=1, ports mismatch -> false\n");
}

}  // namespace

int main() {
    TestDefaultOff();
    TestEnabledAllPorts();
    TestPortMismatch();
    std::printf("[tunnel-public-tls] checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
