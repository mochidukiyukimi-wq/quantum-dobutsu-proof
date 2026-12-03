#pragma once

#include "quantum_dobutsu/move_ordering.hpp"
#include "quantum_dobutsu/pair_oracle.hpp"
#include "quantum_dobutsu/resolved_tablebase.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace quantum {

class WinningMoveRecorder {
public:
    virtual void remember(const Position& parent, const Position& child) = 0;
    virtual ~WinningMoveRecorder() = default;
};

// Bounded AND/OR search proving forced reachability into verified endgame
// tablebases (fully resolved + one-pair tables). Uses a 2-way set-associative
// transposition table with proven-entry protection and tactical move ordering.
class OpeningSearch {
public:
    std::uint64_t calls = 0;
    std::uint64_t table_hits = 0;

    OpeningSearch(const ResolvedTablebase& resolved_table,
                  const PairTables* pair_tables = nullptr,
                  unsigned table_index_bits = 20,
                  WinningMoveRecorder* witness = nullptr)
        : buckets_(std::size_t{1} << (table_index_bits > 0 ? table_index_bits - 1 : 0)),
          resolved_table_(resolved_table),
          pair_tables_(pair_tables),
          witness_(witness) {}

    bool can_force(const Position& position,
                   unsigned remaining_plies,
                   bool is_claimant_turn,
                   bool draw_counts_as_success) {
        ++calls;
        if (resolved_table_.eligible(position)) {
            ++table_hits;
            const int signed_plies = resolved_table_.signed_plies_to_capture(position);
            return signed_plies == 0 ? draw_counts_as_success
                                     : ((signed_plies > 0) == is_claimant_turn);
        }
        if (pair_tables_ != nullptr) {
            const int signed_plies = pair_tables_->lookup_signed_plies(position);
            if (signed_plies != PairOracle::kUnresolved) {
                return signed_plies == 0 ? draw_counts_as_success
                                         : ((signed_plies > 0) == is_claimant_turn);
            }
        }
        if (remaining_plies == 0) {
            return false;
        }

        // 2-bit index over (is_claimant_turn, draw_counts_as_success).
        const unsigned goal_slot = static_cast<unsigned>(is_claimant_turn) |
                                   (static_cast<unsigned>(draw_counts_as_success) << 1);
        const unsigned opposite_goal_slot = goal_slot ^ 3U;

        Entry* cache_slot = nullptr;
        PositionKey key{};
        if (remaining_plies >= 2) {
            key = strategy_key(position);
            const auto hash =
                (key.first ^ (key.second * 0x9e3779b97f4a7c15ULL)) * 0xbf58476d1ce4e5b9ULL;
            auto& bucket = buckets_[(hash ^ (hash >> 31)) & (buckets_.size() - 1)];
            cache_slot = select_slot(bucket, key);
            if (cache_slot->key == key && !is_empty(*cache_slot)) {
                if ((cache_slot->proven_goals_mask & (1U << goal_slot)) != 0) {
                    return true;
                }
                if ((cache_slot->proven_goals_mask & (1U << opposite_goal_slot)) != 0 ||
                    cache_slot->max_failed_plies[goal_slot] >= remaining_plies) {
                    return false;
                }
            }
        }

        auto store_result = [&](bool succeeded) {
            if (cache_slot != nullptr) {
                if (!(cache_slot->key == key) || is_empty(*cache_slot)) {
                    *cache_slot = {};
                    cache_slot->key = key;
                }
                if (succeeded) {
                    // Proving a strict win also proves safety (draw_counts_as_success = true).
                    cache_slot->proven_goals_mask |=
                        static_cast<std::uint8_t>((1U << goal_slot) | (1U << (goal_slot | 2U)));
                } else {
                    cache_slot->max_failed_plies[goal_slot] = static_cast<std::uint8_t>(
                        std::max<unsigned>(cache_slot->max_failed_plies[goal_slot],
                                           remaining_plies));
                }
            }
            return succeeded;
        };

        Successor moves[kMaxSuccessors];
        const auto move_count = generate_successors(position, moves);
        if (move_count == 0) {
            return store_result(draw_counts_as_success);
        }
        for (std::size_t i = 0; i < move_count; ++i) {
            if (moves[i].wins) {
                return store_result(is_claimant_turn);
            }
        }

        move_ordering_.prefer(position, moves, move_count, remaining_plies);
        for (std::size_t i = 0; i < move_count; ++i) {
            if (can_force(moves[i].position, remaining_plies - 1, !is_claimant_turn,
                          draw_counts_as_success) == is_claimant_turn) {
                if (is_claimant_turn && witness_ != nullptr) {
                    witness_->remember(position, moves[i].position);
                }
                return store_result(is_claimant_turn);
            }
        }
        return store_result(!is_claimant_turn);
    }

private:
    struct Entry {
        PositionKey key{};
        std::uint8_t proven_goals_mask = 0;
        std::array<std::uint8_t, 4> max_failed_plies{};
    };

    struct Bucket {
        Entry slots[2];
    };

    static unsigned deepest_failed_plies(const Entry& entry) {
        return std::max({entry.max_failed_plies[0], entry.max_failed_plies[1],
                         entry.max_failed_plies[2], entry.max_failed_plies[3]});
    }

    static bool is_empty(const Entry& entry) {
        return entry.proven_goals_mask == 0 && deepest_failed_plies(entry) == 0;
    }

    Entry* select_slot(Bucket& bucket, PositionKey key) {
        if (bucket.slots[0].key == key && !is_empty(bucket.slots[0])) {
            return &bucket.slots[0];
        }
        if (bucket.slots[1].key == key && !is_empty(bucket.slots[1])) {
            return &bucket.slots[1];
        }
        if (is_empty(bucket.slots[0])) {
            return &bucket.slots[0];
        }
        if (is_empty(bucket.slots[1])) {
            return &bucket.slots[1];
        }
        // Protect proven entries from eviction; tie-break by shallower failed depth.
        const bool slot0_is_proven = bucket.slots[0].proven_goals_mask != 0;
        const bool slot1_is_proven = bucket.slots[1].proven_goals_mask != 0;
        if (slot0_is_proven != slot1_is_proven) {
            return slot0_is_proven ? &bucket.slots[1] : &bucket.slots[0];
        }
        return deepest_failed_plies(bucket.slots[0]) <= deepest_failed_plies(bucket.slots[1])
                   ? &bucket.slots[0]
                   : &bucket.slots[1];
    }

    std::vector<Bucket> buckets_;
    const ResolvedTablebase& resolved_table_;
    const PairTables* pair_tables_ = nullptr;
    MoveOrdering move_ordering_;
    WinningMoveRecorder* witness_ = nullptr;
};

} // namespace quantum
