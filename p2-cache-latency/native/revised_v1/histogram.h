#pragma once
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace latency_revision {
// IMPORTANT: retain the SOURCE'S CLZ bin mapping, not the bit-length mapping
// described by its comments. Correcting that ordering would be a DIFFERENT policy.
// Only signed-shift UB, empty outputs and counter/percentage overflow are repaired.
inline unsigned cbits(std::int32_t value) {
    if (value < 0) throw std::invalid_argument("negative histogram temperature");
    if (value == 0) return 0;
    std::uint32_t bits = static_cast<std::uint32_t>(value);
    unsigned leading = 0;
    for (std::uint32_t mask = 0x80000000u; (bits & mask) == 0; mask >>= 1) ++leading;
    return leading;
}
struct pow2_hist_t {
    std::vector<std::uint64_t> h;
    void add(std::int32_t value) {
        const auto bin = cbits(value);
        if (h.size() <= bin) h.resize(bin + 1, 0);
        if (h[bin] == (std::numeric_limits<std::uint64_t>::max)())
            throw std::overflow_error("histogram counter overflow");
        ++h[bin];
    }
    static std::uint64_t micro(std::uint64_t part, std::uint64_t total) {
        if (total == 0) return 0;
        if (part <= (std::numeric_limits<std::uint64_t>::max)() / 1000000ULL)
            return part * 1000000ULL / total;
        return static_cast<std::uint64_t>(
            static_cast<long double>(part) * 1000000.0L / total);
    }
    int get_position_micro(std::int32_t value, std::uint64_t* lower, std::uint64_t* upper) const {
        *lower = *upper = 0;
        if (value < 0) return -1;
        const auto bin = cbits(value);
        std::uint64_t lower_sum = 0, upper_sum = 0, total = 0;
        for (std::size_t i = 0; i < h.size(); ++i) {
            if (h[i] > (std::numeric_limits<std::uint64_t>::max)() - total)
                throw std::overflow_error("histogram total overflow");
            total += h[i];
            if (i <= bin) upper_sum += h[i];
            if (i < bin) lower_sum += h[i];
        }
        if (total == 0) return -1;
        *lower = micro(lower_sum, total);
        *upper = micro(upper_sum, total);
        return 0;
    }
};
} // namespace latency_revision
