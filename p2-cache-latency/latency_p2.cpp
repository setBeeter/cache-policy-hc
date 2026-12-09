#include "benchmark_io.h"
#include "native/ihc.h"
#include "third_party/3L-Cache/3LCache/TLCache.h"
#include "native/revised_v1/score.h"
// 【仅 SCORE 时延副本优化】另加 score-inc；旧 score 及其他算法路径不变。
#include "native/score_incremental_v1/score_incremental.h"
#include "native/revised_v1/TDC.h"
#include "native/revised_v1/tiercache.h"
// 【LRU/LFU 时延副本接入】复用本地复制源码；其它算法实现和计时插桩不改。
#include "native/baselines_v1/baseline_adapter.h"

#include <LightGBM/c_api.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::int64_t kBlockSizeBytes = 4096;
constexpr std::uint64_t kBatchSize = 8192;
constexpr std::uint64_t kSampleStride = 256;
constexpr std::uint64_t kMinimumRepeatCount = 5;

const std::filesystem::path kDefaultOutputRoot = std::filesystem::path("res") / "p2_latency_v3";
constexpr const char* kSchemaVersion = "p2-latency-v3";
constexpr const char* kCsvHeader =
    "schema_version,run_id,algorithm,implementation_version,capacity_blocks,capacity_bytes,"
    "repetition,requests,sampled_requests,total_ns,mean_ns,sampled_p50_ns,sampled_p95_ns,sampled_p99_ns,"
    "sampled_max_ns,qps,hits,misses,admissions,bypasses,evictions,max_resident_blocks,"
    "metadata_persistent_lower_bound_bytes,metadata_peak_bytes,eviction_ns,training_ns,inference_ns";

enum class Algorithm { IHC, ThreeLCache, Score, CacheTier, Tdc, ScoreIncremental, Lru, Lfu };

struct TraceRow {
    std::uint64_t original_line = 0;
    std::uint64_t first_sequence = 0;
    std::int64_t starting_block = 0;
    std::int64_t size_of_blocks = 0;
    std::int64_t ignore = 0;
    std::int64_t request_number = 0;
};
struct LoadedTrace {
    // Expanded block IDs and the boundaries of the original I/O rows.
    std::vector<std::int32_t> requests;
    std::vector<TraceRow> rows; // original-row metadata, not precomputed algorithm state
};

struct RunResult {
    std::uint64_t requests = 0;
    std::uint64_t sampled_requests = 0;
    std::vector<double> sampled_request_ns; // original observation order, not pooled/sorted
    double total_ns = 0.0;
    std::optional<latency_revision::CacheStats> cache_stats;
    std::optional<double> metadata_lower_bound_bytes;
    double mean_ns = 0.0;
    double p50_ns = 0.0;
    double p95_ns = 0.0;
    double p99_ns = 0.0;
    double max_ns = 0.0;
    double qps = 0.0;
    double eviction_ns = 0.0;
    double training_ns = 0.0;
    double inference_ns = 0.0;
};

struct RawRunStats {
    std::uint64_t requests = 0;
    double total_ns = 0.0;
    double eviction_ns = 0.0;
    double training_ns = 0.0;
    double inference_ns = 0.0;
    std::vector<double> sampled_request_ns;
    std::optional<latency_revision::CacheStats> cache_stats;
    std::optional<double> metadata_lower_bound_bytes;
};

class NullBuffer final : public std::streambuf {
protected:
    int_type overflow(int_type ch) override {
        return traits_type::not_eof(ch);
    }
};

class ScopedNativeOutputSilence final {
public:
    ScopedNativeOutputSilence()
        : old_cout_(std::cout.rdbuf(&null_buffer_)),
          old_cerr_(std::cerr.rdbuf(&null_buffer_)),
          old_clog_(std::clog.rdbuf(&null_buffer_)) {}

    ScopedNativeOutputSilence(const ScopedNativeOutputSilence&) = delete;
    ScopedNativeOutputSilence& operator=(const ScopedNativeOutputSilence&) = delete;

    ~ScopedNativeOutputSilence() {
        std::cout.rdbuf(old_cout_);
        std::cerr.rdbuf(old_cerr_);
        std::clog.rdbuf(old_clog_);
    }

private:
    NullBuffer null_buffer_;
    std::streambuf* old_cout_;
    std::streambuf* old_cerr_;
    std::streambuf* old_clog_;
};

double elapsed_ns(const Clock::time_point begin, const Clock::time_point end) {
    return std::chrono::duration<double, std::nano>(end - begin).count();
}

std::string algorithm_name(const Algorithm algorithm) {
    switch (algorithm) {
    case Algorithm::IHC: return "IHC";
    case Algorithm::ThreeLCache: return "3L-Cache";
    case Algorithm::Score: return "NWHCC-SCORE";
    case Algorithm::ScoreIncremental: return "NWHCC-SCORE-INC";
    case Algorithm::CacheTier: return "CacheTier";
    case Algorithm::Tdc: return "TDC";
    case Algorithm::Lru: return "LRU";
    case Algorithm::Lfu: return "LFU";
    }
    throw std::logic_error("unknown algorithm");
}
std::string implementation_version(const Algorithm algorithm) {
    switch (algorithm) {
    case Algorithm::IHC: return ihc::kImplementationVersion;
    case Algorithm::ThreeLCache: return "existing-3lcache-copy-unchanged";
    case Algorithm::ScoreIncremental: return "p2-score-inc-v1";
    case Algorithm::Lru: return "p2-lru-copy-v1";
    case Algorithm::Lfu: return "p2-lfu-cpp-copy-v1";
    default: return "p2-revised-v1";
    }
}
std::optional<Algorithm> parse_algorithm(const std::string& mode) {
    if (mode == "ihc") return Algorithm::IHC;
    if (mode == "3lcache") return Algorithm::ThreeLCache;
    if (mode == "score" || mode == "nwhcc") return Algorithm::Score;
    if (mode == "score-inc" || mode == "nwhcc-inc") return Algorithm::ScoreIncremental;
    if (mode == "cachetier" || mode == "tiercache") return Algorithm::CacheTier;
    if (mode == "tdc") return Algorithm::Tdc;
    if (mode == "lru") return Algorithm::Lru;
    if (mode == "lfu") return Algorithm::Lfu;
    return std::nullopt; // no ISCORE, TDC2, LFUDA or WTinyLFU aliases
}

