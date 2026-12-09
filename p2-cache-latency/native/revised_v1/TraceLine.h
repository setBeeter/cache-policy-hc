#pragma once
// Standalone p2-revised-v1 types; original sources are archived, never included.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace latency_revision {
constexpr std::uint64_t kBlockBytes = 4096;
constexpr double kSimStepMs = 1.0;

struct BlockAccess {
    int target = 0;
    std::uint64_t original_line = 1; // one-based, never expanded-block sequence
    std::int64_t request_number = 0; // metadata, NOT a timestamp
    std::uint64_t sequence = 0;     // zero-based expanded-block sequence
    double time_ms() const { return static_cast<double>(sequence) * kSimStepMs; }
    std::uint64_t cycle() const { return original_line / 10000 + 1; }
};

inline void validate_access(const BlockAccess& access, double previous_ms) {
    if (access.original_line == 0 || access.sequence > 9007199254740991ULL ||
        !std::isfinite(access.time_ms()) || access.time_ms() < previous_ms) {
        throw std::invalid_argument("invalid or backwards synthetic access time/line");
    }
}

struct trace_line {
    int starting_block = 0;
    int size_of_blocks = 1;
    std::int64_t ignore = 0;
    std::int64_t request_number = 0;
    std::uint64_t access_count = 0; // snapshot count WHEN this request was observed
    double current_time = 0.0;     // synthetic milliseconds
    std::uint64_t original_line = 1;
    std::uint64_t block_sequence = 0;
};

struct AccessOutcome {
    bool hit = false;
    bool admitted = false; // a miss inserted an object, not a hit
    std::uint64_t evicted = 0;
};

struct CacheStats {
    std::uint64_t requests = 0;
    std::uint64_t hits = 0;
    std::uint64_t admissions = 0;
    std::uint64_t bypasses = 0;
    std::uint64_t evictions = 0;
    std::uint64_t max_resident_blocks = 0;
    void finish(const AccessOutcome& outcome, std::uint64_t resident_blocks) {
        ++requests;
        hits += outcome.hit ? 1 : 0;
        admissions += outcome.admitted ? 1 : 0;
        bypasses += (!outcome.hit && !outcome.admitted) ? 1 : 0;
        evictions += outcome.evicted;
        max_resident_blocks = (std::max)(max_resident_blocks, resident_blocks);
    }
};

inline void require_finite(double value, const char* what) {
    if (!std::isfinite(value)) throw std::runtime_error(what);
}
} // namespace latency_revision
