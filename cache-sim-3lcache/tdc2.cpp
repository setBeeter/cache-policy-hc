#include "tdc2.h"
#include <cassert> 
#include <iostream>
#include <chrono>
#include <iomanip>
using namespace std;
using namespace std::chrono;
//��ʼ��һ����Ϊ grade_table �����飬���������ڴ洢��ͬ���д����ķ�ֵ����ֵ�������д��������Ӷ��ݼ����ݼ����� hit_set_grade_decay_rate ���ơ�
void tdcCache::calc_grade_table() {
    unsigned v = 1000000;
    grade_table.resize(hit_set_count);
    for (unsigned i = 0; i < hit_set_count; i++) {
        v = v * (1 - (hit_set_grade_decay_rate / 100.0));
        grade_table[i] = v;
    }
}
//��������������д������ض�Ӧ�ķ���������ṩ������������ grade_table �Ĵ�С���������� 0��
uint32_t tdcCache::get_grade(unsigned i) const {
    if (grade_table.size() <= i)
        return 0;
    return grade_table[i];
}

bool tdcCache::get(int oid, int size) {
    ++_get_count;//���������
    object_c obj(oid, size);
    //��黺������
    if (obj_map.find(oid) != obj_map.end()) {
        ++_hit_count;
        hit_set->setBit(obj.oid);
        return true;
    }
    //���µ�ǰ��С
    _current_size += obj.size;
    if (_current_size > _capacity) {
        //���ܽ��л����������������
        agent_work();
    }
    obj_set.push_front(obj);
    obj_map[oid] = obj_set.begin();// ��obj_map�и�����������λ�á�
    // ��hit_set�����øö����λ����ʾ��������
    hit_set->setBit(obj.oid);
    //���hit_set��ʣ���������㣬����renew_hit_set()���������»�ˢ��hit_set��
    if (hit_set->remain_capacity() <= 0) {
        renew_hit_set();
    }
    //����һ�����ԣ�����ȷ��obj_map��obj_set�Ĵ�Сһ�£��������ݽṹ��һ���ԡ�
    assert(obj_map.size() == obj_set.size());
    return true;
}
//������ objects_list_partial ����ȡһ���ֶ���Ȼ����� agent_maybe_evict �������Ƿ���̭��Щ����
// �������ִ�д����Ĺ�����ѡ��һ���ֶ��������̭��飬�����Ƿ�ɹ�ִ�й�����

