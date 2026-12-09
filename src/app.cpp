#include "app.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace wk {

namespace {

constexpr size_t kMaxSharesPerSecond = 5;
constexpr uint64_t kShareRateWindowMs = 1000;

std::string formatPercent(double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f%%", value);
    return std::string(buffer);
}

uint64_t parsePoolTarget(const nlohmann::json& value, bool littleEndian) {
    try {
        if (value.is_string()) {
            return targetFromPoolHex(value.get<std::string>(), littleEndian);
        }
        uint64_t target = 0;
        if (value.is_number_unsigned()) {
            target = value.get<uint64_t>();
        } else if (value.is_number_integer()) {
            int64_t raw = value.get<int64_t>();
            if (raw > 0) target = static_cast<uint64_t>(raw);
        } else if (value.is_number_float()) {
            double raw = value.get<double>();
            if (raw > 0.0) target = static_cast<uint64_t>(raw);
        }
        if (target > 0xFFFFFFFFull) target >>= 32;
        return target;
    } catch (const std::exception&) {
    }
    return 0;
}

double parseDifficultyValue(const nlohmann::json& value) {
    try {
        if (value.is_string()) {
            return std::stod(value.get<std::string>());
        }
        if (value.is_number()) {
            return value.get<double>();
        }
    } catch (const std::exception&) {
    }
    return 0.0;
}

std::string toLowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

// 兼容两种方言: 布尔/字符串/数字，以及 CryptoNote 的 {"status":"OK"} 对象。
bool isSuccessResult(const nlohmann::json& result) {
    if (result.is_boolean()) return result.get<bool>();
    if (result.is_string()) {
        std::string text = result.get<std::string>();
        return text == "true" || text == "OK" || text == "ok" || text == "Ok";
    }
    if (result.is_number()) return result.get<double>() != 0.0;
    if (result.is_object()) {
        if (!result.contains("status")) return false;
        const auto& status = result["status"];
        if (status.is_boolean()) return status.get<bool>();
        if (status.is_number()) return status.get<double>() != 0.0;
        if (status.is_string()) {
            std::string text = status.get<std::string>();
            return text == "OK" || text == "ok" || text == "Ok" || text == "true";
        }
    }
    return false;
}

} // namespace

App::App(const Config& cfg)
    : cfg_(cfg), login_(cfg.login()), miner_(cfg_), cpuLimiter_(cfg.cpuLimit) {
    miner_.onShare = [this](const Share& share) {
        std::lock_guard<std::mutex> lock(shareMutex_);
        if (shareQueue_.size() < 512) {
            shareQueue_.push_back(share);
        } else {
            ++dropped_;
        }
    };
}

App::~App() {
    miner_.stop();
}

