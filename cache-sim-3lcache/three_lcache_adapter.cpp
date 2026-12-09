#include "three_lcache_adapter.h"

#include "third_party/3L-Cache/3LCache/TLCache.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>

namespace tlcache_adapter {
namespace {

using Clock = std::chrono::steady_clock;

void set_parse_error(std::wstring& error,
                     std::uint64_t line_number,
                     const std::wstring& detail) {
    error = L"trace parse error at line " + std::to_wstring(line_number) +
            L": " + detail;
}

}  // namespace

bool run_trace(const std::filesystem::path& trace_path,
               std::uint64_t cache_size_bytes,
               RunStats& stats,
               std::wstring& error) {
    stats = RunStats{};
    stats.cache_size_bytes = cache_size_bytes;

    std::ifstream trace(trace_path);
    if (!trace.is_open()) {
        error = L"cannot open trace file: " + trace_path.wstring();
        return false;
    }

    TLCache::TLCacheCache cache;
    cache.setSize(cache_size_bytes);
    std::map<std::string, std::string> cache_params;
    cache_params["objective"] = "byte-miss-ratio";
    cache_params["num_threads"] = "1";
    cache.init_with_params(cache_params);

    // The full trace can contain millions of expanded block requests.  Keep
    // the Visual Studio console visibly alive while it runs; this is progress
    // output only and does not affect any cache decision.
    constexpr std::uint64_t kProgressInterval = 100000;
    std::cout << "3L-Cache started; dataset = " << trace_path.u8string()
              << "; cache_size_bytes = " << cache_size_bytes
              << "; block_size_bytes = " << kBlockSizeBytes << std::endl;

    const auto run_start = Clock::now();
    std::uint64_t line_number = 0;
    std::int64_t starting_block = 0;
    std::int64_t size_of_blocks = 0;
    std::int64_t ignore = 0;
    std::int64_t request_number = 0;

    while (true) {
        if (!(trace >> starting_block >> size_of_blocks >> ignore >> request_number)) {
            if (trace.eof()) {
                break;
            }
            set_parse_error(error, line_number + 1,
                            L"expected four integer fields");
            return false;
        }
        ++line_number;

        // The fourth field is retained for trace compatibility but is not a
        // cache decision input in the whc program.  The sequence passed to
        // SimpleRequest is the global expanded-block sequence instead.
        (void)ignore;
        (void)request_number;

        for (std::int64_t offset = 0; offset < size_of_blocks; ++offset) {
            if (stats.total_requests ==
                (std::numeric_limits<std::uint64_t>::max)()) {
                error = L"expanded trace contains more than UINT64_MAX block requests";
                return false;
            }

            const std::uint64_t global_sequence = stats.total_requests;
            const std::int64_t object_id = starting_block + offset;
            SimpleRequest request(static_cast<std::int64_t>(global_sequence),
                                  object_id,
                                  static_cast<std::int64_t>(kBlockSizeBytes));

            const bool hit = cache.lookup(request);
            ++stats.total_requests;
            if (stats.total_requests % kProgressInterval == 0) {
                std::cout << "processed_blocks = " << stats.total_requests
                          << "; trace_lines = " << line_number << std::endl;
            }
            if (hit) {
                ++stats.hit_count;
                continue;
            }

            ++stats.miss_count;

            // TLCacheCache uses byte capacity.  Make room for one 4096-byte
            // object without converting the user-provided byte capacity to a
            // block count.  A sub-block cache therefore records misses and
            // lets the upstream admit() reject the object.
            const auto eviction_start = Clock::now();
            while (cache.getSize() >= kBlockSizeBytes &&
                   cache.getCurrentSize() > cache.getSize() - kBlockSizeBytes) {
                if (cache.getCurrentSize() == 0) {
                    break;
                }
                const std::uint64_t size_before = cache.getCurrentSize();
                cache.evict();
                ++stats.eviction_count;
                if (cache.getCurrentSize() >= size_before) {
                    error = L"3L-Cache eviction did not reduce occupied bytes";
                    return false;
                }
            }
            stats.eviction_time_seconds +=
                std::chrono::duration<double>(Clock::now() - eviction_start).count();

            cache.admit(request);
        }
    }

    stats.trace_lines = line_number;
    stats.training_time_seconds = cache.training_time;
    stats.inference_time_seconds = cache.inference_time;
    stats.training_samples_generated = cache.training_samples_generated;
    stats.training_invocations = cache.training_invocations;
    stats.prediction_batches = cache.prediction_batches;
    stats.model_trained = cache.booster != nullptr;
    stats.total_runtime_seconds =
        std::chrono::duration<double>(Clock::now() - run_start).count();

    if (stats.total_requests != 0) {
        const long double requests =
            static_cast<long double>(stats.total_requests);
        const long double misses = static_cast<long double>(stats.miss_count);
        stats.hit_ratio = static_cast<double>(
            static_cast<long double>(stats.hit_count) / requests);
        stats.object_miss_ratio = static_cast<double>(misses / requests);
        // Every expanded object is exactly one 4096-byte block, so this is
        // mathematically equal to object_miss_ratio but is reported
        // separately for the requested byte metric.
        stats.byte_miss_ratio = static_cast<double>(
            misses * static_cast<long double>(kBlockSizeBytes) /
            (requests * static_cast<long double>(kBlockSizeBytes)));
    }
    if (stats.total_runtime_seconds > 0.0) {
        stats.qps = static_cast<double>(stats.total_requests) /
                    stats.total_runtime_seconds;
    }

    std::cout << "3L-Cache trace processing complete." << std::endl;
    return true;
}

}  // namespace tlcache_adapter
