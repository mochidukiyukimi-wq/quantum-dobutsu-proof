#pragma once

#include "quantum_dobutsu/assignment_verifier.hpp"
#include "quantum_dobutsu/board.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace quantum {

// Exact 81-bit state table (80-bit position key + 1-bit claimant-turn flag).
// Open addressing with full key equality guarantees hash collisions never alias.
class CaptureDepths {
public:
    static constexpr unsigned kVisitingSentinel = 65535;
    std::size_t count = 0;

    explicit CaptureDepths(unsigned table_index_bits) : slots_(std::size_t{1} << table_index_bits) {}

    std::uint16_t& find(PositionKey key, bool is_claimant_turn) {
        const std::uint64_t low_bits = key.first | (key.second << 40);
        const unsigned high_bits = static_cast<unsigned>(key.second >> 24) |
                                   (static_cast<unsigned>(is_claimant_turn) << 16);
        const auto hash =
            (low_bits ^ (static_cast<std::uint64_t>(high_bits) * 0x9e3779b97f4a7c15ULL)) *
            0xbf58476d1ce4e5b9ULL;
        std::size_t slot_index =
            static_cast<std::size_t>(hash ^ (hash >> 31)) & (slots_.size() - 1);

        while (slots_[slot_index].max_plies != 0 &&
               (slots_[slot_index].low_bits != low_bits ||
                slots_[slot_index].high_bits != high_bits)) {
            slot_index = (slot_index + 1) & (slots_.size() - 1);
        }

        auto& entry = slots_[slot_index];
        if (entry.max_plies == 0) {
            if (count >= slots_.size() * 7 / 8) {
                throw std::runtime_error("Increase verifier table bits");
            }
            ++count;
            entry.low_bits = low_bits;
            entry.high_bits = high_bits;
        }
        return entry.max_plies;
    }

private:
    struct Slot {
        std::uint64_t low_bits = 0;
        std::uint32_t high_bits = 0;
        std::uint16_t max_plies = 0;
    };

    std::vector<Slot> slots_;
};

// Recursively verifies a standalone capture proof without any endgame tablebase.
// The strategy stream supplies one move index per newly visited claimant state,
// while every legal opponent response is checked until an immediate lion capture.
template <class ChooseMoveFn>
unsigned check_capture_strategy(const Position& position,
                                bool is_claimant_turn,
                                CaptureDepths& verified_depths,
                                ChooseMoveFn& choose_move,
                                std::uint64_t& checked_edges,
                                std::uint64_t& capture_leaves,
                                bool fold_independent_origins = false,
                                const AssignmentVerifier* independent_rules = nullptr) {
    const bool can_capture_lion_now =
        independent_rules != nullptr ? (independent_rules->generate(position, {}, true) != 0)
                                     : has_winning_capture(position);
    if (can_capture_lion_now) {
        if (!is_claimant_turn) {
            throw std::runtime_error("Opponent can capture the lion");
        }
        ++capture_leaves;
        return 1;
    }

    const auto key = fold_independent_origins ? strategy_key(position) : canonical_key(position);
    auto& cached_max_plies = verified_depths.find(key, is_claimant_turn);
    if (cached_max_plies == CaptureDepths::kVisitingSentinel) {
        throw std::runtime_error("Winning strategy permits a cycle");
    }
    if (cached_max_plies != 0) {
        return cached_max_plies;
    }

    cached_max_plies = CaptureDepths::kVisitingSentinel;
    const auto normalized_position = from_key(key);
    Successor move_buffer[kMaxSuccessors];
    const auto move_count = independent_rules != nullptr
                                ? independent_rules->generate(normalized_position, move_buffer)
                                : generate_successors(normalized_position, move_buffer);
    const std::span<const Successor> moves{move_buffer, move_count};
    if (moves.empty()) {
        throw std::runtime_error("Winning strategy permits stalemate");
    }

    const std::size_t first_move =
        is_claimant_turn ? choose_move(normalized_position, moves) : std::size_t{0};
    if (first_move >= moves.size()) {
        throw std::runtime_error("Strategy byte does not select a legal move");
    }
    const std::size_t end_move = is_claimant_turn ? (first_move + 1) : moves.size();

    unsigned longest_branch_plies = 0;
    for (std::size_t i = first_move; i < end_move; ++i) {
        if (moves[i].wins) {
            throw std::logic_error("Terminal and move generation disagree");
        }
        ++checked_edges;
        longest_branch_plies =
            std::max(longest_branch_plies,
                     check_capture_strategy(moves[i].position,
                                            !is_claimant_turn,
                                            verified_depths,
                                            choose_move,
                                            checked_edges,
                                            capture_leaves,
                                            fold_independent_origins,
                                            independent_rules));
    }

    if (longest_branch_plies + 1 >= CaptureDepths::kVisitingSentinel) {
        throw std::runtime_error("Capture bound overflow");
    }
    cached_max_plies = static_cast<std::uint16_t>(1 + longest_branch_plies);
    return cached_max_plies;
}

} // namespace quantum