int App::run() {
    std::string error;
    if (!miner_.init(error)) {
        logf(LogLevel::Error, "RandomX 初始化失败: ", error);
        return 1;
    }

    startMs_ = nowMs();
    lastCpuUpdateMs_ = startMs_;
    if (cpuLimiter_.enabled()) {
        // 先暂停 0.5 秒采集一份无挖矿负载的基线，避免启动瞬间冲高。
        miner_.setThrottlePermille(0);
    }
    miner_.start();
    if (cpuLimiter_.enabled()) {
        logf(LogLevel::Info, "CPU 限制已启用: 含其他程序的总占用不超过 ",
             cfg_.cpuLimit, "%（每 500ms 动态调整）");
    }
    int attempt = 0;

    while (!g_stop.load()) {
        logf(LogLevel::Info, "正在连接 ", cfg_.host, ":", cfg_.port,
             cfg_.tls ? " (TLS)" : "");

        if (!client_.connect(cfg_.host, cfg_.port, cfg_.tls, error)) {
            logf(LogLevel::Warn, "连接失败: ", error);
            ++attempt;
            if (cfg_.retries > 0 && attempt > cfg_.retries) {
                logf(LogLevel::Error, "重试次数用尽，退出");
                break;
            }
            int delay = std::min(5 * attempt, 60);
            logf(LogLevel::Info, delay, " 秒后重试...");
            if (!sleepInterruptible(delay)) break;
            continue;
        }

        attempt = 0;
        authorized_ = false;
        loginDialect_ = false;
        sessionId_.clear();
        pending_.clear();
        difficultyKnown_ = false;
        lastTarget32_ = 0;
        pendingJob_.reset();
        submitStamps_.clear();
        floodUntilMs_ = 0;
        lastFloodWarnMs_ = 0;
        miner_.clearJob();
        {
            std::lock_guard<std::mutex> lock(shareMutex_);
            shareQueue_.clear();
        }

        // Monero/SupportXMR 使用 CryptoNote 方言：连接后先发 login。
        // 若矿池明确返回 unknown method，则自动回退到 Bitcoin 风格的 mining.subscribe。
        nlohmann::json handshake;
        if (useSubscribe_) {
            subscribeId_ = nextId_++;
            handshake = {
                {"id", subscribeId_},
                {"jsonrpc", "2.0"},
                {"method", "mining.subscribe"},
                {"params", nlohmann::json::array({"wakuang/0.2.0"})}};
        } else {
            loginId_ = nextId_++;
            nlohmann::json params = {
                {"login", login_},
                {"pass", cfg_.pass},
                {"agent", "wakuang/0.2.0"}};
            handshake = {
                {"id", loginId_},
                {"method", "login"},
                {"params", params}};
        }

        if (!client_.sendLine(handshake.dump(), error)) {
            logf(LogLevel::Warn, useSubscribe_ ? "订阅请求发送失败: " : "登录请求发送失败: ",
                 error);
            client_.close();
            continue;
        }
        logf(LogLevel::Info, useSubscribe_ ? "已发送 mining.subscribe，等待矿池响应"
                                           : "已发送 login，等待矿池响应");

        uint64_t lastRecv = nowMs();
        uint64_t lastKeepalive = lastRecv;
        uint64_t lastPrint = lastRecv;
        uint64_t lastSample = lastRecv;

        while (!g_stop.load() && client_.isOpen()) {
            std::string line;
            int rc = client_.readLine(line, 500, error);
            if (rc < 0) {
                logf(LogLevel::Warn, "连接断开: ", error);
                break;
            }
            if (rc > 0) {
                lastRecv = nowMs();
                handleLine(line);
            }

            drainShares();

            uint64_t now = nowMs();

            if (cpuLimiter_.enabled() && now - lastCpuUpdateMs_ >= 500) {
                bool wasPaused = cpuPaused_;
                int duty = cpuLimiter_.update(miner_.threadCount());
                miner_.setThrottlePermille(duty);
                bool paused = duty <= 0;

                if (cpuLimiter_.hasSample()) {
                    logf(LogLevel::Debug, "CPU 采样: 系统 ",
                         formatPercent(cpuLimiter_.systemPercent()), "，进程 ",
                         formatPercent(cpuLimiter_.processPercent()), "，其他 ",
                         formatPercent(cpuLimiter_.otherPercent()), "，占空比 ",
                         duty / 10.0, "%");
                }
                if (!cpuLimitAnnounced_ && cpuLimiter_.hasSample()) {
                    cpuLimitAnnounced_ = true;
                    logf(LogLevel::Info, "CPU 限制: 目标总占用 <= ", cfg_.cpuLimit,
                         "%，当前系统占用 ", formatPercent(cpuLimiter_.systemPercent()),
                         "，占空比 ", duty / 10.0, "%");
                }
                if (paused && !wasPaused && cpuLimiter_.hasSample()) {
                    logf(LogLevel::Warn, "CPU 限制: 系统占用 ",
                         formatPercent(cpuLimiter_.systemPercent()), "，超过 ",
                         cfg_.cpuLimit, "%，暂停挖矿");
                } else if (!paused && wasPaused) {
                    logf(LogLevel::Info, "CPU 限制: 系统占用 ",
                         formatPercent(cpuLimiter_.systemPercent()),
                         "，恢复挖矿（占空比 ", duty / 10.0, "%）");
                }
                cpuPaused_ = paused;
                lastCpuUpdateMs_ = now;
            }

            if (now - lastSample >= 1000) {
                miner_.sample();
                lastSample = now;
            }
            if (now - lastPrint >= 10000) {
                printStats();
                lastPrint = now;
            }

            if (cfg_.keepaliveSeconds > 0 &&
                now - lastKeepalive >= static_cast<uint64_t>(cfg_.keepaliveSeconds) * 1000) {
                nlohmann::json keepalive = {
                    {"id", nextId_++},
                    {"jsonrpc", "2.0"},
                    {"method", loginDialect_ ? "keepalived" : "mining.keepalived"},
                    {"params", nlohmann::json::object()}};
                std::string ignored;
                client_.sendLine(keepalive.dump(), ignored);
                lastKeepalive = now;
            }
        }

        client_.close();
        miner_.clearJob();

        if (g_stop.load()) break;

        ++attempt;
        if (cfg_.retries > 0 && attempt > cfg_.retries) {
            logf(LogLevel::Error, "重试次数用尽，退出");
            break;
        }
        int delay = std::min(5 * attempt, 60);
        logf(LogLevel::Warn, "连接已关闭，", delay, " 秒后重连");
        if (!sleepInterruptible(delay)) break;
    }

    miner_.stop();
    logf(LogLevel::Info, "已停止。累计哈希 ", miner_.totalHashes(), "，接受 ",
         accepted_.load(), "，拒绝 ", rejected_.load(), "，丢弃 ", dropped_.load());
    return 0;
}

