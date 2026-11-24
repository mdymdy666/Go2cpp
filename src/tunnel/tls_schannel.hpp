#pragma once

/**
 * @file tls_schannel.hpp
 * @brief tunnel 的 Windows TLS 后端：Schannel（SSPI）透明层。
 *
 * @details 与 `net.cpp` 中 POSIX/OpenSSL 的 `TlsSession` 一一对应，只替换
 *          「TLS 协议引擎」，不改上层 mux/relay：
 *          - 握手：AcquireCredentialsHandleA(SCHANNEL) →
 *            InitializeSecurityContextA / AcceptSecurityContext 循环；
 *          - 记录层：QueryContextAttributes(SECPKG_ATTR_STREAM_SIZES) →
 *            EncryptMessage / DecryptMessage；
 *          - 证书：PEM → CERT_CONTEXT + 私钥导入 CSP（服务端），
 *            Certificate Store / 自定义 CA + CertVerifyCertificateChainPolicy
 *            （客户端）。
 *
 *          与 libcurl `lib/vtls/schannel.c` 的关键取舍一致：Schannel 没有
 *          OpenSSL 的 WANT_READ/WANT_WRITE，握手用 `SEC_E_INCOMPLETE_MESSAGE`
 *          + `SECBUFFER_EXTRA` 驱动；记录层一次 `DecryptMessage` 可能解出整条
 *          记录，必须自己缓存明文与 EXTRA。
 *
 * @note 本文件是 header-only：文件所有权不允许改 `cmake/Go2CppTunnel.cmake`，
 *       因此用 `#pragma comment(lib)`（MSVC）把 secur32/crypt32 带进目标。
 *       MinGW 构建需后续在 CMake 中显式链接这两个库。
 *
 * @author go2cpp contributors
 * @date 2026-11-24
 * @copyright MIT License
 */

#if !defined(_WIN32)
#error "tls_schannel.hpp 仅用于 Windows 构建"
#endif

// CERT_CHAIN_ENGINE_CONFIG.hExclusiveRoot 需要 Win8+ 的头文件可见性；
// 必须在任何 windows.h 之前定义（net.cpp 把本头放在最前）。
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0602
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif

#ifndef SECURITY_WIN32
#define SECURITY_WIN32  // sspi.h 要求：未定义会在编译期直接 #error
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <schannel.h>
#include <sspi.h>
#include <wincrypt.h>

#if defined(_MSC_VER)
#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "crypt32.lib")
#endif

#include "go2cpp/platform/socket_compat.hpp"
#include "go2cpp/tunnel/net.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace go2cpp {
namespace tunnel {
namespace schannel {

class Session;

/// 进程级服务端 TLS 状态：证书/私钥/credential 只加载一次，多连接共享。
/// @note Schannel 的 credential 可并发用于多个 AcceptSecurityContext；
///       每条连接重复 CryptImportKey 会在并发握手时覆盖容器里的私钥。
struct ServerTlsState {
    std::vector<PCCERT_CONTEXT> certs;
    HCRYPTPROV prov = 0;
    std::wstring container;
    CredHandle cred{};
    bool cred_valid = false;

    ~ServerTlsState() {
        if (cred_valid) {
            (void)::FreeCredentialsHandle(&cred);
            cred_valid = false;
        }
        for (PCCERT_CONTEXT cert : certs) {
            if (cert != nullptr) {
                ::CertFreeCertificateContext(cert);
            }
        }
        certs.clear();
        if (prov != 0) {
            (void)::CryptReleaseContext(prov, 0);
            prov = 0;
        }
    }
};

namespace detail {

using Clock = std::chrono::steady_clock;

/// 握手/读写的绝对截止时间；`infinite` 表示不限时（阻塞语义）。
struct Deadline {
    Clock::time_point at{};
    bool infinite = false;

    static Deadline After(int timeout_ms) {
        Deadline deadline;
        if (timeout_ms < 0) {
            deadline.infinite = true;
        } else {
            deadline.at = Clock::now() + std::chrono::milliseconds(timeout_ms);
        }
        return deadline;
    }

