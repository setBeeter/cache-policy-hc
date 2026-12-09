#include "region_model.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ihc_region {
namespace {
void expect(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }
double sum(const std::array<double,8>& x) { double n=0; for(double a:x) n+=a; return n; }
}
Predictor::Predictor(std::size_t capacity)
    : horizon_(static_cast<Tick>(capacity)), limit_(horizon_ * 64) {
    expect(capacity > 0 && capacity < 100000000, "Invalid predictor capacity");
    const double h = static_cast<double>(horizon_);
    bounds_ = {h / 2, h, 2 * h, 4 * h, 8 * h, 16 * h, 64 * h};
}

Tick Predictor::group(Tick block) const {
    return block / 128;
}

std::array<double,8> Predictor::decayed(const Hist& hist, Tick now) const {
    expect(now>=hist.updated,"Predictor clock moved backwards");
    auto x=hist.count;
    const double half_life = 64.0 * static_cast<double>(horizon_);
    const double decay=std::exp2(-static_cast<double>(now-hist.updated)/half_life);
    for(double& a:x) a*=decay;
    return x;
}
void Predictor::add(Tick block, Tick now, std::size_t bucket) {
    auto update=[&](Hist& hist) {
        hist.count=decayed(hist,now);
        hist.updated=now;
        hist.count[bucket]+=1;
    };
    update(global_); update(groups_[group(block)]);
}
void Predictor::touch(Tick block, Tick now) {
    const auto previous = last_.find(block);
    // Strict expiry before the current access: a return exactly at the limit succeeds.
    while(!pending_.empty() && now-pending_.front().at>limit_) {
        const auto old=pending_.front(); pending_.pop_front();
        if(last_.at(old.block)==old.at) {
            add(old.block,now,7); ++timeout_;
        }
    }
    if(previous!=last_.end()) {
        const Tick gap=now-previous->second;
        if(gap<=limit_) {
            std::size_t bucket=0;
            while (bucket < 6 && static_cast<double>(gap) > bounds_[bucket]) ++bucket;
            add(block,now,bucket); ++positive_;
        }
    }
    last_[block]=now;
    pending_.push_back({block,now});
    pending_peak_=(std::max)(pending_peak_,pending_.size());
}
double Predictor::conditional(const std::array<double,8>& count, double age) const {
    // Piecewise-uniform finite return-gap bins; overflow is censored at limit_,
    // not labelled "never returns". Predictions beyond limit_ are unsupported.
    if(age>=bounds_.back()) return 0;
    const double end=age+static_cast<double>(horizon_);
    double survivors=count[7], near=0, lower=0;
    for(std::size_t k=0;k<7;++k) {
        const double upper=bounds_[k],width=upper-lower;
        survivors+=count[k]*std::clamp((upper-age)/width,0.0,1.0);
        const double overlap=(std::max)(0.0,(std::min)(upper,end)-(std::max)(lower,age));
        near+=count[k]*overlap/width; lower=upper;
    }
    return survivors>1e-20?near/survivors:0;
}
double Predictor::signal(Tick block, Tick now) const {
    const auto found=groups_.find(group(block));
    const auto object=last_.find(block);
    if(found==groups_.end() || object==last_.end()) return 0.5;
    const auto base = decayed(global_, now);
    auto local = decayed(found->second, now);
    const double base_total=sum(base);
    if(base_total<1e-12) return 0.5;
    // 128 pseudo-observations = one Segment's block count. This shrinks a
    // sparsely observed group toward the global model without min-max scaling.
    constexpr double prior=128;
    for(std::size_t k=0;k<8;++k) local[k]+=prior*base[k]/base_total;
    const double age=static_cast<double>(now-object->second);
    const double lift=conditional(local,age)-conditional(base,age);
    const double value=0.5+0.5*std::clamp(lift,-1.0,1.0);
    expect(std::isfinite(value)&&value>=0&&value<=1,"Invalid bounded region signal");
    return value;
}
void Predictor::self_check() const {
    for(const auto& item:groups_) for(double x:item.second.count)
        expect(std::isfinite(x)&&x>=0,"Invalid histogram count");
    expect(pending_.size()<=limit_+1,"Exposure horizon bound");
}

} // namespace ihc_region