void App::handleLine(const std::string& line) {
    nlohmann::json message;
    try {
        message = nlohmann::json::parse(line);
    } catch (const std::exception&) {
        logf(LogLevel::Debug, "收到非 JSON 数据: ", line);
        return;
    }

    if (message.contains("method") && message["method"].is_string()) {
        std::string method = message["method"].get<std::string>();
        nlohmann::json params = message.contains("params") ? message["params"]
                                                           : nlohmann::json::array();
        if (method == "job") {
            // CryptoNote 方言的 job 一定是小端 target。
            handleNotify(params, true);
        } else if (method == "mining.notify") {
            handleNotify(params, loginDialect_);
        } else if (method == "mining.set_difficulty" ||
                   method == "set_difficulty" ||
                   method == "mining.setDifficulty") {
            handleSetDifficulty(params);
        } else if (method == "mining.set_target" ||
                   method == "set_target" ||
                   method == "mining.setTarget") {
            handleSetTarget(params);
        } else if (method == "mining.set_extranonce") {
            logf(LogLevel::Debug, "忽略 extranonce 消息");
        } else if (method == "client.show_message") {
            logf(LogLevel::Info, "矿池消息: ", params.dump());
        } else {
            logf(LogLevel::Debug, "未处理的方法 ", method, ": ", params.dump());
        }
        return;
    }

    // 少数代理不按请求 id 回包（例如统一回 id=0），但首个 login 响应一定带 job。
    if (!authorized_ && loginId_ != 0 && message.contains("result") &&
        message["result"].is_object() && message["result"].contains("job")) {
        handleLoginResponse(message);
        return;
    }

    if (message.contains("id") &&
        (message["id"].is_number_integer() || message["id"].is_number_unsigned())) {
        handleResponse(message);
    }
}

