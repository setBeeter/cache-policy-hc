#include "score_incremental.h"

namespace latency_revision {
void SCOREIncrementalCache::observe(const BlockAccess& access) {
    // 【优化点 1】只执行新记录对应的一步，不从历史第 1 条重新计算。
    // 逐次乘 exp 的顺序与旧版重放完全一致；不能合并为一次总年龄指数，
    // 否则浮点舍入/下溢可能改变严格小于均值的淘汰决策。
    const double now_ms = access.time_ms();
    const auto inserted = _objects.try_emplace(access.target, SCOREObjectState{
        TemperatureRecord{access.target, 1000.0, 0.0, now_ms}, 1, 1.0});
    auto current = inserted.first;
    if (!inserted.second) {
        ++current->second.access_count;
        auto& record = current->second.record;
        const double age = now_ms - record.last_access_time;
        if (age < 0.0) throw std::runtime_error("SCORE incremental history moved backwards");
        record.temperature *= std::exp(-0.5 * age);
        require_finite(record.temperature, "invalid SCORE incremental temperature");
        record.last_access_time = now_ms;
        if (_has_previous_object) {
            auto previous = _objects.find(_previous_object);
            if (previous == _objects.end())
                throw std::runtime_error("SCORE incremental previous object missing");
            const double related = record.temperature +
                (record.temperature - previous->second.record.temperature) * std::exp(-0.5);
            require_finite(related, "invalid SCORE incremental related temperature");
            previous->second.record.related_temperature = related;
        }
        // Deliberately retain the source overwrite even if previous == current.
        record.related_temperature = record.temperature;
    }
    _previous_object = access.target;
    _has_previous_object = true;
}

double SCOREIncrementalCache::normalize(double value, double minimum, double maximum) {
    const double result = maximum == minimum ? 0.0 :
        value * ((value - minimum) / (maximum - minimum));
    require_finite(result, "invalid SCORE incremental normalization");
    return result;
}

void SCOREIncrementalCache::evaluate_into(SCORESnapshot& snapshot) const {
    // 【优化点 2】旧版同一对象的每条历史都会写入同一个密度值。
    // block 大小统一为 4096 后可按不同对象算一次；时间变化后的密度仍重算，
    // 不能复用过期分数，也不能把评分范围缩减为仅驻留的 1024 个对象。
    snapshot.entries.clear();
    snapshot.average = 0.0;
    double min_importance = (std::numeric_limits<double>::max)();
    double max_importance = (std::numeric_limits<double>::lowest)();
    double min_density = (std::numeric_limits<double>::max)();
    double max_density = (std::numeric_limits<double>::lowest)();
    for (const auto& object : _objects) {
        const auto& state = object.second;
        // Importance normalization includes ALL observed objects, including ones
        // excluded from density by zero age, exactly as the baseline does.
        require_finite(state.first_importance, "invalid SCORE incremental importance");
        min_importance = (std::min)(min_importance, state.first_importance);
        max_importance = (std::max)(max_importance, state.first_importance);
        const double age = _previous_ms - state.record.last_access_time;
        if (age <= 0.0) continue;
        const double density = 10.0 * state.record.temperature /
            (static_cast<double>(kBlockBytes) * age);
        require_finite(density, "invalid SCORE incremental density");
        min_density = (std::min)(min_density, density);
        max_density = (std::max)(max_density, density);
        snapshot.entries.push_back(SCOREEntry{object.first, density, state.first_importance});
    }
    if (snapshot.entries.empty()) return;
    double sum = 0.0;
    for (auto& entry : snapshot.entries) {
        entry.normalized_density = normalize(entry.density, min_density, max_density);
        entry.normalized_importance = normalize(entry.importance, min_importance, max_importance);
        entry.score = entry.normalized_importance + entry.normalized_density;
        require_finite(entry.score, "invalid SCORE incremental score");
        // std::map traversal preserves the baseline's sorted-ID floating sum.
        sum += entry.score;
    }
    require_finite(sum, "SCORE incremental score sum overflow");
    snapshot.average = sum / static_cast<double>(snapshot.entries.size());
}

AccessOutcome SCOREIncrementalCache::get(const BlockAccess& access) {
    validate_access(access, _previous_ms);
    _previous_ms = access.time_ms();
    // 【计时边界不变】命中、未命中、拒绝准入都必须先观察当前请求。
    // 不把温度维护移到输入解析/计时之前，也不从预加载数据读取未来记录。
    observe(access);
    AccessOutcome outcome;
    const auto hit = _table.find(access.target);
    if (hit != _table.end()) {
        outcome.hit = true;
        _items.splice(_items.begin(), _items, hit->second);
    } else {
        if (_capacity > 0 && _items.size() >= _capacity) {
            evaluate_into(_scratch);
            for (const auto& candidate : _scratch.entries) {
                if (!(candidate.score < _scratch.average)) continue;
                const auto victim = _table.find(candidate.object_id);
                if (victim == _table.end()) continue;
                _items.erase(victim->second);
                _table.erase(victim);
                ++outcome.evicted;
            }
        }
        if (_items.size() < _capacity) {
            _items.emplace_front(access.target, access.target);
            _table.emplace(access.target, _items.begin());
            outcome.admitted = true;
        }
    }
    _stats.finish(outcome, _items.size());
    return outcome;
}

SCORESnapshot SCOREIncrementalCache::score_snapshot() const {
    SCORESnapshot snapshot;
    evaluate_into(snapshot);
    return snapshot;
}

std::vector<int> SCOREIncrementalCache::resident_ids() const {
    std::vector<int> ids;
    for (const auto& item : _items) ids.push_back(item.first);
    return ids;
}

bool SCOREIncrementalCache::invariant() const {
    if (_items.size() > _capacity || _items.size() != _table.size() ||
        _has_previous_object != (_stats.requests != 0)) return false;
    for (auto it = _items.begin(); it != _items.end(); ++it) {
        const auto found = _table.find(it->first);
        if (found == _table.end() || found->second != it || it->first != it->second ||
            _objects.find(it->first) == _objects.end()) return false;
    }
    std::uint64_t count = 0;
    for (const auto& object : _objects) {
        const auto& state = object.second;
        if (state.record.object_id != object.first || state.access_count == 0 ||
            state.first_importance != 1.0 || !std::isfinite(state.record.temperature) ||
            state.record.temperature < 0.0 || !std::isfinite(state.record.related_temperature) ||
            !std::isfinite(state.record.last_access_time) ||
            state.record.last_access_time > _previous_ms) return false;
        count += state.access_count;
    }
    return count == _stats.requests;
}

std::uint64_t SCOREIncrementalCache::metadata_bytes_lower_bound() const {
    return sizeof(*this) + _items.size() * sizeof(decltype(_items)::value_type) +
        _table.size() * sizeof(decltype(_table)::value_type) +
        _objects.size() * sizeof(decltype(_objects)::value_type) +
        _scratch.entries.capacity() * sizeof(SCOREEntry);
}
} // namespace latency_revision
