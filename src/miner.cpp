#include "miner.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>

#ifdef _WIN32
#include <windows.h>
#endif

namespace wk {

namespace {

bool enableLargePagesPrivilege() {
#ifdef _WIN32
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY,
                          &token)) {
        return false;
    }
    LUID luid{};
    if (!LookupPrivilegeValueA(nullptr, SE_LOCK_MEMORY_NAME, &luid)) {
        CloseHandle(token);
        return false;
    }
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Luid = luid;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    BOOL ok = AdjustTokenPrivileges(token, FALSE, &privileges, sizeof(privileges),
                                    nullptr, nullptr);
    bool enabled = (ok != FALSE) && (GetLastError() == ERROR_SUCCESS);
    CloseHandle(token);
    return enabled;
#else
    return false;
#endif
}

randomx_flags withoutLargePages(randomx_flags flags) {
    return static_cast<randomx_flags>(static_cast<int>(flags) &
                                      ~static_cast<int>(RANDOMX_FLAG_LARGE_PAGES));
}

#ifdef _WIN32
std::vector<uintptr_t> collectCoreMasks() {
    std::vector<uintptr_t> masks;
    DWORD length = 0;
    GetLogicalProcessorInformation(nullptr, &length);
    if (length == 0) return masks;

    std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> entries(
        length / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
    if (!GetLogicalProcessorInformation(entries.data(), &length)) return masks;

    for (const auto& entry : entries) {
        if (entry.Relationship == RelationProcessorCore && entry.ProcessorMask != 0) {
            masks.push_back(static_cast<uintptr_t>(entry.ProcessorMask));
        }
    }
    return masks;
}
#endif

} // namespace

Miner::Miner(const Config& cfg) : cfg_(cfg) {
    unsigned hw = std::thread::hardware_concurrency();
    int defaultThreads = hw > 0 ? static_cast<int>(hw) : physicalCoreCount();
    threads_ = cfg.threads > 0 ? cfg.threads : defaultThreads;
    if (threads_ < 1) threads_ = 1;
    if (threads_ > 64) threads_ = 64;
}

Miner::~Miner() {
    stop();
    if (dataset_ != nullptr) {
        randomx_release_dataset(dataset_);
        dataset_ = nullptr;
    }
    if (cache_ != nullptr) {
        randomx_release_cache(cache_);
        cache_ = nullptr;
    }
}

