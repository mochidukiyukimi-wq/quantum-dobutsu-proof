#pragma once

#include "quantum_dobutsu/assignment_verifier.hpp"
#include "quantum_dobutsu/pair_oracle.hpp"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace quantum {

struct CertificateHash {
    std::size_t operator()(PositionKey key) const {
        const auto hash =
            (key.first ^ (key.second * 0x9e3779b97f4a7c15ULL)) * 0xbf58476d1ce4e5b9ULL;
        return static_cast<std::size_t>(hash ^ (hash >> 31));
    }
};

using CertificateMoves = std::unordered_map<PositionKey, PositionKey, CertificateHash>;

// Independently traverses an opening strategy certificate until every branch
// terminates in a verified endgame tablebase win or an immediate lion capture.
class CertificateVerifier {
public:
    std::vector<std::pair<PositionKey, PositionKey>> required_moves;
    std::uint64_t terminals = 0;
    std::uint64_t cycles = 0;
    std::uint64_t branches = 0;

    CertificateVerifier(const ResolvedTablebase& resolved_table,
                        const PairTables& pair_tables,
                        const CertificateMoves& policy_moves,
                        bool draw_counts_as_success,
                        const AssignmentVerifier* independent_rules = nullptr)
        : resolved_table_(resolved_table),
          pair_tables_(pair_tables),
          policy_moves_(policy_moves),
          draw_counts_as_success_(draw_counts_as_success),
          independent_rules_(independent_rules) {}

    unsigned verify(PositionKey state_key, bool is_claimant_turn) {
        PositionKey tagged_key = state_key;
        if (is_claimant_turn) {
            tagged_key.first |= 1ULL << 40;
        }
        constexpr unsigned kVisitingSentinel = ~0U;
        const auto [visit_entry, inserted] =
            verified_ply_bounds_.emplace(tagged_key, kVisitingSentinel);
        if (!inserted) {
            if (visit_entry->second == kVisitingSentinel) {
                if (!draw_counts_as_success_) {
                    throw std::runtime_error("Winning strategy contains a cycle");
                }
                ++cycles;
                return 0;
            }
            return visit_entry->second;
        }

        unsigned max_plies_to_capture = 0;
        const auto position = from_key(state_key);
        if (independent_rules_ != nullptr) {
            independent_rules_->compare(position);
        }

        const int signed_plies = resolved_table_.eligible(position)
                                     ? resolved_table_.signed_plies_to_capture(position)
                                     : pair_tables_.lookup_signed_plies(position);
        if (signed_plies != PairOracle::kUnresolved) {
            const bool is_favorable = signed_plies == 0
                                          ? draw_counts_as_success_
                                          : ((signed_plies > 0) == is_claimant_turn);
            if (!is_favorable) {
                throw std::runtime_error("Strategy enters an unfavorable tablebase position");
            }
            max_plies_to_capture = static_cast<unsigned>(std::abs(signed_plies));
            ++terminals;
        } else if (has_winning_capture(position)) {
            if (!is_claimant_turn) {
                throw std::runtime_error("Opponent can capture the lion");
            }
            max_plies_to_capture = 1;
            ++terminals;
        } else {
            const auto child_keys = legal_child_keys(position);
            if (child_keys.empty()) {
                if (!draw_counts_as_success_) {
                    throw std::runtime_error("Winning strategy stalls");
                }
                ++terminals;
            } else if (is_claimant_turn) {
                const auto selected = policy_moves_.find(state_key);
                const bool is_legal_selection =
                    selected != policy_moves_.end() &&
                    std::find(child_keys.begin(), child_keys.end(), selected->second) !=
                        child_keys.end();
                if (!is_legal_selection) {
                    throw std::runtime_error("Missing or illegal strategy move");
                }
                required_moves.emplace_back(state_key, selected->second);
                ++branches;
                max_plies_to_capture = 1 + verify(selected->second, false);
            } else {
                branches += child_keys.size();
                for (auto child_key : child_keys) {
                    max_plies_to_capture =
                        std::max(max_plies_to_capture, 1 + verify(child_key, true));
                }
            }
        }

        // Re-lookup because recursive insertion may have rehashed verified_ply_bounds_.
        verified_ply_bounds_.find(tagged_key)->second = max_plies_to_capture;
        return max_plies_to_capture;
    }

    std::size_t states() const { return verified_ply_bounds_.size(); }

private:
    static std::vector<PositionKey> legal_child_keys(const Position& position) {
        Successor moves[kMaxSuccessors];
        const auto move_count = generate_successors(position, moves);
        std::vector<PositionKey> result;
        result.reserve(move_count);
        for (std::size_t i = 0; i < move_count; ++i) {
            if (moves[i].wins) {
                throw std::logic_error("Capture disagrees with immediate test");
            }
            result.push_back(strategy_key(moves[i].position));
        }
        return result;
    }

    const ResolvedTablebase& resolved_table_;
    const PairTables& pair_tables_;
    const CertificateMoves& policy_moves_;
    bool draw_counts_as_success_ = false;
    const AssignmentVerifier* independent_rules_ = nullptr;
    std::unordered_map<PositionKey, unsigned, CertificateHash> verified_ply_bounds_;
};

} // namespace quantum
