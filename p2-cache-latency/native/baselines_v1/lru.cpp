#include "lru.h"
// 【适配原因】保留原 get(int) 主路径，只补计数/边界；全部在批量计时内调用。
namespace latency_baselines {
int LRUCache::get(int target) {
    ++_get_count;
    if (_capacity <= 0) {
        ++_miss_count; // 容量为零只拒绝准入，也要记录本次请求。
        return -1;
    }

    auto it = _table.find(target);
    if (it != _table.end()) {

        ++_hit_count;
        _items.splice(_items.begin(), _items, it->second);
        return _items.front().second;
    }
    else {
        // 缓存未命中
        _miss_count++;  // 增加未命中计数器
        if (_items.size() >= static_cast<std::size_t>(_capacity)) {
            _table.erase(_items.back().first);
            _items.pop_back();
            ++_evictions;
        }
        _items.emplace_front(target, target);
        _table[target] = _items.begin();
        _max_resident = (std::max)(_max_resident, static_cast<std::uint64_t>(_items.size()));
        return _items.front().second;
    }
    /*当缓存未命中时，需要淘汰一个对象以腾出空间。

    首先，将要淘汰的对象放在队尾（因为它是最久未被访问的对象，符合LRU策略）。

    然后，将新访问的对象插入到队列的前面，表示它是最近访问的对象。

    最后，淘汰队尾的对象，这样就完成了淘汰操作。*/
}
std::string LRUCache::statics() {
    std::stringstream s;
    s << "trace:" << _file_name << " lru_cache:"
        << " cache_size:" << _capacity
        << " request:" << _get_count
        << " hit:" << _hit_count
        << " miss:" << _miss_count  // 添加未命中次数
        << " hit_rate:" << (_get_count == 0 ? 0.0 : 1.0 * _hit_count / _get_count) << std::endl;
    return s.str();
}

latency_revision::CacheStats LRUCache::stats() const {
    return {_get_count, _hit_count, _capacity > 0 ? _miss_count : 0,
        _capacity > 0 ? 0 : _miss_count, _evictions, _max_resident};
}
std::vector<int> LRUCache::resident_ids() const {
    std::vector<int> ids;
    for (const auto& item : _items) ids.push_back(item.first);
    return ids;
}
bool LRUCache::invariant() const {
    if (_items.size() != _table.size() ||
        _items.size() > static_cast<std::size_t>((std::max)(0, _capacity))) return false;
    for (auto it = _items.begin(); it != _items.end(); ++it) {
        const auto found = _table.find(it->first);
        if (found == _table.end() || found->second != it || it->second != it->first) return false;
    }
    return true;
}
std::uint64_t LRUCache::metadata_bytes_lower_bound() const {
    // 只在计时结束后读取；不是实际或峰值内存，不含链表/哈希节点额外开销。
    return sizeof(*this) + _items.size() * sizeof(decltype(_items)::value_type) +
        _table.size() * sizeof(decltype(_table)::value_type);
}
} // namespace latency_baselines