void App::handleResponse(const nlohmann::json& message) {
    uint64_t id = message["id"].get<uint64_t>();

    if (id == loginId_) {
        handleLoginResponse(message);
        return;
    }

    if (id == subscribeId_) {
        nlohmann::json error =
            message.contains("error") ? message["error"] : nlohmann::json();
        if (!error.is_null()) {
            logf(LogLevel::Error, "订阅被拒绝: ", error.dump());
            client_.close();
            return;
        }

        authorizeId_ = nextId_++;
        nlohmann::json authorize = {
            {"id", authorizeId_},
            {"jsonrpc", "2.0"},
            {"method", "mining.authorize"},
            {"params", nlohmann::json::array({login_, cfg_.pass})}};
        sendJson(authorize);
        logf(LogLevel::Info, "订阅成功，正在认证 ", login_);
        return;
    }

    if (id == authorizeId_) {
        bool ok = message.contains("result") && isSuccessResult(message["result"]);
        nlohmann::json error =
            message.contains("error") ? message["error"] : nlohmann::json();
        if (ok && error.is_null()) {
            authorized_ = true;
            logf(LogLevel::Info, "认证成功，开始挖矿");
        } else {
            logf(LogLevel::Error, "认证失败: ",
                 error.is_null() ? std::string("unknown error") : error.dump());
            client_.close();
        }
        return;
    }

    auto pending = pending_.find(id);
    if (pending != pending_.end()) {
        bool ok = message.contains("result") && isSuccessResult(message["result"]);
        nlohmann::json error =
            message.contains("error") ? message["error"] : nlohmann::json();

        PendingShare share = pending->second;
        pending_.erase(pending);

        if (ok && error.is_null()) {
            ++accepted_;
            logf(LogLevel::Info, "✔ 份额被接受 (任务 ", share.jobId.substr(0, 8),
                 " nonce ", nonceToHex(share.nonce), " 难度 ", share.difficulty, ")");
        } else {
            ++rejected_;
            logf(LogLevel::Warn, "✘ 份额被拒绝: ",
                 error.is_null() ? std::string("unknown error") : error.dump());
        }
        return;
    }

    logf(LogLevel::Debug, "未知响应 id=", id, ": ", message.dump());
}

void App::handleLoginResponse(const nlohmann::json& message) {
    nlohmann::json error =
        message.contains("error") ? message["error"] : nlohmann::json();

    if (!error.is_null()) {
        std::string text = error.dump();
        logf(LogLevel::Error, "登录失败: ", text);

        std::string lower = toLowerAscii(text);
        if (lower.find("unknown method") != std::string::npos ||
            lower.find("method not found") != std::string::npos ||
            lower.find("unsupported method") != std::string::npos) {
            useSubscribe_ = true;
            logf(LogLevel::Warn, "矿池不支持 login，回退到 mining.subscribe 协议");
        }
        client_.close();
        return;
    }

    if (!message.contains("result")) {
        logf(LogLevel::Error, "登录响应缺少 result: ", message.dump());
        client_.close();
        return;
    }

    const auto& result = message["result"];
    if (result.is_boolean()) {
        if (result.get<bool>()) {
            authorized_ = true;
            loginDialect_ = true;
            logf(LogLevel::Info, "登录成功，开始挖矿");
        } else {
            logf(LogLevel::Error, "登录被拒绝");
            client_.close();
        }
        return;
    }

    if (!result.is_object()) {
        logf(LogLevel::Error, "登录响应格式无法识别: ", message.dump());
        client_.close();
        return;
    }

    if (result.contains("id")) {
        if (result["id"].is_string()) {
            sessionId_ = result["id"].get<std::string>();
        } else if (result["id"].is_number_integer()) {
            sessionId_ = std::to_string(result["id"].get<int64_t>());
        } else if (result["id"].is_number_unsigned()) {
            sessionId_ = std::to_string(result["id"].get<uint64_t>());
        }
    }

    bool ok = false;
    if (result.contains("status")) {
        ok = isSuccessResult(nlohmann::json{{"status", result["status"]}});
    } else {
        // 部分矿池不返回 status，但会直接附带首个 job。
        ok = result.contains("job");
    }

    if (!ok) {
        logf(LogLevel::Error, "登录被拒绝: ", result.dump());
        client_.close();
        return;
    }

    authorized_ = true;
    loginDialect_ = true;
    logf(LogLevel::Info, "登录成功，会话 ", sessionId_.empty() ? "(未提供)" : sessionId_,
         "，开始挖矿");

    if (result.contains("job") && result["job"].is_object()) {
        handleNotify(result["job"], true);
    }
}

