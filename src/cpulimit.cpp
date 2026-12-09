#include "cpulimit.h"

#include <algorithm>
#include <cmath>
#include <thread>

#include <windows.h>

namespace wk {

namespace {

uint64_t fileTimeValue(const FILETIME& time) {
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return value.QuadPart;
}

} // namespace

CpuLimiter::CpuLimiter(int limitPercent) : limit_(limitPercent) {
    if (limit_ < 0) limit_ = 0;
    if (limit_ > 100) limit_ = 100;
    // 初始占空比先给一个保守值，避免启动第一秒就冲到满载；
    // 之后由 update() 根据实际系统占用逐步调整。
    if (enabled()) {
        duty_ = limit_ / 100.0;
        dutyPermille_ = limit_ * 10;
    }
}

bool CpuLimiter::sample() {
    FILETIME idle{};
    FILETIME kernel{};
    FILETIME user{};
    FILETIME creation{};
    FILETIME exit{};
    FILETIME processKernel{};
    FILETIME processUser{};

    if (!GetSystemTimes(&idle, &kernel, &user)) return false;
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &processKernel,
                         &processUser)) {
        return false;
    }

    const uint64_t idleNow = fileTimeValue(idle);
    const uint64_t kernelNow = fileTimeValue(kernel);
    const uint64_t userNow = fileTimeValue(user);
    const uint64_t processKernelNow = fileTimeValue(processKernel);
    const uint64_t processUserNow = fileTimeValue(processUser);

    const bool first = (lastKernel_ == 0);
    if (first) {
        lastIdle_ = idleNow;
        lastKernel_ = kernelNow;
        lastUser_ = userNow;
        lastProcKernel_ = processKernelNow;
        lastProcUser_ = processUserNow;
        return false;
    }

    const uint64_t idleDelta = idleNow - lastIdle_;
    const uint64_t kernelDelta = kernelNow - lastKernel_;
    const uint64_t userDelta = userNow - lastUser_;
    const uint64_t procKernelDelta = processKernelNow - lastProcKernel_;
    const uint64_t procUserDelta = processUserNow - lastProcUser_;

    lastIdle_ = idleNow;
    lastKernel_ = kernelNow;
    lastUser_ = userNow;
    lastProcKernel_ = processKernelNow;
    lastProcUser_ = processUserNow;

    // kernelDelta 已经包含 idle 时间。
    const uint64_t totalDelta = kernelDelta + userDelta;
    if (totalDelta == 0) return false;

    const uint64_t idleClamped = std::min(idleDelta, totalDelta);
    systemPercent_ = static_cast<double>(totalDelta - idleClamped) * 100.0 /
                     static_cast<double>(totalDelta);
    processPercent_ = static_cast<double>(procKernelDelta + procUserDelta) * 100.0 /
                      static_cast<double>(totalDelta);
    if (processPercent_ > systemPercent_) processPercent_ = systemPercent_;
    otherPercent_ = std::max(0.0, systemPercent_ - processPercent_);

    sampled_ = true;
    return true;
}

int CpuLimiter::update(int activeThreads) {
    if (!enabled()) {
        duty_ = 1.0;
        dutyPermille_ = 1000;
        return dutyPermille_;
    }

    if (!sample()) return dutyPermille_;

    unsigned hw = std::thread::hardware_concurrency();
    const double logical = hw > 0 ? static_cast<double>(hw) : 1.0;
    if (activeThreads < 1) activeThreads = 1;

    // 全速时本进程最多能占用的系统百分比（2 线程 / 4 逻辑核 = 50%）。
    const double maxProcessPercent =
        std::min(100.0, static_cast<double>(activeThreads) * 100.0 / logical);

    // 目标：总占用 <= limit。留给本程序的份额 = limit - 其他程序占用。
    const double targetProcess =
        std::max(0.0, static_cast<double>(limit_) - otherPercent_);
    double desired = targetProcess / std::max(1.0, maxProcessPercent);
    desired = std::max(0.0, std::min(1.0, desired));

    // 已经超过上限时彻底暂停，等回落到上限以下再恢复。
    if (systemPercent_ > static_cast<double>(limit_) + 1.0) {
        desired = 0.0;
    }

    if (desired <= 0.0) {
        duty_ = 0.0;
    } else if (duty_ <= 0.001) {
        // 从暂停恢复时直接采用计算出的占空比，避免长时间爬升。
        duty_ = desired;
    } else if (desired < duty_) {
        // 超限时快速降速。
        duty_ = desired;
    } else {
        // 余量增加时缓慢升速，避免来回震荡。
        duty_ = std::min(desired, duty_ + 0.10);
    }

    dutyPermille_ = static_cast<int>(std::lround(duty_ * 1000.0));
    dutyPermille_ = std::max(0, std::min(1000, dutyPermille_));
    return dutyPermille_;
}

} // namespace wk