bool is_baseline_algorithm(Algorithm algorithm) {
    return algorithm == Algorithm::Lru || algorithm == Algorithm::Lfu;
}
class RunProgress final {
public:
    RunProgress(std::ostream& output,
                const std::uint64_t repetition,
                const std::uint64_t repeat_count,
                const std::uint64_t request_count)
        : output_(output),
          repetition_(repetition),
          repeat_count_(repeat_count),
          request_count_(request_count),
          wall_begin_(Clock::now()) {
        prefix() << "Starting a cold-cache run." << std::endl;
    }

    // Call only after closing a measured batch and before starting the next one.
    void update(const std::uint64_t processed_requests) {
        if (request_count_ == 0) {
            return;
        }
        const double percentage = processed_requests == request_count_
            ? 100.0
            : 100.0 * static_cast<double>(processed_requests) /
                static_cast<double>(request_count_);
        if (percentage < next_percentage_) {
            return;
        }

        const double wall_seconds = elapsed_ns(wall_begin_, Clock::now()) / 1.0e9;
        prefix() << std::fixed << std::setprecision(1) << percentage << "% ("
                 << processed_requests << '/' << request_count_ << " requests), wall="
                 << std::setprecision(3) << wall_seconds << " s" << std::endl;
        next_percentage_ = 10.0 * (std::floor(percentage / 10.0) + 1.0);
    }

    void finish(const RunResult& result) {
        const double wall_seconds = elapsed_ns(wall_begin_, Clock::now()) / 1.0e9;
        prefix() << "Complete: mean=" << std::fixed << std::setprecision(3)
                 << result.mean_ns << " ns, sampled_P99=" << result.p99_ns
                 << " ns, QPS=" << result.qps << ", wall=" << wall_seconds
                 << " s, measured_total=" << result.total_ns / 1.0e9 << " s" << std::endl;
    }

private:
    std::ostream& prefix() {
        return output_ << "[Run " << repetition_ << '/' << repeat_count_ << "] ";
    }

    std::ostream& output_;
    std::uint64_t repetition_;
    std::uint64_t repeat_count_;
    std::uint64_t request_count_;
    Clock::time_point wall_begin_;
    double next_percentage_ = 10.0;
};

bool is_sampled(const std::uint64_t sequence, const std::uint64_t request_count) {
    return sequence % kSampleStride == 0 || sequence + 1 == request_count;
}

double quantile(std::vector<double>& values, const double probability) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const double position = probability * static_cast<double>(values.size());
    const std::size_t index = position <= 1.0
        ? 0
        : std::min(values.size() - 1,
                   static_cast<std::size_t>(std::ceil(position)) - 1);
    return values[index];
}

RunResult finalize_run(RawRunStats raw) {
    RunResult result;
    result.requests = raw.requests;
    result.sampled_requests = raw.sampled_request_ns.size();
    result.sampled_request_ns = raw.sampled_request_ns; // save raw samples outside timed batches
    result.total_ns = raw.total_ns;
    result.cache_stats = raw.cache_stats;
    result.metadata_lower_bound_bytes = raw.metadata_lower_bound_bytes;
    if (raw.requests != 0) {
        if (!(raw.total_ns > 0.0)) throw std::runtime_error("non-positive measured duration");
        result.mean_ns = raw.total_ns / static_cast<double>(raw.requests);
        result.qps = 1.0e9 / result.mean_ns;
    }
    result.p50_ns = quantile(raw.sampled_request_ns, 0.50);
    result.p95_ns = quantile(raw.sampled_request_ns, 0.95);
    result.p99_ns = quantile(raw.sampled_request_ns, 0.99);
    if (!raw.sampled_request_ns.empty()) {
        result.max_ns = *std::max_element(raw.sampled_request_ns.begin(),
                                          raw.sampled_request_ns.end());
    }
    result.eviction_ns = raw.eviction_ns;
    result.training_ns = raw.training_ns;
    result.inference_ns = raw.inference_ns;
    return result;
}

bool checked_last_object_id(const std::int64_t starting_block,
                            const std::int64_t size_of_blocks,
                            std::int64_t& last_object_id) {
    if (size_of_blocks <= 0 ||
        starting_block < static_cast<std::int64_t>((std::numeric_limits<int>::min)()) ||
        starting_block > static_cast<std::int64_t>((std::numeric_limits<int>::max)())) {
        return false;
    }
    const std::int64_t available =
        static_cast<std::int64_t>((std::numeric_limits<int>::max)()) - starting_block + 1;
    if (size_of_blocks > available) {
        return false;
    }
    last_object_id = starting_block + size_of_blocks - 1;
    return true;
}

LoadedTrace parse_trace_requests(const std::string& bytes) {
    std::istringstream trace(bytes);
    LoadedTrace loaded;
    std::string line;
    std::uint64_t line_number = 0;
    while (std::getline(trace, line)) {
        ++line_number;
        std::istringstream fields(line);
        TraceRow row;
        row.original_line = line_number;
        row.first_sequence = loaded.requests.size();
        std::string extra;
        if (!(fields >> row.starting_block >> row.size_of_blocks >>
              row.ignore >> row.request_number) || (fields >> extra)) {
            throw std::runtime_error("trace parse error at line " + std::to_string(line_number) +
                                     ": expected exactly four integer fields");
        }
        std::int64_t last_id = 0;
        if (!checked_last_object_id(row.starting_block, row.size_of_blocks, last_id))
            throw std::runtime_error("trace block range error at line " + std::to_string(line_number));
        loaded.rows.push_back(row);
        for (std::int64_t offset = 0; offset < row.size_of_blocks; ++offset)
            loaded.requests.push_back(static_cast<std::int32_t>(row.starting_block + offset));
    }
    if (loaded.requests.empty()) throw std::runtime_error("trace expanded to zero requests");
    return loaded;
}

