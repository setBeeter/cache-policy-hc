#include <windows.h>

#include "arc.h"
#include "ihc.h"
#include "trace_reader.h"
#include "iscore.h"
#include "lru.h"
#include "score.h"
#include "TDC.h"
#include "tdc2.h"
#include "tiercache.h"
#include "TraceLine.h"
#include "three_lcache_adapter.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace {

constexpr std::uint64_t kBlockSizeBytes = 4096;

enum class Algorithm {
    ThreeLCache,
    Arc,
    Ihc,
    Iscore,
    Lru,
    Score,
    Tdc,
    Tdc2,
    TierCache,
};

struct LegacyStats {
    std::uint64_t trace_lines = 0;
    std::uint64_t total_requests = 0;
    double total_runtime_seconds = 0.0;
};

using LegacyAccess = std::function<void(
    int,
    std::uint64_t,
    const trace_line&,
    const std::vector<trace_line>&)>;

void configure_utf8_console() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
}

std::string utf8_from_wide(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int bytes = WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return "<unicode conversion failed>";
    }
    std::string result(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        result.data(), bytes, nullptr, nullptr);
    return result;
}

void print_usage() {
    std::cerr
        << "Usage: cache-sim-3lcache.exe [algorithm] <capacity_blocks> <trace_file>\n"
        << "Default algorithm: 3lcache. Each 3L-Cache block counts as 4096 bytes.\n"
        << "Algorithms: 3lcache, arc, ihc, iscore, lru, score, tdc, tdc2, tiercache\n";
}

bool parse_cache_size(const wchar_t* text, std::uint64_t& value) {
    if (text == nullptr || *text == L'\0' || *text == L'-') {
        return false;
    }
    errno = 0;
    wchar_t* end = nullptr;
    const unsigned long long parsed = std::wcstoull(text, &end, 10);
    if (errno == ERANGE || end == text || end == nullptr || *end != L'\0' ||
        parsed == 0 || parsed > (std::numeric_limits<std::uint64_t>::max)()) {
        return false;
    }
    value = static_cast<std::uint64_t>(parsed);
    return true;
}

std::string lower_ascii(const wchar_t* text) {
    std::string result;
    if (text == nullptr) {
        return result;
    }
    for (const wchar_t ch : std::wstring(text)) {
        if (ch >= L'A' && ch <= L'Z') {
            result.push_back(static_cast<char>(ch - L'A' + L'a'));
        } else if (ch >= 0 && ch <= 127) {
            result.push_back(static_cast<char>(ch));
        } else {
            result.push_back('?');
        }
    }
    return result;
}

bool parse_algorithm(const wchar_t* text, Algorithm& algorithm) {
    const std::string name = lower_ascii(text);
    if (name == "3lcache" || name == "3l-cache" || name == "3l") {
        algorithm = Algorithm::ThreeLCache;
    } else if (name == "arc") {
        algorithm = Algorithm::Arc;
    } else if (name == "ihc") {
        algorithm = Algorithm::Ihc;
    } else if (name == "iscore") {
        algorithm = Algorithm::Iscore;
    } else if (name == "lru") {
        algorithm = Algorithm::Lru;
    } else if (name == "score") {
        algorithm = Algorithm::Score;
    } else if (name == "tdc") {
        algorithm = Algorithm::Tdc;
    } else if (name == "tdc2") {
        algorithm = Algorithm::Tdc2;
    } else if (name == "tiercache" || name == "tier") {
        algorithm = Algorithm::TierCache;
    } else {
        return false;
    }
    return true;
}

const char* algorithm_name(Algorithm algorithm) {
    switch (algorithm) {
    case Algorithm::ThreeLCache: return "3L-Cache";
    case Algorithm::Arc: return "ARC";
    case Algorithm::Ihc: return "IHC";
    case Algorithm::Iscore: return "ISCORE";
    case Algorithm::Lru: return "LRU";
    case Algorithm::Score: return "SCORE";
    case Algorithm::Tdc: return "TDC";
    case Algorithm::Tdc2: return "TDC2";
    case Algorithm::TierCache: return "TierCache";
    }
    return "unknown";
}

bool project1_capacity_to_int(
    std::uint64_t project1_capacity,
    int& capacity,
    std::wstring& error) {
    if (project1_capacity > static_cast<std::uint64_t>((std::numeric_limits<int>::max)())) {
        error = L"cache size is too large for the legacy Project1 int capacity interface";
        return false;
    }
    capacity = static_cast<int>(project1_capacity);
    return true;
}

