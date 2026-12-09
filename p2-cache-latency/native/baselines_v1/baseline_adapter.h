#pragma once
// 【仅时延项目适配】本文件不实现淘汰策略，分别调用复制的 LRUCache::get
// 与 LFUCpp_get/cache_get_base；算法更新和内存操作全部留在 get 的计时范围内。
#include "lru.h"
#include "abstractRank.hpp"
#include <limits>

namespace latency_baselines {
inline int checked_lru_capacity(std::uint64_t blocks) {
    if (blocks > static_cast<std::uint64_t>((std::numeric_limits<int>::max)()))
        throw std::invalid_argument("LRU block capacity does not fit source int");
    return static_cast<int>(blocks);
}
class LRUBenchmarkCache {
public:
    explicit LRUBenchmarkCache(std::uint64_t blocks) : _cache(checked_lru_capacity(blocks), "P2") {}
    void get(const latency_revision::BlockAccess& access) { _cache.get(access.target); }
    latency_revision::CacheStats stats() const { return _cache.stats(); }
    std::vector<int> resident_ids() const { return _cache.resident_ids(); }
    bool invariant() const { return _cache.invariant(); }
    std::uint64_t metadata_bytes_lower_bound() const {
        return sizeof(*this) - sizeof(_cache) + _cache.metadata_bytes_lower_bound();
    }
private:
    LRUCache _cache;
};

class LFUBenchmarkCache {
public:
    explicit LFUBenchmarkCache(std::uint64_t blocks) {
        if (blocks > (std::numeric_limits<std::uint64_t>::max)() / latency_revision::kBlockBytes)
            throw std::invalid_argument("LFU byte capacity overflow");
        _cache = LFUCpp_init({blocks * latency_revision::kBlockBytes, false}, nullptr);
    }
    ~LFUBenchmarkCache() { _cache->cache_free(_cache); }
    LFUBenchmarkCache(const LFUBenchmarkCache&) = delete;
    LFUBenchmarkCache& operator=(const LFUBenchmarkCache&) = delete;
    void get(const latency_revision::BlockAccess& access) {
        const request_t req{access.target, latency_revision::kBlockBytes};
        _cache->get(_cache, &req);
    }
    const latency_revision::CacheStats& stats() const { return _cache->stats; }
    std::vector<int> resident_ids() const {
        std::vector<int> ids;
        for (const auto& item : rank().pq) ids.push_back(item.obj->obj_id);
        return ids; // 原排序：低频到高频，同频为最近访问序号升序。
    }
    std::vector<std::pair<int, std::int64_t>> frequencies() const {
        std::vector<std::pair<int, std::int64_t>> result;
        for (const auto& item : rank().pq) result.emplace_back(item.obj->obj_id, item.obj->lfu.freq);
        return result;
    }
    bool invariant() const {
        const auto& r = rank();
        if (_cache->n_obj != _cache->hashtable->size() || r.pq.size() != _cache->n_obj ||
            r.itr_map.size() != r.pq.size() || _cache->occupied_byte > _cache->cache_size ||
            _cache->occupied_byte != _cache->n_obj * latency_revision::kBlockBytes) return false;
        for (auto it = r.pq.begin(); it != r.pq.end(); ++it) {
            const auto* obj = it->obj;
            const auto found = _cache->hashtable->find(obj->obj_id);
            const auto iterator = r.itr_map.find(it->obj);
            if (found == _cache->hashtable->end() || found->second != obj ||
                iterator == r.itr_map.end() || iterator->second != it || obj->lfu.freq < 1 ||
                it->priority != static_cast<double>(obj->lfu.freq) ||
                it->last_request_vtime < 1 || it->last_request_vtime > _cache->n_req) return false;
        }
        return true;
    }
    bool remove_for_test(int id) { return _cache->remove(_cache, id); }
    std::uint64_t metadata_bytes_lower_bound() const {
        const auto& r = rank();
        return sizeof(*this) + sizeof(*_cache) + sizeof(r) + sizeof(*_cache->hashtable) +
            _cache->n_obj * sizeof(cache_obj_t) +
            _cache->hashtable->size() * sizeof(hashtable_t::value_type) +
            r.pq.size() * sizeof(decltype(r.pq)::value_type) +
            r.itr_map.size() * sizeof(decltype(r.itr_map)::value_type);
    }
private:
    const eviction::abstractRank& rank() const {
        return *static_cast<const eviction::abstractRank*>(_cache->eviction_params);
    }
    cache_t* _cache = nullptr;
};
} // namespace latency_baselines