bool Miner::init(std::string& error) {
    if (initialized_) return true;

    flags_ = randomx_get_flags();

#ifdef _WIN32
    if (cfg_.affinity) {
        coreMasks_ = collectCoreMasks();
        if (!coreMasks_.empty()) {
            logf(LogLevel::Debug, "检测到 ", coreMasks_.size(),
                 " 个物理核心，工作线程将绑定到物理核心");
        }
    }
#endif

    bool wantHuge = cfg_.hugePages;
    if (wantHuge && !enableLargePagesPrivilege()) {
        logf(LogLevel::Info,
             "未获得大页内存权限（以管理员身份运行可开启），本次使用普通内存页");
        wantHuge = false;
    }

    randomx_flags allocFlags = flags_;
    if (wantHuge) {
        allocFlags |= RANDOMX_FLAG_LARGE_PAGES;
    }

    cache_ = randomx_alloc_cache(allocFlags);
    if (cache_ != nullptr && wantHuge) {
        hugePages_ = true;
    }
    if (cache_ == nullptr && wantHuge) {
        logf(LogLevel::Warn, "大页缓存分配失败，回退到普通内存页");
        allocFlags = withoutLargePages(allocFlags);
        cache_ = randomx_alloc_cache(allocFlags);
    }
    if (cache_ == nullptr) {
        error = "randomx_alloc_cache failed";
        return false;
    }

    randomx_init_cache(cache_, "RandomX\x03", 8);

    if (!cfg_.light) {
        dataset_ = randomx_alloc_dataset(allocFlags);
        if (dataset_ == nullptr && (allocFlags & RANDOMX_FLAG_LARGE_PAGES)) {
            logf(LogLevel::Warn,
                 "大页数据集分配失败，回退到普通内存页（管理员权限 + “锁定内存页”策略可提升性能）");
            allocFlags = withoutLargePages(allocFlags);
            hugePages_ = false;
            dataset_ = randomx_alloc_dataset(allocFlags);
        }
        if (dataset_ == nullptr) {
            logf(LogLevel::Warn,
                 "无法分配 2080 MiB 数据集，自动回退到轻量模式（速度会明显下降）");
        } else {
            unsigned hw = std::thread::hardware_concurrency();
            int initThreads = std::max(threads_, hw > 0 ? static_cast<int>(hw) : threads_);
            initThreads = std::max(1, std::min(initThreads, 8));
            if (cfg_.cpuLimit > 0) {
                int cpuCapped = static_cast<int>(hw) * cfg_.cpuLimit / 100;
                initThreads = std::max(1, std::min(initThreads, cpuCapped));
            }
            logf(LogLevel::Info, "正在初始化 RandomX 数据集（2080 MiB，",
                 initThreads, " 线程）...");
            uint64_t begin = nowMs();
            initDataset(initThreads);
            logf(LogLevel::Info, "数据集初始化完成，用时 ",
                 (nowMs() - begin) / 1000.0, " 秒");
        }
    }

    vmFlags_ = flags_;
    if (dataset_ != nullptr) {
        vmFlags_ |= RANDOMX_FLAG_FULL_MEM;
    }
    if (hugePages_) {
        vmFlags_ |= RANDOMX_FLAG_LARGE_PAGES;
    }
    vmFlagsNoHuge_ = withoutLargePages(vmFlags_);

    resetCounters();

    initialized_ = true;
    logf(LogLevel::Info, "RandomX 就绪: ",
         (dataset_ != nullptr ? "完整数据集 (2080 MiB)" : "轻量模式 (256 MiB)"),
         ", ", ((flags_ & RANDOMX_FLAG_JIT) ? "JIT" : "解释器"),
         ", ", ((flags_ & RANDOMX_FLAG_HARD_AES) ? "硬件 AES" : "软件 AES"),
         ", ", (hugePages_ ? "大页内存" : "普通内存页"),
         ", ", threads_, " 线程");
    return true;
}

