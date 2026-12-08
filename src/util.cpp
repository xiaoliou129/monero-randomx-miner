#include "util.h"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace wk {

std::atomic<bool> g_stop{false};

namespace {

std::atomic<LogLevel> g_level{LogLevel::Info};
std::mutex g_logMutex;

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

const char* levelTag(LogLevel level) {
    switch (level) {
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info: return "INFO";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}

} // namespace

std::string toHex(const void* data, size_t len) {
    static const char digits[] = "0123456789abcdef";
    const uint8_t* p = static_cast<const uint8_t*>(data);
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = digits[p[i] >> 4];
        out[i * 2 + 1] = digits[p[i] & 0x0f];
    }
    return out;
}

std::string toHex(const Bytes& data) {
    return toHex(data.data(), data.size());
}

std::string nonceToHex(uint32_t nonce) {
    uint8_t bytes[sizeof(nonce)];
    std::memcpy(bytes, &nonce, sizeof(bytes));
    return toHex(bytes, sizeof(bytes));
}

bool fromHex(const std::string& hex, Bytes& out) {
    size_t start = 0;
    if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
        start = 2;
    }
    if ((hex.size() - start) % 2 != 0) {
        return false;
    }
    out.clear();
    out.reserve((hex.size() - start) / 2);
    for (size_t i = start; i < hex.size(); i += 2) {
        int hi = hexValue(hex[i]);
        int lo = hexValue(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            out.clear();
            return false;
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

uint64_t nowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

std::string formatDuration(uint64_t seconds) {
    uint64_t h = seconds / 3600;
    uint64_t m = (seconds % 3600) / 60;
    uint64_t s = seconds % 60;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02llu:%02llu:%02llu",
                  static_cast<unsigned long long>(h),
                  static_cast<unsigned long long>(m),
                  static_cast<unsigned long long>(s));
    return buf;
}

std::string formatHashrate(double hps) {
    std::ostringstream os;
    os.setf(std::ios::fixed);
    if (hps >= 1000000.0) {
        os << std::setprecision(2) << (hps / 1000000.0) << " MH/s";
    } else if (hps >= 1000.0) {
        os << std::setprecision(2) << (hps / 1000.0) << " kH/s";
    } else {
        os << std::setprecision(1) << hps << " H/s";
    }
    return os.str();
}

size_t nonceOffset(const Bytes& blob) {
    size_t pos = 0;
    uint64_t value = 0;

    auto readVarint = [&](uint64_t& v) -> bool {
        v = 0;
        int shift = 0;
        while (pos < blob.size() && shift < 64) {
            uint8_t c = blob[pos++];
            v |= static_cast<uint64_t>(c & 0x7f) << shift;
            if ((c & 0x80) == 0) {
                return true;
            }
            shift += 7;
        }
        return false;
    };

    // Monero block header: major_version, minor_version, timestamp, prev_id, nonce.
    if (!readVarint(value)) return 39; // major
    if (!readVarint(value)) return 39; // minor
    if (!readVarint(value)) return 39; // timestamp
    if (pos + 32 > blob.size()) return 39;
    pos += 32; // prev_id
    if (pos + 4 > blob.size()) return 39;
    return pos;
}

bool meetsTarget(const uint8_t hash[32], uint64_t target32) {
    // target256 = target32 << 224, so only the most significant limb matters.
    // Windows x64 为小端，直接读哈希最高 8 字节即为最高 64 位。
    uint64_t hi = 0;
    std::memcpy(&hi, hash + 24, sizeof(hi));
    return hi < (target32 << 32);
}

uint64_t difficultyFromTarget(uint64_t target32) {
    if (target32 == 0) return 0;
    return 0xFFFFFFFFull / target32;
}

uint64_t targetFromDifficulty(uint64_t difficulty) {
    if (difficulty == 0) return 0xFFFFFFFFull;
    return 0xFFFFFFFFull / difficulty;
}

uint64_t targetFromPoolHex(const std::string& text, bool littleEndian) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    if (end - begin >= 2 && text[begin] == '0' &&
        (text[begin + 1] == 'x' || text[begin + 1] == 'X')) {
        begin += 2;
    }

    std::string hex = text.substr(begin, end - begin);
    if (hex.empty()) return 0;
    if (hex.size() % 2 != 0) hex.insert(hex.begin(), '0');
    if (hex.size() > 16) hex.resize(16); // compact 32-bit target only

    uint64_t value = 0;
    for (size_t i = 0; i < hex.size() / 2; ++i) {
        int hi = hexValue(hex[i * 2]);
        int lo = hexValue(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return 0;
        uint64_t byte = static_cast<uint64_t>((hi << 4) | lo);
        if (littleEndian) {
            value |= byte << (8 * i);
        } else {
            value = (value << 8) | byte;
        }
    }

    // 64-bit targets are reduced to their most significant 32 bits.
    if (value > 0xFFFFFFFFull) value >>= 32;
    return value;
}

std::string poolHexFromTarget(uint64_t target32) {
    char bigEndian[9];
    std::snprintf(bigEndian, sizeof(bigEndian), "%08llx",
                  static_cast<unsigned long long>(target32 & 0xFFFFFFFFull));
    std::string out;
    out.reserve(8);
    for (int i = 3; i >= 0; --i) {
        out.push_back(bigEndian[i * 2]);
        out.push_back(bigEndian[i * 2 + 1]);
    }
    return out;
}

int physicalCoreCount() {
#ifdef _WIN32
    DWORD length = 0;
    GetLogicalProcessorInformation(nullptr, &length);
    if (length == 0) {
        unsigned n = std::thread::hardware_concurrency();
        return n == 0 ? 1 : static_cast<int>(n);
    }
    std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> entries(
        length / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
    if (!GetLogicalProcessorInformation(entries.data(), &length)) {
        unsigned n = std::thread::hardware_concurrency();
        return n == 0 ? 1 : static_cast<int>(n);
    }
    int count = 0;
    for (const auto& entry : entries) {
        if (entry.Relationship == RelationProcessorCore) {
            ++count;
        }
    }
    if (count > 0) return count;
#endif
    unsigned n = std::thread::hardware_concurrency();
    return n == 0 ? 1 : static_cast<int>(n);
}

Bytes makeTestBlob(uint64_t timestamp) {
    Bytes blob;
    blob.push_back(0x10); // major_version 16
    blob.push_back(0x10); // minor_version 16

    // timestamp as varint
    uint64_t ts = timestamp;
    while (ts >= 0x80) {
        blob.push_back(static_cast<uint8_t>((ts & 0x7f) | 0x80));
        ts >>= 7;
    }
    blob.push_back(static_cast<uint8_t>(ts));

    blob.insert(blob.end(), 32, 0x00); // prev_id
    blob.insert(blob.end(), 4, 0x00);  // nonce
    blob.insert(blob.end(), 32, 0x00); // tx merkle root
    blob.insert(blob.end(), 1, 0x00);  // trailing byte, matches pool blob size
    return blob;
}

void setLogLevel(LogLevel level) {
    g_level.store(level);
}

LogLevel logLevel() {
    return g_level.load();
}

void logMessage(LogLevel level, const std::string& message) {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char stamp[16];
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);

    std::lock_guard<std::mutex> lock(g_logMutex);
    std::ostream& os = (level >= LogLevel::Warn) ? std::cerr : std::cout;
    os << '[' << stamp << "] [" << levelTag(level) << "] " << message << '\n';
    os.flush();
}

} // namespace wk
