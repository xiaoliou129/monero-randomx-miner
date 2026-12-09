#pragma once

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <nlohmann/json.hpp>

#include "config.h"
#include "cpulimit.h"
#include "miner.h"
#include "stratum.h"

namespace wk {

class App {
public:
    explicit App(const Config& cfg);
    ~App();

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    int run();

private:
    void handleLine(const std::string& line);
    void handleResponse(const nlohmann::json& message);
    void handleLoginResponse(const nlohmann::json& message);
    void handleNotify(const nlohmann::json& params, bool poolTargetLittleEndian);
    void handleSetDifficulty(const nlohmann::json& params);
    void handleSetTarget(const nlohmann::json& params);
    void applyTarget(uint64_t target, const char* source);

    void drainShares();
    void printStats();
    void sendJson(const nlohmann::json& message);
    bool sleepInterruptible(int seconds);

    Config cfg_;
    std::string login_;
    Miner miner_;
    StratumClient client_;
    CpuLimiter cpuLimiter_;
    uint64_t lastCpuUpdateMs_ = 0;
    bool cpuLimitAnnounced_ = false;
    bool cpuPaused_ = false;

    uint64_t nextId_ = 1;
    uint64_t loginId_ = 0;
    uint64_t subscribeId_ = 0;
    uint64_t authorizeId_ = 0;
    uint64_t lastTarget32_ = 0; // 0 表示尚未收到有效 target/难度
    std::string sessionId_;
    bool authorized_ = false;
    bool loginDialect_ = false;
    bool useSubscribe_ = false;
    bool difficultyKnown_ = false;

    // 收到但没有 target 的任务，等 mining.set_difficulty 后再交给矿机。
    std::shared_ptr<Job> pendingJob_;

    struct PendingShare {
        std::string jobId;
        uint32_t nonce = 0;
        uint64_t difficulty = 0;
    };
    std::map<uint64_t, PendingShare> pending_;

    std::mutex shareMutex_;
    std::deque<Share> shareQueue_;

    std::atomic<uint64_t> submitted_{0};
    std::atomic<uint64_t> accepted_{0};
    std::atomic<uint64_t> rejected_{0};
    std::atomic<uint64_t> dropped_{0};

    // 防刷：最近 1 秒的提交时间戳，超过 5 个即进入冷却。
    std::deque<uint64_t> submitStamps_;
    uint64_t floodUntilMs_ = 0;
    uint64_t lastFloodWarnMs_ = 0;

    uint64_t startMs_ = 0;
};

} // namespace wk
