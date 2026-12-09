#pragma once
// 【LRU 时延独立副本】复制自 Project1/lru.h，原文件及原始字节快照不修改。
// 原因：接入统一统计、修复未初始化 miss；链表和哈希表及 LRU 决策不变。
// 仅本副本的 GBK 注释机械转为 UTF-8，适配工程 /utf-8 编译选项。
#include "../revised_v1/TraceLine.h"
#include <string>
#include <vector>

#include <unordered_map>
#include <list>
#include <sstream>
#include <cstdint>


namespace latency_baselines {
class LRUCache {

public:
    explicit LRUCache(int c, std::string file_name) :
        _capacity(c), _miss_count(0), _hit_count(0), _get_count(0), _file_name(file_name) {}

    LRUCache(const LRUCache&) = delete;
    LRUCache& operator=(const  LRUCache&) = delete;

    ~LRUCache() {}

public:
    int get(int target);
    std::string statics();
    latency_revision::CacheStats stats() const;
    std::vector<int> resident_ids() const;
    bool invariant() const;
    std::uint64_t metadata_bytes_lower_bound() const;

private:
    std::list<std::pair<int, int>> _items; // (target, cache_addr) 链表
    std::unordered_map<int, std::list<std::pair<int, int>>::iterator> _table;//哈希表
    int _capacity;
    std::uint64_t _miss_count; // 【修复】初始化并扩为 64 位，不参与淘汰决策。
    std::uint64_t _hit_count;
    std::uint64_t _get_count;
    std::string _file_name;
    std::uint64_t _evictions = 0;
    std::uint64_t _max_resident = 0;
};
} // namespace latency_baselines