std::string synthetic_smoke_trace() {
    std::ostringstream text;
    for (int row = 0; row < 300; ++row)
        text << row % 12 << ' ' << 1 + row % 3 << " 0 " << 100000 + row << '\n';
    return text.str(); // 600 block requests; no P2 file is opened
}

RawRunStats run_ihc(const LoadedTrace& trace, std::size_t capacity_blocks,
                    RunProgress& progress) {
    ihc::Cache cache(ihc::Config{capacity_blocks});

    RawRunStats raw;
    raw.requests = trace.requests.size();
    raw.sampled_request_ns.reserve(raw.requests / kSampleStride + 2);

    auto batch_begin = Clock::now();
    for (const auto& row : trace.rows) {
        const auto start = row.first_sequence;
        const auto blocks = static_cast<ihc::Count>(row.size_of_blocks);
        const auto end = start + blocks;
        for (auto sequence = start; sequence < end; ++sequence) {
            const auto process_request = [&]() {
                if (sequence == start) {
                    cache.begin_io(static_cast<ihc::Block>(row.starting_block), blocks);
                }
                cache.access_block(static_cast<ihc::Block>(trace.requests[sequence]));
                if (sequence + 1 == end) cache.end_io();
            };

            if (is_sampled(sequence, raw.requests)) {
                const auto sample_begin = Clock::now();
                process_request();
                raw.sampled_request_ns.push_back(elapsed_ns(sample_begin, Clock::now()));
            } else {
                process_request();
            }

            if ((sequence + 1) % kBatchSize == 0 || sequence + 1 == raw.requests) {
                raw.total_ns += elapsed_ns(batch_begin, Clock::now());
                progress.update(sequence + 1);
                batch_begin = Clock::now();
            }
        }
    }

    const auto& stats = cache.stats();
    // The published IHC admits every miss, so its resident size never decreases.
    raw.cache_stats = latency_revision::CacheStats{
        stats.block_access_count, stats.real_hit, stats.miss, 0,
        stats.evict_hot + stats.evict_warm, cache.hot_size() + cache.warm_size()};
    return raw;
}

void release_tlcache_resources(TLCache::TLCacheCache& cache) noexcept {
    if (cache.booster != nullptr) {
        LGBM_BoosterFree(cache.booster);
        cache.booster = nullptr;
    }

    delete cache.training_data;
    cache.training_data = nullptr;

    std::free(cache.evcition_distribution);
    cache.evcition_distribution = nullptr;
    std::free(cache.object_distribution_n_eviction);
    cache.object_distribution_n_eviction = nullptr;

    // The native implementation can temporarily share MetaExtra pointers
    // between in_cache and out_cache. Deduplicate before releasing survivors.
    std::unordered_set<TLCache::MetaExtra*> released;
    const auto release_queue = [&released](TLCache::CacheUpdateQueue& queue) {
        for (auto& meta : queue.metas) {
            if (meta._extra != nullptr && released.insert(meta._extra).second) {
                delete meta._extra;
            }
            meta._extra = nullptr;
        }
    };
    release_queue(cache.in_cache);
    release_queue(cache.out_cache);
}

class ScopedTLCacheCleanup final {
public:
    explicit ScopedTLCacheCleanup(TLCache::TLCacheCache& cache) : cache_(cache) {}

    ScopedTLCacheCleanup(const ScopedTLCacheCleanup&) = delete;
    ScopedTLCacheCleanup& operator=(const ScopedTLCacheCleanup&) = delete;

    ~ScopedTLCacheCleanup() {
        release_tlcache_resources(cache_);
    }

private:
    TLCache::TLCacheCache& cache_;
};

RawRunStats run_3lcache(const std::vector<std::int32_t>& requests,
                        const std::uint64_t capacity_bytes,
                        RunProgress& progress) {
    ScopedNativeOutputSilence silence;
    TLCache::TLCacheCache cache;
    cache.training_data = nullptr;
    ScopedTLCacheCleanup cleanup(cache);
    cache.setSize(capacity_bytes);
    cache.init_with_params({
        {"objective", "byte-miss-ratio"},
        {"num_threads", "1"},
    });

    RawRunStats raw;
    raw.requests = requests.size();
    raw.sampled_request_ns.reserve(requests.size() / kSampleStride + 2);

    auto batch_begin = Clock::now();
    for (std::uint64_t sequence = 0; sequence < requests.size(); ++sequence) {
        const bool sample = is_sampled(sequence, requests.size());
        const auto process_request = [&]() {
            SimpleRequest request(
                static_cast<std::int64_t>(sequence),
                static_cast<std::int64_t>(requests[sequence]),
                kBlockSizeBytes);

            const bool hit = cache.lookup(request);
            if (hit) {
                return;
            }

            const auto eviction_begin = Clock::now();
            while (cache.getSize() >= static_cast<std::uint64_t>(kBlockSizeBytes) &&
                   cache.getCurrentSize() >
                       cache.getSize() - static_cast<std::uint64_t>(kBlockSizeBytes)) {
                if (cache.getCurrentSize() == 0) {
                    break;
                }

                const std::uint64_t size_before = cache.getCurrentSize();
                cache.evict();
                if (cache.getCurrentSize() >= size_before) {
                    throw std::runtime_error(
                        "3L-Cache eviction did not reduce occupied bytes");
                }
            }
            raw.eviction_ns += elapsed_ns(eviction_begin, Clock::now());
            cache.admit(request);
        };

        if (sample) {
            const auto sample_begin = Clock::now();
            process_request();
            raw.sampled_request_ns.push_back(elapsed_ns(sample_begin, Clock::now()));
        } else {
            process_request();
        }

        if ((sequence + 1) % kBatchSize == 0 || sequence + 1 == requests.size()) {
            const auto batch_end = Clock::now();
            raw.total_ns += elapsed_ns(batch_begin, batch_end);
            progress.update(sequence + 1);
            // Keep the native lookup/miss path timed, but exclude progress I/O.
            batch_begin = Clock::now();
        }
    }

    raw.training_ns = cache.training_time * 1.0e9;
    raw.inference_ns = cache.inference_time * 1.0e9;
    return raw;
}

