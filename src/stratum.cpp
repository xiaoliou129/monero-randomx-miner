#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "stratum.h"

#include <cstring>

#ifdef WAKUANG_TLS
#include <openssl/err.h>
#include <openssl/ssl.h>
#endif

namespace wk {

namespace {

constexpr uintptr_t kInvalidSocket = static_cast<uintptr_t>(~static_cast<uintptr_t>(0));
bool g_winsockReady = false;

bool ensureWinsock(std::string& error) {
    if (g_winsockReady) return true;
    WSADATA data;
    int rc = WSAStartup(MAKEWORD(2, 2), &data);
    if (rc != 0) {
        error = "WSAStartup failed with code " + std::to_string(rc);
        return false;
    }
    g_winsockReady = true;
    return true;
}

std::string socketError(const std::string& what) {
    return what + " failed (WSA error " + std::to_string(WSAGetLastError()) + ")";
}

} // namespace

StratumClient::StratumClient() : socket_(kInvalidSocket), ssl_(nullptr), sslCtx_(nullptr) {}

StratumClient::~StratumClient() {
    close();
}

bool StratumClient::isOpen() const {
    return socket_ != kInvalidSocket;
}

bool StratumClient::tlsActive() const {
    return ssl_ != nullptr;
}

bool StratumClient::connect(const std::string& host, uint16_t port, bool useTls,
                            std::string& error) {
    close();
    if (!ensureWinsock(error)) return false;

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* results = nullptr;
    std::string portText = std::to_string(port);
    int rc = getaddrinfo(host.c_str(), portText.c_str(), &hints, &results);
    if (rc != 0) {
        error = "DNS lookup failed for " + host + ": " + gai_strerrorA(rc);
        return false;
    }

    SOCKET sock = INVALID_SOCKET;
    for (addrinfo* ai = results; ai != nullptr; ai = ai->ai_next) {
        sock = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == INVALID_SOCKET) continue;

        u_long nonBlocking = 1;
        ioctlsocket(sock, FIONBIO, &nonBlocking);

        int connectResult = ::connect(sock, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
        if (connectResult == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS) {
                fd_set writeSet;
                FD_ZERO(&writeSet);
                FD_SET(sock, &writeSet);
                timeval timeout{15, 0};
                int selected = ::select(0, nullptr, &writeSet, nullptr, &timeout);
                if (selected > 0) {
                    int soError = 0;
                    int len = sizeof(soError);
                    getsockopt(sock, SOL_SOCKET, SO_ERROR,
                               reinterpret_cast<char*>(&soError), &len);
                    if (soError == 0) {
                        connectResult = 0;
                    } else {
                        WSASetLastError(soError);
                        connectResult = SOCKET_ERROR;
                    }
                } else {
                    WSASetLastError(selected == 0 ? WSAETIMEDOUT : WSAGetLastError());
                    connectResult = SOCKET_ERROR;
                }
            }
        }

        if (connectResult == 0) {
            nonBlocking = 0;
            ioctlsocket(sock, FIONBIO, &nonBlocking);
            break;
        }

        closesocket(sock);
        sock = INVALID_SOCKET;
    }

    freeaddrinfo(results);

    if (sock == INVALID_SOCKET) {
        error = "could not connect to " + host + ":" + portText + " (" +
                socketError("connect") + ")";
        return false;
    }

    int one = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one),
               sizeof(one));
    DWORD timeout = 30000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout),
               sizeof(timeout));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout),
               sizeof(timeout));

    socket_ = static_cast<uintptr_t>(sock);

    if (useTls && !startTls(host, error)) {
        close();
        return false;
    }
    return true;
}

bool StratumClient::startTls(const std::string& host, std::string& error) {
#ifdef WAKUANG_TLS
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (ctx == nullptr) {
        error = "SSL_CTX_new failed";
        return false;
    }
    // Mining pools occasionally use self-signed certificates; integrity of the
    // share data is not security-critical here.
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
    SSL_CTX_set_mode(ctx, SSL_MODE_AUTO_RETRY);

    SSL* ssl = SSL_new(ctx);
    if (ssl == nullptr) {
        SSL_CTX_free(ctx);
        error = "SSL_new failed";
        return false;
    }

    SSL_set_fd(ssl, static_cast<int>(socket_));
    SSL_set_tlsext_host_name(ssl, host.c_str());

    if (SSL_connect(ssl) != 1) {
        unsigned long code = ERR_get_error();
        char text[256] = {0};
        if (code != 0) {
            ERR_error_string_n(code, text, sizeof(text));
        }
        error = std::string("TLS handshake failed: ") + (text[0] ? text : "unknown error");
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        return false;
    }

    ssl_ = ssl;
    sslCtx_ = ctx;
    return true;
#else
    (void)host;
    error = "TLS support was not compiled in";
    return false;
#endif
}

