#pragma once

#include "quantum_dobutsu/board.hpp"

#include <bit>
#include <cstddef>
#include <limits>
#include <utility>

namespace quantum {

// Tactical move-ordering heuristic used during opening proof search.
// Prefers captures, promotions, and widening the lion-candidate advantage.
inline int tactical_score(const Successor& move, unsigned side, unsigned enemy_squares) {
    const unsigned enemy = side ^ 1U;
    const auto lion_count = [](unsigned candidates) {
        return std::popcount(candidates & 0x1111U);
    };
    const int lion_advantage =
        lion_count(move.position.candidates[side]) - lion_count(move.position.candidates[enemy]);
    const bool captures = (enemy_squares & (1U << move.destination)) != 0;
    return 6 * static_cast<int>(captures) + 2 * static_cast<int>(move.promotes) +
           3 * lion_advantage;
}

// Promotes the single highest-scoring tactical move to index 0 without full sorting.
struct MoveOrdering {
    bool enabled = true;

    void prefer(const Position& parent,
                Successor* moves,
                std::size_t count,
                unsigned remaining) const {
        if (!enabled || remaining < 3 || count < 2) {
            return;
        }
        const unsigned side = (parent.occupancy_and_turn & kTurnBit) != 0 ? 1U : 0U;
        const unsigned enemy_squares =
            (parent.occupancy_and_turn >> (16 * (side ^ 1U))) & kBoardMask;

        int best_score = std::numeric_limits<int>::min();
        std::size_t best_move = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const int score = tactical_score(moves[i], side, enemy_squares);
            if (score > best_score) {
                best_score = score;
                best_move = i;
            }
        }
        if (best_move != 0) {
            std::swap(moves[0], moves[best_move]);
        }
    }
};

} // namespace quantum