latency_revision::BlockAccess access_at(const LoadedTrace& trace, std::uint64_t sequence,
                                       std::size_t& row_index) {
    while (row_index + 1 < trace.rows.size() &&
           trace.rows[row_index + 1].first_sequence <= sequence) ++row_index;
    const auto& row = trace.rows.at(row_index);
    return latency_revision::BlockAccess{static_cast<int>(trace.requests.at(sequence)),
        row.original_line, row.request_number, sequence};
}

template<class Cache>
RawRunStats run_revised_cache(const LoadedTrace& trace, Cache& cache, RunProgress& progress) {
    RawRunStats raw;
    raw.requests = trace.requests.size();
    raw.sampled_request_ns.reserve(trace.requests.size() / kSampleStride + 2);
    std::size_t row_index = 0;
    auto batch_begin = Clock::now();
    for (std::uint64_t sequence = 0; sequence < trace.requests.size(); ++sequence) {
        const auto process_request = [&]() {
            cache.get(access_at(trace, sequence, row_index));
        };
        if (is_sampled(sequence, trace.requests.size())) {
            const auto sample_begin = Clock::now();
            process_request();
            raw.sampled_request_ns.push_back(elapsed_ns(sample_begin, Clock::now()));
        } else {
            process_request();
        }
        if ((sequence + 1) % kBatchSize == 0 || sequence + 1 == trace.requests.size()) {
            const auto batch_end = Clock::now();
            raw.total_ns += elapsed_ns(batch_begin, batch_end);
            progress.update(sequence + 1);
            batch_begin = Clock::now();
        }
    }
    raw.cache_stats = cache.stats();
    raw.metadata_lower_bound_bytes = static_cast<double>(cache.metadata_bytes_lower_bound());
    return raw; // metadata inspection is outside measured batches, state updates are NOT
}

RawRunStats run_algorithm(Algorithm algorithm, const LoadedTrace& trace,
                         std::uint64_t blocks, RunProgress& progress) {
    switch (algorithm) {
    case Algorithm::IHC:
        return run_ihc(trace, static_cast<std::size_t>(blocks), progress);
    case Algorithm::ThreeLCache:
        return run_3lcache(trace.requests, blocks * kBlockSizeBytes, progress);
    case Algorithm::Score: {
        latency_revision::SCORECache cache(blocks, "P2");
        return run_revised_cache(trace, cache, progress);
    }
    case Algorithm::ScoreIncremental: {
        // 【原因】避免全历史重复重放；复用同一批量计时驱动，所有维护仍计时。
        latency_revision::SCOREIncrementalCache cache(blocks, "P2");
        return run_revised_cache(trace, cache, progress);
    }
    case Algorithm::CacheTier: {
        latency_revision::CephTierCache cache(blocks * kBlockSizeBytes, "P2");
        return run_revised_cache(trace, cache, progress);
    }
    case Algorithm::Tdc: {
        latency_revision::TDCCache cache(blocks, "P2");
        return run_revised_cache(trace, cache, progress);
    }
    case Algorithm::Lru: {
        latency_baselines::LRUBenchmarkCache cache(blocks);
        return run_revised_cache(trace, cache, progress);
    }
    case Algorithm::Lfu: {
        latency_baselines::LFUBenchmarkCache cache(blocks);
        return run_revised_cache(trace, cache, progress);
    }
    }
    throw std::logic_error("unknown runner");
}

double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t middle = values.size() / 2;
    return values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) / 2.0;
}

RunResult summarize_repetitions(const std::vector<RunResult>& repetitions) {
    RunResult summary;
    if (repetitions.empty()) {
        return summary;
    }
    summary.requests = repetitions.front().requests;
    summary.sampled_requests = repetitions.front().sampled_requests;

    const auto collect = [&repetitions](const auto member) {
        std::vector<double> values;
        values.reserve(repetitions.size());
        for (const auto& repetition : repetitions) {
            values.push_back(repetition.*member);
        }
        return median(std::move(values));
    };

    summary.total_ns = collect(&RunResult::total_ns);
    summary.mean_ns = collect(&RunResult::mean_ns);
    summary.p50_ns = collect(&RunResult::p50_ns);
    summary.p95_ns = collect(&RunResult::p95_ns);
    summary.p99_ns = collect(&RunResult::p99_ns);
    summary.max_ns = collect(&RunResult::max_ns);
    summary.qps = collect(&RunResult::qps);
    summary.eviction_ns = collect(&RunResult::eviction_ns);
    summary.training_ns = collect(&RunResult::training_ns);
    summary.inference_ns = collect(&RunResult::inference_ns);
    summary.cache_stats = repetitions.front().cache_stats;
    for (const auto& run : repetitions) {
        if (run.requests != summary.requests || run.sampled_requests != summary.sampled_requests ||
            run.cache_stats.has_value() != summary.cache_stats.has_value())
            throw std::runtime_error("inconsistent repetition configuration");
        if (run.cache_stats) {
            const auto& a = *run.cache_stats;
            const auto& b = *summary.cache_stats;
            if (a.requests != b.requests || a.hits != b.hits || a.admissions != b.admissions ||
                a.bypasses != b.bypasses || a.evictions != b.evictions ||
                a.max_resident_blocks != b.max_resident_blocks)
                throw std::runtime_error("revised algorithm decisions changed between cold runs");
        }
    }
    if (repetitions.front().metadata_lower_bound_bytes) {
        std::vector<double> bytes;
        for (const auto& run : repetitions) {
            if (!run.metadata_lower_bound_bytes)
                throw std::runtime_error("missing repetition metadata estimate");
            bytes.push_back(*run.metadata_lower_bound_bytes);
        }
        summary.metadata_lower_bound_bytes = median(std::move(bytes));
    }
    return summary;
}