    /// @return 剩余毫秒；无限返回 -1，已到期返回 0。
    int RemainingMs() const {
        if (infinite) {
            return -1;
        }
        const auto now = Clock::now();
        if (now >= at) {
            return 0;
        }
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(at - now)
                .count();
        return static_cast<int>(std::max<std::int64_t>(1, left));
    }
};

/// SSPI 状态码转可诊断文本（十六进制，附带常见状态名）。
inline std::string SspiError(const char* what, SECURITY_STATUS status) {
    const char* name = "unknown";
    switch (status) {
        case SEC_E_INCOMPLETE_MESSAGE: name = "SEC_E_INCOMPLETE_MESSAGE"; break;
        case SEC_E_INVALID_TOKEN: name = "SEC_E_INVALID_TOKEN"; break;
        case SEC_E_UNSUPPORTED_FUNCTION: name = "SEC_E_UNSUPPORTED_FUNCTION"; break;
        case SEC_E_NO_CREDENTIALS: name = "SEC_E_NO_CREDENTIALS"; break;
        case SEC_E_INTERNAL_ERROR: name = "SEC_E_INTERNAL_ERROR"; break;
        case SEC_E_WRONG_PRINCIPAL: name = "SEC_E_WRONG_PRINCIPAL"; break;
        case SEC_E_CERT_EXPIRED: name = "SEC_E_CERT_EXPIRED"; break;
        case SEC_E_UNTRUSTED_ROOT: name = "SEC_E_UNTRUSTED_ROOT"; break;
        case SEC_I_CONTINUE_NEEDED: name = "SEC_I_CONTINUE_NEEDED"; break;
        case SEC_I_CONTEXT_EXPIRED: name = "SEC_I_CONTEXT_EXPIRED"; break;
        case SEC_I_RENEGOTIATE: name = "SEC_I_RENEGOTIATE"; break;
        default: break;
    }
    char buffer[160] = {};
    std::snprintf(buffer, sizeof(buffer), "%s: 0x%08lX (%s)", what,
                  static_cast<unsigned long>(status), name);
    return std::string(buffer);
}

/// 把 Win32 错误码拼进诊断文本。
inline std::string Win32Error(const char* what) {
    char buffer[128] = {};
    std::snprintf(buffer, sizeof(buffer), "%s: Win32 error %lu", what,
                  static_cast<unsigned long>(::GetLastError()));
    return std::string(buffer);
}

inline std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) {
        return std::wstring();
    }
    const int length = ::MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) {
        return std::wstring();
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(),
                          static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

/// 读整个文件（UTF-8 路径；Windows 下经 std::filesystem::u8path）。
inline bool ReadFileText(const std::string& path, std::string* out,
                         std::string* err) {
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
    if (!file) {
        if (err != nullptr) {
            *err = "无法打开文件: " + path + " (" + Win32Error("open") + ")";
        }
        return false;
    }
    out->assign(std::istreambuf_iterator<char>(file),
                std::istreambuf_iterator<char>());
    if (!file.good() && !file.eof()) {
        if (err != nullptr) {
            *err = "读取文件失败: " + path;
        }
        return false;
    }
    return true;
}

/// 一条 PEM 块（类型 + DER 字节）。
struct PemBlock {
    std::string type;
    std::vector<std::uint8_t> der;
};

/// 解析 PEM：支持 CERTIFICATE / RSA PRIVATE KEY / PRIVATE KEY。
inline bool ParsePem(const std::string& text, std::vector<PemBlock>* blocks,
                     std::string* err) {
    std::size_t cursor = 0;
    while (true) {
        const std::size_t begin = text.find("-----BEGIN ", cursor);
        if (begin == std::string::npos) {
            break;
        }
        const std::size_t type_begin = begin + 11;
        const std::size_t type_end = text.find("-----", type_begin);
        if (type_end == std::string::npos) {
            break;
        }
        const std::string type = text.substr(type_begin, type_end - type_begin);
        const std::size_t body_begin = type_end + 5;
        const std::string end_marker = "-----END " + type + "-----";
        const std::size_t end = text.find(end_marker, body_begin);
        if (end == std::string::npos) {
            if (err != nullptr) {
                *err = "PEM 块缺少结束标记: " + type;
            }
            return false;
        }
        std::string base64 = text.substr(body_begin, end - body_begin);
        // CryptStringToBinaryA 会跳过空白；这里保留原样以减少一次拷贝。
        DWORD der_length = 0;
        if (!::CryptStringToBinaryA(base64.c_str(),
                                    static_cast<DWORD>(base64.size()),
                                    CRYPT_STRING_BASE64, nullptr, &der_length,
                                    nullptr, nullptr) ||
            der_length == 0) {
            if (err != nullptr) {
                *err = "PEM base64 解码失败: " + type;
            }
            return false;
        }
        PemBlock block;
        block.type = type;
        block.der.resize(der_length);
        if (!::CryptStringToBinaryA(base64.c_str(),
                                    static_cast<DWORD>(base64.size()),
                                    CRYPT_STRING_BASE64, block.der.data(),
                                    &der_length, nullptr, nullptr)) {
            if (err != nullptr) {
                *err = "PEM base64 解码失败: " + type;
            }
            return false;
        }
        block.der.resize(der_length);
        blocks->push_back(std::move(block));
        cursor = end + end_marker.size();
    }
    if (blocks->empty()) {
        if (err != nullptr) {
            *err = "文件中没有可用 PEM 块";
        }
        return false;
    }
    return true;
}

/// `CryptDecodeObjectEx` 的两段式封装（先取长度再解码）。
inline bool DecodeObject(DWORD encoding, LPCSTR structure,
                         const std::uint8_t* data, DWORD length,
                         std::vector<std::uint8_t>* out, std::string* err) {
    DWORD needed = 0;
    if (!::CryptDecodeObjectEx(encoding, structure, data, length, 0, nullptr,
                               nullptr, &needed)) {
        if (err != nullptr) {
            *err = Win32Error("CryptDecodeObjectEx");
        }
        return false;
    }
    out->resize(needed);
    if (!::CryptDecodeObjectEx(encoding, structure, data, length, 0, nullptr,
                               out->data(), &needed)) {
        if (err != nullptr) {
            *err = Win32Error("CryptDecodeObjectEx");
        }
        return false;
    }
    out->resize(needed);
    return true;
}

/// 从 PEM 文件加载证书链；失败返回 false，已创建的 context 全部释放。
inline bool LoadCertificateChain(const std::string& path,
                                 std::vector<PCCERT_CONTEXT>* certs,
                                 std::string* err) {
    std::string text;
    if (!ReadFileText(path, &text, err)) {
        return false;
    }
    std::vector<PemBlock> blocks;
    if (!ParsePem(text, &blocks, err)) {
        return false;
    }
    for (const PemBlock& block : blocks) {
        if (block.type != "CERTIFICATE") {
            continue;
        }
        PCCERT_CONTEXT cert = ::CertCreateCertificateContext(
            X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, block.der.data(),
            static_cast<DWORD>(block.der.size()));
        if (cert == nullptr) {
            if (err != nullptr) {
                *err = Win32Error("CertCreateCertificateContext");
            }
            for (PCCERT_CONTEXT existing : *certs) {
                ::CertFreeCertificateContext(existing);
            }
            certs->clear();
            return false;
        }
        certs->push_back(cert);
    }
    if (certs->empty()) {
        if (err != nullptr) {
            *err = "证书文件里没有 CERTIFICATE 块: " + path;
        }
        return false;
    }
    return true;
}

/// 把 PEM 私钥（PKCS#8 / PKCS#1 RSA）导入进程内 CAPI 密钥容器。
/// @note 容器名按 pid 固定：同一进程的多条连接复用同一容器。
///       Schannel 的 `SCHANNEL_CRED.paCred` 只接受 CAPI 私钥
///       （`CERT_KEY_PROV_INFO_PROP_ID`），CNG key 会被
///       `AcquireCredentialsHandle` 拒绝为 SEC_E_NO_CREDENTIALS。
inline bool ImportPrivateKey(const std::string& path, HCRYPTPROV* prov,
                             std::wstring* container, std::string* err) {
    std::string text;
    if (!ReadFileText(path, &text, err)) {
        return false;
    }
    std::vector<PemBlock> blocks;
    if (!ParsePem(text, &blocks, err)) {
        return false;
    }

    const PemBlock* key_block = nullptr;
    for (const PemBlock& block : blocks) {
        if (block.type == "RSA PRIVATE KEY" || block.type == "PRIVATE KEY") {
            key_block = &block;
            break;
        }
    }
    if (key_block == nullptr) {
        if (err != nullptr) {
            *err = "私钥文件里没有 RSA PRIVATE KEY / PRIVATE KEY 块: " + path;
        }
        return false;
    }

    std::vector<std::uint8_t> rsa_blob;
    if (key_block->type == "RSA PRIVATE KEY") {
        if (!DecodeObject(X509_ASN_ENCODING, PKCS_RSA_PRIVATE_KEY,
                          key_block->der.data(),
                          static_cast<DWORD>(key_block->der.size()), &rsa_blob,
                          err)) {
            return false;
        }
    } else {
        std::vector<std::uint8_t> info_buf;
        if (!DecodeObject(X509_ASN_ENCODING, PKCS_PRIVATE_KEY_INFO,
                          key_block->der.data(),
                          static_cast<DWORD>(key_block->der.size()), &info_buf,
                          err)) {
            return false;
        }
        const auto* info =
            reinterpret_cast<const CRYPT_PRIVATE_KEY_INFO*>(info_buf.data());
        if (info->Algorithm.pszObjId == nullptr ||
            std::strcmp(info->Algorithm.pszObjId, szOID_RSA_RSA) != 0) {
            if (err != nullptr) {
                *err = "仅支持 RSA 私钥（PKCS#8 algorithm=" +
                       std::string(info->Algorithm.pszObjId == nullptr
                                       ? "null"
                                       : info->Algorithm.pszObjId) +
                       "）";
            }
            return false;
        }
        if (!DecodeObject(X509_ASN_ENCODING, PKCS_RSA_PRIVATE_KEY,
                          info->PrivateKey.pbData, info->PrivateKey.cbData,
                          &rsa_blob, err)) {
            return false;
        }
    }

    wchar_t name[64] = {};
    std::swprintf(name, sizeof(name) / sizeof(name[0]),
                  L"go2cpp-tunnel-%lu",
                  static_cast<unsigned long>(::GetCurrentProcessId()));
    *container = name;

    HCRYPTPROV handle = 0;
    if (!::CryptAcquireContextW(&handle, container->c_str(),
                                MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES,
                                CRYPT_NEWKEYSET)) {
        const DWORD first_error = ::GetLastError();
        if (first_error != NTE_EXISTS ||
            !::CryptAcquireContextW(&handle, container->c_str(),
                                    MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, 0)) {
            if (err != nullptr) {
                *err = "CryptAcquireContextW(server key) failed: " +
                       std::to_string(first_error) + "/" +
                       std::to_string(::GetLastError());
            }
            return false;
        }
    }

    HCRYPTKEY key = 0;
    if (!::CryptImportKey(handle, rsa_blob.data(),
                          static_cast<DWORD>(rsa_blob.size()), 0, 0, &key)) {
        if (err != nullptr) {
            *err = Win32Error("CryptImportKey");
        }
        (void)::CryptReleaseContext(handle, 0);
        return false;
    }
    (void)::CryptDestroyKey(key);
    *prov = handle;
    return true;
}

/// 把私钥容器绑定到叶子证书；Schannel 在握手时按 CERT_KEY_PROV_INFO 取私钥。
inline bool BindPrivateKey(PCCERT_CONTEXT leaf, const std::wstring& container,
                           std::string* err) {
    CRYPT_KEY_PROV_INFO info{};
    info.pwszContainerName = const_cast<LPWSTR>(container.c_str());
    info.pwszProvName = const_cast<LPWSTR>(MS_ENH_RSA_AES_PROV_W);
    info.dwProvType = PROV_RSA_AES;
    info.dwFlags = 0;
    info.cProvParam = 0;
    info.rgProvParam = nullptr;
    info.dwKeySpec = AT_KEYEXCHANGE;
    if (!::CertSetCertificateContextProperty(leaf, CERT_KEY_PROV_INFO_PROP_ID, 0,
                                             &info)) {
        if (err != nullptr) {
            *err = Win32Error("CertSetCertificateContextProperty");
        }
        return false;
    }
    return true;
}

/// 自定义 CA：PEM → 内存 store（供 CertGetCertificateChain 的 hAdditionalStore）。
inline HCERTSTORE LoadCaStore(const std::string& path, std::string* err) {
    std::vector<PCCERT_CONTEXT> certs;
    if (!LoadCertificateChain(path, &certs, err)) {
        return nullptr;
    }
    HCERTSTORE store = ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0,
                                       CERT_STORE_CREATE_NEW_FLAG, nullptr);
    if (store == nullptr) {
        if (err != nullptr) {
            *err = Win32Error("CertOpenStore");
        }
        for (PCCERT_CONTEXT cert : certs) {
            ::CertFreeCertificateContext(cert);
        }
        return nullptr;
    }
    for (PCCERT_CONTEXT cert : certs) {
        if (!::CertAddCertificateContextToStore(store, cert,
                                                CERT_STORE_ADD_ALWAYS,
                                                nullptr)) {
            if (err != nullptr) {
                *err = Win32Error("CertAddCertificateContextToStore");
            }
            ::CertCloseStore(store, 0);
            for (PCCERT_CONTEXT item : certs) {
                ::CertFreeCertificateContext(item);
            }
            return nullptr;
        }
    }
    for (PCCERT_CONTEXT cert : certs) {
        ::CertFreeCertificateContext(cert);
    }
    return store;
}

/// 非阻塞 recv，读到一段就返回；超时/关闭/错误三态分开。
enum class IoStatus { kOk, kTimeout, kClosed, kError };

inline IoStatus RecvInto(SocketHandle fd, std::vector<std::uint8_t>* buffer,
                         const Deadline& deadline, std::string* err) {
    std::uint8_t chunk[16384];
    for (;;) {
        const int wait_ms = deadline.RemainingMs();
        if (wait_ms == 0) {
            return IoStatus::kTimeout;
        }
        const int poll_status = TcpConn::PollFd(fd, POLLIN, wait_ms);
        if (poll_status == ETIMEDOUT) {
            return IoStatus::kTimeout;
        }
        if (poll_status != 0) {
            if (err != nullptr) {
                *err = "TLS poll 失败: " + std::to_string(poll_status);
            }
            return IoStatus::kError;
        }
        const auto got = platform::Recv(fd, chunk, sizeof(chunk), 0);
        if (got > 0) {
            buffer->insert(buffer->end(), chunk,
                           chunk + static_cast<std::size_t>(got));
            return IoStatus::kOk;
        }
        if (got == 0) {
            return IoStatus::kClosed;
        }
        const int code = ::WSAGetLastError();
        if (code == WSAEWOULDBLOCK || code == WSAEINTR) {
            continue;
        }
        if (code == WSAECONNRESET || code == WSAECONNABORTED) {
            return IoStatus::kClosed;
        }
        if (err != nullptr) {
            *err = "TLS recv 失败: WSA " + std::to_string(code);
        }
        return IoStatus::kError;
    }
}

/// 整段发送（带总截止时间与 POLLOUT 等待）。
inline bool SendAll(SocketHandle fd, const void* data, std::size_t length,
                    const Deadline& deadline, std::string* err) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t offset = 0;
    while (offset < length) {
        const std::size_t chunk =
            std::min<std::size_t>(length - offset, static_cast<std::size_t>(INT_MAX));
        const std::ptrdiff_t sent =
            platform::Send(fd, bytes + offset, chunk, 0);
        if (sent > 0) {
            offset += static_cast<std::size_t>(sent);
            continue;
        }
        const int code = ::WSAGetLastError();
        if (code == WSAEWOULDBLOCK || code == WSAEINTR) {
            const int wait_ms = deadline.RemainingMs();
            if (wait_ms == 0) {
                if (err != nullptr) {
                    *err = "TLS 写超时";
                }
                return false;
            }
            const int poll_status = TcpConn::PollFd(fd, POLLOUT, wait_ms);
            if (poll_status == ETIMEDOUT) {
                if (err != nullptr) {
                    *err = "TLS 写超时";
                }
                return false;
            }
            if (poll_status != 0) {
                if (err != nullptr) {
                    *err = "TLS poll 失败: " + std::to_string(poll_status);
                }
                return false;
            }
            continue;
        }
        if (err != nullptr) {
            *err = "TLS send 失败: WSA " + std::to_string(code);
        }
        return false;
    }
    return true;
}

