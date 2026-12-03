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

    OpeningSearch(const ResolvedTablebase& table,
                  const PairTables* pairs = nullptr,
                  unsigned memo_bits = 20,
                  WinningMoveRecorder* witness = nullptr)
        : buckets_(std::size_t{1} << (memo_bits > 0 ? memo_bits - 1 : 0)),
          table_(table),
          pairs_(pairs),
          witness_(witness) {}

    bool can_force(const Position& position,
                   unsigned remaining,
                   bool target_turn,
                   bool draw_counts) {
        ++calls;
        if (table_.eligible(position)) {
            ++table_hits;
            const int d = table_.distance(position);
            return d == 0 ? draw_counts : ((d > 0) == target_turn);
        }
        if (pairs_ != nullptr) {
            const int d = pairs_->lookup(position);
            if (d != PairOracle::kUnresolved) {
                return d == 0 ? draw_counts : ((d > 0) == target_turn);
            }
        }
        if (remaining == 0) {
            return false;
        }

        const unsigned goal =
            static_cast<unsigned>(target_turn) | (static_cast<unsigned>(draw_counts) << 1);
        Entry* slot = nullptr;
        PositionKey key{};
        if (remaining >= 2) {
            key = strategy_key(position);
            const auto hash =
                (key.first ^ (key.second * 0x9e3779b97f4a7c15ULL)) * 0xbf58476d1ce4e5b9ULL;
            auto& bucket = buckets_[(hash ^ (hash >> 31)) & (buckets_.size() - 1)];
            slot = select_slot(bucket, key);
            if (slot->key == key && !is_empty(*slot)) {
                if ((slot->proven & (1U << goal)) != 0) {
                    return true;
                }
                if ((slot->proven & (1U << (goal ^ 3U))) != 0 ||
                    slot->failed_depth[goal] >= remaining) {
                    return false;
                }
            }
        }

        auto record = [&](bool success) {
            if (slot != nullptr) {
                if (!(slot->key == key) || is_empty(*slot)) {
                    *slot = {};
                    slot->key = key;
                }
                if (success) {
                    slot->proven |= static_cast<std::uint8_t>((1U << goal) | (1U << (goal | 2U)));
                } else {
                    slot->failed_depth[goal] = static_cast<std::uint8_t>(
                        std::max<unsigned>(slot->failed_depth[goal], remaining));
                }
            }
            return success;
        };

        Successor moves[kMaxSuccessors];
        const auto count = generate_successors(position, moves);
        if (count == 0) {
            return record(draw_counts);
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (moves[i].wins) {
                return record(target_turn);
            }
        }

        ordering_.prefer(position, moves, count, remaining);
        for (std::size_t i = 0; i < count; ++i) {
            if (can_force(moves[i].position, remaining - 1, !target_turn, draw_counts) ==
                target_turn) {
                if (target_turn && witness_ != nullptr) {
                    witness_->remember(position, moves[i].position);
                }
                return record(target_turn);
            }
        }
        return record(!target_turn);
    }

private:
    struct Entry {
        PositionKey key{};
        std::uint8_t proven = 0;
        std::array<std::uint8_t, 4> failed_depth{};
    };

    struct Bucket {
        Entry slots[2];
    };

    static unsigned max_failed_depth(const Entry& entry) {
        return std::max({entry.failed_depth[0], entry.failed_depth[1], entry.failed_depth[2],
                         entry.failed_depth[3]});
    }

    static bool is_empty(const Entry& entry) {
        return entry.proven == 0 && max_failed_depth(entry) == 0;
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
        const bool p0 = bucket.slots[0].proven != 0;
        const bool p1 = bucket.slots[1].proven != 0;
        if (p0 != p1) {
            return p0 ? &bucket.slots[1] : &bucket.slots[0];
        }
        return max_failed_depth(bucket.slots[0]) <= max_failed_depth(bucket.slots[1])
                   ? &bucket.slots[0]
                   : &bucket.slots[1];
    }

    std::vector<Bucket> buckets_;
    const ResolvedTablebase& table_;
    const PairTables* pairs_ = nullptr;
    MoveOrdering ordering_;
    WinningMoveRecorder* witness_ = nullptr;
};

} // namespace quantum
