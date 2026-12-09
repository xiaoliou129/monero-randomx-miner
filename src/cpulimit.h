#pragma once

#include <cstdint>

namespace wk {

// 根据系统总 CPU 占用动态计算挖矿线程的占空比，把“程序 + 其他程序”的
// 总占用控制在 limitPercent 以内。
class CpuLimiter {
public:
    explicit CpuLimiter(int limitPercent);

    // 采样一次并返回 0..1000 的占空比（1000 = 全速，0 = 暂停）。
    int update(int activeThreads);

    bool enabled() const { return limit_ > 0 && limit_ < 100; }
    int limit() const { return limit_; }
    int dutyPermille() const { return dutyPermille_; }
    bool paused() const { return dutyPermille_ <= 0; }
    bool hasSample() const { return sampled_; }

    double systemPercent() const { return systemPercent_; }
    double processPercent() const { return processPercent_; }
    double otherPercent() const { return otherPercent_; }

private:
    bool sample();

    int limit_ = 0;
    int dutyPermille_ = 1000;
    double duty_ = 1.0;

    double systemPercent_ = 0.0;
    double processPercent_ = 0.0;
    double otherPercent_ = 0.0;
    bool sampled_ = false;

    uint64_t lastIdle_ = 0;
    uint64_t lastKernel_ = 0;
    uint64_t lastUser_ = 0;
    uint64_t lastProcKernel_ = 0;
    uint64_t lastProcUser_ = 0;
};

} // namespace wk
