#pragma once
// 【本地源码副本适配】来自 libCacheSim/cache/eviction/cpp/abstractRank.hpp。
// 原因：改用本项目 base 类型；pq、itr_map、比较器与 pop 次序不变。

#include <math.h>

#include <fstream>
#include <iostream>
#include <map>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "lfu_compat.h"

using namespace std;

namespace latency_baselines {
namespace eviction {

/* cache_obj, priority, request_vtime
 * we use request_vtime to order objects with the same priority (FIFO) **/
// using pq_node_type = tuple<cache_obj_t *, double, int64_t>;
// const pq_node_type INVALID_PQ_PAIR{nullptr, 0, -1};

struct pq_node_type {
  cache_obj_t *obj;
  double priority;
  int64_t last_request_vtime;

  pq_node_type(cache_obj_t *obj, double priority, int64_t last_request_vtime)
      : obj(obj), priority(priority), last_request_vtime(last_request_vtime){};

  void print() const {
    // 【Windows 类型适配】long 为 32 位，不能截断源 int64 请求序号。
    printf("obj %d, priority %f, last_request_vtime %lld\n",
           obj->obj_id, priority, static_cast<long long>(last_request_vtime));
  }

  bool operator<(const pq_node_type &rhs) const {
    if (this->priority == rhs.priority) {
      /* use FIFO when objects have the same priority */
      return this->last_request_vtime < rhs.last_request_vtime;
    }

    return this->priority < rhs.priority;
  }

  bool operator==(const pq_node_type &n) {
    return this->obj->obj_id == n.obj->obj_id;
  }
};

class abstractRank {
  /* ranking based eviction algorithm */

 public:
  abstractRank() = default;

  inline pq_node_type peek_lowest_score() {
    if (pq.empty()) throw std::logic_error("LFU peek on empty candidates");
    auto p = pq.begin();
    pq_node_type p_copy(*p);

    return std::move(p_copy);
  }

  inline pq_node_type pop_lowest_score() {
    if (pq.empty()) throw std::logic_error("LFU eviction on empty candidates");
    auto p = pq.begin();
    pq_node_type p_copy(*p);
    // itr_map.erase(get<0>(*p));
    itr_map.erase(p->obj);
    pq.erase(p);

    return std::move(p_copy);
  }

  inline void remove_obj(cache_t *cache, cache_obj_t *obj) {
    const auto found = itr_map.find(obj);
    if (found == itr_map.end()) throw std::logic_error("LFU missing removal iterator");
    auto itr = found->second;
    pq.erase(itr);
    itr_map.erase(obj);
    cache_remove_obj_base(cache, obj, true);
  }

  inline bool remove(cache_t *cache, obj_id_t obj_id) {
    cache_obj_t *obj = hashtable_find_obj_id(cache->hashtable, obj_id);
    if (obj == nullptr) {
      return false;
    }
    remove_obj(cache, obj);

    return true;
  }

  std::set<pq_node_type> pq{};
  std::unordered_map<cache_obj_t *, std::set<pq_node_type>::iterator> itr_map{};

 private:
};
}  // namespace eviction
}  // namespace latency_baselines
