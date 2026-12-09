#include "ihc.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace ihc {
namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::logic_error(message);
}

void finite_nonnegative(double value) {
    if (!std::isfinite(value) || value < 0) {
        throw std::runtime_error("Non-finite or negative heat/score feature");
    }
}

void increment(Count& value, Count amount = 1) {
    if (amount > (std::numeric_limits<Count>::max)() - value) {
        throw std::overflow_error("Counter overflow");
    }
    value += amount;
}

} // namespace

void Config::validate() const {
    if (!capacity || capacity >= 100000000) {
        throw std::invalid_argument("IHC capacity must be between 1 and 99999999 blocks");
    }
}

double Stats::hit_rate() const {
    return block_access_count ? static_cast<double>(real_hit) / block_access_count : 0.0;
}

std::size_t score_candidates(std::vector<Candidate>& items, const Config& config) {
    if (items.empty()) throw std::logic_error("No eviction candidates");
    double min_object = items.front().object_heat, max_object = min_object;
    for (const auto& candidate : items) {
        finite_nonnegative(candidate.object_heat);
        finite_nonnegative(candidate.interval_value);
        min_object = (std::min)(min_object, candidate.object_heat);
        max_object = (std::max)(max_object, candidate.object_heat);
    }
    const double object_denominator = max_object - min_object + config.epsilon;
    finite_nonnegative(object_denominator);
    std::size_t victim = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        auto& c = items[i];
        c.norm_object = (c.object_heat - min_object) / object_denominator;
        c.score = config.alpha_score * c.norm_object +
            (1.0 - config.alpha_score) * c.interval_value;
        finite_nonnegative(c.score);
        if (c.score < items[victim].score) victim = i;
    }
    return victim;
}

bool Cache::Queue::contains(Block block) const { return positions.find(block) != positions.end(); }

void Cache::Queue::remove(Block block) {
    auto it = positions.find(block);
    require(it != positions.end(), "Queue remove: missing block");
    keys.erase(it->second.iterator);
    const std::size_t slot=it->second.slot;
    const Block moved=members.back();
    members[slot]=moved;
    if(moved!=block) positions.at(moved).slot=slot;
    members.pop_back();
    positions.erase(it);
}

void Cache::Queue::push_front(Block block) {
    require(!contains(block), "Queue insert: duplicate block");
    keys.push_front(block);
    increment(clock);
    positions.emplace(block, Position{keys.begin(),members.size(),clock});
    members.push_back(block);
}

void Cache::Queue::move_front(Block block) {
    auto it = positions.find(block);
    require(it != positions.end(), "Queue move: missing block");
    keys.splice(keys.begin(), keys, it->second.iterator);
    increment(clock);
    it->second.recency=clock;
}

Cache::Cache(Config config) : config_(std::move(config)),
    region_(config_.capacity) {
    config_.validate();
    hot_target_ = config_.capacity / 2;
    // Reserve only the bounded working buffer; history can grow beyond C.
    candidates_.reserve((std::min)(config_.candidates, config_.capacity));
}

Count Cache::current_period() const {
    return stats_.io_count ? 1 + (stats_.io_count - 1) / config_.period_io : 0;
}

double Cache::read_heat(const Heat& heat) const {
    const Count period = current_period();
    if (!period) return 0;
    require(heat.committed_period <= period, "Heat from a future period");
    // After end_io on a boundary, this period has already been committed.
    if (heat.committed_period == period) return heat.committed;
    const Count gap = period - heat.committed_period;
    // Includes exactly one rho for the current provisional period. This is
    // algebraically rho * H(t-1), not an access-triggered EMA update.
    double value = heat.committed * std::pow(config_.rho_object, static_cast<double>(gap));
    if (heat.active_period == period && heat.count) {
        double contribution = static_cast<double>(heat.count);
        require(heat.last_io <= stats_.io_count, "Object last access is in the future");
        contribution *= std::exp(-config_.lambda_object *
            static_cast<double>(stats_.io_count - heat.last_io));
        value += contribution;
    }
    finite_nonnegative(value);
    return value;
}

