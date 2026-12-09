#pragma once
#include "TraceLine.h"
#include <list>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace latency_revision {
struct temp {
    std::uint64_t n = 1;
    double temperature = 0.0;
    std::uint64_t size = kBlockBytes;
    double last_access_time = 0.0; // synthetic milliseconds
};

class TDCCache {
public:
    explicit TDCCache(std::uint64_t blocks, std::string file_name = {})
        : _capacity(blocks), _file_name(std::move(file_name)) {}
    TDCCache(const TDCCache&) = delete;
    TDCCache& operator=(const TDCCache&) = delete;
    AccessOutcome get(const BlockAccess& access);
    const CacheStats& stats() const { return _stats; }
    const std::unordered_map<int, std::unordered_map<std::uint64_t, temp>>& temperatures() const {
        return temperatureTable;
    }
    std::vector<std::pair<int, double>> densities(std::uint64_t cycle, double now_ms) const;
    std::vector<int> resident_ids() const;
    bool invariant() const;
    std::uint64_t metadata_bytes_lower_bound() const;
private:
    std::list<std::pair<int, int>> _items;
    std::unordered_map<int, std::list<std::pair<int, int>>::iterator> _table;
    std::unordered_map<int, std::unordered_map<std::uint64_t, temp>> temperatureTable;
    std::uint64_t _capacity;
    std::string _file_name;
    CacheStats _stats;
    double _previous_ms = -1.0;
};
} // namespace latency_revision