void print_legacy_summary(
    Algorithm algorithm,
    const std::filesystem::path& trace_path,
    std::uint64_t cache_size_bytes,
    const LegacyStats& stats) {
    const double qps = stats.total_runtime_seconds > 0.0
        ? static_cast<double>(stats.total_requests) / stats.total_runtime_seconds
        : 0.0;
    std::cout << "dataset = " << trace_path.u8string() << "\n"
              << "algorithm = " << algorithm_name(algorithm) << "\n"
              << "cache_size_parameter = " << cache_size_bytes << "\n"
              << "capacity_semantics = Project1 raw capacity parameter\n"
              << "block_size_bytes = " << kBlockSizeBytes << "\n"
              << "trace_lines = " << stats.trace_lines << "\n"
              << "total_requests = " << stats.total_requests << "\n"
              << std::fixed << std::setprecision(6)
              << "total_runtime = " << stats.total_runtime_seconds << " sec\n"
              << "QPS = " << qps << " req/sec\n";
}

bool process_legacy_trace(
    Algorithm algorithm,
    const std::filesystem::path& trace_path,
    std::uint64_t cache_size_bytes,
    bool keep_trace_records,
    const LegacyAccess& access,
    const std::function<void()>& finish,
    std::wstring& error) {
    std::ifstream trace(trace_path);
    if (!trace.is_open()) {
        error = L"cannot open trace file: " + trace_path.wstring();
        return false;
    }

    LegacyStats stats;
    std::vector<trace_line> trace_records;
    if (keep_trace_records) {
        trace_records.reserve(100000);
    }

    std::int64_t starting_block = 0;
    std::int64_t size_of_blocks = 0;
    std::int64_t ignore = 0;
    std::int64_t request_number = 0;
    const auto run_start = std::chrono::steady_clock::now();

    std::cout << algorithm_name(algorithm) << " started; dataset = "
              << trace_path.u8string() << "; cache_size_bytes = "
              << cache_size_bytes << "; block_size_bytes = "
              << kBlockSizeBytes << std::endl;

    while (true) {
        if (!(trace >> starting_block >> size_of_blocks >> ignore >> request_number)) {
            if (trace.eof()) {
                break;
            }
            error = L"trace parse error at line " +
                    std::to_wstring(stats.trace_lines + 1) +
                    L": expected four integer fields";
            return false;
        }
        ++stats.trace_lines;
        (void)ignore;
        (void)request_number;

        trace_line record{};
        if (starting_block < (std::numeric_limits<int>::min)() ||
            starting_block > (std::numeric_limits<int>::max)() ||
            size_of_blocks < (std::numeric_limits<int>::min)() ||
            size_of_blocks > (std::numeric_limits<int>::max)()) {
            error = L"trace value exceeds the legacy Project1 int trace interface at line " +
                    std::to_wstring(stats.trace_lines);
            return false;
        }
        record.starting_block = static_cast<int>(starting_block);
        record.size_of_blocks = static_cast<int>(size_of_blocks);
        record.ignore = static_cast<int>(ignore);
        record.request_number = static_cast<int>(request_number);
        if (keep_trace_records) {
            trace_records.push_back(record);
        }

        for (std::int64_t offset = 0; offset < size_of_blocks; ++offset) {
            const std::int64_t object_id_64 = starting_block + offset;
            if (object_id_64 < (std::numeric_limits<int>::min)() ||
                object_id_64 > (std::numeric_limits<int>::max)()) {
                error = L"expanded block id exceeds the legacy Project1 int interface at line " +
                        std::to_wstring(stats.trace_lines);
                return false;
            }
            const int object_id = static_cast<int>(object_id_64);
            access(object_id, stats.trace_lines, record, trace_records);
            ++stats.total_requests;
            if (stats.total_requests % 100000 == 0) {
                std::cout << "processed_blocks = " << stats.total_requests
                          << "; trace_lines = " << stats.trace_lines << std::endl;
            }
        }
    }

    stats.total_runtime_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - run_start).count();
    std::cout << algorithm_name(algorithm) << " trace processing complete." << std::endl;
    print_legacy_summary(algorithm, trace_path, cache_size_bytes, stats);
    finish();
    return true;
}

