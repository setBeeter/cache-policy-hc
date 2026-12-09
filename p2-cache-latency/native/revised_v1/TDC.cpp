#include "TDC.h"
#include <algorithm>
#include <cmath>

namespace latency_revision {
std::vector<std::pair<int, double>> TDCCache::densities(
    std::uint64_t cycle, double now_ms) const {
    std::vector<std::pair<int, double>> result;
    for (const auto& item : _items) {
        auto object = temperatureTable.find(item.first);
        if (object == temperatureTable.end()) continue;
        auto record = object->second.find(cycle);
        // Preserve source: ONLY current-cycle records participate in eviction.
        if (record == object->second.end()) continue;
        const double age_seconds = (now_ms - record->second.last_access_time) / 1000.0;
        if (age_seconds <= 0.0) continue;
        const double denominator = static_cast<double>(record->second.size) * age_seconds;
        if (!(denominator > 0.0)) continue;
        const double density = record->second.temperature / denominator;
        require_finite(density, "invalid TDC density");
        result.emplace_back(item.first, density);
    }
    std::sort(result.begin(), result.end());
    return result;
}

AccessOutcome TDCCache::get(const BlockAccess& access) {
    validate_access(access, _previous_ms);
    _previous_ms = access.time_ms();
    const auto cycle = access.cycle();
    AccessOutcome outcome;
    const auto hit = _table.find(access.target);
    double temperature = 0.0;
    if (hit != _table.end()) {
        outcome.hit = true;
        _items.splice(_items.begin(), _items, hit->second);
        // Source HIT rule: overwrite, not accumulate and not rebased at cycle boundary.
        temperature = 1000000.0 * std::pow(0.5, static_cast<double>(cycle));
    } else {
        if (_capacity > 0 && _items.size() >= _capacity) {
            const auto table = densities(cycle, access.time_ms());
            if (!table.empty()) {
                double sum = 0.0;
                for (const auto& entry : table) sum += entry.second;
                require_finite(sum, "TDC density sum overflow");
                const double average = sum / static_cast<double>(table.size());
                for (const auto& entry : table) {
                    if (!(entry.second < average)) continue; // strict source threshold
                    auto victim = _table.find(entry.first);
                    if (victim == _table.end()) continue;
                    _items.erase(victim->second);
                    _table.erase(victim);
                    ++outcome.evicted;
                }
            }
        }
        // Source MISS rule: sum stored temperatures in periods 1..n-1.
        // Retain the explicit scan, including its real implementation cost.
        const auto& history = temperatureTable[access.target];
        for (std::uint64_t n = 1; n < cycle; ++n) {
            auto previous = history.find(n);
            if (previous != history.end()) temperature += previous->second.temperature;
        }
    }
    require_finite(temperature, "invalid TDC temperature");
    // Observe every request, including misses that could not be admitted.
    temperatureTable[access.target][cycle] =
        temp{cycle, temperature, kBlockBytes, access.time_ms()};
    if (!outcome.hit && _items.size() < _capacity) {
        _items.emplace_front(access.target, access.target);
        _table.emplace(access.target, _items.begin());
        outcome.admitted = true;
    }
    _stats.finish(outcome, _items.size());
    return outcome;
}

std::vector<int> TDCCache::resident_ids() const {
    std::vector<int> ids;
    for (const auto& item : _items) ids.push_back(item.first);
    return ids;
}
bool TDCCache::invariant() const {
    if (_items.size() > _capacity || _items.size() != _table.size()) return false;
    for (auto it = _items.begin(); it != _items.end(); ++it) {
        const auto found = _table.find(it->first);
        if (found == _table.end() || found->second != it) return false;
    }
    for (const auto& object : temperatureTable) {
        for (const auto& entry : object.second) {
            const auto& record = entry.second;
            if (record.n != entry.first || record.size != kBlockBytes ||
                !std::isfinite(record.temperature) || record.temperature < 0.0 ||
                !std::isfinite(record.last_access_time)) return false;
        }
    }
    return true;
}
std::uint64_t TDCCache::metadata_bytes_lower_bound() const {
    std::uint64_t bytes = sizeof(*this) +
        _items.size() * sizeof(decltype(_items)::value_type) +
        _table.size() * sizeof(decltype(_table)::value_type) +
        temperatureTable.size() * sizeof(decltype(temperatureTable)::value_type);
    for (const auto& object : temperatureTable) {
        bytes += object.second.size() * sizeof(decltype(object.second)::value_type);
    }
    return bytes;
}
} // namespace latency_revision
