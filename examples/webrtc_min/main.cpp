/**
 * @file main.cpp
 * @brief WebRTC 等价最小 demo：`--role=offerer|answerer` 两端建立会话并传输 PCM。
 * @details 用法：
 *          ```
 *          ./webrtc_min_demo --role=offerer --port=28080 --frames=50
 *          ./webrtc_min_demo --role=answerer --port=28080 --frames=50
 *          ```
 *          每步打印 `[role][stage] ...`：signal / ice / dtls / srtp / media / rtcp / cc。
 *          退出码：0 = 本端校验通过；1 = 失败（见 stderr 的 error）；2 = 参数错误。
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include "webrtc_min.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

struct Options {
    go2cpp::webrtc_min::Role role = go2cpp::webrtc_min::Role::kOfferer;
    std::uint16_t port = 0;
    int frames = 50;
    int drop = -1;
    std::string psk = go2cpp::webrtc_min::kDefaultPsk;
    std::string host = "127.0.0.1";
    bool quiet = false;
};

void PrintUsage(const char* program) {
    std::printf(
        "usage: %s --role=offerer|answerer [options]\n"
        "  --port=N       offerer: listen port (0 = ephemeral); answerer: connect port (required)\n"
        "  --frames=N     media frames, default 50 (= 1s @ 20ms)\n"
        "  --drop=N       offerer skips frame N to exercise NACK/retransmit\n"
        "  --psk=S        DTLS-PSK pre-shared key (both sides must match)\n"
        "  --host=ADDR    default 127.0.0.1\n"
        "  --quiet        suppress per-stage logs\n"
        "  --help\n",
        program);
}

bool ParseOptions(int argc, char** argv, Options* options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            return false;
        }
        const auto value = [&arg](const char* key) -> const char* {
            const std::string prefix = std::string(key) + "=";
            return arg.rfind(prefix, 0) == 0 ? arg.c_str() + prefix.size() : nullptr;
        };
        if (const char* role = value("--role"); role != nullptr) {
            if (std::strcmp(role, "offerer") == 0) {
                options->role = go2cpp::webrtc_min::Role::kOfferer;
            } else if (std::strcmp(role, "answerer") == 0) {
                options->role = go2cpp::webrtc_min::Role::kAnswerer;
            } else {
                std::fprintf(stderr, "invalid --role: %s\n", role);
                return false;
            }
        } else if (const char* port = value("--port"); port != nullptr) {
            options->port = static_cast<std::uint16_t>(std::atoi(port));
        } else if (const char* frames = value("--frames"); frames != nullptr) {
            options->frames = std::atoi(frames);
        } else if (const char* drop = value("--drop"); drop != nullptr) {
            options->drop = std::atoi(drop);
        } else if (const char* psk = value("--psk"); psk != nullptr) {
            options->psk = psk;
        } else if (const char* host = value("--host"); host != nullptr) {
            options->host = host;
        } else if (arg == "--quiet") {
            options->quiet = true;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
            return false;
        }
    }
    return options->frames > 0;
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    if (!ParseOptions(argc, argv, &options)) {
        PrintUsage(argv[0]);
        return 2;
    }
    if (options.role == go2cpp::webrtc_min::Role::kAnswerer && options.port == 0) {
        std::fprintf(stderr, "--port is required for --role=answerer\n");
        return 2;
    }

    go2cpp::webrtc_min::SessionConfig config;
    config.role = options.role;
    config.host = options.host;
    config.signal_port = options.role == go2cpp::webrtc_min::Role::kOfferer ? options.port : 0;
    config.connect_port = options.port;
    config.frames = options.frames;
    config.drop_frame = options.drop;
    config.psk = options.psk;
    config.verbose = !options.quiet;

    std::printf("=== WebRTC-min demo: role=%s frames=%d psk=%s ===\n",
                go2cpp::webrtc_min::RoleName(config.role), config.frames,
                config.psk == go2cpp::webrtc_min::kDefaultPsk ? "default" : "override");

    go2cpp::webrtc_min::Session session(config);
    const auto result = session.Run();

    std::printf("=== summary ===\n");
    std::printf("dtls: connected=%d rounds=%d srtp-key-first8=%s\n", result.dtls_connected ? 1 : 0,
                result.dtls_handshake_rounds, result.dtls_srtp_key_hex.c_str());
    std::printf("frames sent=%d received=%d decoded=%d mismatches=%d mse=%.6f\n", result.frames_sent,
                result.frames_received, result.frames_decoded, result.payload_mismatches, result.mse);
    std::printf("srtp failures=%d replay-rejected=%d pli(sent/recv)=%d/%d nack(sent/recv)=%d/%d "
                "retransmits=%d loss=%.3f\n",
                result.srtp_failures, result.replay_rejected, result.pli_sent, result.pli_received,
                result.nack_sent, result.nack_received, result.retransmits, result.loss_ratio);
    std::printf("ports: signal=%d media=%d remote-media=%d\n", result.local_signal_port,
                result.local_media_port, result.remote_media_port);
    if (!result.error.empty()) {
        std::fprintf(stderr, "error: %s\n", result.error.c_str());
    }
    std::printf("result: %s\n", result.ok ? "PASS" : "FAIL");
    return result.ok ? 0 : 1;
}
