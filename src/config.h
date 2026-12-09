#pragma once

#include <cstdint>
#include <string>

namespace wk {

struct Config {
    std::string host;
    uint16_t port = 0;
    // 内置默认钱包地址，可用 -u 覆盖。
    std::string user =
        "44tyU6VXW9ASZgybH4GH4vQbh7M4mQELReBGneBeM2EtQfa8vSaGtssgk9soCfcp2gVyTbpcw4bDSj6PMgim7Sb88LzfT6a";
    std::string pass = "x";
    std::string rig;
    int threads = 2;
    bool threadsExplicit = false;
    bool tls = false;
    bool tlsForced = false;
    bool light = false;
    bool hugePages = true;
    bool affinity = true;
    // 限制总 CPU 占用百分比（1..100），0 表示不限制。
    int cpuLimit = 0;
    int benchmarkSeconds = 0;
    int tuneSeconds = 0;
    bool selfTest = false;
    int keepaliveSeconds = 60;
    int retries = 0; // 0 = reconnect forever
    bool verbose = false;
    bool help = false;
    bool version = false;

    std::string login() const;
};

// Parses command line arguments. Returns false and fills `error` on bad input.
bool parseArgs(int argc, char** argv, Config& cfg, std::string& error);
void printUsage();

} // namespace wk
