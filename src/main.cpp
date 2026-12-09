#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include <windows.h>
#include <mmsystem.h>

#include "app.h"
#include "config.h"
#include "miner.h"
#include "selftest.h"
#include "util.h"

namespace {

BOOL WINAPI controlHandler(DWORD type) {
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
        wk::g_stop.store(true);
        return TRUE;
    default:
        return FALSE;
    }
}

// 避免 Windows 11 的 EcoQoS 降频，并在挖矿期间阻止系统自动睡眠。
void prepareMiningEnvironment() {
#ifdef _WIN32
    struct PowerThrottlingState {
        ULONG Version;
        ULONG ControlMask;
        ULONG StateMask;
    };
    using SetProcessInformationFn = BOOL(WINAPI*)(HANDLE, int, void*, DWORD);

    HMODULE kernel = GetModuleHandleA("kernel32.dll");
    if (kernel != nullptr) {
        FARPROC proc = GetProcAddress(kernel, "SetProcessInformation");
        SetProcessInformationFn setProcessInformation = nullptr;
        static_assert(sizeof(setProcessInformation) == sizeof(proc),
                      "unexpected function pointer size");
        std::memcpy(&setProcessInformation, &proc, sizeof(proc));
        if (setProcessInformation != nullptr) {
            PowerThrottlingState state{1, 1, 0}; // version 1, disable execution speed limit
            setProcessInformation(GetCurrentProcess(), 4 /* ProcessPowerThrottling */,
                                  &state, sizeof(state));
        }
    }
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
#endif
}

// 提高 Sleep 精度，CPU 限流才能按毫秒级占空比工作。
struct ScopedTimerResolution {
    bool active = false;

    explicit ScopedTimerResolution(bool enable) {
        if (enable) {
            timeBeginPeriod(1);
            active = true;
        }
    }

    ~ScopedTimerResolution() {
        if (active) timeEndPeriod(1);
    }

    ScopedTimerResolution(const ScopedTimerResolution&) = delete;
    ScopedTimerResolution& operator=(const ScopedTimerResolution&) = delete;
};

int runBenchmark(const wk::Config& cfg) {
    wk::Miner miner(cfg);
    std::string error;
    if (!miner.init(error)) {
        wk::logf(wk::LogLevel::Error, "RandomX 初始化失败: ", error);
        return 1;
    }

    auto job = std::make_shared<wk::Job>();
    job->id = "benchmark";
    job->blob = wk::makeTestBlob(0x6A000000ull);
    job->nonceOffset = wk::nonceOffset(job->blob);
    job->target32 = 1; // never submit
    miner.setJob(job);
    miner.start();

    int seconds = cfg.benchmarkSeconds > 0 ? cfg.benchmarkSeconds : 10;
    wk::logf(wk::LogLevel::Info, "RandomX 基准测试 ", seconds, " 秒，",
             miner.threadCount(), " 线程，", (miner.fullMemory() ? "完整数据集" : "轻量模式"),
             "...");

    double sum = 0.0;
    double peak = 0.0;
    int samples = 0;

    for (int i = 0; i < seconds && !wk::g_stop.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        miner.sample();
        double hps = miner.hashrate();
        sum += hps;
        ++samples;
        if (hps > peak) peak = hps;
        wk::logf(wk::LogLevel::Info, "  ", wk::formatHashrate(hps));
    }

    miner.stop();

    double average = samples > 0 ? sum / samples : 0.0;
    wk::logf(wk::LogLevel::Info, "平均 ", wk::formatHashrate(average), "，峰值 ",
             wk::formatHashrate(peak), "，累计哈希 ", miner.totalHashes());
    return 0;
}

int runTune(const wk::Config& cfg) {
    int logical = static_cast<int>(std::thread::hardware_concurrency());
    if (logical < 1) logical = 1;
    if (logical > 16) logical = 16;

    wk::Config base = cfg;
    base.threads = logical;
    wk::Miner miner(base);

    std::string error;
    if (!miner.init(error)) {
        wk::logf(wk::LogLevel::Error, "RandomX 初始化失败: ", error);
        return 1;
    }

    auto job = std::make_shared<wk::Job>();
    job->id = "tune";
    job->blob = wk::makeTestBlob(0x6A000000ull);
    job->nonceOffset = wk::nonceOffset(job->blob);
    job->target32 = 1; // never submit
    miner.setJob(job);

    int seconds = cfg.tuneSeconds > 0 ? cfg.tuneSeconds : 5;
    wk::logf(wk::LogLevel::Info, "自动调优: 测试 1..", logical, " 线程，每档 ", seconds,
             " 秒（数据集只初始化一次）...");

    int bestThreads = 1;
    double bestHashrate = -1.0;
    for (int threads = 1; threads <= logical && !wk::g_stop.load(); ++threads) {
        miner.setThreads(threads);
        miner.start();
        uint64_t begin = wk::nowMs();
        for (int tick = 0; tick < seconds * 10 && !wk::g_stop.load(); ++tick) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        uint64_t elapsed = wk::nowMs() - begin;
        uint64_t hashes = miner.totalHashes();
        miner.stop();

        double hps = elapsed > 0 ? static_cast<double>(hashes) * 1000.0 / elapsed : 0.0;
        wk::logf(wk::LogLevel::Info, "  ", threads, " 线程: ", wk::formatHashrate(hps));
        if (hps > bestHashrate) {
            bestHashrate = hps;
            bestThreads = threads;
        }
    }

    if (wk::g_stop.load()) return 0;

    wk::logf(wk::LogLevel::Info, "建议线程数: ", bestThreads, "（",
             wk::formatHashrate(bestHashrate), "），使用 -t ", bestThreads, " 开始挖矿");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"wakuang - Monero RandomX miner");

    wk::Config cfg;
    std::string error;
    if (!wk::parseArgs(argc, argv, cfg, error)) {
        std::fprintf(stderr, "参数错误: %s\n\n", error.c_str());
        wk::printUsage();
        return 1;
    }

    if (cfg.help) {
        wk::printUsage();
        return 0;
    }
    if (cfg.version) {
        std::printf("wakuang 0.2.0 (RandomX 1.2.1)\n");
        return 0;
    }

    wk::setLogLevel(cfg.verbose ? wk::LogLevel::Debug : wk::LogLevel::Info);
    SetConsoleCtrlHandler(controlHandler, TRUE);
    prepareMiningEnvironment();
    ScopedTimerResolution timerResolution(cfg.cpuLimit > 0 && cfg.cpuLimit < 100);

    if (cfg.selfTest) {
        return wk::runSelfTest(cfg);
    }
    if (cfg.tuneSeconds > 0) {
        return runTune(cfg);
    }
    if (cfg.benchmarkSeconds > 0) {
        return runBenchmark(cfg);
    }

    const std::string login = cfg.login();
    if (login.size() < 90) {
        wk::logf(wk::LogLevel::Warn,
                 "登录名长度异常（", login.size(),
                 " 字符），请确认钱包地址是否正确");
    }
    if (!cfg.threadsExplicit) {
        wk::logf(wk::LogLevel::Info, "未指定线程数，使用默认 ", cfg.threads,
                 " 线程；可运行 --tune 测试最佳线程数");
    }

    wk::App app(cfg);
    return app.run();
}
