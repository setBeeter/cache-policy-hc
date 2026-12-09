#include "tiercache.h"
#include <algorithm>
#include <cmath>

namespace latency_revision {
CephTierCache::CephTierCache(std::uint64_t bytes, std::string name)
    : hit_set(bloomfilter_max), _capacity(bytes), _file_name(std::move(name)),
      _next(obj_set.end()) {
    calc_grade_table();
}
void CephTierCache::calc_grade_table() {
    std::uint32_t v = 1000000;
    grade_table.resize(hit_set_count);
    for (unsigned i = 0; i < hit_set_count; ++i) {
        v = static_cast<std::uint32_t>(v * (1.0 - hit_set_grade_decay_rate / 100.0));
        grade_table[i] = v;
    }
}
std::uint32_t CephTierCache::get_grade(unsigned i) const {
    return i < grade_table.size() ? grade_table[i] : 0;
}
int CephTierCache::estimated_temperature(int id) const {
    int temperature = hit_set.checkBit(id) ? 1000000 : 0;
    unsigned i = 0;
    unsigned last_n = hit_set_search_last_n;
    // Preserve source: last_n counts MATCHING windows, not merely visited windows.
    // Grades beyond the first three windows are zero, but the scan is retained.
    for (auto it = hit_set_map.rbegin(); last_n > 0 && it != hit_set_map.rend(); ++it, ++i) {
        if (it->second.checkBit(id)) {
            temperature += static_cast<int>(get_grade(i));
            --last_n;
        }
    }
    return temperature;
}
bool CephTierCache::eligible_by_age(int id, double now_ms) const {
    const auto it = obj_map.find(id);
    return it != obj_map.end() && now_ms - it->second->mtime >= cache_min_evict_age_ms;
}
int CephTierCache::objects_list_partial(std::vector<std::list<object_c>::iterator>& candidates) {
    candidates.clear();
    if (obj_set.empty()) return 0;
    auto n = static_cast<std::size_t>(obj_set.size() * max_evict_check_fraction);
    n = (std::min)(obj_set.size(), (std::max)(std::size_t{1}, n));
    candidates.reserve(n); // source Project1_3LCache clear/reserve fix, never resize+push
    auto it = _next;
    for (std::size_t i = 0; i < n; ++i) {
        if (it == obj_set.end()) it = obj_set.begin();
        candidates.push_back(it++);
    }
    _next = it;
    return static_cast<int>(candidates.size());
}
bool CephTierCache::agent_maybe_evict(std::list<object_c>::iterator it, double now_ms) {
    if (now_ms - it->mtime < cache_min_evict_age_ms) return false;
    const int temperature = estimated_temperature(it->oid);
    temp_hist.add(temperature); // source cumulative probe histogram, no new decay policy
    std::uint64_t lower = 0, upper = 0;
    if (temp_hist.get_position_micro(temperature, &lower, &upper) != 0) return false;
    if (1000000ULL - upper <= evict_effort) return false;
    auto found = obj_map.find(it->oid);
    if (found == obj_map.end()) throw std::runtime_error("CacheTier candidate/map mismatch");
    _current_size -= it->size;
    obj_map.erase(found);
    _next = obj_set.erase(it); // source cursor update; other list iterators remain valid
    return true;
}
std::uint64_t CephTierCache::agent_work(double now_ms) {
    std::vector<std::list<object_c>::iterator> candidates;
    objects_list_partial(candidates);
    std::uint64_t removed = 0;
    for (auto it : candidates) removed += agent_maybe_evict(it, now_ms) ? 1 : 0;
    return removed; // ONE source candidate pass, no invented exhaustive fallback
}
void CephTierCache::renew_hit_set() {
    // Preserve the source copy/history-retention work, repair only ownership.
    hit_set_map.emplace(_next_window++, hit_set);
    hit_set = BloomFilter(bloomfilter_max);
}
void CephTierCache::record_access(int id) {
    hit_set.setBit(id);
    if (hit_set.remain_capacity() == 0) renew_hit_set(); // hits and bypasses rotate too
}
AccessOutcome CephTierCache::get(const BlockAccess& access) {
    validate_access(access, _previous_ms);
    _previous_ms = access.time_ms();
    const object_c object{access.time_ms(), access.target, kBlockBytes};
    AccessOutcome outcome;
    if (obj_map.find(object.oid) != obj_map.end()) {
        outcome.hit = true;
    } else {
        if (object.size <= _capacity && _current_size > _capacity - object.size)
            outcome.evicted = agent_work(access.time_ms());
        if (object.size <= _capacity && _current_size <= _capacity - object.size) {
            obj_set.push_front(object);
            obj_map.emplace(object.oid, obj_set.begin());
            _current_size += object.size;
            outcome.admitted = true;
        }
    }
    // Preserve eviction-before-record order; observe even a rejected miss.
    record_access(object.oid);
    _stats.finish(outcome, obj_set.size());
    return outcome;
}
std::vector<int> CephTierCache::resident_ids() const {
    std::vector<int> ids;
    for (const auto& object : obj_set) ids.push_back(object.oid);
    return ids;
}
bool CephTierCache::invariant() const {
    if (obj_set.size() != obj_map.size() || _current_size > _capacity) return false;
    std::uint64_t sum = 0;
    bool cursor_valid = _next == obj_set.end();
    for (auto it = obj_set.begin(); it != obj_set.end(); ++it) {
        const auto found = obj_map.find(it->oid);
        if (found == obj_map.end() || found->second != it || it->size != kBlockBytes ||
            !std::isfinite(it->mtime)) return false;
        sum += it->size;
        cursor_valid = cursor_valid || _next == it;
    }
    return sum == _current_size && cursor_valid &&
        hit_set.remain_capacity() > 0 && hit_set.observations() < bloomfilter_max;
}
std::uint64_t CephTierCache::metadata_bytes_lower_bound() const {
    std::uint64_t bytes = sizeof(*this) +
        obj_set.size() * sizeof(decltype(obj_set)::value_type) +
        obj_map.size() * sizeof(decltype(obj_map)::value_type) +
        grade_table.capacity() * sizeof(std::uint32_t) +
        temp_hist.h.capacity() * sizeof(std::uint64_t) +
        hit_set.entries_bytes_lower_bound() +
        hit_set_map.size() * sizeof(decltype(hit_set_map)::value_type);
    for (const auto& window : hit_set_map) bytes += window.second.entries_bytes_lower_bound();
    return bytes;
}
} // namespace latency_revision
