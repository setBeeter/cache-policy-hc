#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace tlcache_adapter {

inline constexpr std::uint64_t kBlockSizeBytes = 4096;

struct RunStats {
    std::uint64_t cache_size_bytes = 0;
    std::uint64_t total_requests = 0;
    std::uint64_t hit_count = 0;
    std::uint64_t miss_count = 0;
    std::uint64_t eviction_count = 0;
    std::uint64_t trace_lines = 0;
    double training_time_seconds = 0.0;
    double inference_time_seconds = 0.0;
    double eviction_time_seconds = 0.0;
    double total_runtime_seconds = 0.0;
    double hit_ratio = 0.0;
    double object_miss_ratio = 0.0;
    double byte_miss_ratio = 0.0;
    double qps = 0.0;
    std::uint64_t training_samples_generated = 0;
    std::uint64_t training_invocations = 0;
    std::uint64_t prediction_batches = 0;
    bool model_trained = false;
};

// Read the Project1 four-column trace, expand each record to block requests,
// and drive the upstream TLCacheCache directly.  The error string is wide so
// a Chinese Windows path can be reported without lossy code-page conversion.
bool run_trace(const std::filesystem::path& trace_path,
               std::uint64_t cache_size_bytes,
               RunStats& stats,
               std::wstring& error);

}  // namespace tlcache_adapter
