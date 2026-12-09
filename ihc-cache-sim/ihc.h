#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <string>
#include <unordered_map>
#include <vector>
#include "region_model.h"

namespace ihc {

using Block = std::uint64_t;
using Count = std::uint64_t;
constexpr Count kSegmentBlocks = 128;
constexpr Count kBlockBytes = 4096;
inline constexpr const char* kImplementationVersion = "ihc-v2-long-survival";

struct Config {
    std::size_t capacity = 10000;
    static constexpr Count period_io = 1024;
    static constexpr double rho_object = 0.8408964152537145;
    static constexpr double lambda_object = 0.0006769015435155716;
    static constexpr double alpha_score = 0.5;
    static constexpr std::size_t candidates = 32;
    static constexpr double epsilon = 1e-12;

    void validate() const;
};

struct Stats {
    Count io_count = 0;
    Count block_access_count = 0;
    Count real_hit = 0;
    Count miss = 0;
    Count hot_hit = 0;
    Count warm_hit = 0;
    Count ghost_hot_hit = 0;
    Count ghost_warm_hit = 0;
    Count evict_hot = 0;
    Count evict_warm = 0;
    Count promotions = 0;
    Count ghost_trims = 0;
    Count completed_periods = 0;
    Count candidate_total = 0;
    Count candidate_min = 0;
    Count candidate_max = 0;
    Count flat_interval_evictions = 0;
    Count region_changed_victims = 0;
    Count candidate_physical_groups_total = 0;
    Count candidate_single_group_evictions = 0;
    double hit_rate() const;
};

struct Candidate {
    Block block = 0;
    double object_heat = 0;
    double interval_value = 0;
    double norm_object = 0;
    double score = 0;
    Count queue_recency = 0;
};

// Input order is LRU -> MRU. Exact score ties retain the first candidate.
std::size_t score_candidates(std::vector<Candidate>& items, const Config& config);

enum class AccessKind { HotHit, WarmHit, GhostHotMiss, GhostWarmMiss, ColdMiss };

struct AccessEvent {
    Count io = 0;
    Block block = 0;
    AccessKind kind = AccessKind::ColdMiss;
    bool evicted = false;
    bool victim_hot = false;
    Block victim = 0;
    Block object_only_victim = 0;
    double victim_score = 0;
    std::size_t candidate_count = 0;
};

struct Snapshot {
    std::vector<Block> hot, warm, ghost_hot, ghost_warm; // MRU -> LRU
    std::size_t hot_target = 0;
};

class Cache {
public:
    explicit Cache(Config config);
    Cache(const Cache&) = delete;
    Cache& operator=(const Cache&) = delete;
    Cache(Cache&&) = delete;
    Cache& operator=(Cache&&) = delete;

    // Replay all ascending block accesses inside their original I/O.
    // The object heat clock advances once per I/O.
    void begin_io(Block first, Count blocks);
    AccessEvent access_block(Block block);
    void end_io();
    void process_io(Block first, Count blocks);

    const Config& config() const { return config_; }
    const Stats& stats() const { return stats_; }
    std::size_t hot_target() const { return hot_target_; }
    std::size_t hot_size() const { return hot_.keys.size(); }
    std::size_t warm_size() const { return warm_.keys.size(); }
    std::size_t ghost_hot_size() const { return ghost_hot_.keys.size(); }
    std::size_t ghost_warm_size() const { return ghost_warm_.keys.size(); }
    std::size_t object_metadata_count() const { return objects_.size(); }
    bool io_active() const { return io_active_; }
    const ihc_region::Predictor& region_predictor() const { return region_; }

    // Diagnostics are read-only: they never count an access or materialize state.
    double object_heat(Block block) const;
    double interval_value(Block block) const;
    Snapshot snapshot() const;
    void validate_full() const;

private:
    struct Heat {
        double committed = 0;
        Count committed_period = 0;
        Count active_period = 0;
        Count count = 0;
        Count last_io = 0;
    };
    struct Queue {
        struct Position {
            std::list<Block>::iterator iterator;
            std::size_t slot;
            Count recency;
        };
        std::list<Block> keys;
        std::unordered_map<Block, Position> positions;
        std::vector<Block> members;
        Count clock = 0;
        bool contains(Block block) const;
        void remove(Block block);
        void push_front(Block block);
        void move_front(Block block);
    };

    Count current_period() const;
    double read_heat(const Heat& heat) const;
    void touch_object(Block block);
    void commit_period();
    void evict_one(AccessEvent& event);
    void trim_ghosts();
    void validate_sizes() const;

    Config config_;
    ihc_region::Predictor region_;
    Stats stats_;
    std::size_t hot_target_ = 0;
    Queue hot_, warm_, ghost_hot_, ghost_warm_;
    std::unordered_map<Block, Heat> objects_;
    std::vector<Block> active_objects_;
    std::unordered_map<Block, Count> ghost_eviction_order_;
    std::vector<Candidate> candidates_;
    Count eviction_order_ = 0;
    bool io_active_ = false;
    Block expected_block_ = 0;
    Count blocks_remaining_ = 0;
};

} // namespace ihc