void App::handleNotify(const nlohmann::json& params, bool poolTargetLittleEndian) {
    std::string jobId;
    std::string blobHex;
    std::string seedHash;
    uint64_t poolTarget = 0;
    bool hasTarget = false;
    int64_t height = 0;

    if (params.is_object()) {
        if (params.contains("job_id") && params["job_id"].is_string())
            jobId = params["job_id"].get<std::string>();
        if (params.contains("blob") && params["blob"].is_string())
            blobHex = params["blob"].get<std::string>();
        if (params.contains("seed_hash") && params["seed_hash"].is_string())
            seedHash = params["seed_hash"].get<std::string>();
        if (params.contains("height") && params["height"].is_number())
            height = params["height"].get<int64_t>();
        if (params.contains("target")) {
            hasTarget = true;
            poolTarget = parsePoolTarget(params["target"], poolTargetLittleEndian);
        }
    } else if (params.is_array()) {
        if (params.size() >= 1 && params[0].is_string())
            jobId = params[0].get<std::string>();
        if (params.size() >= 2 && params[1].is_string())
            blobHex = params[1].get<std::string>();
        if (params.size() >= 3) {
            hasTarget = true;
            poolTarget = parsePoolTarget(params[2], poolTargetLittleEndian);
        }
        if (params.size() >= 4 && params[3].is_number())
            height = params[3].get<int64_t>();
    }

    Bytes blob;
    if (blobHex.empty() || !fromHex(blobHex, blob) || blob.size() < 43) {
        logf(LogLevel::Error, "收到无效任务: blob 长度 ", blobHex.size() / 2, " 字节");
        return;
    }

    size_t offset = nonceOffset(blob);
    if (offset + 4 > blob.size()) {
        logf(LogLevel::Error, "收到无效任务: 无法定位 nonce");
        return;
    }

    auto job = std::make_shared<Job>();
    job->id = std::move(jobId);
    job->blob = std::move(blob);
    job->nonceOffset = offset;
    job->height = static_cast<uint64_t>(height);
    job->seedHash = std::move(seedHash);

    uint64_t target = poolTarget;
    if (target == 0) {
        if (difficultyKnown_ && lastTarget32_ != 0) {
            // 任务没带 target，但矿池已经通过难度包给过有效值。
            target = lastTarget32_;
        } else {
            // 绝不能用难度 1 兜底。先停算，等 mining.set_difficulty。
            pendingJob_ = job;
            miner_.clearJob();
            logf(LogLevel::Warn, "新任务 ", job->id.substr(0, 8),
                 hasTarget ? " 的 target 无法解析，暂停计算，等待矿池下发难度包"
                           : " 未携带 target，暂停计算，等待矿池下发 mining.set_difficulty");
            return;
        }
    }

    if (target > 0xFFFFFFFFull) target >>= 32;

    job->target32 = target;
    difficultyKnown_ = true;
    lastTarget32_ = target;
    pendingJob_.reset();
    miner_.setJob(job);

    logf(LogLevel::Info, "新任务 ", job->id.substr(0, 8), " 高度 ", job->height,
         " 难度 ", job->difficulty(), " target ", poolHexFromTarget(target),
         " (", poolTargetLittleEndian ? "LE" : "BE", ")");
    if (job->difficulty() <= 1) {
        logf(LogLevel::Warn,
             "矿池下发难度仅为 1，可能是占位难度；防刷保护已启用，超过 5 个/秒将暂停提交");
    }
}

