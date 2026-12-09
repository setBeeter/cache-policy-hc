#pragma once
#include <cstdint>
#include <set>
#include <stdexcept>

namespace latency_revision {
// Intentionally an EXACT std::set, NOT a probabilistic Bloom filter.
// A window counts observations (duplicates included), matching source setBit calls.
class BloomFilter {
public:
    explicit BloomFilter(std::uint64_t capacity = 10000)
        : _capacity(capacity), _remaining(capacity) {
        if (capacity == 0) throw std::invalid_argument("zero filter observation window");
    }
    void setBit(int id) {
        if (_remaining == 0) throw std::logic_error("filter window must rotate before reuse");
        _set.insert(id);
        --_remaining;
    }
    bool checkBit(int id) const { return _set.find(id) != _set.end(); }
    std::uint64_t remain_capacity() const { return _remaining; }
    std::uint64_t observations() const { return _capacity - _remaining; }
    std::uint64_t distinct_size() const { return _set.size(); }
    std::uint64_t entries_bytes_lower_bound() const { return _set.size() * sizeof(int); }
private:
    std::set<int> _set;
    std::uint64_t _capacity;
    std::uint64_t _remaining;
};
} // namespace latency_revision