bool run_legacy_algorithm(
    Algorithm algorithm,
    const std::filesystem::path& trace_path,
    std::uint64_t cache_size_bytes,
    std::wstring& error) {
    const std::string file_name = trace_path.u8string();

    switch (algorithm) {
    case Algorithm::Lru: {
        int capacity = 0;
        if (!project1_capacity_to_int(cache_size_bytes, capacity, error)) return false;
        LRUCache cache(capacity, file_name);
        return process_legacy_trace(algorithm, trace_path, cache_size_bytes, false,
            [&](int id, std::uint64_t, const trace_line&, const std::vector<trace_line>&) {
                cache.get(id);
            },
            [&]() { std::cout << cache.statics(); }, error);
    }
    case Algorithm::Arc: {
        int capacity = 0;
        if (!project1_capacity_to_int(cache_size_bytes, capacity, error)) return false;
        ARCCache cache(capacity, file_name);
        return process_legacy_trace(algorithm, trace_path, cache_size_bytes, false,
            [&](int id, std::uint64_t, const trace_line&, const std::vector<trace_line>&) {
                cache.get(id);
            },
            [&]() { std::cout << cache.statics(); }, error);
    }
    case Algorithm::Ihc: {
        int capacity = 0;
        if (!project1_capacity_to_int(cache_size_bytes, capacity, error)) return false;
        std::ifstream trace(trace_path);
        if (!trace) {
            error = L"cannot open trace file: " + trace_path.wstring();
            return false;
        }

        ihc::Cache cache(ihc::Config{static_cast<std::size_t>(capacity)});
        ihc::Count line = 0;
        ihc::TraceRecord record;
        while (ihc::read_trace_record(trace, record, line)) {
            cache.process_io(record.first, record.blocks);
        }
        if (!line) {
            error = L"trace file is empty";
            return false;
        }
        cache.validate_full();
        const auto& stats = cache.stats();
        std::cout << "implementation = " << ihc::kImplementationVersion << "\n"
                  << "capacity_blocks = " << capacity << "\n"
                  << "trace_lines = " << stats.io_count << "\n"
                  << "total_requests = " << stats.block_access_count << "\n"
                  << "hit_count = " << stats.real_hit << "\n"
                  << "miss_count = " << stats.miss << "\n"
                  << "hit_ratio = " << stats.hit_rate() << "\n"
                  << "eviction_count = " << stats.evict_hot + stats.evict_warm << "\n";
        return true;
    }
    case Algorithm::Iscore: {
        int capacity = 0;
        if (!project1_capacity_to_int(cache_size_bytes, capacity, error)) return false;
        g_t_evict_ns = 0.0;
        g_t_evict_traverse_ns = 0.0;
        g_evict_count = 0;
        ISCORECache cache(capacity, file_name);
        return process_legacy_trace(algorithm, trace_path, cache_size_bytes, false,
            [&](int id, std::uint64_t, const trace_line&, const std::vector<trace_line>&) {
                cache.get(ISCOREParams{id, static_cast<int>(kBlockSizeBytes)});
            },
            [&]() { std::cout << cache.statics(); }, error);
    }
    case Algorithm::Score: {
        int capacity = 0;
        if (!project1_capacity_to_int(cache_size_bytes, capacity, error)) return false;
        SCORECache cache(capacity, file_name);
        return process_legacy_trace(algorithm, trace_path, cache_size_bytes, true,
            [&](int id, std::uint64_t, const trace_line&, const std::vector<trace_line>& records) {
                cache.get(SCOREParams{id, records});
            },
            [&]() { std::cout << cache.statics(); }, error);
    }
    case Algorithm::Tdc: {
        int capacity = 0;
        if (!project1_capacity_to_int(cache_size_bytes, capacity, error)) return false;
        TDCCache cache(capacity, file_name);
        return process_legacy_trace(algorithm, trace_path, cache_size_bytes, false,
            [&](int id, std::uint64_t line_number, const trace_line&, const std::vector<trace_line>&) {
                TDCParams params{};
                params.target = id;
                params.n = static_cast<int>(line_number / 10000 + 1);
                params.size = static_cast<double>(kBlockSizeBytes);
                cache.get(params);
            },
            [&]() { std::cout << cache.statics(); }, error);
    }
    case Algorithm::Tdc2: {
        int capacity = 0;
        if (!project1_capacity_to_int(cache_size_bytes, capacity, error)) return false;
        tdcCache cache(capacity, file_name);
        return process_legacy_trace(algorithm, trace_path, cache_size_bytes, false,
            [&](int id, std::uint64_t, const trace_line&, const std::vector<trace_line>&) {
                cache.get(id, static_cast<int>(kBlockSizeBytes));
            },
            [&]() { cache.statics(); }, error);
    }
    case Algorithm::TierCache: {
        int capacity = 0;
        if (!project1_capacity_to_int(cache_size_bytes, capacity, error)) return false;
        CephTierCache cache(capacity, file_name);
        return process_legacy_trace(algorithm, trace_path, cache_size_bytes, false,
            [&](int id, std::uint64_t, const trace_line&, const std::vector<trace_line>&) {
                cache.get(id, static_cast<int>(kBlockSizeBytes));
            },
            [&]() { cache.statics(); }, error);
    }
    case Algorithm::ThreeLCache:
        error = L"3L-Cache is handled by the dedicated adapter";
        return false;
    }
    error = L"unknown algorithm";
    return false;
}

