#pragma once

#include "quantum_dobutsu/assignment_verifier.hpp"
#include "quantum_dobutsu/board.hpp"
#include "quantum_dobutsu/capture_proof.hpp"
#include "quantum_dobutsu/resolved_tablebase.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>

namespace quantum {

enum class TryRule { None, CertainLion, CandidateLion };

inline TryRule parse_try_rule(const std::string& name) {
    if (name == "none") return TryRule::None;
    if (name == "certain") return TryRule::CertainLion;
    if (name == "candidate") return TryRule::CandidateLion;
    throw std::runtime_error("Unknown try rule: " + name);
}

inline const char* try_rule_name(TryRule rule) {
    switch (rule) {
    case TryRule::None:
        return "none";
    case TryRule::CertainLion:
        return "certain";
    case TryRule::CandidateLion:
        return "candidate";
    }
    throw std::logic_error("Invalid try rule");
}

inline bool side_on_try_rank(const Position& pos, unsigned side, TryRule rule) {
    if (rule == TryRule::None) {
        return false;
    }
    const unsigned target_rank = (side == 0) ? 0U : 3U;
    for (unsigned slot = 0; slot < kTotalPieces; ++slot) {
        const unsigned piece = pos.pieces[slot];
        const unsigned sq = piece_square(piece);
        if (sq == kHandSquare || piece_owner(piece) != side || sq / 3U != target_rank) {
            continue;
        }
        const unsigned roles = role_candidates_of(pos, slot);
        if (rule == TryRule::CertainLion ? (roles == kLionBit) : ((roles & kLionBit) != 0)) {
            return true;
        }
    }
    return false;
}

inline bool safe_for_try_table(const Position& pos) {
    if (!ResolvedTablebase::eligible(pos)) {
        return false;
    }
    for (unsigned slot = 0; slot < kTotalPieces; ++slot) {
        if (role_candidates_of(pos, slot) != kLionBit) {
            continue;
        }
        const unsigned piece = pos.pieces[slot];
        const unsigned sq = piece_square(piece);
        if (sq == kHandSquare) {
            return false;
        }
        const unsigned enemy_rank = (piece_owner(piece) == 0) ? 0U : 3U;
        if (sq / 3U == enemy_rank) {
            return false;
        }
    }
    return true;
}

inline constexpr std::int16_t kDtmUnknown = -32768;
inline constexpr std::int16_t kDtmTryNow = 32766;

template <class LookupFn>
inline int resolved_child_exact_dtm(const Position& child,
                                    TryRule rule,
                                    LookupFn&& lookup_table_dtm,
                                    bool treat_unknown_as_draw) {
    if (rule != TryRule::None && side_on_try_rank(child, side_to_move(child), rule)) {
        return kDtmTryNow;
    }
    if (has_winning_capture(child)) {
        return 1;
    }
    const bool in_table =
        (rule == TryRule::None) ? ResolvedTablebase::eligible(child) : safe_for_try_table(child);
    if (in_table) {
        const int v = lookup_table_dtm(child);
        return (treat_unknown_as_draw && v == kDtmUnknown) ? 0 : v;
    }
    Successor replies[kMaxSuccessors];
    return generate_successors(child, replies) == 0 ? 0 : -1;
}

template <class ChooseMoveFn>
unsigned check_try_strategy(const Position& position,
                            bool is_claimant_turn,
                            TryRule rule,
                            CaptureDepths& verified_depths,
                            ChooseMoveFn& choose_move,
                            std::uint64_t& checked_edges,
                            std::uint64_t& capture_leaves,
                            std::uint64_t& try_leaves,
                            bool fold_independent_origins = true,
                            const AssignmentVerifier* independent_rules = nullptr) {
    if (side_on_try_rank(position, side_to_move(position), rule)) {
        if (!is_claimant_turn) {
            throw std::runtime_error("Opponent wins by try");
        }
        ++try_leaves;
        return 0;
    }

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
                     check_try_strategy(moves[i].position,
                                        !is_claimant_turn,
                                        rule,
                                        verified_depths,
                                        choose_move,
                                        checked_edges,
                                        capture_leaves,
                                        try_leaves,
                                        fold_independent_origins,
                                        independent_rules));
    }

    if (longest_branch_plies + 1 >= CaptureDepths::kVisitingSentinel) {
        throw std::runtime_error("Proof bound overflow");
    }
    cached_max_plies = static_cast<std::uint16_t>(1 + longest_branch_plies);
    return cached_max_plies;
}

} // namespace quantum