struct RunConfig {
    Algorithm algorithm = Algorithm::IHC;
    std::uint64_t capacity_blocks = 0;
    std::uint64_t repeats = 0;
    std::uint64_t source_lines = 0;
    std::string input_name;
    std::string input_sha256;
    std::string binary_sha256;
    std::string source_manifest_sha256;
    std::string revision_manifest_sha256;
    bool synthetic_test = false;
};

std::string csv_row(const RunConfig& config, const std::string& run_id,
                    const std::string& repetition, const RunResult& result) {
    std::ostringstream row;
    row << std::setprecision(17) << kSchemaVersion << ',' << run_id << ','
        << algorithm_name(config.algorithm) << ',' << implementation_version(config.algorithm)
        << ',' << config.capacity_blocks << ',' << config.capacity_blocks * kBlockSizeBytes
        << ',' << repetition << ',' << result.requests << ',' << result.sampled_requests << ',' << result.total_ns
        << ',' << result.mean_ns << ',' << result.p50_ns << ',' << result.p95_ns
        << ',' << result.p99_ns << ',' << result.max_ns << ',' << result.qps;
    if (result.cache_stats) {
        const auto& s = *result.cache_stats;
        row << ',' << s.hits << ',' << s.requests - s.hits << ',' << s.admissions
            << ',' << s.bypasses << ',' << s.evictions << ',' << s.max_resident_blocks;
    } else {
        row << ",N/A,N/A,N/A,N/A,N/A,N/A";
    }
    if (result.metadata_lower_bound_bytes) row << ',' << *result.metadata_lower_bound_bytes;
    else row << ",N/A";
    row << ",N/A"; // peak TOTAL metadata memory is not measured
    if (config.algorithm == Algorithm::ThreeLCache) {
        row << ',' << result.eviction_ns << ',' << result.training_ns << ',' << result.inference_ns;
    } else {
        // No invented zeros and no modifications to IHC native timing instrumentation.
        row << ",N/A,N/A,N/A";
    }
    return row.str();
}

// 【新增算法元数据】独立分支避免把 SCORE 的公式/合成时钟误标到 LRU/LFU，
// 旧算法配置输出保持原样；结果仍使用既有唯一目录和拒绝覆盖的保存逻辑。
std::string baseline_configuration_json(const RunConfig& config, const std::string& run_id) {
    const auto quote = benchmark_io::json_string;
    const bool lfu = config.algorithm == Algorithm::Lfu;
    std::ostringstream output;
    output << "{\n"
        << "  \"schema_version\": " << quote(kSchemaVersion) << ",\n"
        << "  \"run_id\": " << quote(run_id) << ",\n"
        << "  \"algorithm\": " << quote(algorithm_name(config.algorithm)) << ",\n"
        << "  \"implementation_version\": " << quote(implementation_version(config.algorithm)) << ",\n"
        << "  \"experiment_kind\": " << quote(config.synthetic_test ? "synthetic_test" : "trace_replay") << ",\n"
        << "  \"input\": " << quote(config.input_name) << ",\n"
        << "  \"input_sha256\": " << quote(config.input_sha256) << ",\n"
        << "  \"binary_sha256\": " << quote(config.binary_sha256) << ",\n"
        << "  \"source_manifest_sha256\": " << quote(config.source_manifest_sha256) << ",\n"
        << "  \"revision_manifest_sha256\": " << quote(config.revision_manifest_sha256) << ",\n"
#ifdef NDEBUG
        << "  \"build_configuration\": \"Release-x64\",\n"
#else
        << "  \"build_configuration\": \"Debug-x64\",\n"
#endif
        << "  \"capacity_blocks\": " << config.capacity_blocks << ",\n"
        << "  \"capacity_bytes\": " << config.capacity_blocks * kBlockSizeBytes << ",\n"
        << "  \"block_bytes\": 4096,\n"
        << "  \"source_lines\": " << config.source_lines << ",\n"
        << "  \"repetitions\": " << config.repeats << ",\n"
        << "  \"cold_cache_each_repetition\": true,\n"
        << "  \"batch_size\": " << kBatchSize << ",\n"
        << "  \"sample_stride\": " << kSampleStride << ",\n"
        << "  \"sample_rule\": \"zero_based_sequence % 256 == 0 OR final_request\",\n"
        << "  \"raw_sample_file\": \"samples.csv_original_observation_order\",\n"
        << "  \"tail_metrics\": \"sampled_request_latencies_not_full_population_max\",\n"
        << "  \"summary\": \"median_of_each_metric_not_pooled_percentiles\",\n"
        << "  \"timing_clock\": \"std::chrono::steady_clock\",\n"
        << "  \"timing_scope\": \"sum_of_batches_including_lookup_policy_updates_eviction_admission_allocations_and_statistics\",\n"
        << "  \"excluded\": [\"input_IO\", \"parsing\", \"input_hashing\", \"cache_construction\", "
           "\"cache_destruction\", \"progress_IO\", \"quantile_sorting\", \"result_saving\", \"metadata_estimation\"],\n"
        << "  \"synthetic_policy_time_ms_per_expanded_block\": null,\n"
        << "  \"policy_time_note\": \"request_order_only_no_wall_clock_or_time_decay\",\n"
        << "  \"source_variant\": " << quote(lfu ? "libCacheSim_LFUCpp_std_set_copy"
                                                  : "Project1_LRUCache_list_hash_copy") << ",\n"
        << "  \"lfu_frequency\": " << (lfu ? quote("resident_only_start_1_increment_on_hit_reset_after_eviction") : "null") << ",\n"
        << "  \"lfu_tie_rule\": " << (lfu ? quote("lowest_last_request_order_within_equal_frequency_as_source_comparator") : "null") << ",\n"
        << "  \"lfu_priority_container\": " << (lfu ? quote("std_set_and_original_pointer_iterator_map_not_O1_bucket_LFU") : "null") << ",\n"
        << "  \"capacity_accounting\": \"data_only_4096_bytes_per_resident_object\",\n"
        << "  \"ttl_prefetch_and_extra_admission_policy\": false,\n"
        << "  \"metadata_metric\": \"final_persistent_structure_lower_bound_excludes_allocator_tree_list_nodes_and_hash_buckets\",\n"
        << "  \"unmeasured_metrics\": \"N/A_not_zero\",\n"
        << "  \"implementation_claim\": \"local_source_copy_adapted_for_standalone_benchmark_not_unmodified_framework_native_performance\"\n"
        << "}\n";
    return output.str();
}

