#pragma once

#include "quantum_dobutsu/board.hpp"

#include <bit>
#include <cstddef>
#include <limits>
#include <utility>

namespace quantum {

// Tactical move-ordering heuristic used during opening proof search.
// Prefers captures, promotions, and widening the lion-candidate advantage.
inline int tactical_score(const Successor& move,
                          unsigned mover_side,
                          unsigned enemy_occupied_squares) {
    constexpr unsigned kLionBitsInGroup = 0x1111U;
    const unsigned enemy_side = mover_side ^ 1U;
    const auto count_lion_candidates = [](unsigned group_candidates) {
        return std::popcount(group_candidates & kLionBitsInGroup);
    };
    const int lion_candidate_advantage =
        count_lion_candidates(move.position.candidates[mover_side]) -
        count_lion_candidates(move.position.candidates[enemy_side]);
    const bool is_capture = (enemy_occupied_squares & (1U << move.destination)) != 0;
    return 6 * static_cast<int>(is_capture) + 2 * static_cast<int>(move.promotes) +
           3 * lion_candidate_advantage;
}

// Promotes the single highest-scoring tactical move to index 0 without full sorting.
struct MoveOrdering {
    bool enabled = true;

    void prefer(const Position& parent,
                Successor* moves,
                std::size_t move_count,
                unsigned remaining_plies) const {
        if (!enabled || remaining_plies < 3 || move_count < 2) {
            return;
        }
        const unsigned mover_side = side_to_move(parent);
        const unsigned enemy_occupied_squares =
            (parent.occupancy_and_turn >> (16 * (mover_side ^ 1U))) & kBoardOccupancyMask;

        int best_score = std::numeric_limits<int>::min();
        std::size_t best_move_index = 0;
        for (std::size_t i = 0; i < move_count; ++i) {
            const int score = tactical_score(moves[i], mover_side, enemy_occupied_squares);
            if (score > best_score) {
                best_score = score;
                best_move_index = i;
            }
        }
        if (best_move_index != 0) {
            std::swap(moves[0], moves[best_move_index]);
        }
    }
};

} // namespace quantum
