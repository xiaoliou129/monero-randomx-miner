#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <randomx.h>

#include "config.h"
#include "util.h"

namespace wk {

struct Job {
    std::string id;
    Bytes blob;
    size_t nonceOffset = 39;
    uint64_t target32 = 1;
    uint64_t height = 0;
    std::string seedHash;

    uint64_t difficulty() const { return difficultyFromTarget(target32); }
};

struct Share {
    std::string jobId;
    uint32_t nonce = 0;
    std::string hashHex;
    uint64_t difficulty = 0;
};

// Owns the RandomX cache/dataset and the mining threads.
class Miner {
public:
    explicit Miner(const Config& cfg);
    ~Miner();

    Miner(const Miner&) = delete;
    Miner& operator=(const Miner&) = delete;

    bool init(std::string& error);
    void start();
    void stop();
    // Call while stopped. Recreates per-thread hash counters and restarts sampling.
    void setThreads(int count);

    void setJob(std::shared_ptr<const Job> job);
    void clearJob();
    std::shared_ptr<const Job> currentJob() const;

    // 0 = 暂停挖矿，1000 = 全速，其余按占空比降速。
    void setThrottlePermille(int permille);

    uint64_t totalHashes() const;
    void sample();
    double hashrate() const { return hashrate_; }

    int threadCount() const { return threads_; }
    bool fullMemory() const { return dataset_ != nullptr; }
    bool hugePages() const { return hugePages_; }
    bool jit() const { return (flags_ & RANDOMX_FLAG_JIT) != 0; }
    bool hardwareAes() const { return (flags_ & RANDOMX_FLAG_HARD_AES) != 0; }

    std::function<void(const Share&)> onShare;

private:
    void worker(int index);
    void initDataset(int threadCount);
    void applyAffinity(int index);
    void resetCounters();

    const Config& cfg_;
    randomx_cache* cache_ = nullptr;
    randomx_dataset* dataset_ = nullptr;
    randomx_flags flags_ = RANDOMX_FLAG_DEFAULT;
    randomx_flags vmFlags_ = RANDOMX_FLAG_DEFAULT;
    randomx_flags vmFlagsNoHuge_ = RANDOMX_FLAG_DEFAULT;
    bool hugePages_ = false;
    bool initialized_ = false;

    int threads_ = 1;
    std::atomic<bool> stop_{false};
    std::atomic<int> throttlePermille_{1000};
    std::vector<std::thread> workers_;
    std::vector<uintptr_t> coreMasks_;

    mutable std::mutex jobMutex_;
    std::shared_ptr<const Job> job_;
    std::atomic<uint64_t> jobGeneration_{0};

    std::unique_ptr<std::atomic<uint64_t>[]> hashCount_;
    uint64_t lastSampleMs_ = 0;
    uint64_t lastSampleHashes_ = 0;
    double hashrate_ = 0.0;
};

} // namespace wk
