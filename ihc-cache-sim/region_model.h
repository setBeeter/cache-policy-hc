#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <unordered_map>

namespace ihc_region {
using Tick = std::uint64_t;
// Only completed past returns or matured timeouts train the model.
// No trace pre-reading or future next-use lookup is available to this class.
class Predictor {
public:
    explicit Predictor(std::size_t capacity);
    void touch(Tick block, Tick now);
    double signal(Tick block, Tick now) const; // bounded [0,1]; .5 = no local evidence
    Tick positive_labels() const { return positive_; }
    Tick timeout_labels() const { return timeout_; }
    std::size_t groups() const { return groups_.size(); }
    std::size_t pending() const { return pending_.size(); }
    std::size_t pending_peak() const { return pending_peak_; }
    void self_check() const;
private:
    struct Hist { std::array<double,8> count{}; Tick updated = 0; };
    struct Exposure { Tick block, at; };
    Tick group(Tick block) const;
    void add(Tick block, Tick now, std::size_t bucket);
    std::array<double,8> decayed(const Hist& hist, Tick now) const;
    double conditional(const std::array<double,8>& count, double age) const;
    Tick horizon_, limit_;
    std::array<double,7> bounds_{};
    Hist global_;
    std::unordered_map<Tick,Hist> groups_;
    std::unordered_map<Tick,Tick> last_;
    std::deque<Exposure> pending_;
    Tick positive_ = 0, timeout_ = 0;
    std::size_t pending_peak_ = 0;
};
}
