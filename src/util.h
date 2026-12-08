#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace wk {

using Bytes = std::vector<uint8_t>;

// Set by Ctrl+C handler and by the self-test harness.
extern std::atomic<bool> g_stop;

std::string toHex(const void* data, size_t len);
std::string toHex(const Bytes& data);
// 按 nonce 在 blob 中的实际内存字节序（Windows x64 为小端）编码为 8 位 hex。
std::string nonceToHex(uint32_t nonce);
bool fromHex(const std::string& hex, Bytes& out);

uint64_t nowMs();
std::string formatDuration(uint64_t seconds);
std::string formatHashrate(double hashesPerSecond);

// Locate the 4-byte nonce inside a Monero block hashing blob.
// Standard blobs put it at offset 39 (version, timestamp, prev_id before it).
size_t nonceOffset(const Bytes& blob);

// True when the 256-bit little-endian hash meets the compact 32-bit pool target.
bool meetsTarget(const uint8_t hash[32], uint64_t target32);
uint64_t difficultyFromTarget(uint64_t target32);
uint64_t targetFromDifficulty(uint64_t difficulty);

// Monero/CryptoNote pools send the target as little-endian hex bytes, e.g.
// difficulty 75000 -> target 0x0000dfb2 -> wire string "b2df0000".
// `littleEndian=false` is only for Bitcoin-style mining.set_target messages.
// Returns 0 when the text is not a valid target.
uint64_t targetFromPoolHex(const std::string& hex, bool littleEndian = true);
// Encode a compact target back to the 8-character little-endian wire format.
std::string poolHexFromTarget(uint64_t target32);

// Number of physical CPU cores (falls back to hardware_concurrency()).
int physicalCoreCount();

// A synthetic 76-byte block hashing blob used by benchmark/self-test.
Bytes makeTestBlob(uint64_t timestamp);

enum class LogLevel { Debug = 0, Info = 1, Warn = 2, Error = 3 };

void setLogLevel(LogLevel level);
LogLevel logLevel();
void logMessage(LogLevel level, const std::string& message);

template <typename... Args>
void logf(LogLevel level, const Args&... args) {
    if (level < logLevel()) {
        return;
    }
    std::ostringstream os;
    (os << ... << args);
    logMessage(level, os.str());
}

} // namespace wk