/// 把 Schannel 返回的 EXTRA（下一条记录/令牌）保留到缓冲区开头。
inline void ConsumeExtra(std::vector<std::uint8_t>* buffer,
                         const SecBuffer& extra) {
    if (extra.BufferType == SECBUFFER_EXTRA && extra.cbBuffer > 0 &&
        extra.pvBuffer != nullptr) {
        const auto* source = static_cast<const std::uint8_t*>(extra.pvBuffer);
        std::memmove(buffer->data(), source, extra.cbBuffer);
        buffer->resize(extra.cbBuffer);
    } else {
        buffer->clear();
    }
}

/// 释放 SSPI 上下文/凭据、证书、CA store、私钥容器。
inline void ResetSession(Session* session);

}  // namespace detail

/// 服务端 TLS 配置：PEM 证书链 + PEM 私钥。
struct ServerConfig {
    std::string cert_path;
    std::string key_path;
    int handshake_timeout_ms = 5000;
};

/// 客户端 TLS 配置：可选自定义 CA、SNI/校验名、insecure（仅测试）。
struct ClientConfig {
    std::string ca_path;
    std::string server_name;
    bool insecure = false;
    int handshake_timeout_ms = 5000;
};

/// 一条 Schannel 会话；与 POSIX 的 `TlsSession` 同职责。
class Session final {
public:
    Session() = default;
    ~Session() { detail::ResetSession(this); }

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    std::mutex io;                 ///< 串行化 SSPI 调用（读/写线程共享）
    std::atomic<bool> eof{false};  ///< 对端 close_notify 或连接已断
    std::atomic<bool> shutdown_sent{false};