void StratumClient::close() {
    if (ssl_ != nullptr) {
        SSL_free(static_cast<SSL*>(ssl_));
        ssl_ = nullptr;
    }
    if (sslCtx_ != nullptr) {
        SSL_CTX_free(static_cast<SSL_CTX*>(sslCtx_));
        sslCtx_ = nullptr;
    }
    if (socket_ != kInvalidSocket) {
        closesocket(static_cast<SOCKET>(socket_));
        socket_ = kInvalidSocket;
    }
    buffer_.clear();
}

int StratumClient::rawRead(char* buffer, int length, std::string& error) {
    if (ssl_ != nullptr) {
        int n = SSL_read(static_cast<SSL*>(ssl_), buffer, length);
        if (n <= 0) {
            int err = SSL_get_error(static_cast<SSL*>(ssl_), n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                return 0;
            }
            error = "TLS read failed (SSL error " + std::to_string(err) + ")";
            return -1;
        }
        return n;
    }

    int n = ::recv(static_cast<SOCKET>(socket_), buffer, length, 0);
    if (n == SOCKET_ERROR) {
        error = socketError("recv");
        return -1;
    }
    if (n == 0) {
        error = "connection closed by peer";
        return -1;
    }
    return n;
}

bool StratumClient::rawWrite(const char* data, int length, std::string& error) {
    int offset = 0;
    while (offset < length) {
        int n;
        if (ssl_ != nullptr) {
            n = SSL_write(static_cast<SSL*>(ssl_), data + offset, length - offset);
            if (n <= 0) {
                int err = SSL_get_error(static_cast<SSL*>(ssl_), n);
                error = "TLS write failed (SSL error " + std::to_string(err) + ")";
                return false;
            }
        } else {
            n = ::send(static_cast<SOCKET>(socket_), data + offset, length - offset, 0);
            if (n == SOCKET_ERROR) {
                error = socketError("send");
                return false;
            }
        }
        offset += n;
    }
    return true;
}

bool StratumClient::sendLine(const std::string& line, std::string& error) {
    if (socket_ == kInvalidSocket) {
        error = "not connected";
        return false;
    }
    std::string payload = line;
    payload.push_back('\n');
    return rawWrite(payload.data(), static_cast<int>(payload.size()), error);
}

int StratumClient::readLine(std::string& line, int timeoutMs, std::string& error) {
    for (;;) {
        size_t newline = buffer_.find('\n');
        if (newline != std::string::npos) {
            line = buffer_.substr(0, newline);
            buffer_.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) continue;
            return 1;
        }

        if (socket_ == kInvalidSocket) {
            error = "not connected";
            return -1;
        }

        bool pending = false;
#ifdef WAKUANG_TLS
        if (ssl_ != nullptr && SSL_pending(static_cast<SSL*>(ssl_)) > 0) {
            pending = true;
        }
#endif

        if (!pending) {
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(static_cast<SOCKET>(socket_), &readSet);
            timeval timeout;
            timeout.tv_sec = timeoutMs / 1000;
            timeout.tv_usec = (timeoutMs % 1000) * 1000;
            int selected = ::select(0, &readSet, nullptr, nullptr, &timeout);
            if (selected == 0) return 0;
            if (selected == SOCKET_ERROR) {
                error = socketError("select");
                return -1;
            }
        }

        char chunk[4096];
        int n = rawRead(chunk, static_cast<int>(sizeof(chunk)), error);
        if (n < 0) return -1;
        if (n == 0) continue;
        buffer_.append(chunk, static_cast<size_t>(n));
        if (buffer_.size() > (1u << 20)) {
            error = "stratum line exceeded 1 MiB";
            return -1;
        }
    }
}

} // namespace wk
