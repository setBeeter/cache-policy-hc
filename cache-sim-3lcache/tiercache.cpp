#include "tiercache.h"
#include <chrono>
#include <list>
#include <map>
#include <iostream>
#include <cassert> 
using namespace std;
using namespace std::chrono;
//grade_table������,�����е�ÿ��Ԫ�ش�����ͬ���д����µķ�ֵ����ʼֵΪ1000000������ÿ�μ���hit_set_grade_decay_rate�ٷֱȡ�
void CephTierCache::calc_grade_table() {
    unsigned v = 1000000;
    grade_table.resize(hit_set_count);
    for (unsigned i = 0; i < hit_set_count; i++) {
        v = v * (1 - (hit_set_grade_decay_rate / 100.0));
        grade_table[i] = v;

    }
}
//�������д���i��ȡ��Ӧ�ķ�ֵ�����i������grade_table�Ĵ�С������0
uint32_t CephTierCache::get_grade(unsigned i) const {
    if (grade_table.size() <= i)
        return 0;
    return grade_table[i];
}
//��������Ļ�ȡ����,����_get_count���ж϶����Ƿ����ڻ����У������У������δ���У������¶��󲢿��ܴ���agent_work()��ά�ֻ����С��
bool CephTierCache::get(int oid, int size) {
    ++_get_count;
    object_c obj(oid, size);
    if (obj_map.find(oid) != obj_map.end()) {
        ++_hit_count;
        hit_set->setBit(obj.oid);
        return true;
    }
    _current_size += obj.size;
    if (_current_size > _capacity) {
        agent_work();
    }
    obj_set.push_front(obj);
    obj_map[oid] = obj_set.begin();
    hit_set->setBit(obj.oid);

    if (hit_set->remain_capacity() <= 0) {
        renew_hit_set();
    }
    assert(obj_map.size() == obj_set.size());
    return true;
}

//������������ġ��¶ȡ���������һ�����ȼ�����Ҫ�ԵĶ���������������ʷ���������
void CephTierCache::agent_estimate_temp(const list<object_c>::iterator& it, int* temp) {
    *temp = 0;
    if (hit_set->checkBit(it->oid))
        *temp = 1000000;
    unsigned i = 0;
    int last_n = hit_set_search_last_n;
    for (map<time_t, BloomFilter>::reverse_iterator p = hit_set_map.rbegin(); last_n > 0 && p != hit_set_map.rend(); ++p, ++i) {
        if (p->second.checkBit(it->oid)) {
            *temp += get_grade(i);
            --last_n;
        }
    }
}

//����һ�����ֶ����б�����Щ������ܻᱻ�����
int CephTierCache::objects_list_partial(vector<list<object_c>::iterator>& ls) {
    if (obj_set.empty()) {
        ls.clear();
        return 0;
    }
    int n = obj_map.size() * osd_pool_default_cache_max_evict_check_size;//����Ҫѡ��Ķ�������
    n = max(1, n);//��֤�������ٴ���һ������
    ls.clear();
    ls.reserve(n);
    auto it = _next; // ʹ�þֲ��������������޸� _next ��״̬
    for (int i = 0; i < n; ++i) {
        // ȷ��������û�е��� obj_set ��ĩβ
        if (it == obj_set.end()) {
            it = obj_set.begin(); // �������ĩβ�����¿�ʼ
        }

        // ��鵱ǰ�����Ƿ��� obj_map ��
        if (obj_map.find(it->oid) == obj_map.end()) {
            // ��������� obj_map �У���ͨ����ʾ�߼�����
            // ��������������Ӵ������߼�
            break;
        }

        ls.push_back(it); // ���ӵ������� ls

        // �ƶ�����һ��Ԫ�أ�ȷ������Խ��
        ++it;
        if (it == obj_set.end() && i < n - 1) {
            it = obj_set.begin(); // ��ֹ���һ��Ԫ�غ��и������
        }
    }
    // ���� _next Ϊ��һ�ε����Ŀ�ʼ��
    _next = it;
    return static_cast<int>(ls.size()); // ������ѡ���������
}

//���ݴ�objects_list_partial()�õ��ĺ�ѡ�����б�,ִ��ʵ�ʵ��������
bool CephTierCache::agent_work() {
    vector<list<object_c>::iterator> ls;
    int selectedCount = objects_list_partial(ls);
    bool workExecuted = false;

    // �ڳ������ǰ��ӡ ls �еĶ�����Ϣ
    std::cout << "Selected objects for possible eviction:" << std::endl;
    for (int i = 0; i < ls.size(); ++i) {
        // �����õ��������� object_c ���󣬲���ӡ oid �� size
        object_c& obj = *(ls[i]); // ע��˫�ؽ�����
        std::cout << "Object ID: " << obj.oid << ", Size: " << obj.size << std::endl;

        if (agent_maybe_evict(ls[i])) {
            workExecuted = true;
        }
    }

    return workExecuted; // �����Ƿ�ɹ�ִ�й���
}
//�ж��Ƿ�Ӧ�ôӻ�����������Ƴ����ض��������漰������ġ��¶ȡ����Լ����Ƿ�̫�»�̫���ȡ��������������ʣ���
bool CephTierCache::agent_maybe_evict(list<object_c>::iterator& it) {
    // ʹ�� std::chrono ��ȡ��ǰʱ���
    auto now = system_clock::now();
    // ���� object_c ���е� mtime �Ѿ����޸�Ϊ std::chrono::system_clock::time_point ����
    auto obj_local_mtime = it->mtime;
    // ����ʱ���������Ƿ�"̫����"�����
    // cache_min_evict_age ��Ҫ������Ϊ��λ�ĳ���ʱ��
    if (obj_local_mtime + seconds(static_cast<long long>(cache_min_evict_age)) > now) {
        // ���������޸�ʱ�������С���������ڵ�ǰʱ�䣬������
        return false;
    }
    int temp = 0;
    uint64_t temp_upper = 0, temp_lower = 0;
    if (hit_set)
        agent_estimate_temp(it, &temp);
    temp_hist.add(temp);

    temp_hist.get_position_micro(temp, &temp_lower, &temp_upper);
    if (1000000 - temp_upper <= evict_effort) {
        // cout<<__func__<<" skip (too hot) "<<it->oid<<" "<<temp<<" upper: "<<temp_upper<<endl;
        return false;
    }
    // cout<<__func__<<"\t"<<it->oid<<"\t"<<temp<<"\t"<<temp_upper<<endl;
    if (obj_map.find(it->oid) == obj_map.end()) {
        return false;
    }
    _current_size -= it->size;
    auto temp_it = obj_map[it->oid];
    obj_map.erase(it->oid);    //map<int, list<object_c>::iterator> obj_map;
    _next = obj_set.erase(temp_it);   //list<object_c> obj_set;
    return true;
}
//�����м��ϵ���������ʱ�������µ����м��ϣ��������ɵ��������ݡ�
void CephTierCache::renew_hit_set() {
    time_t t;
    time(&t);
    t += hit_set_map.size();
    hit_set_map.insert(pair<time_t, BloomFilter>(t, *(hit_set)));
    BloomFilter* bf = new BloomFilter(bloomfilter_max);
    hit_set = bf;
}

void CephTierCache::statics() {
    cout << "trace:" << _file_name << " ceph_tier_cache:"
        << "\tcache_size:" << _capacity
        << "\trequest:" << _get_count
        << "\thit:" << _hit_count
        << "\thit_rate: " << 1.0 * _hit_count / _get_count << endl;
}