    CredHandle cred{};
    bool cred_valid = false;
    CtxtHandle ctx{};
    bool ctx_valid = false;
    SecPkgContext_StreamSizes sizes{};
    bool sizes_valid = false;
    bool is_server = false;
    std::string server_name;  ///< 客户端 SNI/校验名；关闭时 ISC 需要
    SocketHandle fd = kInvalidSocket;  ///< 关闭时发 close_notify 用

    std::vector<std::uint8_t> recv_buf;  ///< 尚未被 Schannel 消费的密文
    std::vector<std::uint8_t> plain;     ///< 已解密、尚未交给调用方的明文
    std::size_t plain_offset = 0;

    HCERTSTORE ca_store = nullptr;      ///< 客户端自定义 CA（可选）
    std::shared_ptr<ServerTlsState> server_state;  ///< 服务端共享证书/credential
};

namespace detail {

inline void ResetSession(Session* session) {
    if (session == nullptr) {
        return;
    }
    if (session->ctx_valid) {
        (void)::DeleteSecurityContext(&session->ctx);
        session->ctx_valid = false;
    }
    if (session->cred_valid) {
        (void)::FreeCredentialsHandle(&session->cred);
        session->cred_valid = false;
    }
    if (session->ca_store != nullptr) {
        ::CertCloseStore(session->ca_store, 0);
        session->ca_store = nullptr;
    }
    session->server_state.reset();
}

/// 服务端：进程级加载 PEM 证书/私钥并创建 inbound credential（多连接共享）。
inline bool AcquireServerCredentials(Session* session,
                                     const ServerConfig& config,
                                     std::string* err) {
    static std::mutex mutex;
    static std::shared_ptr<ServerTlsState> state;
    static std::string failure;
    std::lock_guard<std::mutex> lock(mutex);

    if (state) {
        session->server_state = state;
        session->cred = state->cred;
        session->cred_valid = false;  // credential 由 ServerTlsState 释放
        session->is_server = true;
        return true;
    }
    if (!failure.empty()) {
        if (err != nullptr) {
            *err = failure;
        }
        return false;
    }

    auto created = std::make_shared<ServerTlsState>();
    std::string detail;
    if (!LoadCertificateChain(config.cert_path, &created->certs, &detail) ||
        !ImportPrivateKey(config.key_path, &created->prov,
                          &created->container, &detail) ||
        !BindPrivateKey(created->certs.front(), created->container, &detail)) {
        failure = "tunnel TLS 服务端配置错误: " + detail;
        if (err != nullptr) {
            *err = failure;
        }
        std::fprintf(stderr, "%s\n", failure.c_str());
        return false;
    }

    SCHANNEL_CRED credential{};
    credential.dwVersion = SCHANNEL_CRED_VERSION;
    credential.cCreds = static_cast<DWORD>(created->certs.size());
    credential.paCred = created->certs.data();
    credential.grbitEnabledProtocols = SP_PROT_TLS1_2;
    credential.dwFlags = 0;

    TimeStamp expiry{};
    const SECURITY_STATUS status = ::AcquireCredentialsHandleA(
        nullptr, const_cast<SEC_CHAR*>(UNISP_NAME_A), SECPKG_CRED_INBOUND,
        nullptr, &credential, nullptr, nullptr, &created->cred, &expiry);
    if (status != SEC_E_OK) {
        failure = SspiError("AcquireCredentialsHandleA(server)", status);
        if (err != nullptr) {
            *err = failure;
        }
        std::fprintf(stderr, "%s\n", failure.c_str());
        return false;
    }
    created->cred_valid = true;

    state = created;
    session->server_state = state;
    session->cred = state->cred;
    session->cred_valid = false;
    session->is_server = true;
    return true;
}

/// 客户端：可选 CA store + outbound credential（手工校验证书链）。
inline bool AcquireClientCredentials(Session* session,
                                     const ClientConfig& config,
                                     std::string* err) {
    if (!config.ca_path.empty()) {
        session->ca_store = LoadCaStore(config.ca_path, err);
        if (session->ca_store == nullptr) {
            return false;
        }
    }

    SCHANNEL_CRED credential{};
    credential.dwVersion = SCHANNEL_CRED_VERSION;
    credential.grbitEnabledProtocols = SP_PROT_TLS1_2;
    credential.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION;

    TimeStamp expiry{};
    const SECURITY_STATUS status = ::AcquireCredentialsHandleA(
        nullptr, const_cast<SEC_CHAR*>(UNISP_NAME_A), SECPKG_CRED_OUTBOUND,
        nullptr, &credential, nullptr, nullptr, &session->cred, &expiry);
    if (status != SEC_E_OK) {
        if (err != nullptr) {
            *err = SspiError("AcquireCredentialsHandleA(client)", status);
        }
        return false;
    }
    session->cred_valid = true;
    session->is_server = false;
    return true;
}

/// 发送握手输出令牌并释放 Schannel 分配的缓冲。
inline bool SendToken(SocketHandle fd, SecBuffer* token,
                      const Deadline& deadline, std::string* err) {
    if (token->pvBuffer == nullptr || token->cbBuffer == 0) {
        if (token->pvBuffer != nullptr) {
            (void)::FreeContextBuffer(token->pvBuffer);
            token->pvBuffer = nullptr;
        }
        return true;
    }
    const bool ok = SendAll(fd, token->pvBuffer, token->cbBuffer, deadline, err);
    (void)::FreeContextBuffer(token->pvBuffer);
    token->pvBuffer = nullptr;
    token->cbBuffer = 0;
    return ok;
}

/// 查询 STREAM_SIZES；没有它就无法做记录层加解密。
inline bool QueryStreamSizes(Session* session, std::string* err) {
    const SECURITY_STATUS status = ::QueryContextAttributesA(
        &session->ctx, SECPKG_ATTR_STREAM_SIZES, &session->sizes);
    if (status != SEC_E_OK) {
        if (err != nullptr) {
            *err = SspiError("QueryContextAttributes(STREAM_SIZES)", status);
        }
        return false;
    }
    if (session->sizes.cbHeader == 0 || session->sizes.cbMaximumMessage == 0) {
        if (err != nullptr) {
            *err = "Schannel 返回的 STREAM_SIZES 非法";
        }
        return false;
    }
    session->sizes_valid = true;
    return true;
}

/// 客户端证书校验：链（含自定义 CA）+ SSL policy（含主机名/EKU）。
inline bool VerifyServerCertificate(Session* session, const std::string& host,
                                    std::string* err) {
    PCCERT_CONTEXT remote = nullptr;
    SECURITY_STATUS status = ::QueryContextAttributesA(
        &session->ctx, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &remote);
    if (status != SEC_E_OK || remote == nullptr) {
        if (err != nullptr) {
            *err = SspiError("QueryContextAttributes(REMOTE_CERT_CONTEXT)",
                             status);
        }
        return false;
    }

    CERT_CHAIN_PARA chain_para{};
    chain_para.cbSize = sizeof(chain_para);

    // 自定义 CA：用 exclusive root 引擎，链只信任 `_CA` 里的根。
    // 不这么做的话，自签根在默认引擎里会得到 CERT_TRUST_IS_UNTRUSTED_ROOT。
    HCERTCHAINENGINE engine = nullptr;
    if (session->ca_store != nullptr) {
        CERT_CHAIN_ENGINE_CONFIG engine_config{};
        engine_config.cbSize = sizeof(engine_config);
        engine_config.hExclusiveRoot = session->ca_store;
        if (!::CertCreateCertificateChainEngine(&engine_config, &engine)) {
            engine = nullptr;  // 旧系统不支持 exclusive root：退回默认引擎
        }
    }

    PCCERT_CHAIN_CONTEXT chain = nullptr;
    const BOOL got_chain = ::CertGetCertificateChain(
        engine, remote, nullptr, session->ca_store, &chain_para, 0, nullptr,
        &chain);
    if (!got_chain || chain == nullptr) {
        if (err != nullptr) {
            *err = Win32Error("CertGetCertificateChain");
        }
        if (engine != nullptr) {
            ::CertFreeCertificateChainEngine(engine);
        }
        ::CertFreeCertificateContext(remote);
        return false;
    }

    const std::wstring wide_host = Utf8ToWide(host);
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA extra{};
    extra.cbSize = sizeof(extra);
    extra.dwAuthType = AUTHTYPE_SERVER;
    extra.fdwChecks = 0;
    extra.pwszServerName = const_cast<LPWSTR>(wide_host.c_str());

    CERT_CHAIN_POLICY_PARA policy{};
    policy.cbSize = sizeof(policy);
    // 自签/内网 CA 没有 CRL/OCSP：忽略「吊销状态未知」，链与主机名校验仍生效。
    policy.dwFlags = CERT_CHAIN_POLICY_IGNORE_ALL_REV_UNKNOWN_FLAGS;
    policy.pvExtraPolicyPara = &extra;

    CERT_CHAIN_POLICY_STATUS policy_status{};
    policy_status.cbSize = sizeof(policy_status);
    const BOOL verified = ::CertVerifyCertificateChainPolicy(
        CERT_CHAIN_POLICY_SSL, chain, &policy, &policy_status);

    bool ok = verified != FALSE && policy_status.dwError == 0;
    if (!ok && err != nullptr) {
        char buffer[160] = {};
        std::snprintf(buffer, sizeof(buffer),
                      "服务端证书校验失败: policy=0x%08lX win32=%lu",
                      static_cast<unsigned long>(policy_status.dwError),
                      static_cast<unsigned long>(::GetLastError()));
        *err = std::string(buffer) + "（host=" + host + "）";
    }

    ::CertFreeCertificateChain(chain);
    if (engine != nullptr) {
        ::CertFreeCertificateChainEngine(engine);
    }
    ::CertFreeCertificateContext(remote);
    return ok;
}

}  // namespace detail