void App::handleSetDifficulty(const nlohmann::json& params) {
    nlohmann::json value;
    bool found = false;
    if (params.is_array() && !params.empty()) {
        value = params[0];
        found = true;
    } else if (params.is_object() && params.contains("difficulty")) {
        value = params["difficulty"];
        found = true;
    } else if (params.is_number() || params.is_string()) {
        value = params;
        found = true;
    }

    double raw = found ? parseDifficultyValue(value) : 0.0;
    if (!(raw >= 1.0) || raw > 4294967295.0) {
        logf(LogLevel::Warn, "忽略无效难度包: ", params.dump());
        return;
    }

    uint64_t difficulty = static_cast<uint64_t>(raw);
    uint64_t target = targetFromDifficulty(difficulty);
    if (target == 0) target = 1; // 难度超过 2^32 时按最高难度处理

    lastTarget32_ = target;
    difficultyKnown_ = true;
    logf(LogLevel::Info, "矿池难度调整: ", difficulty, " (target ",
         poolHexFromTarget(target), ")");

    applyTarget(target, "难度包");
    if (difficulty <= 1) {
        logf(LogLevel::Warn,
             "矿池下发难度仅为 1，可能是占位难度；防刷保护已启用，超过 5 个/秒将暂停提交");
    }
}

void App::handleSetTarget(const nlohmann::json& params) {
    nlohmann::json value;
    bool found = false;
    if (params.is_array() && !params.empty()) {
        value = params[0];
        found = true;
    } else if (params.is_object() && params.contains("target")) {
        value = params["target"];
        found = true;
    } else if (params.is_number() || params.is_string()) {
        value = params;
        found = true;
    }
    if (!found) return;

    uint64_t target = parsePoolTarget(value, loginDialect_);
    if (target == 0) {
        logf(LogLevel::Warn, "忽略无效目标包: ", params.dump());
        return;
    }

    lastTarget32_ = target;
    difficultyKnown_ = true;
    logf(LogLevel::Info, "矿池目标调整: ", poolHexFromTarget(target),
         " (难度 ", difficultyFromTarget(target), ")");
    applyTarget(target, "目标包");
}

void App::applyTarget(uint64_t target, const char* source) {
    if (target == 0) return;

    if (auto current = miner_.currentJob()) {
        auto job = std::make_shared<Job>(*current);
        job->target32 = target;
        miner_.setJob(job);
        logf(LogLevel::Info, source, " 已应用，当前任务难度 ", job->difficulty());
        return;
    }

    if (pendingJob_) {
        auto job = pendingJob_;
        pendingJob_.reset();
        job->target32 = target;
        miner_.setJob(job);
        logf(LogLevel::Info, source, " 已应用，开始计算任务 ", job->id.substr(0, 8),
             " 难度 ", job->difficulty());
        return;
    }

    logf(LogLevel::Info, source, " 已记录，等待下一个任务");
}

