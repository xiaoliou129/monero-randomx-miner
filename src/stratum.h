#pragma once

#include <cstdint>
#include <string>

namespace wk {

// Minimal line-oriented TCP/TLS client for the Monero stratum protocol.
class StratumClient {
public:
    StratumClient();
    ~StratumClient();

    StratumClient(const StratumClient&) = delete;
    StratumClient& operator=(const StratumClient&) = delete;

    bool connect(const std::string& host, uint16_t port, bool useTls, std::string& error);
    void close();
    bool isOpen() const;
    bool tlsActive() const;

    bool sendLine(const std::string& line, std::string& error);

    // Returns 1 when a line was read, 0 on timeout, -1 on error/closed.
    int readLine(std::string& line, int timeoutMs, std::string& error);

private:
    bool startTls(const std::string& host, std::string& error);
    int rawRead(char* buffer, int length, std::string& error);
    bool rawWrite(const char* data, int length, std::string& error);

    uintptr_t socket_;
    void* ssl_;
    void* sslCtx_;
    std::string buffer_;
};

} // namespace wk