/// 客户端握手；成功返回已登记前的会话（由 net.cpp 登记）。
inline std::shared_ptr<Session> ClientHandshake(SocketHandle fd,
                                                const std::string& host,
                                                const ClientConfig& config,
                                                std::string* err) {
    auto session = std::make_shared<Session>();
    if (!detail::AcquireClientCredentials(session.get(), config, err)) {
        return nullptr;
    }

    const std::string target =
        config.server_name.empty() ? host : config.server_name;
    session->server_name = target;

    const ULONG flags =
        ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
        ISC_REQ_CONFIDENTIALITY | ISC_REQ_EXTENDED_ERROR |
        ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM |
        ISC_REQ_MANUAL_CRED_VALIDATION;

    const detail::Deadline deadline =
        detail::Deadline::After(config.handshake_timeout_ms);
    bool first = true;
    bool needs_read = false;
    for (;;) {
        if (needs_read) {
            const detail::IoStatus io = detail::RecvInto(
                fd, &session->recv_buf, deadline, err);
            if (io == detail::IoStatus::kTimeout) {
                if (err != nullptr) {
                    *err = "TLS 客户端握手超时";
                }
                return nullptr;
            }
            if (io != detail::IoStatus::kOk) {
                if (err != nullptr && io == detail::IoStatus::kClosed) {
                    *err = "TLS 握手期间对端关闭连接";
                }
                return nullptr;
            }
            needs_read = false;
        }

        SecBuffer input_buffers[2] = {};
        input_buffers[0].BufferType = SECBUFFER_TOKEN;
        input_buffers[0].pvBuffer = session->recv_buf.empty()
                                        ? nullptr
                                        : session->recv_buf.data();
        input_buffers[0].cbBuffer =
            static_cast<unsigned long>(session->recv_buf.size());
        input_buffers[1].BufferType = SECBUFFER_EMPTY;
        SecBufferDesc input_desc = {SECBUFFER_VERSION, 2, input_buffers};

        SecBuffer output{0, SECBUFFER_TOKEN, nullptr};
        SecBufferDesc output_desc = {SECBUFFER_VERSION, 1, &output};
        ULONG attributes = 0;
        TimeStamp expiry{};

        const SECURITY_STATUS status = ::InitializeSecurityContextA(
            &session->cred, first ? nullptr : &session->ctx,
            const_cast<SEC_CHAR*>(target.c_str()), flags, 0, 0,
            first ? nullptr : &input_desc, 0, &session->ctx, &output_desc,
            &attributes, &expiry);
        first = false;

        const bool sent = detail::SendToken(fd, &output, deadline, err);
        if (!sent) {
            return nullptr;
        }

        if (status == SEC_E_INCOMPLETE_MESSAGE) {
            needs_read = true;
            continue;
        }
        if (status == SEC_I_CONTINUE_NEEDED) {
            detail::ConsumeExtra(&session->recv_buf, input_buffers[1]);
            // 若 EXTRA 里已经带了下一个令牌，直接继续，不额外 recv。
            needs_read = session->recv_buf.empty();
            continue;
        }
        if (status != SEC_E_OK) {
            if (err != nullptr) {
                *err = detail::SspiError("InitializeSecurityContextA", status);
            }
            return nullptr;
        }

        detail::ConsumeExtra(&session->recv_buf, input_buffers[1]);
        session->ctx_valid = true;
        session->fd = fd;
        break;
    }

    if (!config.insecure &&
        !detail::VerifyServerCertificate(session.get(), target, err)) {
        return nullptr;
    }
    if (!detail::QueryStreamSizes(session.get(), err)) {
        return nullptr;
    }
    return session;
}

