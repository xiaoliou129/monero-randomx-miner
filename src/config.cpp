#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <stdexcept>

namespace wk {

namespace {

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool parsePort(const std::string& text, uint16_t& port, std::string& error) {
    try {
        size_t used = 0;
        unsigned long value = std::stoul(text, &used, 10);
        if (used != text.size() || value == 0 || value > 65535) {
            error = "invalid port: " + text;
            return false;
        }
        port = static_cast<uint16_t>(value);
        return true;
    } catch (const std::exception&) {
        error = "invalid port: " + text;
        return false;
    }
}

bool parsePoolUrl(const std::string& url, Config& cfg, std::string& error) {
    std::string rest = url;
    std::string scheme;

    size_t schemeEnd = url.find("://");
    if (schemeEnd != std::string::npos) {
        scheme = toLower(url.substr(0, schemeEnd));
        rest = url.substr(schemeEnd + 3);
    }

    bool tls = false;
    if (scheme == "tls" || scheme == "ssl" || scheme == "stratum+tls" ||
        scheme == "stratum+ssl") {
        tls = true;
    } else if (scheme.empty() || scheme == "tcp" || scheme == "stratum" ||
               scheme == "stratum+tcp") {
        tls = false;
    } else {
        error = "unsupported pool scheme: " + scheme;
        return false;
    }

    std::string host;
    uint16_t port = 0;

    if (!rest.empty() && rest.front() == '[') {
        size_t close = rest.find(']');
        if (close == std::string::npos) {
            error = "invalid IPv6 pool address";
            return false;
        }
        host = rest.substr(1, close - 1);
        if (close + 1 < rest.size()) {
            if (rest[close + 1] != ':' ||
                !parsePort(rest.substr(close + 2), port, error)) {
                if (error.empty()) error = "invalid pool address: " + url;
                return false;
            }
        }
    } else {
        size_t colon = rest.rfind(':');
        if (colon == std::string::npos) {
            error = "missing port in pool address, use host:port";
            return false;
        }
        host = rest.substr(0, colon);
        if (!parsePort(rest.substr(colon + 1), port, error)) {
            return false;
        }
    }

    if (host.empty()) {
        error = "missing host in pool address";
        return false;
    }
    if (port == 0) {
        error = "missing port in pool address";
        return false;
    }

    cfg.host = host;
    cfg.port = port;
    if (!cfg.tlsForced) {
        // 443 端口默认按 TLS 处理（绝大多数矿池的 TLS 端口）。
        cfg.tls = tls || port == 443;
    }
    return true;
}

int parseInt(const std::string& text, const char* name, std::string& error) {
    try {
        size_t used = 0;
        long value = std::stol(text, &used, 10);
        if (used != text.size()) {
            error = std::string("invalid value for ") + name + ": " + text;
            return 0;
        }
        return static_cast<int>(value);
    } catch (const std::exception&) {
        error = std::string("invalid value for ") + name + ": " + text;
        return 0;
    }
}

} // namespace

std::string Config::login() const {
    if (rig.empty()) {
        return user;
    }
    if (user.find('.') != std::string::npos) {
        return user;
    }
    return user + "." + rig;
}

bool parseArgs(int argc, char** argv, Config& cfg, std::string& error) {
    auto takeValue = [&](int& index, const std::string& option) -> std::string {
        if (index + 1 >= argc) {
            error = "missing value for " + option;
            return {};
        }
        return argv[++index];
    };

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];