void App::drainShares() {
    std::deque<Share> shares;
    {
        std::lock_guard<std::mutex> lock(shareMutex_);
        shares.swap(shareQueue_);
    }
    if (shares.empty()) return;

    if (!authorized_) {
        logf(LogLevel::Debug, "尚未认证，暂存 ", shares.size(), " 个份额");
        std::lock_guard<std::mutex> lock(shareMutex_);
        for (auto& share : shares) {
            shareQueue_.push_back(std::move(share));
        }
        return;
    }

    uint64_t now = nowMs();
    auto pruneWindow = [&](uint64_t stamp) {
        while (!submitStamps_.empty() &&
               stamp - submitStamps_.front() >= kShareRateWindowMs) {
            submitStamps_.pop_front();
        }
    };
    pruneWindow(now);

    // 冷却期内直接丢弃，绝不再向矿池刷份额。
    if (now < floodUntilMs_) {
        dropped_ += shares.size();
        logf(LogLevel::Debug, "防刷冷却中，丢弃 ", shares.size(), " 个份额");
        return;
    }

    for (size_t i = 0; i < shares.size(); ++i) {
        now = nowMs();
        pruneWindow(now);

        if (submitStamps_.size() >= kMaxSharesPerSecond) {
            size_t remaining = shares.size() - i;
            dropped_ += remaining;
            floodUntilMs_ = now + kShareRateWindowMs;
            if (lastFloodWarnMs_ == 0 ||
                now >= lastFloodWarnMs_ + kShareRateWindowMs) {
                lastFloodWarnMs_ = now;
                auto job = miner_.currentJob();
                logf(LogLevel::Warn,
                     "防刷保护触发: 1 秒内已提交 ", submitStamps_.size(),
                     " 个份额，暂停提交并丢弃 ", remaining, " 个；当前难度 ",
                     job ? job->difficulty() : 0,
                     "。请检查矿池难度包是否生效！");
            }
            break;
        }

        const auto& share = shares[i];
        uint64_t id = nextId_++;
        nlohmann::json submit;
        if (loginDialect_) {
            nlohmann::json params = {
                {"id", sessionId_},
                {"job_id", share.jobId},
                {"nonce", nonceToHex(share.nonce)},
                {"result", share.hashHex}};
            submit = {
                {"id", id},
                {"jsonrpc", "2.0"},
                {"method", "submit"},
                {"params", params}};
        } else {
            submit = {
                {"id", id},
                {"jsonrpc", "2.0"},
                {"method", "mining.submit"},
                {"params", nlohmann::json::array(
                               {login_, share.jobId, nonceToHex(share.nonce), share.hashHex})}};
        }

        std::string error;
        if (!client_.sendLine(submit.dump(), error)) {
            logf(LogLevel::Warn, "提交份额失败: ", error);
            dropped_ += shares.size() - i;
            break;
        }

        submitStamps_.push_back(now);
        pending_[id] = PendingShare{share.jobId, share.nonce, share.difficulty};
        ++submitted_;
        logf(LogLevel::Info, "找到份额! nonce ", nonceToHex(share.nonce), " 难度 ",
             share.difficulty);

        while (pending_.size() > 128) {
            pending_.erase(pending_.begin());
        }
    }
}

void App::printStats() {
    uint64_t uptime = (nowMs() - startMs_) / 1000;
    auto job = miner_.currentJob();

    std::string jobText = "无任务";
    if (job) {
        jobText = "任务 " + job->id.substr(0, 8) + " 难度 " +
                  std::to_string(job->difficulty()) + " 高度 " +
                  std::to_string(job->height);
    }

    std::string cpuText;
    if (cpuLimiter_.enabled()) {
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer),
                      " | CPU %.1f%% (限制 %d%%, 占空比 %.0f%%)",
                      cpuLimiter_.systemPercent(), cfg_.cpuLimit,
                      cpuLimiter_.dutyPermille() / 10.0);
        cpuText = buffer;
    }

    logf(LogLevel::Info, formatHashrate(miner_.hashrate()), " | 累计 ",
         miner_.totalHashes(), " | 份额 ", accepted_.load(), " 接受 / ",
         rejected_.load(), " 拒绝 / ", submitted_.load(), " 提交 / ",
         dropped_.load(), " 丢弃", cpuText, " | ", jobText, " | 运行 ",
         formatDuration(uptime));
}

void App::sendJson(const nlohmann::json& message) {
    std::string error;
    if (!client_.sendLine(message.dump(), error)) {
        logf(LogLevel::Warn, "发送失败: ", error);
    }
}

bool App::sleepInterruptible(int seconds) {
    for (int i = 0; i < seconds * 10; ++i) {
        if (g_stop.load()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return !g_stop.load();
}

} // namespace wk