/// 服务端握手；成功返回已登记前的会话（由 net.cpp 登记）。
inline std::shared_ptr<Session> ServerHandshake(SocketHandle fd,
                                                const ServerConfig& config,
                                                std::string* err) {
    auto session = std::make_shared<Session>();
    if (!detail::AcquireServerCredentials(session.get(), config, err)) {
        return nullptr;
    }

    const ULONG flags =
        ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT |
        ASC_REQ_CONFIDENTIALITY | ASC_REQ_EXTENDED_ERROR |
        ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM;

    const detail::Deadline deadline =
        detail::Deadline::After(config.handshake_timeout_ms);
    bool first = true;
    bool needs_read = true;
    for (;;) {
        if (needs_read) {
            const detail::IoStatus io = detail::RecvInto(
                fd, &session->recv_buf, deadline, err);
            if (io == detail::IoStatus::kTimeout) {
                if (err != nullptr) {
                    *err = "TLS 服务端握手超时";
                }
                return nullptr;
            }
            if (io != detail::IoStatus::kOk) {
                if (err != nullptr && io == detail::IoStatus::kClosed) {
                    *err = "TLS 握手期间对端关闭连接";
                }
                return nullptr;
            }
            needs_read = false;
        }

        SecBuffer input_buffers[2] = {};
        input_buffers[0].BufferType = SECBUFFER_TOKEN;
        input_buffers[0].pvBuffer = session->recv_buf.empty()
                                        ? nullptr
                                        : session->recv_buf.data();
        input_buffers[0].cbBuffer =
            static_cast<unsigned long>(session->recv_buf.size());
        input_buffers[1].BufferType = SECBUFFER_EMPTY;
        SecBufferDesc input_desc = {SECBUFFER_VERSION, 2, input_buffers};

        SecBuffer output{0, SECBUFFER_TOKEN, nullptr};
        SecBufferDesc output_desc = {SECBUFFER_VERSION, 1, &output};
        ULONG attributes = 0;
        TimeStamp expiry{};

        const SECURITY_STATUS status = ::AcceptSecurityContext(
            &session->cred, first ? nullptr : &session->ctx, &input_desc,
            flags, 0, &session->ctx, &output_desc, &attributes, &expiry);
        first = false;

        if (!detail::SendToken(fd, &output, deadline, err)) {
            return nullptr;
        }

        if (status == SEC_E_INCOMPLETE_MESSAGE) {
            needs_read = true;
            continue;
        }
        if (status == SEC_I_CONTINUE_NEEDED) {
            detail::ConsumeExtra(&session->recv_buf, input_buffers[1]);
            // 若 EXTRA 里已经带了下一个令牌，直接继续，不额外 recv。
            needs_read = session->recv_buf.empty();
            continue;
        }
        if (status != SEC_E_OK) {
            if (err != nullptr) {
                *err = detail::SspiError("AcceptSecurityContext", status);
            }
            return nullptr;
        }

        detail::ConsumeExtra(&session->recv_buf, input_buffers[1]);
        session->ctx_valid = true;
        session->fd = fd;
        break;
    }

    if (!detail::QueryStreamSizes(session.get(), err)) {
        return nullptr;
    }
    return session;
}