bool tdcCache::agent_work() {
    vector<list<object_c>::iterator> ls;//������һ������Ϊls
    int selectedCount = objects_list_partial(ls);
    if (selectedCount > 0) {
       
        // ��ӡ ls �еĶ�����Ϣ
        std::cout << "Objects in ls after maybe_evict:" << std::endl;
        for (auto it = ls.begin(); it != ls.end(); ++it) {
            // �����õ������Է��� object_c ���󣬲���ӡ��Ϣ
            object_c& obj = **it; // ע��˫�ؽ����ã���Ϊ ls �洢����ָ�� list �ж���ĵ�����
            std::cout << "Object ID: " << obj.oid << ", Size: " << obj.size << std::endl;
        }
        return agent_maybe_evict(ls); // ���ش����Ƿ�ɹ�ִ�й���
    }
    return false; // ���û��ѡ���κζ����򷵻�false��ʾ����δ�ɹ�ִ��
}
//������������Ƿ���Ҫ�ӻ�������̭һЩ���������ݶ���ġ��¶ȡ��ʹ�С�������ܶȣ�Ȼ����ƽ���ܶȽ��бȽϣ�����ƽ���ܶȵĶ�����ܱ���̭��
bool tdcCache::agent_maybe_evict(vector<list<object_c>::iterator>& ls) {
    vector<pair<int, list<object_c>::iterator>> v;
    uint64_t dentisy_sum = 0;

    for (int i = 0; i < ls.size(); ++i) {
        auto now = system_clock::now();
        auto obj_local_mtime = ls[i]->mtime;

        std::time_t mtime_t = std::chrono::system_clock::to_time_t(obj_local_mtime);
        char buffer[26]; // ctime_s ��Ҫһ���㹻��Ļ��������洢����ַ���
        errno_t err = ctime_s(buffer, sizeof(buffer), &mtime_t);
        if (err == 0) {
            std::cout << "mtime: " << buffer;
        }
        else {
            std::cerr << "Error formatting time\n";
        }
        // ����ʱ���ж��Ƿ�������
        if (obj_local_mtime + seconds(static_cast<long long>(cache_min_evict_age)) > now) {
            // �������̫�����ᡱ��������
            continue;
        }

        int temp = 0;
        if (hit_set)
            agent_estimate_temp(ls[i], &temp);

        // ����ʱ��ת��Ϊ��
        auto duration = duration_cast<seconds>(now - obj_local_mtime).count();
        std::cout << "Duration: " << duration << " seconds" << std::endl;

        int density = 0;
        if (ls[i]->size * duration != 0) { // ����������
            density = temp / (ls[i]->size * duration);
        }
        else {
            std::cout << "Warning: division by zero (size * duration is 0)." << std::endl;
            continue; // ����ѡ���������ѭ��
        }

        dentisy_sum += density;

        v.push_back({ density, ls[i] });
    }
    std::cout << "Size of v: " << v.size() << std::endl; // ��ӡ v �Ĵ�С
    if (v.empty()) {
        return false;
    }
    uint64_t density_avg = dentisy_sum / v.size();

    bool evicted = false;
    for (int i = 0; i < v.size(); ++i) {
        if (v[i].first > density_avg) {
            continue;
        }
        auto it = v[i].second;
        if (obj_map.find(it->oid) == obj_map.end()) {
            return false;
        }
        _current_size -= it->size;
        auto temp_it = obj_map[it->oid];
        obj_map.erase(it->oid);
        _next = obj_set.erase(temp_it);
        evicted = true;
    }
    return evicted;
}

//��������ӻ�����ѡ��һ���ֶ��������̭��顣
int tdcCache::objects_list_partial(vector<list<object_c>::iterator>& ls) {
    // �������Ϊ�գ���ֱ�ӷ���
    if (obj_set.empty()) {
        ls.clear(); // ȷ�����������ӳ�����ĵ�ǰ״̬
        return 0; // û��ѡ�еĶ���
    }

    int n = max(1, static_cast<int>(obj_map.size() * osd_pool_default_cache_max_evict_check_size));
    ls.resize(n);
    int selectedCount = 0; // ���ڼ�¼ѡ��Ķ�������

    for (int i = 0; i < n; ++i) {
        if (_next == obj_set.end()) {
            _next = obj_set.begin();
        }

        // ���ﲻ��Ҫ�ټ�� _next != obj_set.end()����Ϊ�����Ѿ�����������Ϊ�յ����
        ls[i] = _next;
        ++_next;
        ++selectedCount;
    }

    return selectedCount;
}



//����������Ƹ��������ڻ����еġ��¶ȡ���һ������������Ҫ�Ե�ָ�꣩�������ݶ����ڲ�ͬʱ������������������¶ȡ�
void tdcCache::agent_estimate_temp(const list<object_c>::iterator& it, int* temp) {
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

// class density_compare{ 
// public:
//     bool operator()(pair<int,list<object_c>::iterator> a, pair<int,list<object_c>::iterator> b){
//         return a.first < b.first;
//     }
// };


//����Ҫ��ʱ�������������� hit_set��������һ����¡�����������ڿ��ټ������Ƿ�����ڻ����У���
void tdcCache::renew_hit_set() {
    time_t t;
    time(&t);
    t += hit_set_map.size();
    hit_set_map.insert(pair<time_t, BloomFilter>(t, *(hit_set)));
    BloomFilter* bf = new BloomFilter(bloomfilter_max);
    hit_set = bf;
}

void tdcCache::statics() {
    cout << "trace:" << _file_name << " tdc_cache:"
        << "\tcache_size:" << _capacity
        << "\trequest:" << _get_count
        << "\thit:" << _hit_count
        << "\thit_rate: " << 1.0 * _hit_count / _get_count << endl;
}

