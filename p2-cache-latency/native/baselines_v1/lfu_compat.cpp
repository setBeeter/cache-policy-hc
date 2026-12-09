#include "lfu_compat.h"
#include <limits>
#include <memory>

namespace latency_baselines {
cache_t* cache_struct_init(const char*, common_cache_params_t params, const char*) {
    if (params.consider_obj_metadata)
        throw std::invalid_argument("baseline LFU uses data-only capacity");
    auto cache = std::make_unique<cache_t>();
    cache->hashtable = new hashtable_t;
    cache->cache_size = params.cache_size;
    return cache.release();
}
void cache_struct_free(cache_t* cache) {
    for (const auto& entry : *cache->hashtable) delete entry.second;
    delete cache->hashtable;
    delete cache;
}
cache_obj_t* hashtable_find_obj_id(hashtable_t* table, obj_id_t id) {
    const auto it = table->find(id);
    return it == table->end() ? nullptr : it->second;
}
cache_obj_t* cache_find_base(cache_t* cache, const request_t* req, bool update_cache) {
    auto* obj = hashtable_find_obj_id(cache->hashtable, req->obj_id);
    if (obj && update_cache) ++obj->misc.freq; // 原 cache.c 相同步骤；不用于 LFU 排序。
    return obj;
}
bool cache_get_base(cache_t* cache, const request_t* req) {
    // 【适配原因】保留 cache.c 的 find -> evict-until-space -> insert 顺序。
    // 不读取未来请求；n_req 仅表示当前请求次序，不作为秒或毫秒。
    // <=2^53 保证原 double 频率排序键仍精确，超过支持域报错而不静默溢出。
    if (cache->n_req >= 9007199254740991LL)
        throw std::overflow_error("LFU request/frequency exceeds exact supported range");
    if (req->obj_size != latency_revision::kBlockBytes)
        throw std::invalid_argument("LFU baseline requires 4096-byte blocks");
    ++cache->n_req;
    latency_revision::AccessOutcome outcome;
    outcome.hit = cache->find(cache, req, true) != nullptr;
    if (!outcome.hit && req->obj_size <= cache->cache_size) {
        while (cache->occupied_byte > cache->cache_size - req->obj_size) {
            const auto before = cache->occupied_byte;
            cache->evict(cache, req);
            if (cache->occupied_byte >= before)
                throw std::logic_error("LFU eviction did not release data capacity");
            ++outcome.evicted;
        }
        cache->insert(cache, req);
        outcome.admitted = true;
    }
    cache->stats.finish(outcome, cache->n_obj);
    return outcome.hit;
}
cache_obj_t* cache_insert_base(cache_t* cache, const request_t* req) {
    if (req->obj_size > cache->cache_size ||
        cache->occupied_byte > cache->cache_size - req->obj_size)
        throw std::logic_error("LFU insert without capacity");
    auto obj = std::make_unique<cache_obj_t>();
    obj->obj_id = req->obj_id;
    obj->obj_size = req->obj_size;
    const auto inserted = cache->hashtable->emplace(obj->obj_id, obj.get());
    if (!inserted.second) throw std::logic_error("LFU duplicate insertion");
    cache->occupied_byte += obj->obj_size;
    ++cache->n_obj;
    return obj.release();
}
void cache_remove_obj_base(cache_t* cache, cache_obj_t* obj, bool remove_from_hashtable) {
    DEBUG_ASSERT(obj && cache->n_obj > 0 && cache->occupied_byte >= obj->obj_size);
    DEBUG_ASSERT(remove_from_hashtable); // 本实验不使用无删除所有权的旁路。
    const auto it = cache->hashtable->find(obj->obj_id);
    DEBUG_ASSERT(it != cache->hashtable->end() && it->second == obj);
    cache->occupied_byte -= obj->obj_size;
    --cache->n_obj;
    cache->hashtable->erase(it);
    delete obj; // 与原 hashtable_delete 一样释放对象，不能由 LFU 再次释放。
}
} // namespace latency_baselines