/// 读：解密记录层并返回明文；错误分类与 POSIX 的 `TlsReadImpl` 对齐。
inline IoResult Read(Session& session, const std::atomic<bool>& closed,
                     SocketHandle fd, void* data, std::size_t length,
                     int timeout_ms) {
    IoResult result;
    auto* bytes = static_cast<std::uint8_t*>(data);
    const detail::Deadline deadline = detail::Deadline::After(timeout_ms);
    std::string error;

    for (;;) {
        if (closed.load(std::memory_order_acquire)) {
            result.error = ECANCELED;
            return result;
        }
        {
            std::lock_guard<std::mutex> lock(session.io);
            if (session.plain_offset < session.plain.size()) {
                const std::size_t available =
                    session.plain.size() - session.plain_offset;
                const std::size_t copied = std::min(available, length);
                std::memcpy(bytes, session.plain.data() + session.plain_offset,
                            copied);
                session.plain_offset += copied;
                if (session.plain_offset == session.plain.size()) {
                    session.plain.clear();
                    session.plain_offset = 0;
                }
                result.count = copied;
                return result;
            }
            if (session.eof.load(std::memory_order_acquire)) {
                result.eof = true;
                return result;
            }
            if (!session.recv_buf.empty()) {
                SecBuffer buffers[2] = {};
                buffers[0].BufferType = SECBUFFER_DATA;
                buffers[0].pvBuffer = session.recv_buf.data();
                buffers[0].cbBuffer =
                    static_cast<unsigned long>(session.recv_buf.size());
                buffers[1].BufferType = SECBUFFER_EMPTY;
                SecBufferDesc desc = {SECBUFFER_VERSION, 2, buffers};

                const SECURITY_STATUS status =
                    ::DecryptMessage(&session.ctx, &desc, 0, nullptr);
                if (status == SEC_E_OK || status == SEC_I_CONTEXT_EXPIRED) {
                    if (buffers[0].BufferType == SECBUFFER_DATA &&
                        buffers[0].cbBuffer > 0) {
                        const auto* plain =
                            static_cast<const std::uint8_t*>(buffers[0].pvBuffer);
                        session.plain.assign(plain,
                                             plain + buffers[0].cbBuffer);
                        session.plain_offset = 0;
                    }
                    detail::ConsumeExtra(&session.recv_buf, buffers[1]);
                    if (status == SEC_I_CONTEXT_EXPIRED) {
                        session.eof.store(true, std::memory_order_release);
                    }
                    if (session.plain_offset < session.plain.size()) {
                        continue;  // 回到循环顶部拷贝明文
                    }
                    if (session.eof.load(std::memory_order_acquire)) {
                        result.eof = true;
                        return result;
                    }
                    continue;  // 解出空记录，继续解下一条
                }
                if (status != SEC_E_INCOMPLETE_MESSAGE) {
                    session.eof.store(true, std::memory_order_release);
                    result.error = EPIPE;
                    return result;
                }
                // 记录不完整：保留 recv_buf，继续读 socket。
                if (session.recv_buf.size() > 1024 * 1024) {
                    session.eof.store(true, std::memory_order_release);
                    result.error = EPIPE;
                    return result;
                }
            }
        }

        const detail::IoStatus io =
            detail::RecvInto(fd, &session.recv_buf, deadline, &error);
        if (io == detail::IoStatus::kTimeout) {
            result.error = ETIMEDOUT;
            return result;
        }
        if (io == detail::IoStatus::kClosed) {
            session.eof.store(true, std::memory_order_release);
            result.eof = true;
            return result;
        }
        if (io == detail::IoStatus::kError) {
            session.eof.store(true, std::memory_order_release);
            result.error = EPIPE;
            return result;
        }
    }
}