void Miner::initDataset(int threadCount) {
    unsigned long items = randomx_dataset_item_count();
    if (threadCount <= 1) {
        randomx_init_dataset(dataset_, cache_, 0, items);
        return;
    }

    std::vector<std::thread> threads;
    threads.reserve(static_cast<size_t>(threadCount));
    for (int i = 0; i < threadCount; ++i) {
        unsigned long begin =
            items * static_cast<unsigned long>(i) / static_cast<unsigned long>(threadCount);
        unsigned long end = items * static_cast<unsigned long>(i + 1) /
                            static_cast<unsigned long>(threadCount);
        threads.emplace_back([this, begin, end] {
            randomx_init_dataset(dataset_, cache_, begin, end - begin);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
}

void Miner::start() {
    if (!initialized_ || !workers_.empty()) return;
    stop_.store(false);
    lastSampleMs_ = nowMs();
    lastSampleHashes_ = totalHashes();
    hashrate_ = 0.0;
    workers_.reserve(static_cast<size_t>(threads_));
    for (int i = 0; i < threads_; ++i) {
        workers_.emplace_back([this, i] { worker(i); });
    }
}

void Miner::stop() {
    stop_.store(true);
    for (auto& thread : workers_) {
        if (thread.joinable()) thread.join();
    }
    workers_.clear();
}

void Miner::resetCounters() {
    hashCount_.reset(new std::atomic<uint64_t>[threads_]);
    for (int i = 0; i < threads_; ++i) {
        hashCount_[i].store(0, std::memory_order_relaxed);
    }
    lastSampleMs_ = 0;
    lastSampleHashes_ = 0;
    hashrate_ = 0.0;
}

void Miner::setThreads(int count) {
    if (!workers_.empty()) stop();
    threads_ = std::max(1, std::min(count, 64));
    resetCounters();
}

void Miner::applyAffinity(int index) {
#ifdef _WIN32
    if (!cfg_.affinity || coreMasks_.empty()) return;
    uintptr_t mask = coreMasks_[static_cast<size_t>(index) % coreMasks_.size()];
    if (mask != 0) {
        SetThreadAffinityMask(GetCurrentThread(), static_cast<DWORD_PTR>(mask));
    }
#else
    (void)index;
#endif
}

void Miner::setJob(std::shared_ptr<const Job> job) {
    {
        std::lock_guard<std::mutex> lock(jobMutex_);
        job_ = std::move(job);
    }
    jobGeneration_.fetch_add(1, std::memory_order_release);
}

void Miner::clearJob() {
    setJob(nullptr);
}

void Miner::setThrottlePermille(int permille) {
    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;
    throttlePermille_.store(permille, std::memory_order_relaxed);
}

std::shared_ptr<const Job> Miner::currentJob() const {
    std::lock_guard<std::mutex> lock(jobMutex_);
    return job_;
}

uint64_t Miner::totalHashes() const {
    if (!hashCount_) return 0;
    uint64_t total = 0;
    for (int i = 0; i < threads_; ++i) {
        total += hashCount_[i].load(std::memory_order_relaxed);
    }
    return total;
}

void Miner::sample() {
    uint64_t now = nowMs();
    uint64_t total = totalHashes();
    if (lastSampleMs_ != 0) {
        double seconds = (now - lastSampleMs_) / 1000.0;
        if (seconds > 0.05) {
            hashrate_ = static_cast<double>(total - lastSampleHashes_) / seconds;
        }
    }
    lastSampleMs_ = now;
    lastSampleHashes_ = total;
}

void Miner::worker(int index) {
    randomx_vm* vm = randomx_create_vm(vmFlags_, cache_, dataset_);
    if (vm == nullptr && (vmFlags_ & RANDOMX_FLAG_LARGE_PAGES)) {
        vm = randomx_create_vm(vmFlagsNoHuge_, cache_, dataset_);
    }
    if (vm == nullptr) {
        logf(LogLevel::Error, "线程 ", index, " 创建 RandomX VM 失败");
        return;
    }

    applyAffinity(index);

    std::mt19937 rng(static_cast<uint32_t>(std::random_device{}()) ^
                     (static_cast<uint32_t>(index) * 0x9E3779B9u));

    std::shared_ptr<const Job> job;
    uint64_t seenGeneration = 0;
    Bytes blob;
    uint32_t nonce = rng();
    uint32_t stride = static_cast<uint32_t>(threads_);
    uint8_t hash[32];

    while (!stop_.load(std::memory_order_relaxed)) {
        uint64_t generation = jobGeneration_.load(std::memory_order_acquire);
        if (generation != seenGeneration) {
            std::shared_ptr<const Job> next;
            {
                std::lock_guard<std::mutex> lock(jobMutex_);
                next = job_;
            }
            seenGeneration = generation;
            job = std::move(next);
            if (job) {
                blob = job->blob;
                nonce = rng();
            }
        }

        if (!job) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (job->nonceOffset + 4 > blob.size()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        uint32_t usedNonce = nonce;
        nonce += stride;
        std::memcpy(blob.data() + job->nonceOffset, &usedNonce, 4);

        auto hashBegin = std::chrono::steady_clock::now();
        randomx_calculate_hash(vm, blob.data(), blob.size(), hash);
        auto hashEnd = std::chrono::steady_clock::now();
        // 每个哈希都立即计入统计，低占空比时针数不会因批量刷新而长时间不动。
        hashCount_[index].fetch_add(1, std::memory_order_relaxed);

        if (meetsTarget(hash, job->target32)) {
            Share share;
            share.jobId = job->id;
            share.nonce = usedNonce;
            share.hashHex = toHex(hash, sizeof(hash));
            share.difficulty = job->difficulty();
            if (onShare) {
                onShare(share);
            }
        }

        // CPU 占用限制：按占空比在每次哈希后休眠；0 表示暂停。
        int throttle = throttlePermille_.load(std::memory_order_relaxed);
        if (throttle <= 0) {
            while (!stop_.load(std::memory_order_relaxed) &&
                   throttlePermille_.load(std::memory_order_relaxed) <= 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        } else if (throttle < 1000) {
            auto busyUs = std::chrono::duration_cast<std::chrono::microseconds>(
                              hashEnd - hashBegin)
                              .count();
            if (busyUs > 0) {
                long long sleepUs = busyUs * (1000 - throttle) / throttle;
                if (sleepUs > 200000) sleepUs = 200000;
                if (sleepUs > 0) {
                    std::this_thread::sleep_for(std::chrono::microseconds(sleepUs));
                }
            }
        }
    }

    randomx_destroy_vm(vm);
}

} // namespace wk
