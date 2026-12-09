#pragma once
#include "TraceLine.h"
#include "bloomfilter.h"
#include "histogram.h"
#include <list>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace latency_revision {
struct object_c {
    double mtime; // synthetic admission time in milliseconds; hits do NOT refresh it
    int oid;
    std::uint64_t size;
};

class CephTierCache {
public:
    explicit CephTierCache(std::uint64_t capacity_bytes, std::string file_name = {});
    CephTierCache(const CephTierCache&) = delete;
    CephTierCache& operator=(const CephTierCache&) = delete;
    AccessOutcome get(const BlockAccess& access);
    std::uint32_t get_grade(unsigned i) const;
    int estimated_temperature(int id) const;
    bool eligible_by_age(int id, double now_ms) const;
    const CacheStats& stats() const { return _stats; }
    std::vector<int> resident_ids() const;
    std::uint64_t current_size_bytes() const { return _current_size; }
    std::size_t history_window_count() const { return hit_set_map.size(); }
    std::uint64_t current_window_observations() const { return hit_set.observations(); }
    bool invariant() const;
    std::uint64_t metadata_bytes_lower_bound() const;
private:
    void calc_grade_table();
    int objects_list_partial(std::vector<std::list<object_c>::iterator>& candidates);
    bool agent_maybe_evict(std::list<object_c>::iterator it, double now_ms);
    std::uint64_t agent_work(double now_ms);
    void record_access(int id);
    void renew_hit_set();

    std::list<object_c> obj_set;
    std::map<int, std::list<object_c>::iterator> obj_map;
    std::vector<std::uint32_t> grade_table;
    pow2_hist_t temp_hist;
    BloomFilter hit_set; // value ownership: no leaked old or current filters
    std::map<std::uint64_t, BloomFilter> hit_set_map; // ALL historical windows retained
    std::uint64_t _capacity;
    std::uint64_t _current_size = 0; // actual resident bytes, never pending insertions
    std::string _file_name;
    CacheStats _stats;
    double _previous_ms = -1.0;
    std::uint64_t _next_window = 0;
    std::list<object_c>::iterator _next;
    static constexpr double cache_min_evict_age_ms = 800.0;
    static constexpr unsigned hit_set_count = 3;
    static constexpr unsigned hit_set_grade_decay_rate = 40;
    static constexpr std::uint64_t bloomfilter_max = 10000;
    static constexpr unsigned hit_set_search_last_n = 3;
    static constexpr unsigned evict_effort = 5000;
    static constexpr double max_evict_check_fraction = 0.005;
};
} // namespace latency_revision
