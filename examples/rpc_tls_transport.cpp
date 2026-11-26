// ============================================================================
// examples/rpc_tls_transport.cpp
//
// RPC over TLS：把一个「TLS 包装的 Transport」交给 go2cpp::rpc::Server /
// Client，验证 RPC 数据面可以在加密链路上跑通。
//
// 背景：`docs/reports/t3/module-audit-network-v2.md` Top#7 —— rpc 本身没有
// TLS、也没有认证，文档（`docs/modules/rpc.md`）只声明「内网假设」。RPC 的
// `Transport` 是四动作接口（Read/WriteAll/Close/fd），因此不需要改 RPC 核心，
// 在传输层套一层 TLS 即可。本示例就是那个最小可编译的「套法」。
//
// 运行链路（单进程，127.0.0.1，不依赖外部网络）：
//   1. 运行时用 OpenSSL 生成自签证书（CN=localhost，SAN=DNS:localhost,IP:127.0.0.1），
//      证书 PEM 写入 mkdtemp 的临时文件，供客户端做校验根；
//   2. 服务端：TcpListener 收到明文 TCP 后先做 TLS 握手（SSL_accept），
//      再把握手后的 TlsTransport 通过 Server::AddConnection 交给 RPC 服务端；
//   3. 客户端：TcpTransport::Connect 后做 TLS 握手（SSL_connect，校验服务端证书
//      + 主机名），再把 TlsTransport 交给 rpc::Client；
//   4. 调用一次 Echo.Echo，打印结果。
//
// 构建（与 examples/rpc 一致：先构建 go2cpp_rpc 静态库，再单独编译本示例）：
//   cmake -B .build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=OFF
//   cmake --build .build --target go2cpp_rpc -j
//   g++ -std=c++17 -O2 -Iinclude examples/rpc_tls_transport.cpp -o /tmp/rpc_tls_demo
//       -L.build -Wl,-rpath,$PWD/.build
//       -lgo2cpp_rpc -lgo2cpp_frame -lgo2cpp_reflect -lgo2cpp_log
//       -lgo2cpp_platform -lgo2cpp_hash -lssl -lcrypto -lz -ldl -lm -pthread
//   /tmp/rpc_tls_demo
//
// 预期输出（端口/密文随环境变化）：
//   [1] RPC service Echo registered (server control port = <p0>, 明文, 不对外)
//   [2] TLS listener on 127.0.0.1:<p1>, cert = /tmp/go2cpp_rpc_tls_xxxx/cert.pem
//   [3] client TLS handshake ok: TLSv1.3 / TLS_AES_256_GCM_SHA384, peer verified (CN=localhost)
//   [4] RPC Echo.Echo -> "tls-echo: hello over tls"
//   [ok] 1 RPC call over TLS succeeded, service calls = 1
//
// 局限（详见 docs/modules/rpc.md 的「TLS 传输（示例）」一节）：
//   - 只有服务端证书，没有客户端证书（mTLS）→ 没有「谁在调用」的认证；
//   - 证书是运行时自签的，只用于本示例；生产要用真实 CA 签发并做轮换；
//   - 同一个 SSL 对象会被 RPC 的读线程与 handler 写线程并发使用。OpenSSL 不
//     承诺单个 SSL 对象跨线程并发安全；示例靠「一读一写不同方向」的实际行为
//     工作，生产环境应把 TLS 收发收敛到单线程事件循环，或改用专门的 TLS 栈；
//   - 本示例仅 POSIX（依赖 mkdtemp/setsockopt timeval）；Windows 需换成
//     CreateDirectory/WSAPoll 等平台封装。
// ============================================================================

#include "go2cpp/platform/net_types.hpp"
#include "go2cpp/rpc/rpc.hpp"
#include "go2cpp/reflect/field.hpp"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <utility>

