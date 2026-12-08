#pragma once

#include "quantum_dobutsu/assignment_verifier.hpp"
#include "quantum_dobutsu/try_proof.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <unordered_map>

namespace quantum {

inline constexpr auto kTryLowerHeader = "QDO_CERTAIN_LOWER_1";
inline constexpr auto kLowerHeader = "QDO_LOWER_2";

struct LowerKeyHash {
    std::size_t operator()(PositionKey key) const noexcept {
        const auto h = (key.first ^ (key.second * 0x9e3779b97f4a7c15ULL)) * 0xbf58476d1ce4e5b9ULL;
        return static_cast<std::size_t>(h ^ (h >> 31));
    }
};

using RefutedHorizons = std::unordered_map<PositionKey, unsigned, LowerKeyHash>;

inline PositionKey first_win_key(const Position& position) {
    auto key = strategy_key(position);
    key.second |= std::uint64_t{side_to_move(position)} << 40;
    return key;
}

// Independently verifies a bounded refutation tree without any endgame tablebase.
// Repetitions are ignored: disallowing repetition draws can only make it easier
// for the first player to win, so a repetition-free refutation is sound for the
// real game.
template <class ChooseReply>
void check_lower_strategy(const Position& position,
                          unsigned remaining,
                          TryRule rule,
                          const AssignmentVerifier& rules,
                          RefutedHorizons& verified,
                          std::uint64_t& reply_count,
                          ChooseReply& choose_reply) {
    const auto mover = side_to_move(position);
    if (side_on_try_rank(position, mover, rule)) {
        if (mover == 0) {
            throw std::runtime_error("Refutation allows a first-player try");
        }
        return;
    }
    if (remaining == 0) {
        return;
    }
    const auto key = first_win_key(position);
    if (const auto it = verified.find(key); it != verified.end() && it->second >= remaining) {
        return;
    }

    Successor moves[kMaxSuccessors];
    const std::span<const Successor> legal{moves, rules.generate(position, moves)};
    if (std::ranges::any_of(legal, &Successor::wins)) {
        if (mover == 0) {
            throw std::runtime_error("Refutation allows a first-player capture");
        }
    } else if (!legal.empty()) {
        if (mover == 0) {
            for (const auto& move : legal) {
                check_lower_strategy(
                    move.position, remaining - 1, rule, rules, verified, reply_count, choose_reply);
            }
        } else {
            const auto choice = choose_reply(position, legal, remaining - 1);
            if (choice >= legal.size()) {
                throw std::runtime_error("Invalid defender reply");
            }
            ++reply_count;
            check_lower_strategy(legal[choice].position,
                                 remaining - 1,
                                 rule,
                                 rules,
                                 verified,
                                 reply_count,
                                 choose_reply);
        }
    }
    auto& horizon = verified[key];
    horizon = std::max(horizon, remaining);
}

} // namespace quantum