void Cache::touch_object(Block block) {
    auto& heat = objects_[block];
    const Count period = current_period();
    if (heat.active_period != period) {
        require(!heat.count, "Uncommitted object count from an earlier period");
        heat.active_period = period;
        active_objects_.push_back(block);
    }
    increment(heat.count);
    heat.last_io = stats_.io_count;
}

void Cache::begin_io(Block first, Count blocks) {
    require(!io_active_, "An I/O is already active");
    if (!blocks || blocks - 1 > (std::numeric_limits<Block>::max)() - first) {
        throw std::invalid_argument("Invalid block range");
    }
    if (blocks > (std::numeric_limits<Count>::max)() - stats_.block_access_count) {
        throw std::overflow_error("Block access counter would overflow");
    }
    increment(stats_.io_count);
    io_active_ = true;
    expected_block_ = first;
    blocks_remaining_ = blocks;
}

AccessEvent Cache::access_block(Block block) {
    require(io_active_ && blocks_remaining_, "No block is pending in the active I/O");
    require(block == expected_block_, "Blocks must be replayed in ascending original order");
    region_.touch(block, stats_.block_access_count+1);
    touch_object(block);
    increment(stats_.block_access_count);
    AccessEvent event;
    event.io = stats_.io_count;
    event.block = block;

    const bool in_hot = hot_.contains(block), in_warm = warm_.contains(block);
    const bool in_gh = ghost_hot_.contains(block), in_gw = ghost_warm_.contains(block);
    require(static_cast<int>(in_hot) + in_warm + in_gh + in_gw <= 1,
        "Block appears in multiple queues");
    if (in_hot) {
        event.kind = AccessKind::HotHit;
        increment(stats_.real_hit);
        increment(stats_.hot_hit);
        hot_.move_front(block);
    } else if (in_warm) {
        event.kind = AccessKind::WarmHit;
        increment(stats_.real_hit);
        increment(stats_.warm_hit);
        increment(stats_.promotions);
        warm_.remove(block);
        hot_.push_front(block);
    } else {
        increment(stats_.miss);
        if (in_gh) {
            event.kind = AccessKind::GhostHotMiss;
            increment(stats_.ghost_hot_hit);
            ghost_hot_.remove(block);
            ghost_eviction_order_.erase(block);
            if (hot_target_ < config_.capacity) ++hot_target_;
        } else if (in_gw) {
            event.kind = AccessKind::GhostWarmMiss;
            increment(stats_.ghost_warm_hit);
            ghost_warm_.remove(block);
            ghost_eviction_order_.erase(block);
            if (hot_target_) --hot_target_;
        }
        if (hot_.keys.size() + warm_.keys.size() == config_.capacity) evict_one(event);
        if (in_gh || in_gw) hot_.push_front(block);
        else warm_.push_front(block);
        trim_ghosts();
    }
    --blocks_remaining_;
    if (blocks_remaining_) ++expected_block_;
    validate_sizes();
    return event;
}