std::string configuration_json(const RunConfig& config, const std::string& run_id) {
    if (is_baseline_algorithm(config.algorithm)) return baseline_configuration_json(config, run_id);
    const auto quote = benchmark_io::json_string;
    const bool revised = config.algorithm == Algorithm::Score ||
        config.algorithm == Algorithm::ScoreIncremental ||
        config.algorithm == Algorithm::CacheTier || config.algorithm == Algorithm::Tdc;
    std::ostringstream output;
    output << "{\n"
        << "  \"schema_version\": " << quote(kSchemaVersion) << ",\n"
        << "  \"run_id\": " << quote(run_id) << ",\n"
        << "  \"algorithm\": " << quote(algorithm_name(config.algorithm)) << ",\n"
        << "  \"implementation_version\": " << quote(implementation_version(config.algorithm)) << ",\n"
        << "  \"experiment_kind\": " << quote(config.synthetic_test ? "synthetic_test" : "trace_replay") << ",\n"
        << "  \"input\": " << quote(config.input_name) << ",\n"
        << "  \"input_sha256\": " << quote(config.input_sha256) << ",\n"
        << "  \"binary_sha256\": " << quote(config.binary_sha256) << ",\n"
        << "  \"source_manifest_sha256\": " << quote(config.source_manifest_sha256) << ",\n"
        << "  \"revision_manifest_sha256\": " << quote(config.revision_manifest_sha256) << ",\n"
#ifdef NDEBUG
        << "  \"build_configuration\": \"Release-x64\",\n"
#else
        << "  \"build_configuration\": \"Debug-x64\",\n"
#endif
        << "  \"capacity_blocks\": " << config.capacity_blocks << ",\n"
        << "  \"capacity_bytes\": " << config.capacity_blocks * kBlockSizeBytes << ",\n"
        << "  \"block_bytes\": 4096,\n"
        << "  \"source_lines\": " << config.source_lines << ",\n"
        << "  \"repetitions\": " << config.repeats << ",\n"
        << "  \"cold_cache_each_repetition\": true,\n"
        << "  \"batch_size\": " << kBatchSize << ",\n"
        << "  \"sample_stride\": " << kSampleStride << ",\n"
        << "  \"sample_rule\": \"zero_based_sequence % 256 == 0 OR final_request\",\n"
        << "  \"raw_sample_file\": \"samples.csv_original_observation_order\",\n"
        << "  \"tail_metrics\": \"sampled_request_latencies_not_full_population_max\",\n"
        << "  \"summary\": \"median_of_each_metric_not_pooled_percentiles\",\n"
        << "  \"timing_clock\": \"std::chrono::steady_clock\",\n"
        << "  \"timing_scope\": "
        << quote(config.algorithm == Algorithm::IHC
            ? "sum_of_batches_including_original_io_boundaries_and_block_accesses"
            : "sum_of_batches_including_request_updates_history_scans_allocations_and_existing_timer_overhead")
        << ",\n"
        << "  \"ihc_sample_scope\": "
        << (config.algorithm == Algorithm::IHC
            ? quote("sampled_block_includes_its_io_begin_or_end_when_on_the_boundary")
            : "null") << ",\n"
        << "  \"excluded\": [\"input_IO\", \"parsing\", \"input_hashing\", \"cache_construction\", "
           "\"cache_destruction\", \"progress_IO\", \"quantile_sorting\", \"result_saving\", \"metadata_estimation\"],\n"
        << "  \"synthetic_policy_time_ms_per_expanded_block\": " << (revised ? "1.0" : "null") << ",\n"
        << "  \"policy_time_note\": "
        << quote(revised ? "synthetic assumption_not_real_P2_timestamps"
                         : config.algorithm == Algorithm::IHC ? "object_heat_uses_original_io_count_and_region_model_uses_block_count"
                                                              : "existing_3L_internal_time_conventions") << ",\n"
        << "  \"tdc_cycle_rule\": \"one_based_original_line / 10000 + 1\",\n"
        << "  \"score_decay_per_ms\": 0.5,\n"
        << "  \"score_importance\": \"first_observed_record_access_count_snapshot_not_latest_frequency\",\n"
        << "  \"score_related_temperature_used_in_score\": false,\n"
        << "  \"score_equal_normalization\": \"zero_like_source_importance_branch\",\n"
        // Keep optimized results identifiable; never relabel them as baseline SCORE.
        << "  \"score_history\": " << quote(config.algorithm == Algorithm::ScoreIncremental
            ? "online_same_order_temperature_all_observed_unique_objects_rescored_on_full_miss"
            : "full_observed_prefix_rescanned_on_full_cache_miss") << ",\n"
        << "  \"cachetier_filter\": \"exact_std_set_not_probabilistic_Bloom\",\n"
        << "  \"cachetier_window_observations\": 10000,\n"
        << "  \"cachetier_window_counts_duplicates\": true,\n"
        << "  \"cachetier_observe_hits_and_bypasses\": true,\n"
        << "  \"cachetier_history\": \"all_completed_windows_retained_source_search_rule\",\n"
        << "  \"cachetier_age_ms\": 800.0,\n"
        << "  \"cachetier_age_is_since_admission_not_last_hit\": true,\n"
        << "  \"cachetier_histogram\": \"source_actual_CLZ_bin_mapping_retained\",\n"
        << "  \"admission_when_insufficient_space\": \"bypass_no_LRU_fallback\",\n"
        << "  \"zero_age\": \"protected_no_age_constant_added\",\n"
        << "  \"metadata_metric\": \"final_persistent_structure_lower_bound_excludes_allocator_nodes_buckets_and_transient_scoring_tables\",\n"
        << "  \"unmeasured_metrics\": \"N/A_not_zero\",\n"
        << "  \"subtimers\": \"3L_existing_scopes_only_not_mutually_exclusive_or_additive\",\n"
        << "  \"3l_parameters\": {\"objective\": \"byte-miss-ratio\", \"num_threads\": 1},\n"
        << "  \"implementation_claim\": \"source_revised_experiment_not_verified_paper_or_Ceph_native_implementation\"\n"
        << "}\n";
    return output.str();
}

