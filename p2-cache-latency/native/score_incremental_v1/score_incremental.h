#pragma once
// ============================================================================
// 【仅时延项目的 SCORE 优化副本 / p2-score-inc-v1 / 2026-11-11】
// 修改原因：原版每次满缓存未命中都重放全部历史，重复访问越多成本越高。
// 此副本逐请求维护原公式的状态，淘汰时仅逐不同对象重算一次当前密度。
// 不修改 native/revised_v1/score.* 或两个旧项目；score 模式继续作对照。
// 不改变策略时间、评分域、浮点逐次衰减、同分/零年龄/准入规则。
// 所有维护与评分都在 get() 内，仍完整计入算法时延；不预读未来数据。
// ============================================================================
#include "../revised_v1/score.h"
#include <map>

namespace latency_revision {

struct SCOREObjectState {
    TemperatureRecord record;
    std::uint64_t access_count;
    double first_importance; // FIRST observation, never changed into latest frequency
};

struct SCOREEntry {
    int object_id;
    double density;
    double importance;
    double normalized_density = 0.0;
    double normalized_importance = 0.0;
    double score = 0.0;
};

struct SCORESnapshot {
    std::vector<SCOREEntry> entries; // ascending object ID, same sum/victim order as v1
    double average = 0.0;
};

class SCOREIncrementalCache {
public:
    explicit SCOREIncrementalCache(std::uint64_t blocks, std::string file_name = {})
        : _capacity(blocks), _file_name(std::move(file_name)) {}
    SCOREIncrementalCache(const SCOREIncrementalCache&) = delete;
    SCOREIncrementalCache& operator=(const SCOREIncrementalCache&) = delete;

    AccessOutcome get(const BlockAccess& access);
    const CacheStats& stats() const { return _stats; }
    const std::map<int, SCOREObjectState>& object_states() const { return _objects; }
    std::vector<int> resident_ids() const;
    bool invariant() const;
    std::uint64_t metadata_bytes_lower_bound() const;

    // Read-only diagnostics for differential tests; the benchmark never calls this.
    // Tests use a separate scratch vector so they cannot preallocate the timed one.
    SCORESnapshot score_snapshot() const;

private:
    void observe(const BlockAccess& access);
    void evaluate_into(SCORESnapshot& snapshot) const;
    static double normalize(double value, double minimum, double maximum);

    std::list<std::pair<int, int>> _items;
    std::unordered_map<int, std::list<std::pair<int, int>>::iterator> _table;
    // All observed objects survive eviction/bypass. Ordered storage avoids sorting
    // identical IDs on every score rebuild, without changing the scoring domain.
    std::map<int, SCOREObjectState> _objects;
    SCORESnapshot _scratch; // retained allocation, counted in persistent metadata bound
    std::uint64_t _capacity;
    std::string _file_name;
    CacheStats _stats;
    double _previous_ms = -1.0;
    int _previous_object = 0;
    bool _has_previous_object = false;
};
} // namespace latency_revision
