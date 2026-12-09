#include "score.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace latency_revision {
SCORECache::TemperatureTable SCORECache::calculateTemperature(
    const std::vector<trace_line>& records) const {
    const double k = 0.5; // per synthetic millisecond, explicitly approved
    TemperatureTable table;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& trace = records[i];
        const int id = trace.starting_block;
        auto it = table.find(id);
        if (it == table.end()) {
            table.emplace(id, TemperatureRecord{id, 1000.0, 0.0, trace.current_time});
        } else {
            const double age = trace.current_time - it->second.last_access_time;
            if (age < 0.0) throw std::runtime_error("SCORE history time moved backwards");
            // Preserve source expression: no additional heat on repeat access.
            it->second.temperature *= std::exp(-k * age);
            require_finite(it->second.temperature, "invalid SCORE temperature");
            it->second.last_access_time = trace.current_time;
            if (i > 0) {
                auto previous = table.find(records[i - 1].starting_block);
                if (previous != table.end()) {
                    const double related = it->second.temperature +
                        (it->second.temperature - previous->second.temperature) * std::exp(-k);
                    require_finite(related, "invalid SCORE related temperature");
                    previous->second.related_temperature = related;
                }
            }
            it->second.related_temperature = it->second.temperature;
        }
    }
    return table;
}

SCORECache::ValueTable SCORECache::calculateDensity(
    const TemperatureTable& temperatures, const std::vector<trace_line>& records) const {
    ValueTable result;
    if (records.empty()) return result;
    const double now_ms = records.back().current_time;
    // Deliberately retain the source's full history scan on each full-cache miss.
    for (const auto& trace : records) {
        auto it = temperatures.find(trace.starting_block);
        if (it == temperatures.end()) continue;
        const double age = now_ms - it->second.last_access_time;
        if (age <= 0.0) continue; // protected: no epsilon and no division by zero
        const double object_size = static_cast<double>(trace.size_of_blocks) * kBlockBytes;
        if (!(object_size > 0.0)) throw std::runtime_error("invalid SCORE block size");
        const double value = 10.0 * it->second.temperature / (object_size * age);
        require_finite(value, "invalid SCORE density");
        result[trace.starting_block] = value;
    }
    return result;
}

SCORECache::ValueTable SCORECache::calculateImportance(
    const std::vector<trace_line>& records) const {
    ValueTable result;
    for (const auto& trace : records) {
        // Preserve FIRST-record access_count, not a newly invented frequency score.
        result.emplace(trace.starting_block, static_cast<double>(trace.access_count));
    }
    return result;
}

SCORECache::ValueTable SCORECache::normalize(const ValueTable& table) {
    ValueTable result;
    if (table.empty()) return result;
    double minimum = (std::numeric_limits<double>::max)();
    double maximum = (std::numeric_limits<double>::lowest)();
    for (const auto& entry : table) {
        require_finite(entry.second, "non-finite SCORE normalization input");
        minimum = (std::min)(minimum, entry.second);
        maximum = (std::max)(maximum, entry.second);
    }
    for (const auto& entry : table) {
        // Same all-equal convention as the source importance normalization.
        const double value = maximum == minimum ? 0.0 :
            entry.second * ((entry.second - minimum) / (maximum - minimum));
        require_finite(value, "invalid SCORE normalized value");
        result.emplace(entry.first, value);
    }
    return result;
}

SCORECache::ValueTable SCORECache::normalizeImportanceTable(const ValueTable& table) const {
    return normalize(table);
}
SCORECache::ValueTable SCORECache::calculateKdensityTable(const ValueTable& table) const {
    return normalize(table);
}

std::vector<int> SCORECache::evit(const ValueTable& importance, const ValueTable& density) const {
    std::vector<std::pair<int, double>> scores;
    for (const auto& entry : importance) {
        auto it = density.find(entry.first);
        if (it == density.end()) continue;
        const double score = entry.second + it->second;
        require_finite(score, "invalid SCORE score");
        scores.emplace_back(entry.first, score);
    }
    std::sort(scores.begin(), scores.end()); // deterministic reduction and victim order
    if (scores.empty()) return {};
    double sum = 0.0;
    for (const auto& entry : scores) sum += entry.second;
    require_finite(sum, "SCORE score sum overflow");
    const double average = sum / static_cast<double>(scores.size());
    std::vector<int> victims;
    for (const auto& entry : scores) {
        if (entry.second < average) victims.push_back(entry.first);
    }
    return victims;
}

AccessOutcome SCORECache::get(const BlockAccess& access) {
    validate_access(access, _previous_ms);
    _previous_ms = access.time_ms();
    const auto count = ++_access_counts[access.target];
    // Observation, allocation and counting are INSIDE get(), hence timed on hits too.
    _history.push_back(trace_line{access.target, 1, 0, access.request_number, count,
                                  access.time_ms(), access.original_line, access.sequence});
    AccessOutcome outcome;
    auto hit = _table.find(access.target);
    if (hit != _table.end()) {
        outcome.hit = true;
        _items.splice(_items.begin(), _items, hit->second);
    } else {
        if (_c > 0 && _items.size() >= _c) {
            const auto temperature = calculateTemperature(_history);
            const auto density = calculateDensity(temperature, _history);
            const auto importance = calculateImportance(_history);
            const auto kd = calculateKdensityTable(density);
            const auto ki = normalizeImportanceTable(importance);
            const auto victims = evit(ki, kd);
            // Source scoring domain is ALL observed history; delete resident intersection.
            for (int id : victims) {
                auto it = _table.find(id);
                if (it == _table.end()) continue;
                _items.erase(it->second);
                _table.erase(it);
                ++outcome.evicted;
            }
        }
        if (_items.size() < _c) {
            _items.emplace_front(access.target, access.target);
            _table.emplace(access.target, _items.begin());
            outcome.admitted = true;
        }
    }
    _stats.finish(outcome, _items.size());
    return outcome;
}

std::vector<int> SCORECache::resident_ids() const {
    std::vector<int> ids;
    for (const auto& item : _items) ids.push_back(item.first);
    return ids;
}
bool SCORECache::invariant() const {
    if (_items.size() > _c || _items.size() != _table.size() ||
        _history.size() != _stats.requests) return false;
    for (auto it = _items.begin(); it != _items.end(); ++it) {
        auto found = _table.find(it->first);
        if (found == _table.end() || found->second != it || it->first != it->second) return false;
    }
    std::uint64_t count = 0;
    for (const auto& entry : _access_counts) count += entry.second;
    return count == _stats.requests;
}
std::uint64_t SCORECache::metadata_bytes_lower_bound() const {
    return sizeof(*this) + _items.size() * sizeof(decltype(_items)::value_type) +
        _table.size() * sizeof(decltype(_table)::value_type) +
        _history.capacity() * sizeof(trace_line) +
        _access_counts.size() * sizeof(decltype(_access_counts)::value_type);
}
} // namespace latency_revision