void write_new_file(const std::filesystem::path& path, const std::string& bytes) {
    if (std::filesystem::exists(path))
        throw std::runtime_error("refusing to overwrite result: " + path.u8string());
    std::ofstream file(path, std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close(); // errors checked before marking bundle complete
}

std::filesystem::path write_result_bundle(const std::filesystem::path& root,
    const RunConfig& config, const std::vector<RunResult>& repetitions) {
    if (repetitions.empty() || repetitions.size() != config.repeats)
        throw std::runtime_error("cannot save incomplete repetition set");
    std::filesystem::create_directories(root);
    const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::filesystem::path directory;
    std::string run_id;
    bool created = false;
    for (unsigned collision = 0; collision < 1024; ++collision) {
        run_id = algorithm_name(config.algorithm) + "_b" + std::to_string(config.capacity_blocks) +
                 "_" + std::to_string(stamp) + "_" + std::to_string(collision);
        directory = root / run_id;
        if (std::filesystem::create_directory(directory)) { created = true; break; }
    }
    if (!created) throw std::runtime_error("cannot allocate unique result directory");
    std::ostringstream rounds;
    std::ostringstream samples;
    rounds << kCsvHeader << '\n';
    samples << "repetition,request_sequence_zero_based,latency_ns\n" << std::setprecision(17);
    for (std::size_t i = 0; i < repetitions.size(); ++i) {
        rounds << csv_row(config, run_id, std::to_string(i + 1), repetitions[i]) << '\n';
        const auto& run = repetitions[i];
        std::size_t index = 0;
        for (std::uint64_t sequence = 0; sequence < run.requests; sequence += kSampleStride) {
            if (index >= run.sampled_request_ns.size()) throw std::runtime_error("missing raw samples");
            samples << i + 1 << ',' << sequence << ',' << run.sampled_request_ns[index++] << '\n';
        }
        if (run.requests != 0 && (run.requests - 1) % kSampleStride != 0) {
            if (index >= run.sampled_request_ns.size()) throw std::runtime_error("missing final sample");
            samples << i + 1 << ',' << run.requests - 1 << ',' << run.sampled_request_ns[index++] << '\n';
        }
        if (index != run.sampled_request_ns.size() || index != run.sampled_requests)
            throw std::runtime_error("raw sample count mismatch");
    }
    const auto summary = summarize_repetitions(repetitions);
    write_new_file(directory / "per_run.csv", rounds.str());
    write_new_file(directory / "samples.csv", samples.str());
    write_new_file(directory / "summary.csv", std::string(kCsvHeader) + '\n' +
                   csv_row(config, run_id, "median", summary) + '\n');
    write_new_file(directory / "config.json", configuration_json(config, run_id));
    write_new_file(directory / "COMPLETE", "All result files were closed successfully.\n");
    return directory; // existing CSVs are NEVER read, filtered, removed or replaced
}

bool parse_positive_u64(const wchar_t* text, std::uint64_t& value) {
    if (text == nullptr || *text == L'\0' || *text == L'-') {
        return false;
    }
    try {
        std::size_t consumed = 0;
        const std::wstring input(text);
        const unsigned long long parsed = std::stoull(input, &consumed, 10);
        if (consumed != input.size() || parsed == 0) {
            return false;
        }
        value = static_cast<std::uint64_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

void print_usage() {
    std::cerr << "Usage: p2-cache-latency.exe <algorithm> <capacity_blocks> <repeat_count> "
                 "(--trace <path> | --smoke) [--output-dir <path>] [--no-save]\n"
              << "Algorithms: ihc, 3lcache, score, score-inc, cachetier, tdc, lru, lfu\n";
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc < 4) { print_usage(); return 1; }
    const auto parsed_algorithm = parse_algorithm(std::filesystem::path(argv[1]).u8string());
    if (!parsed_algorithm) { print_usage(); return 1; }
    const Algorithm algorithm = *parsed_algorithm;
    std::uint64_t capacity_blocks = 0, repeat_count = 0;
    if (!parse_positive_u64(argv[2], capacity_blocks) ||
        !parse_positive_u64(argv[3], repeat_count) ||
        capacity_blocks > static_cast<std::uint64_t>((std::numeric_limits<int>::max)()) ||
        repeat_count < kMinimumRepeatCount) {
        std::cerr << "error: capacity_blocks must fit int and repeat_count must be >= 5\n";
        return 1;
    }
    bool smoke = false, no_save = false, output_specified = false;
    std::filesystem::path trace_path;
    std::filesystem::path output_root = kDefaultOutputRoot;
    for (int i = 4; i < argc; ++i) {
        const std::wstring flag(argv[i]);
        if (flag == L"--smoke" && !smoke) {
            smoke = true;
        } else if (flag == L"--no-save" && !no_save) {
            no_save = true;
        } else if (flag == L"--trace" && trace_path.empty() && i + 1 < argc && *argv[i + 1]) {
            trace_path = argv[++i];
        } else if (flag == L"--output-dir" && !output_specified && i + 1 < argc && *argv[i + 1]) {
            output_root = argv[++i];
            output_specified = true;
        } else {
            print_usage();
            return 1;
        }
    }
    const bool has_trace = !trace_path.empty();
    if (smoke == has_trace) {
        std::cerr << "Choose either --trace <path> or --smoke.\n";
        return 1;
    }
    no_save = no_save || smoke;
    if (smoke) benchmark_io::unattended_smoke_diagnostics();
    std::string phase = "startup";
    try {
        std::ostream console(std::cout.rdbuf());
        console << "[START] algorithm=" << algorithm_name(algorithm)
                << ", implementation=" << implementation_version(algorithm)
                << ", capacity_blocks=" << capacity_blocks
                << ", capacity_bytes=" << capacity_blocks * kBlockSizeBytes
                << ", repeats=" << repeat_count << std::endl;
        console << "[INPUT] " << (smoke ? "<in-memory synthetic smoke>"
                                       : trace_path.u8string()) << std::endl;
        console << "[INFO] Progress output is excluded from measured batches." << std::endl;
        console << "[INFO] P50/P95/P99/max use sampled requests (stride="
                << kSampleStride << "); max is NOT the full-population maximum." << std::endl;
        phase = "loading trace";
        console << "[LOAD] Reading and expanding block requests..." << std::endl;
        const auto load_begin = Clock::now();
        const std::string input = smoke ? synthetic_smoke_trace()
                                       : benchmark_io::read_binary_file(trace_path);
        const auto requests = parse_trace_requests(input);
        if (algorithm == Algorithm::IHC &&
            std::any_of(requests.rows.begin(), requests.rows.end(),
                [](const TraceRow& row) { return row.starting_block < 0; })) {
            throw std::invalid_argument("IHC requires nonnegative block IDs");
        }
        const std::string input_hash = benchmark_io::sha256(input);
        console << "[LOAD] Ready: " << requests.requests.size() << " requests, "
                << requests.rows.size() << " original lines, block_size=" << kBlockSizeBytes
                << " bytes, load_time=" << std::fixed << std::setprecision(3)
                << elapsed_ns(load_begin, Clock::now()) / 1.0e9 << " s" << std::endl;
        std::vector<RunResult> repetitions;
        repetitions.reserve(static_cast<std::size_t>(repeat_count));
        for (std::uint64_t repetition = 0; repetition < repeat_count; ++repetition) {
            phase = "run " + std::to_string(repetition + 1) + '/' + std::to_string(repeat_count);
            RunProgress progress(console, repetition + 1, repeat_count, requests.requests.size());
            auto raw = run_algorithm(algorithm, requests, capacity_blocks, progress);
            auto result = finalize_run(std::move(raw));
            progress.finish(result);
            repetitions.push_back(result);
        }
        phase = "summarizing";
        const auto summary = summarize_repetitions(repetitions);
        console << "[SUMMARY] Median of " << repeat_count << " runs: total="
                << std::fixed << std::setprecision(6) << summary.total_ns / 1.0e9
                << " s, mean=" << std::setprecision(3) << summary.mean_ns
                << " ns, sampled_P50=" << summary.p50_ns << " ns, sampled_P95="
                << summary.p95_ns << " ns, sampled_P99=" << summary.p99_ns
                << " ns, sampled_max=" << summary.max_ns << " ns, QPS=" << summary.qps
                << std::endl;
        if (no_save) {
            console << "[DONE] " << (smoke ? "Synthetic smoke" : "Trace replay")
                    << " complete; no result files written." << std::endl;
        } else {
            phase = "saving result bundle";
            RunConfig config;
            config.algorithm = algorithm;
            config.capacity_blocks = capacity_blocks;
            config.repeats = repeat_count;
            config.source_lines = requests.rows.size();
            config.input_name = trace_path.u8string();
            config.input_sha256 = input_hash;
            const auto executable = benchmark_io::executable_path();
            const auto manifest_dir = executable.parent_path();
            config.binary_sha256 = benchmark_io::sha256(benchmark_io::read_binary_file(executable));
            config.source_manifest_sha256 = benchmark_io::sha256(
                benchmark_io::read_binary_file(manifest_dir / "source_manifest.json"));
            config.revision_manifest_sha256 = benchmark_io::sha256(
                benchmark_io::read_binary_file(manifest_dir / "revision_manifest.json"));
            console << "[SAVE] Creating new versioned results under " << output_root.u8string()
                    << std::endl;
            const auto saved = write_result_bundle(output_root, config, repetitions);
            console << "[DONE] Saved complete result bundle: " << saved.u8string() << std::endl;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[ERROR] " << phase << ": " << error.what() << " (exit code 2)\n";
        return 2;
    }
}