        if (arg == "-h" || arg == "--help") {
            cfg.help = true;
        } else if (arg == "--version") {
            cfg.version = true;
        } else if (arg == "-o" || arg == "--url") {
            std::string value = takeValue(i, arg);
            if (!error.empty()) return false;
            if (!parsePoolUrl(value, cfg, error)) return false;
        } else if (arg == "-u" || arg == "--user") {
            cfg.user = takeValue(i, arg);
            if (!error.empty()) return false;
        } else if (arg == "-p" || arg == "--pass" || arg == "--password") {
            cfg.pass = takeValue(i, arg);
            if (!error.empty()) return false;
        } else if (arg == "--rig") {
            cfg.rig = takeValue(i, arg);
            if (!error.empty()) return false;
        } else if (arg == "-t" || arg == "--threads") {
            std::string value = takeValue(i, arg);
            if (!error.empty()) return false;
            cfg.threads = parseInt(value, "threads", error);
            if (!error.empty()) return false;
            cfg.threadsExplicit = true;
            if (cfg.threads < 1 || cfg.threads > 64) {
                error = "threads must be between 1 and 64";
                return false;
            }
        } else if (arg == "--tls") {
            cfg.tls = true;
            cfg.tlsForced = true;
        } else if (arg == "--no-tls") {
            cfg.tls = false;
            cfg.tlsForced = true;
        } else if (arg == "--light") {
            cfg.light = true;
        } else if (arg == "--no-huge-pages") {
            cfg.hugePages = false;
        } else if (arg == "--no-affinity") {
            cfg.affinity = false;
        } else if (arg == "--cpu-limit" || arg == "--max-cpu") {
            std::string value = takeValue(i, arg);
            if (!error.empty()) return false;
            cfg.cpuLimit = parseInt(value, "cpu-limit", error);
            if (!error.empty()) return false;
            if (cfg.cpuLimit < 0 || cfg.cpuLimit > 100) {
                error = "cpu-limit must be between 0 and 100 (0 disables the limit)";
                return false;
            }
        } else if (arg == "--benchmark") {
            cfg.benchmarkSeconds = 10;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                std::string value = takeValue(i, arg);
                if (!error.empty()) return false;
                cfg.benchmarkSeconds = parseInt(value, "benchmark", error);
                if (!error.empty()) return false;
                if (cfg.benchmarkSeconds < 1 || cfg.benchmarkSeconds > 3600) {
                    error = "benchmark duration must be between 1 and 3600 seconds";
                    return false;
                }
            }
        } else if (arg == "--self-test") {
            cfg.selfTest = true;
        } else if (arg == "--tune") {
            cfg.tuneSeconds = 5;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                std::string value = takeValue(i, arg);
                if (!error.empty()) return false;
                cfg.tuneSeconds = parseInt(value, "tune", error);
                if (!error.empty()) return false;
                if (cfg.tuneSeconds < 1 || cfg.tuneSeconds > 3600) {
                    error = "tune duration must be between 1 and 3600 seconds";
                    return false;
                }
            }
        } else if (arg == "--keepalive") {
            std::string value = takeValue(i, arg);
            if (!error.empty()) return false;
            cfg.keepaliveSeconds = parseInt(value, "keepalive", error);
            if (!error.empty()) return false;
            if (cfg.keepaliveSeconds < 0 || cfg.keepaliveSeconds > 3600) {
                error = "keepalive must be between 0 and 3600 seconds";
                return false;
            }
        } else if (arg == "--retries") {
            std::string value = takeValue(i, arg);
            if (!error.empty()) return false;
            cfg.retries = parseInt(value, "retries", error);
            if (!error.empty()) return false;
            if (cfg.retries < 0) {
                error = "retries must be >= 0 (0 means reconnect forever)";
                return false;
            }
        } else if (arg == "-v" || arg == "--verbose") {
            cfg.verbose = true;
        } else {
            error = "unknown option: " + arg;
            return false;
        }
    }

    if (cfg.help || cfg.version) {
        return true;
    }

    if (cfg.benchmarkSeconds == 0 && cfg.tuneSeconds == 0 && !cfg.selfTest) {
        if (cfg.host.empty() || cfg.port == 0) {
            error = "no pool specified, use -o host:port";
            return false;
        }
        if (cfg.user.empty()) {
            error = "no wallet/login specified, use -u WALLET";
            return false;
        }
    }
    return true;
}

void printUsage() {
    std::printf(
        "wakuang - Monero (XMR) RandomX CPU miner\n"
        "\n"
        "用法:\n"
        "  wakuang -o <pool:port> -u <钱包地址[.矿工名]> [选项]\n"
        "\n"
        "矿池:\n"
        "  -o, --url <addr>       矿池地址，如 pool.supportxmr.com:3333\n"
        "                         支持 stratum+tcp:// 与 stratum+tls:// 前缀\n"
        "  -u, --user <login>     钱包地址，可写成 钱包.矿工名（已内置默认地址）\n"
        "  -p, --pass <pass>      矿池密码，默认 x\n"
        "      --rig <name>       矿工名，自动拼成 钱包.矿工名\n"
        "      --tls / --no-tls   强制启用/禁用 TLS（默认按前缀判断，443 端口视为 TLS）\n"
        "\n"
        "挖矿:\n"
        "  -t, --threads <n>      线程数，默认 2\n"
        "      难度保护           任务无 target 时暂停计算，等待矿池难度包\n"
        "      防刷保护           1 秒内最多提交 5 个份额，超出自动暂停并丢弃\n"
        "      --light            轻量模式（256 MiB，慢约 5-8 倍，适合小内存）\n"
        "      --no-huge-pages    禁用大页内存（默认尝试启用）\n"
        "      --no-affinity      不绑定物理核心（默认绑定，减少线程迁移）\n"
        "      --cpu-limit <n>    限制总 CPU 占用百分比（1..100，0 关闭）\n"
        "                         例如 50 表示含其他程序在内不超过 50%%\n"
        "      --keepalive <sec>  空闲保活间隔，默认 60 秒，0 为关闭\n"
        "      --retries <n>      断线重连次数，0 表示无限重连\n"
        "\n"
        "测试:\n"
        "      --benchmark [sec]  只跑 RandomX 基准测试，默认 10 秒\n"
        "      --tune [sec]       测试 1..逻辑线程数 的算力并给出建议，默认 5 秒/档\n"
        "      --self-test        本地模拟矿池端到端自检（无需外网）\n"
        "\n"
        "其他:\n"
        "  -v, --verbose          输出调试日志\n"
        "  -h, --help             显示本帮助\n"
        "      --version          显示版本\n"
        "\n"
        "示例:\n"
        "  wakuang --benchmark 15\n"
        "  wakuang --tune 5\n"
        "  wakuang --self-test\n"
        "  wakuang -o pool.supportxmr.com:3333 -u 4...你的钱包 --rig pc1 -t 2\n");
}

} // namespace wk
