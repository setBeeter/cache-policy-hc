#pragma once
#include "TraceLine.h"
#include <list>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace latency_revision {
struct TemperatureRecord {
    int object_id;
    double temperature;
    double related_temperature; // calculated as in source; NOT used in score
    double last_access_time;     // synthetic milliseconds
};

class SCORECache {
public:
    explicit SCORECache(std::uint64_t blocks, std::string file_name = {})
        : _c(blocks), _file_name(std::move(file_name)) {}
    SCORECache(const SCORECache&) = delete;
    SCORECache& operator=(const SCORECache&) = delete;
    AccessOutcome get(const BlockAccess& access);

    using TemperatureTable = std::unordered_map<int, TemperatureRecord>;
    using ValueTable = std::unordered_map<int, double>;
    TemperatureTable calculateTemperature(const std::vector<trace_line>& records) const;
    ValueTable calculateDensity(const TemperatureTable& temperatures,
                                const std::vector<trace_line>& records) const;
    ValueTable calculateImportance(const std::vector<trace_line>& records) const;
    ValueTable normalizeImportanceTable(const ValueTable& table) const;
    ValueTable calculateKdensityTable(const ValueTable& table) const;
    std::vector<int> evit(const ValueTable& importance, const ValueTable& density) const;

    const CacheStats& stats() const { return _stats; }
    const std::vector<trace_line>& history() const { return _history; }
    std::vector<int> resident_ids() const;
    bool invariant() const;
    std::uint64_t metadata_bytes_lower_bound() const;
private:
    static ValueTable normalize(const ValueTable& table);
    std::list<std::pair<int, int>> _items;
    std::unordered_map<int, std::list<std::pair<int, int>>::iterator> _table;
    std::vector<trace_line> _history;
    std::unordered_map<int, std::uint64_t> _access_counts;
    std::uint64_t _c;
    std::string _file_name;
    CacheStats _stats;
    double _previous_ms = -1.0;
};
} // namespace latency_revision