void Cache::evict_one(AccessEvent& event) {
    bool from_hot = hot_.keys.size() > hot_target_;
    Queue* queue = from_hot ? &hot_ : &warm_;
    if (queue->keys.empty()) {
        from_hot = !from_hot;
        queue = from_hot ? &hot_ : &warm_;
    }
    require(!queue->keys.empty(), "Full cache has no victim queue");
    candidates_.clear();
    const auto append=[&](Block block) {
        Candidate candidate;
        candidate.block = block;
        candidate.object_heat = object_heat(block);
        candidate.interval_value = interval_value(block);
        candidate.queue_recency = queue->positions.at(block).recency;
        candidates_.push_back(candidate);
    };
    const std::size_t target=(std::min)(config_.candidates,queue->keys.size());
    const std::size_t tail = (std::min)(std::size_t{8}, target);
    for(auto it=queue->keys.rbegin();it!=queue->keys.rend()&&candidates_.size()<tail;++it)
        append(*it);
    // Stateless SplitMix64 stream, fixed seed and eviction ordinal.
    Count state=0x243f6a8885a308d3ULL+eviction_order_;
    for(std::size_t attempt=0;candidates_.size()<target&&attempt<4*target;++attempt) {
        state+=0x9e3779b97f4a7c15ULL;
        Count z=state;
        z=(z^(z>>30))*0xbf58476d1ce4e5b9ULL;
        z=(z^(z>>27))*0x94d049bb133111ebULL;
        z^=z>>31;
        const Block block=queue->members[static_cast<std::size_t>(z%queue->members.size())];
        if(std::none_of(candidates_.begin(),candidates_.end(),
            [&](const Candidate& c){return c.block==block;})) append(block);
    }
    // Small queues and unlucky duplicates are completed deterministically.
    for(auto it=queue->keys.rbegin();it!=queue->keys.rend()&&candidates_.size()<target;++it)
        if(std::none_of(candidates_.begin(),candidates_.end(),
            [&](const Candidate& c){return c.block==*it;})) append(*it);
    std::sort(candidates_.begin(),candidates_.end(),
        [](const Candidate& a,const Candidate& b){return a.queue_recency<b.queue_recency;});
    Count distinct_groups=0;
    for(std::size_t i=0;i<candidates_.size();++i) {
        bool first=true;
        for(std::size_t j=0;j<i;++j)
            if(candidates_[j].block/kSegmentBlocks==candidates_[i].block/kSegmentBlocks) {
                first=false;break;
            }
        if(first) ++distinct_groups;
    }
    increment(stats_.candidate_physical_groups_total,distinct_groups);
    if(distinct_groups==1) increment(stats_.candidate_single_group_evictions);
    const std::size_t index = score_candidates(candidates_, config_);
    std::size_t object_index = 0;
    for (std::size_t k=1; k<candidates_.size(); ++k) {
        if (candidates_[k].norm_object < candidates_[object_index].norm_object) object_index=k;
    }
    if (index!=object_index) increment(stats_.region_changed_victims);
    const auto& victim = candidates_[index];
    const Count n = static_cast<Count>(candidates_.size());
    if (!stats_.evict_hot && !stats_.evict_warm) stats_.candidate_min = n;
    stats_.candidate_min = (std::min)(stats_.candidate_min, n);
    stats_.candidate_max = (std::max)(stats_.candidate_max, n);
    increment(stats_.candidate_total, n);
    const bool flat = std::all_of(candidates_.begin(), candidates_.end(),
        [&](const Candidate& c) { return c.interval_value == candidates_.front().interval_value; });
    if (flat) increment(stats_.flat_interval_evictions);
    event.evicted = true;
    event.victim_hot = from_hot;
    event.victim = victim.block;
    event.object_only_victim = candidates_[object_index].block;
    event.victim_score = victim.score;
    event.candidate_count = candidates_.size();
    queue->remove(victim.block);
    Queue& ghost = from_hot ? ghost_hot_ : ghost_warm_;
    require(!ghost_hot_.contains(victim.block) && !ghost_warm_.contains(victim.block),
        "Resident victim already in a Ghost queue");
    ghost.push_front(victim.block);
    increment(eviction_order_);
    ghost_eviction_order_.emplace(victim.block, eviction_order_);
    increment(from_hot ? stats_.evict_hot : stats_.evict_warm);
}

void Cache::trim_ghosts() {
    while (ghost_hot_.keys.size() + ghost_warm_.keys.size() > config_.capacity) {
        Queue* queue = &ghost_hot_;
        if (queue->keys.empty() || (!ghost_warm_.keys.empty() &&
            ghost_eviction_order_.at(ghost_warm_.keys.back()) <
            ghost_eviction_order_.at(ghost_hot_.keys.back()))) {
            queue = &ghost_warm_;
        }
        const Block old = queue->keys.back();
        queue->remove(old);
        require(ghost_eviction_order_.erase(old) == 1, "Missing Ghost timestamp");
        increment(stats_.ghost_trims);
    }
}