void print_3lcache_stats(
    const std::filesystem::path& trace_path,
    const tlcache_adapter::RunStats& stats) {
    std::cout << "dataset = " << trace_path.u8string() << "\n"
              << "algorithm = 3L-Cache\n"
              << "cache_size_bytes_effective = " << stats.cache_size_bytes << "\n"
              << "block_size_bytes = " << tlcache_adapter::kBlockSizeBytes << "\n";
    if (stats.cache_size_bytes < tlcache_adapter::kBlockSizeBytes) {
        std::cout << "capacity_note = cache size is smaller than one object;"
                     " upstream admit() rejects each 4096-byte block\n";
    }
    std::cout << "total_requests = " << stats.total_requests << "\n"
              << "hit_count = " << stats.hit_count << "\n"
              << "miss_count = " << stats.miss_count << "\n"
              << std::fixed << std::setprecision(6)
              << "hit_ratio = " << stats.hit_ratio << "\n"
              << "object_miss_ratio = " << stats.object_miss_ratio << "\n"
              << "byte_miss_ratio = " << stats.byte_miss_ratio << "\n"
              << "training_time = " << stats.training_time_seconds << " sec\n"
              << "eviction_time = " << stats.eviction_time_seconds << " sec\n"
              << "total_runtime = " << stats.total_runtime_seconds << " sec\n"
              << "QPS = " << stats.qps << " req/sec\n"
              << "training_samples_generated = " << stats.training_samples_generated << "\n"
              << "training_invocations = " << stats.training_invocations << "\n"
              << "prediction_batches = " << stats.prediction_batches << "\n"
              << "model_trained = " << (stats.model_trained ? "true" : "false") << "\n"
              << "eviction_count = " << stats.eviction_count << "\n";
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    configure_utf8_console();
    try {
        Algorithm algorithm = Algorithm::ThreeLCache;
        const wchar_t* cache_size_text = nullptr;
        const wchar_t* trace_text = nullptr;

        if (argc == 3) {
            cache_size_text = argv[1];
            trace_text = argv[2];
        } else if (argc == 4) {
            if (!parse_algorithm(argv[1], algorithm)) {
                std::cerr << "error: unsupported algorithm: "
                          << lower_ascii(argv[1]) << "\n";
                print_usage();
                return 1;
            }
            cache_size_text = argv[2];
            trace_text = argv[3];
        } else {
            print_usage();
            return 1;
        }

        std::uint64_t cache_size_bytes = 0;
        if (!parse_cache_size(cache_size_text, cache_size_bytes)) {
            std::cerr << "error: capacity_blocks must be a positive integer\n";
            print_usage();
            return 1;
        }
        const std::filesystem::path trace_path(trace_text);

        if (algorithm == Algorithm::ThreeLCache) {
            if (cache_size_bytes > (std::numeric_limits<std::uint64_t>::max)() / kBlockSizeBytes) {
                std::cerr << "error: capacity_blocks is too large for 3L-Cache byte conversion\n";
                return 1;
            }
            const std::uint64_t effective_3l_cache_bytes = cache_size_bytes * kBlockSizeBytes;
            std::cout << "capacity_blocks = " << cache_size_bytes
                      << " blocks\n"
                      << "3l_effective_cache_size_bytes = " << effective_3l_cache_bytes
                      << "\n";
            tlcache_adapter::RunStats stats;
            std::wstring error;
            if (!tlcache_adapter::run_trace(trace_path, effective_3l_cache_bytes, stats, error)) {
                std::cerr << "error: " << utf8_from_wide(error) << "\n";
                return 2;
            }
            print_3lcache_stats(trace_path, stats);
            return 0;
        }

        std::wstring error;
        if (!run_legacy_algorithm(algorithm, trace_path, cache_size_bytes, error)) {
            std::cerr << "error: " << utf8_from_wide(error) << "\n";
            return 2;
        }
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "fatal error: " << ex.what() << "\n";
        return 3;
    } catch (...) {
        std::cerr << "fatal error: unknown exception\n";
        return 3;
    }
}
