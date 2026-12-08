#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "selftest.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "app.h"
#include "util.h"

namespace wk {

namespace {

using json = nlohmann::json;

bool sendJson(SOCKET socket, const json& message) {
    std::string payload = message.dump();
    payload.push_back('\n');
    int offset = 0;
    int length = static_cast<int>(payload.size());
    while (offset < length) {
        int sent = ::send(socket, payload.data() + offset, length - offset, 0);
        if (sent <= 0) return false;
        offset += sent;
    }
    return true;
}

class MockPool {
public:
    ~MockPool() { stop(); }

    bool start(std::string& error) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            error = "WSAStartup failed";
            return false;
        }

        listenSocket_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listenSocket_ == INVALID_SOCKET) {
            error = "socket() failed";
            return false;
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;

        if (bind(listenSocket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
            error = "bind() failed";
            return false;
        }

        int length = sizeof(address);
        if (getsockname(listenSocket_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            error = "getsockname() failed";
            return false;
        }
        port_ = ntohs(address.sin_port);

        if (listen(listenSocket_, 1) != 0) {
            error = "listen() failed";
            return false;
        }

        thread_ = std::thread([this] { serve(); });
        return true;
    }

    void stop() {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
        if (listenSocket_ != INVALID_SOCKET) {
            closesocket(listenSocket_);
            listenSocket_ = INVALID_SOCKET;
        }
    }

    uint16_t port() const { return port_; }
    bool gotShare() const { return gotShare_.load(); }
    std::string lastError() const { return error_; }

private:
    void serve() {
        SOCKET client = INVALID_SOCKET;
        while (!stop_.load()) {
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(listenSocket_, &readSet);
            timeval timeout{0, 200000};
            int selected = ::select(0, &readSet, nullptr, nullptr, &timeout);
            if (selected > 0) {
                client = ::accept(listenSocket_, nullptr, nullptr);
                break;
            }
        }
        if (client == INVALID_SOCKET) return;

        Bytes blob = makeTestBlob(0x6A000000ull);
        std::string blobHex = toHex(blob);
        std::string jobId = "self-test-job";
        std::string buffer;

        while (!stop_.load()) {
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(client, &readSet);
            timeval timeout{0, 200000};
            int selected = ::select(0, &readSet, nullptr, nullptr, &timeout);
            if (selected <= 0) continue;

            char chunk[4096];
            int received = ::recv(client, chunk, sizeof(chunk), 0);
            if (received <= 0) break;
            buffer.append(chunk, static_cast<size_t>(received));

            size_t newline;
            while ((newline = buffer.find('\n')) != std::string::npos) {
                std::string line = buffer.substr(0, newline);
                buffer.erase(0, newline + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty()) handleLine(client, line, blobHex, jobId);
            }
        }

        closesocket(client);
    }

    void handleLine(SOCKET client, const std::string& line, const std::string& blobHex,
                    const std::string& jobId) {
        json message;
        try {
            message = json::parse(line);
        } catch (const std::exception&) {
            return;
        }

        std::string method = message.value("method", std::string());
        json id = message.contains("id") ? message["id"] : json();

        if (method == "login") {
            const auto& params = message.contains("params") ? message["params"]
                                                            : json::object();
            if (!params.is_object() || params.value("login", std::string()).empty()) {
                error_ = "malformed login: " + line;
                sendJson(client, {{"id", id},
                                  {"jsonrpc", "2.0"},
                                  {"result", nullptr},
                                  {"error", {{"code", -1}, {"message", "Invalid login"}}}});
                return;
            }

            // 首个 job 故意不带 target，验证“等难度包再开始计算”的路径。
            json job = {{"job_id", jobId},
                        {"blob", blobHex},
                        {"height", 3000000},
                        {"seed_hash",
                         "0000000000000000000000000000000000000000000000000000000000000000"}};
            sendJson(client, {{"id", id},
                              {"jsonrpc", "2.0"},
                              {"result", {{"id", "self-test-session"},
                                          {"job", job},
                                          {"status", "OK"}}},
                              {"error", nullptr}});

            // 单独下发难度包；App 应把它应用到刚才没有 target 的任务。
            sendJson(client, {{"jsonrpc", "2.0"},
                              {"method", "mining.set_difficulty"},
                              {"params", json::array({256})}});

            // 再推送一条带 target 的 job 通知，覆盖 CryptoNote 的 method="job" 路径。
            json nextJob = job;
            nextJob["job_id"] = "self-test-job-2";
            nextJob["target"] = poolHexFromTarget(0x00FFFFFFull); // "ffffff00"
            sendJson(client, {{"jsonrpc", "2.0"},
                              {"method", "job"},
                              {"params", nextJob}});
        } else if (method == "submit") {
            bool valid = false;
            if (message.contains("params") && message["params"].is_object()) {
                const auto& params = message["params"];
                valid = params.value("id", std::string()) == "self-test-session" &&
                        params.contains("job_id") && params["job_id"].is_string() &&
                        params.contains("nonce") && params["nonce"].is_string() &&
                        params["nonce"].get<std::string>().size() == 8 &&
                        params.contains("result") && params["result"].is_string() &&
                        params["result"].get<std::string>().size() == 64;
            }
            if (!valid) {
                error_ = "malformed submit: " + line;
            } else {
                gotShare_.store(true);
            }
            sendJson(client, {{"id", id},
                              {"jsonrpc", "2.0"},
                              {"result", {{"status", valid ? "OK" : "ERROR"}}},
                              {"error", nullptr}});
        } else if (method == "keepalive" || method == "mining.keepalived") {
            // ignore
        }
    }

    SOCKET listenSocket_ = INVALID_SOCKET;
    uint16_t port_ = 0;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> gotShare_{false};
    std::string error_;
};

} // namespace

int runSelfTest(const Config& base) {
    g_stop.store(false);

    // 目标/难度换算、nonce 偏移的快速断言，防止回归。
    {
        bool ok = targetFromDifficulty(256) == 0x00FFFFFFull &&
                  difficultyFromTarget(0x00FFFFFFull) == 256;

        // 矿池 target 是小端十六进制，必须正确还原，否则难度会算成 1。
        ok = ok && targetFromPoolHex("b2df0000") == 0x0000DFB2ull;
        ok = ok && difficultyFromTarget(0x0000DFB2ull) == 75000;
        ok = ok && targetFromPoolHex("ffffff00") == 0x00FFFFFFull;
        ok = ok && poolHexFromTarget(0x00FFFFFFull) == "ffffff00";
        ok = ok && targetFromPoolHex("00ffffff", false) == 0x00FFFFFFull;

        Bytes blob = makeTestBlob(0x6A000000ull);
        ok = ok && nonceOffset(blob) == 39;

        // nonce 必须按 blob 中的实际内存字节序（小端）编码：
        // 0x12345678 在 blob 中是 78 56 34 12，提交时也必须发 "78563412"。
        ok = ok && nonceToHex(0x12345678u) == "78563412";

        // RandomX 输出的 32 字节哈希直接按内存顺序转 hex，不做任何翻转。
        const uint8_t hashBytes[4] = {0xde, 0xad, 0xbe, 0xef};
        ok = ok && toHex(hashBytes, sizeof(hashBytes)) == "deadbeef";

        uint8_t zero[32] = {};
        uint8_t ones[32];
        std::memset(ones, 0xFF, sizeof(ones));
        ok = ok && meetsTarget(zero, 0x00FFFFFFull);
        ok = ok && !meetsTarget(ones, 0x00FFFFFFull);

        if (!ok) {
            logf(LogLevel::Error, "自检失败: 目标/难度换算、nonce 偏移或 nonce/哈希转码错误");
            return 2;
        }
    }

    MockPool pool;
    std::string error;
    if (!pool.start(error)) {
        logf(LogLevel::Error, "自检启动失败: ", error);
        return 1;
    }
    logf(LogLevel::Info, "自检: 本地模拟矿池监听 127.0.0.1:", pool.port());

    Config cfg = base;
    cfg.host = "127.0.0.1";
    cfg.port = pool.port();
    cfg.tls = false;
    cfg.tlsForced = true;
    cfg.user = "self-test";
    cfg.pass = "x";
    cfg.rig.clear();
    cfg.keepaliveSeconds = 0;
    if (cfg.threads <= 0) cfg.threads = 1;
    if (cfg.threads > 2) cfg.threads = 2;

    App app(cfg);

    std::thread watchdog([&pool] {
        for (int i = 0; i < 1200 && !g_stop.load(); ++i) {
            if (pool.gotShare()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                g_stop.store(true);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        g_stop.store(true);
    });

    int rc = app.run();
    watchdog.join();
    pool.stop();

    if (pool.gotShare()) {
        logf(LogLevel::Info, "自检通过: 份额已找到、提交并被模拟矿池接受");
        return 0;
    }

    logf(LogLevel::Error, "自检失败: 未能在限定时间内提交份额",
         pool.lastError().empty() ? std::string() : (" (" + pool.lastError() + ")"));
    return rc == 0 ? 2 : rc;
}

} // namespace wk