/// 写：把输入切成 STREAM_SIZES 允许的块，逐块 EncryptMessage 后发送。
inline bool Write(Session& session, const std::atomic<bool>& closed,
                  const std::atomic<bool>& write_closed, SocketHandle fd,
                  const void* data, std::size_t length, int timeout_ms,
                  std::string* err) {
    if (!session.sizes_valid) {
        if (err != nullptr) {
            *err = "write: Schannel 尚未完成握手";
        }
        return false;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    const detail::Deadline deadline = detail::Deadline::After(timeout_ms);
    std::size_t offset = 0;
    while (offset < length) {
        if (closed.load(std::memory_order_acquire) ||
            write_closed.load(std::memory_order_acquire)) {
            if (err != nullptr) {
                *err = "write: connection closed";
            }
            return false;
        }

        const std::size_t chunk = std::min<std::size_t>(
            length - offset,
            static_cast<std::size_t>(session.sizes.cbMaximumMessage));
        const std::size_t total = session.sizes.cbHeader + chunk +
                                  session.sizes.cbTrailer;
        std::vector<std::uint8_t> record(total);

        SecBuffer buffers[3] = {};
        buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
        buffers[0].pvBuffer = record.data();
        buffers[0].cbBuffer = session.sizes.cbHeader;
        buffers[1].BufferType = SECBUFFER_DATA;
        buffers[1].pvBuffer = record.data() + session.sizes.cbHeader;
        buffers[1].cbBuffer = static_cast<unsigned long>(chunk);
        buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
        buffers[2].pvBuffer =
            record.data() + session.sizes.cbHeader + chunk;
        buffers[2].cbBuffer = session.sizes.cbTrailer;
        SecBufferDesc desc = {SECBUFFER_VERSION, 3, buffers};

        std::memcpy(buffers[1].pvBuffer, bytes + offset, chunk);

        SECURITY_STATUS status = SEC_E_OK;
        {
            std::lock_guard<std::mutex> lock(session.io);
            if (session.eof.load(std::memory_order_acquire)) {
                if (err != nullptr) {
                    *err = "write: TLS connection closed";
                }
                return false;
            }
            status = ::EncryptMessage(&session.ctx, 0, &desc, 0);
        }
        if (status != SEC_E_OK) {
            if (err != nullptr) {
                *err = detail::SspiError("EncryptMessage", status);
            }
            session.eof.store(true, std::memory_order_release);
            return false;
        }

        if (!detail::SendAll(fd, record.data(), record.size(), deadline, err)) {
            session.eof.store(true, std::memory_order_release);
            return false;
        }
        offset += chunk;
    }
    return true;
}

/// 发 close_notify（尽力而为）：ApplyControlToken(SCHANNEL_SHUTDOWN) + 一次 ISC/ASC。
inline void Shutdown(Session& session) {
    if (session.shutdown_sent.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (!session.ctx_valid) {
        return;
    }
    ULONG shutdown_type = SCHANNEL_SHUTDOWN;
    SecBuffer input_buffer{sizeof(shutdown_type), SECBUFFER_TOKEN,
                           &shutdown_type};
    SecBufferDesc input_desc = {SECBUFFER_VERSION, 1, &input_buffer};
    SecBuffer output{0, SECBUFFER_TOKEN, nullptr};
    SecBufferDesc output_desc = {SECBUFFER_VERSION, 1, &output};
    ULONG attributes = 0;
    TimeStamp expiry{};

    std::vector<std::uint8_t> token;
    {
        std::lock_guard<std::mutex> lock(session.io);
        if (::ApplyControlToken(&session.ctx, &input_desc) != SEC_E_OK) {
            return;
        }
        const SECURITY_STATUS status =
            session.is_server
                ? ::AcceptSecurityContext(
                      &session.cred, &session.ctx, nullptr,
                      ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT |
                          ASC_REQ_CONFIDENTIALITY | ASC_REQ_STREAM |
                          ASC_REQ_ALLOCATE_MEMORY,
                      0, &session.ctx, &output_desc, &attributes, &expiry)
                : ::InitializeSecurityContextA(
                      &session.cred, &session.ctx,
                      const_cast<SEC_CHAR*>(session.server_name.c_str()),
                      ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                          ISC_REQ_CONFIDENTIALITY | ISC_REQ_STREAM |
                          ISC_REQ_ALLOCATE_MEMORY,
                      0, 0, nullptr, 0, &session.ctx, &output_desc, &attributes,
                      &expiry);
        if (output.pvBuffer != nullptr && output.cbBuffer > 0 &&
            (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED)) {
            const auto* source = static_cast<const std::uint8_t*>(output.pvBuffer);
            token.assign(source, source + output.cbBuffer);
        }
        if (output.pvBuffer != nullptr) {
            (void)::FreeContextBuffer(output.pvBuffer);
            output.pvBuffer = nullptr;
        }
    }
    if (!token.empty() && session.fd != kInvalidSocket) {
        // close_notify 是尽力而为：短超时、失败也不影响关闭流程。
        (void)detail::SendAll(session.fd, token.data(), token.size(),
                              detail::Deadline::After(1000), nullptr);
    }
}

}  // namespace schannel
}  // namespace tunnel
}  // namespace go2cpp
