#pragma once
// 【LFU 依赖适配层，不是重写淘汰算法】LFU.cpp / abstractRank.hpp 是本地源码副本。
// 原因：独立 VS 项目没有 GLib/libCacheSim 完整运行时；只适配本实验启用的
// 固定 4096-byte 对象、无 TTL/预取/准入器、元数据不占数据容量的 base 接口。
// 原 LFU 的 std::set + 指针到迭代器映射、频率及同频次序全部在复制品中保留。
#include "../revised_v1/TraceLine.h"
#include <cstdint>
#include <stdexcept>
#include <unordered_map>

#ifndef DEBUG_ASSERT
#define DEBUG_ASSERT(condition) do { if (!(condition)) throw std::logic_error("LFU invariant: " #condition); } while (false)
#endif

namespace latency_baselines {
using obj_id_t = int;
struct request_t { obj_id_t obj_id; std::uint64_t obj_size; };
struct cache_obj_t {
    obj_id_t obj_id = 0;
    std::uint64_t obj_size = 0;
    struct { std::int64_t freq = 0; } lfu;
    struct { std::int64_t freq = 0; } misc; // 保留原 cache_find_base 的辅助计数工作。
};
using hashtable_t = std::unordered_map<obj_id_t, cache_obj_t*>;
struct common_cache_params_t {
    std::uint64_t cache_size;
    bool consider_obj_metadata = false;
};
struct cache_t {
    std::uint64_t cache_size = 0;
    std::uint64_t occupied_byte = 0;
    std::uint64_t n_obj = 0;
    std::int64_t n_req = 0;
    std::uint64_t obj_md_size = 0;
    void* eviction_params = nullptr;
    hashtable_t* hashtable = nullptr;
    cache_t* (*cache_init)(common_cache_params_t, const char*) = nullptr;
    void (*cache_free)(cache_t*) = nullptr;
    bool (*get)(cache_t*, const request_t*) = nullptr;
    cache_obj_t* (*find)(cache_t*, const request_t*, bool) = nullptr;
    cache_obj_t* (*insert)(cache_t*, const request_t*) = nullptr;
    void (*evict)(cache_t*, const request_t*) = nullptr;
    bool (*remove)(cache_t*, obj_id_t) = nullptr;
    latency_revision::CacheStats stats;
};
cache_t* cache_struct_init(const char*, common_cache_params_t, const char*);
void cache_struct_free(cache_t*);
cache_obj_t* hashtable_find_obj_id(hashtable_t*, obj_id_t);
cache_obj_t* cache_find_base(cache_t*, const request_t*, bool);
bool cache_get_base(cache_t*, const request_t*);
cache_obj_t* cache_insert_base(cache_t*, const request_t*);
void cache_remove_obj_base(cache_t*, cache_obj_t*, bool);
cache_t* LFUCpp_init(common_cache_params_t, const char*);
} // namespace latency_baselines
