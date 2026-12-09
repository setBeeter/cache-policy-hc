#include "ihc.h"
#include "trace_reader.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;

std::size_t parse_capacity(const wchar_t* argument) {
    const std::wstring text(argument);
    if (text.empty() || text.find_first_not_of(L"0123456789") != std::wstring::npos) {
        throw std::invalid_argument("Capacity must be a positive number of blocks");
    }
    const auto capacity = std::stoull(text);
    if (!capacity || capacity >= 100000000) {
        throw std::invalid_argument("Capacity must be between 1 and 99999999 blocks");
    }
    return static_cast<std::size_t>(capacity);
}

fs::path create_run_directory(std::size_t capacity) {
    const fs::path root = "res";
    fs::create_directories(root);
    const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const std::string name = "IHC_b" + std::to_string(capacity) + "_" + std::to_string(time);
    for (unsigned sequence = 0; sequence < 1000; ++sequence) {
        const auto directory = root / (name + "_" + std::to_string(sequence));
        if (fs::create_directory(directory)) return directory;
    }
    throw std::runtime_error("Cannot allocate a unique result directory");
}

fs::path write_result(std::size_t capacity, const ihc::Stats& stats) {
    const auto directory = create_run_directory(capacity);
    const auto temporary = directory / "summary.tmp";
    const auto result = directory / "summary.json";
    std::ofstream out(temporary);
    out << std::setprecision(17)
        << "{\n  \"algorithm\": \"IHC\",\n  \"implementation\": \""
        << ihc::kImplementationVersion << "\",\n"
        << "  \"capacity_blocks\": " << capacity << ",\n"
        << "  \"io_count\": " << stats.io_count << ",\n"
        << "  \"block_access_count\": " << stats.block_access_count << ",\n"
        << "  \"hit_count\": " << stats.real_hit << ",\n"
        << "  \"miss_count\": " << stats.miss << ",\n"
        << "  \"hit_ratio\": " << stats.hit_rate() << ",\n"
        << "  \"eviction_count\": " << stats.evict_hot + stats.evict_warm << ",\n"
        << "  \"region_changed_victims\": " << stats.region_changed_victims << "\n}\n";
    out.close();
    if (!out) throw std::runtime_error("Cannot write summary.json");
    fs::rename(temporary, result);
    return result;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        std::cerr << "Usage: ihc-cache-sim.exe <capacity_blocks> <trace_file>\n";
        return 1;
    }
    try {
        const auto capacity = parse_capacity(argv[1]);
        std::ifstream input{fs::path(argv[2])};
        if (!input) throw std::runtime_error("Cannot open trace file");

        ihc::Cache cache(ihc::Config{capacity});
        ihc::Count line = 0;
        ihc::TraceRecord record;
        while (ihc::read_trace_record(input, record, line)) {
            cache.process_io(record.first, record.blocks);
        }
        if (!line) throw std::runtime_error("Trace file is empty");
        cache.validate_full();
        cache.region_predictor().self_check();

        const auto& stats = cache.stats();
        const auto result = write_result(capacity, stats);
        std::cout << "implementation = " << ihc::kImplementationVersion << '\n'
                  << "io_count = " << stats.io_count << '\n'
                  << "block_access_count = " << stats.block_access_count << '\n'
                  << "hit_count = " << stats.real_hit << '\n'
                  << "miss_count = " << stats.miss << '\n'
                  << "hit_ratio = " << stats.hit_rate() << '\n'
                  << "result = " << result.u8string() << '\n';
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 2;
    }
}