void Cache::commit_period() {
    const Count period = current_period();
    require(stats_.io_count % config_.period_io == 0, "Early period commit");
    for (const Block block : active_objects_) {
        auto& heat = objects_.at(block);
        heat.committed = read_heat(heat);
        heat.committed_period = period;
        heat.active_period = 0;
        heat.count = 0;
    }
    active_objects_.clear();
    increment(stats_.completed_periods);
}

void Cache::end_io() {
    require(io_active_ && !blocks_remaining_, "Cannot end I/O before all blocks are processed");
    if (stats_.io_count % config_.period_io == 0) commit_period();
    io_active_ = false;
    validate_sizes();
}

void Cache::process_io(Block first, Count blocks) {
    begin_io(first, blocks);
    for (Count i = 0; i < blocks; ++i) access_block(first + i);
    end_io();
}

double Cache::object_heat(Block block) const {
    const auto it = objects_.find(block);
    return it == objects_.end() ? 0 : read_heat(it->second);
}

double Cache::interval_value(Block block) const {
    return region_.signal(block, stats_.block_access_count);
}

Snapshot Cache::snapshot() const {
    return { {hot_.keys.begin(), hot_.keys.end()}, {warm_.keys.begin(), warm_.keys.end()},
        {ghost_hot_.keys.begin(), ghost_hot_.keys.end()},
        {ghost_warm_.keys.begin(), ghost_warm_.keys.end()}, hot_target_ };
}

void Cache::validate_sizes() const {
    require(hot_target_ <= config_.capacity, "HOT target out of bounds");
    require(hot_.keys.size() + warm_.keys.size() <= config_.capacity, "Resident capacity exceeded");
    require(ghost_hot_.keys.size() + ghost_warm_.keys.size() <= config_.capacity, "Ghost capacity exceeded");
    require(ghost_hot_.keys.size() + ghost_warm_.keys.size() == ghost_eviction_order_.size(),
        "Ghost timestamp count mismatch");
    require(stats_.real_hit + stats_.miss == stats_.block_access_count, "Hit/miss count mismatch");
    require(stats_.hot_hit + stats_.warm_hit == stats_.real_hit, "Hit distribution mismatch");
    require(stats_.ghost_hot_hit + stats_.ghost_warm_hit <= stats_.miss, "Ghost hit counted as real hit");
}

void Cache::validate_full() const {
    validate_sizes();
    std::unordered_set<Block> all;
    const auto check = [&](const Queue& queue, bool ghost) {
        require(queue.keys.size() == queue.positions.size(), "Queue index size mismatch");
        require(queue.members.size()==queue.keys.size(),"Queue sampling index size mismatch");
        Count previous_order = (std::numeric_limits<Count>::max)();
        Count previous_recency = (std::numeric_limits<Count>::max)();
        for (auto it = queue.keys.begin(); it != queue.keys.end(); ++it) {
            require(all.insert(*it).second, "Duplicate across queues");
            const auto& pos=queue.positions.at(*it);
            require(pos.iterator == it, "Queue iterator mismatch");
            require(pos.slot<queue.members.size()&&queue.members[pos.slot]==*it,"Queue sampling slot mismatch");
            require(pos.recency<previous_recency,"Queue recency order mismatch");
            previous_recency=pos.recency;
            require(objects_.find(*it) != objects_.end(), "Missing object metadata");
            if (ghost) {
                const Count order = ghost_eviction_order_.at(*it);
                require(order <= previous_order, "Ghost chronology mismatch");
                previous_order = order;
            }
        }
    };
    check(hot_, false);
    check(warm_, false);
    check(ghost_hot_, true);
    check(ghost_warm_, true);
}

} // namespace ihc