namespace rpcexample {

// ---------------------------------------------------------------------------
// RPC 消息与服务（与 examples/rpc 相同的写法：普通 struct + 反射字段）
// ---------------------------------------------------------------------------

struct EchoRequest {
    std::string message;
};

struct EchoReply {
    std::string message;
};

class EchoService {
public:
    go2cpp::rpc::Status Echo(const EchoRequest& request, EchoReply* reply) {
        if (reply == nullptr) {
            return go2cpp::rpc::Status(go2cpp::rpc::StatusCode::kInvalidArgument,
                                       "null reply");
        }
        reply->message = "tls-echo: " + request.message;
        ++calls;
        return go2cpp::rpc::Status::Ok();
    }

    // RPC 的 handler 在服务端工作线程执行，主线程最后读它 → 用原子量。
    std::atomic<int> calls{0};
};

// 方法表必须放在服务类型所在命名空间（AddService 通过 ADL 找方法表）。
GO2CPP_RPC_SERVICE(EchoService, Echo)

}  // namespace rpcexample

namespace go2cpp::reflect {

template <>
struct FieldList<rpcexample::EchoRequest> {
    static constexpr TypeId kId = 9101;
    static constexpr const char* kName = "rpc.tls.example.EchoRequest";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(rpcexample::EchoRequest, message),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<rpcexample::EchoReply> {
    static constexpr TypeId kId = 9102;
    static constexpr const char* kName = "rpc.tls.example.EchoReply";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(rpcexample::EchoReply, message),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

}  // namespace go2cpp::reflect

namespace {

namespace rpc = go2cpp::rpc;

using SslCtxPtr = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------

std::string OpensslError(const char* what) {
    char buffer[256] = {};
    const unsigned long code = ERR_get_error();
    if (code == 0) {
        return std::string(what);
    }
    ERR_error_string_n(code, buffer, sizeof(buffer));
    return std::string(what) + ": " + buffer;
}

std::string SslErrorString(int ssl_error, const char* what) {
    char buffer[256] = {};
    const unsigned long code = ERR_get_error();
    std::string message(what);
    if (code != 0) {
        ERR_error_string_n(code, buffer, sizeof(buffer));
        message += ": ";
        message += buffer;
    }
    message += " (ssl_error=" + std::to_string(ssl_error) + ")";
    return message;
}

// 阻塞 fd + 阻塞 SSL 调用的兜底：让握手/读不会无限挂住。
void SetSocketTimeout(SocketHandle fd, int seconds) {
    timeval tv{};
    tv.tv_sec = seconds;
    const int native_fd = ToNative(fd);
    ::setsockopt(native_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(native_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

// ---------------------------------------------------------------------------
// TlsTransport：Transport 契约的 TLS 实现（本示例的核心）
// ---------------------------------------------------------------------------
//
// 设计要点：
//   - 用 `SSL_set_fd` 把 SSL 绑定到 TcpTransport 持有的阻塞 fd（TcpTransport
//     在 Connect 成功后会切回阻塞模式；accept 出来的 fd 天然阻塞）；
//   - `Read`/`WriteAll` 直接调 SSL_read/SSL_write，把 SSL 错误映射成 Transport
//     契约（0 = 对端关闭，-1 = 错误，写失败返回 false）；
//   - `pollable()` 返回 false：TLS 解密后的字节可能已躺在 SSL 内部缓冲里，
//     用 poll(fd) 判断「有没有数据」会漏数据。RPC 因此退回「独立读线程」模型
//     （client.hpp 的 ClientOptions::caller_read 只在 pollable 时生效）；
//   - `Close()` 只做 `shutdown(socket)`：SSL 对象不是线程安全的，Close 若
//     SSL_free/SSL_shutdown 会和阻塞在 SSL_read 的读线程竞争。只 shutdown
//     底层 socket 就能让 SSL_read 立即返回错误，SSL 对象留给析构（RPC 会先
//     join 读线程再释放 Transport）。
class TlsTransport final : public rpc::Transport {
public:
    /// @brief 服务端：接管 accept 出来的 TCP 连接并完成 TLS 握手。
    static std::unique_ptr<TlsTransport> AcceptTls(
        std::unique_ptr<rpc::TcpTransport> raw, SSL_CTX* ctx, rpc::Status* status) {
        return Wrap(std::move(raw), ctx, true, nullptr, status);
    }

    /// @brief 客户端：接管已连接的 TCP 连接、完成握手并校验证书/主机名。
    /// @param hostname 用于 SNI 与证书主机名校验（如 "localhost"）。
    static std::unique_ptr<TlsTransport> ConnectTls(
        std::unique_ptr<rpc::TcpTransport> raw, SSL_CTX* ctx, const std::string& hostname,
        rpc::Status* status) {
        return Wrap(std::move(raw), ctx, false, &hostname, status);
    }

    ~TlsTransport() override {
        if (m_ssl != nullptr) {
            // 尽量发一次 close_notify；对端已断开时忽略错误。
            (void)SSL_shutdown(m_ssl);
            SSL_free(m_ssl);  // SSL_set_fd 的 BIO 是 BIO_NOCLOSE，不会关 fd。
        }
    }

    TlsTransport(const TlsTransport&) = delete;
    TlsTransport& operator=(const TlsTransport&) = delete;

    bool WriteAll(const void* data, std::size_t size, rpc::Status* status) override {
        if (m_closed.load(std::memory_order_acquire)) {
            SetStatus(status, "tls transport closed");
            return false;
        }
        const char* cursor = static_cast<const char*>(data);
        std::size_t remaining = size;
        while (remaining > 0) {
            const std::size_t chunk = std::min<std::size_t>(remaining, 1u << 20);
            const int written = SSL_write(m_ssl, cursor, static_cast<int>(chunk));
            if (written <= 0) {
                const int ssl_error = SSL_get_error(m_ssl, written);
                if (ssl_error == SSL_ERROR_WANT_READ ||
                    ssl_error == SSL_ERROR_WANT_WRITE) {
                    continue;  // 阻塞 fd 上只会在 socket 超时后出现，重试即可。
                }
                SetStatus(status, SslErrorString(ssl_error, "tls write"));
                return false;
            }
            cursor += written;
            remaining -= static_cast<std::size_t>(written);
        }
        return true;
    }

    std::ptrdiff_t Read(void* data, std::size_t size, rpc::Status* status) override {
        for (;;) {
            const std::size_t chunk = std::min<std::size_t>(size, 1u << 20);
            const int got = SSL_read(m_ssl, data, static_cast<int>(chunk));
            if (got > 0) {
                return static_cast<std::ptrdiff_t>(got);
            }
            const int ssl_error = SSL_get_error(m_ssl, got);
            switch (ssl_error) {
                case SSL_ERROR_ZERO_RETURN:
                    return 0;  // 收到 close_notify：对端正常关闭。
                case SSL_ERROR_WANT_READ:
                case SSL_ERROR_WANT_WRITE:
                    continue;  // socket 超时；回到 SSL_read 继续等（Close 会唤醒）。
                case SSL_ERROR_SYSCALL:
                    if (errno == EINTR) {
                        continue;
                    }
                    // 对端直接断 TCP（没发 close_notify）：按「连接关闭」处理，
                    // 与 TcpTransport::Read 的 0 语义一致，避免 RPC 报 IO 错误。
                    return 0;
                default:
                    SetStatus(status, SslErrorString(ssl_error, "tls read"));
                    return -1;
            }
        }
    }

    void Close() noexcept override {
        bool expected = false;
        if (!m_closed.compare_exchange_strong(expected, true)) {
            return;  // 幂等。
        }
        // 只 shutdown 底层 socket：唤醒阻塞中的 SSL_read；SSL 对象留给析构。
        if (m_raw) {
            m_raw->Close();
        }
    }

    SocketHandle fd() const noexcept override {
        return m_raw ? m_raw->fd() : kInvalidSocket;
    }

    // TLS 解密后的数据可能已在 SSL 缓冲里，poll 看不到 → 不能自称可 poll。
    bool pollable() const noexcept override { return false; }

    SSL* ssl() const noexcept { return m_ssl; }

private:
    TlsTransport(std::unique_ptr<rpc::TcpTransport> raw, SSL* ssl)
        : m_raw(std::move(raw)), m_ssl(ssl) {}

    static void SetStatus(rpc::Status* status, std::string message) {
        if (status != nullptr) {
            *status = rpc::Status(rpc::StatusCode::kUnavailable, std::move(message));
        }
    }

    static std::unique_ptr<TlsTransport> Wrap(std::unique_ptr<rpc::TcpTransport> raw,
                                              SSL_CTX* ctx, bool server,
                                              const std::string* hostname,
                                              rpc::Status* status) {
        if (!raw || ctx == nullptr) {
            SetStatus(status, "tls: null transport or context");
            return nullptr;
        }
        SSL* ssl = SSL_new(ctx);
        if (ssl == nullptr) {
            SetStatus(status, OpensslError("SSL_new"));
            return nullptr;
        }
        if (SSL_set_fd(ssl, ToNative(raw->fd())) != 1) {
            SetStatus(status, OpensslError("SSL_set_fd"));
            SSL_free(ssl);
            return nullptr;
        }
        if (!server && hostname != nullptr) {
            // SNI（服务端据此选证书）+ 主机名校验（证书 SAN/CN 必须匹配）。
            (void)SSL_set_tlsext_host_name(ssl, hostname->c_str());
            if (SSL_set1_host(ssl, hostname->c_str()) != 1) {
                SetStatus(status, OpensslError("SSL_set1_host"));
                SSL_free(ssl);
                return nullptr;
            }
        }
        // 握手用 loop：阻塞 fd 上只有 socket 超时才返回 WANT_READ，按 deadline 重试。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            const int rc = server ? SSL_accept(ssl) : SSL_connect(ssl);
            if (rc == 1) {
                break;
            }
            const int ssl_error = SSL_get_error(ssl, rc);
            if (ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    SetStatus(status, "tls handshake timeout");
                    SSL_free(ssl);
                    return nullptr;
                }
                continue;
            }
            SetStatus(status, SslErrorString(ssl_error, "tls handshake"));
            SSL_free(ssl);
            return nullptr;
        }
        return std::unique_ptr<TlsTransport>(new TlsTransport(std::move(raw), ssl));
    }

    std::unique_ptr<rpc::TcpTransport> m_raw;  ///< 底层 TCP（拥有 fd）。
    SSL* m_ssl = nullptr;                      ///< TLS 会话（析构时释放）。
    std::atomic<bool> m_closed{false};         ///< Close 幂等 + 写路径快速失败。
};

// ---------------------------------------------------------------------------
// 自签证书：运行时生成，证书 PEM 导出到临时文件（客户端用来做校验根）
// ---------------------------------------------------------------------------

bool MakeSelfSignedPem(std::string* cert_pem, std::string* key_pem, std::string* error) {
    EVP_PKEY* pkey = EVP_EC_gen("P-256");
    if (pkey == nullptr) {
        *error = OpensslError("EVP_EC_gen");
        return false;
    }
    X509* cert = X509_new();
    if (cert == nullptr) {
        EVP_PKEY_free(pkey);
        *error = OpensslError("X509_new");
        return false;
    }
    bool ok = X509_set_version(cert, 2) == 1;
    ok = ok && ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) == 1;
    ok = ok && X509_gmtime_adj(X509_getm_notBefore(cert), 0) != nullptr;
    ok = ok && X509_gmtime_adj(X509_getm_notAfter(cert), 24 * 3600) != nullptr;
    ok = ok && X509_set_pubkey(cert, pkey) == 1;
    X509_NAME* name = X509_get_subject_name(cert);
    ok = ok && name != nullptr;
    if (ok) {
        ok = X509_NAME_add_entry_by_txt(
                 name, "CN", MBSTRING_ASC,
                 reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0) == 1;
    }
    ok = ok && X509_set_issuer_name(cert, name) == 1;
    if (ok) {
        X509V3_CTX v3;
        X509V3_set_ctx_nodb(&v3);
        X509V3_set_ctx(&v3, cert, cert, nullptr, nullptr, 0);
        X509_EXTENSION* san = X509V3_EXT_conf_nid(
            nullptr, &v3, NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1");
        if (san != nullptr) {
            ok = X509_add_ext(cert, san, -1) == 1;
            X509_EXTENSION_free(san);
        } else {
            ok = false;
        }
    }
    ok = ok && X509_sign(cert, pkey, EVP_sha256()) > 0;
    if (!ok) {
        *error = OpensslError("build self-signed certificate");
    } else {
        BIO* bio = BIO_new(BIO_s_mem());
        if (bio == nullptr) {
            ok = false;
            *error = OpensslError("BIO_new");
        } else {
            if (PEM_write_bio_X509(bio, cert) != 1) {
                ok = false;
                *error = OpensslError("PEM_write_bio_X509");
            } else {
                char* data = nullptr;
                const long length = BIO_get_mem_data(bio, &data);
                if (length <= 0 || data == nullptr) {
                    ok = false;
                    *error = "empty certificate PEM";
                } else {
                    cert_pem->assign(data, static_cast<std::size_t>(length));
                }
            }
            BIO_free(bio);
        }
        // 私钥同样只留在内存（PEM 字符串），不落盘：服务端 SSL_CTX 要用它，
        // 但它不应出现在临时目录里。
        if (ok) {
            BIO* bio = BIO_new(BIO_s_mem());
            if (bio == nullptr) {
                ok = false;
                *error = OpensslError("BIO_new");
            } else {
                if (PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr,
                                             nullptr) != 1) {
                    ok = false;
                    *error = OpensslError("PEM_write_bio_PrivateKey");
                } else {
                    char* data = nullptr;
                    const long length = BIO_get_mem_data(bio, &data);
                    if (length <= 0 || data == nullptr) {
                        ok = false;
                        *error = "empty private key PEM";
                    } else {
                        key_pem->assign(data, static_cast<std::size_t>(length));
                    }
                }
                BIO_free(bio);
            }
        }
    }
    X509_free(cert);
    EVP_PKEY_free(pkey);
    return ok;
}

/// @brief 把服务端证书 + 私钥装进 SSL_CTX（两者都只在内存里，私钥不落盘）。
bool InstallCertificate(SSL_CTX* ctx, const std::string& cert_pem,
                        const std::string& key_pem, std::string* error) {
    BIO* cert_bio = BIO_new_mem_buf(cert_pem.data(), static_cast<int>(cert_pem.size()));
    if (cert_bio == nullptr) {
        *error = OpensslError("BIO_new_mem_buf(cert)");
        return false;
    }
    X509* cert = PEM_read_bio_X509(cert_bio, nullptr, nullptr, nullptr);
    BIO_free(cert_bio);
    if (cert == nullptr) {
        *error = OpensslError("PEM_read_bio_X509");
        return false;
    }
    BIO* key_bio = BIO_new_mem_buf(key_pem.data(), static_cast<int>(key_pem.size()));
    if (key_bio == nullptr) {
        X509_free(cert);
        *error = OpensslError("BIO_new_mem_buf(key)");
        return false;
    }
    EVP_PKEY* key = PEM_read_bio_PrivateKey(key_bio, nullptr, nullptr, nullptr);
    BIO_free(key_bio);
    if (key == nullptr) {
        X509_free(cert);
        *error = OpensslError("PEM_read_bio_PrivateKey");
        return false;
    }
    bool ok = SSL_CTX_use_certificate(ctx, cert) == 1;
    ok = ok && SSL_CTX_use_PrivateKey(ctx, key) == 1;
    ok = ok && SSL_CTX_check_private_key(ctx) == 1;
    if (!ok) {
        *error = OpensslError("SSL_CTX_use_certificate/use_PrivateKey");
    }
    X509_free(cert);
    EVP_PKEY_free(key);
    return ok;
}

bool WriteTextFile(const std::string& path, const std::string& data) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const std::size_t written = std::fwrite(data.data(), 1, data.size(), file);
    const bool ok = written == data.size() && std::fclose(file) == 0;
    return ok;
}

}  // namespace

int main() {
    std::string cert_pem;
    std::string key_pem;
    std::string error;
    if (!MakeSelfSignedPem(&cert_pem, &key_pem, &error)) {
        std::fprintf(stderr, "[fatal] generate self-signed cert: %s\n", error.c_str());
        return 1;
    }

    // 证书 PEM 落到临时文件：客户端 SSL_CTX_load_verify_locations 需要文件路径。
    char tmp_template[] = "/tmp/go2cpp_rpc_tls_XXXXXX";
    char* tmp_dir = ::mkdtemp(tmp_template);
    if (tmp_dir == nullptr) {
        std::fprintf(stderr, "[fatal] mkdtemp: %s\n", std::strerror(errno));
        return 1;
    }
    const std::string temp_dir(tmp_dir);
    const std::string cert_path = temp_dir + "/cert.pem";
    if (!WriteTextFile(cert_path, cert_pem)) {
        std::fprintf(stderr, "[fatal] write %s failed\n", cert_path.c_str());
        ::rmdir(temp_dir.c_str());
        return 1;
    }

    SslCtxPtr server_ctx(SSL_CTX_new(TLS_server_method()), &SSL_CTX_free);
    if (!server_ctx) {
        std::fprintf(stderr, "[fatal] SSL_CTX_new(server): %s\n", OpensslError("SSL_CTX_new").c_str());
        std::remove(cert_path.c_str());
        ::rmdir(temp_dir.c_str());
        return 1;
    }
    SSL_CTX_set_min_proto_version(server_ctx.get(), TLS1_2_VERSION);
    if (!InstallCertificate(server_ctx.get(), cert_pem, key_pem, &error)) {
        std::fprintf(stderr, "[fatal] install certificate: %s\n", error.c_str());
        std::remove(cert_path.c_str());
        ::rmdir(temp_dir.c_str());
        return 1;
    }

    // ---- 服务端：注册 1 个方法，并把 Server 置为运行态（AddConnection 前提） ----
    rpcexample::EchoService service;
    rpc::Server server;
    if (!server.Register("Echo", &service)) {
        std::fprintf(stderr, "[fatal] Register(Echo) failed\n");
        return 1;
    }
    if (!server.Listen("127.0.0.1:0")) {
        std::fprintf(stderr, "[fatal] server.Listen failed\n");
        return 1;
    }
    std::printf("[1] RPC service Echo registered (server control port = %u, 明文, 不对外)\n",
                static_cast<unsigned>(server.port()));

    // ---- 自管 TLS 监听：明文 TCP 只作为 TLS 的载体，不做业务 ----
    rpc::Status listen_status;
    auto listener = rpc::TcpListener::Bind(rpc::Endpoint{"127.0.0.1", 0}, 8, &listen_status);
    if (!listener) {
        std::fprintf(stderr, "[fatal] TLS listener bind failed: %s\n",
                     listen_status.message.c_str());
        server.Stop();
        return 1;
    }
    const std::uint16_t tls_port = listener->port();
    std::printf("[2] TLS listener on 127.0.0.1:%u, cert = %s\n",
                static_cast<unsigned>(tls_port), cert_path.c_str());

    std::atomic<bool> server_handshake_ok{false};
    std::thread accept_thread([&listener, &server, &server_ctx, &server_handshake_ok]() {
        rpc::Status status;
        auto raw = listener->Accept(10000, &status);
        if (!raw) {
            std::fprintf(stderr, "[server] TLS accept failed: %s\n", status.message.c_str());
            return;
        }
        SetSocketTimeout(raw->fd(), 3);
        auto tls = TlsTransport::AcceptTls(std::move(raw), server_ctx.get(), &status);
        if (!tls) {
            std::fprintf(stderr, "[server] TLS handshake failed: %s\n",
                         status.message.c_str());
            return;
        }
        if (!server.AddConnection(std::move(tls))) {
            std::fprintf(stderr, "[server] AddConnection failed\n");
            return;
        }
        server_handshake_ok.store(true, std::memory_order_release);
    });

    // ---- 客户端：TLS 握手（校验服务端证书 + CN/SAN）后交给 rpc::Client ----
    SslCtxPtr client_ctx(SSL_CTX_new(TLS_client_method()), &SSL_CTX_free);
    int rc = 1;
    do {
        if (!client_ctx) {
            std::fprintf(stderr, "[fatal] SSL_CTX_new(client): %s\n",
                         OpensslError("SSL_CTX_new").c_str());
            break;
        }
        SSL_CTX_set_min_proto_version(client_ctx.get(), TLS1_2_VERSION);
        SSL_CTX_set_verify(client_ctx.get(), SSL_VERIFY_PEER, nullptr);
        if (SSL_CTX_load_verify_locations(client_ctx.get(), cert_path.c_str(), nullptr) != 1) {
            std::fprintf(stderr, "[fatal] load verify cert: %s\n",
                         OpensslError("SSL_CTX_load_verify_locations").c_str());
            break;
        }

        rpc::Status status;
        auto raw = rpc::TcpTransport::Connect(rpc::Endpoint{"127.0.0.1", tls_port},
                                              std::chrono::seconds(3), &status);
        if (!raw) {
            std::fprintf(stderr, "[fatal] tcp connect: %s\n", status.message.c_str());
            break;
        }
        SetSocketTimeout(raw->fd(), 3);
        auto tls = TlsTransport::ConnectTls(std::move(raw), client_ctx.get(), "localhost",
                                            &status);
        if (!tls) {
            std::fprintf(stderr, "[fatal] TLS handshake: %s\n", status.message.c_str());
            break;
        }
        std::printf("[3] client TLS handshake ok: %s / %s, peer verified (CN=localhost)\n",
                    SSL_get_version(tls->ssl()), SSL_get_cipher_name(tls->ssl()));

        rpc::Client client(std::move(tls));
        if (!client.connected()) {
            std::fprintf(stderr, "[fatal] rpc client not connected\n");
            break;
        }
        rpcexample::EchoReply reply;
        const rpc::Status call_status =
            client.TryCall("Echo.Echo", &reply, rpcexample::EchoRequest{"hello over tls"});
        if (!call_status.ok()) {
            std::fprintf(stderr, "[fatal] RPC call failed: %s (%s)\n",
                         rpc::StatusCodeName(call_status.code),
                         call_status.message.c_str());
            break;
        }
        std::printf("[4] RPC Echo.Echo -> \"%s\"\n", reply.message.c_str());
        std::printf("[ok] 1 RPC call over TLS succeeded, service calls = %d\n",
                    service.calls.load());
        rc = service.calls.load() == 1 ? 0 : 1;
        client.Close();
    } while (false);

    // ---- 收尾：先停 RPC（关闭 TLS transport），再唤醒可能仍在 Accept 的线程 ----
    server.Stop();
    listener->Close();
    if (accept_thread.joinable()) {
        accept_thread.join();
    }
    if (!server_handshake_ok.load()) {
        std::fprintf(stderr, "[warn] server 侧未完成 TLS 握手/AddConnection\n");
    }

    std::remove(cert_path.c_str());
    ::rmdir(temp_dir.c_str());
    return rc;
}
