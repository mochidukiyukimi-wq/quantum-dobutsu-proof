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

    CertificateVerifier(const ResolvedTablebase& complete,
                        const PairTables& pairs,
                        const CertificateMoves& policy,
                        bool draw_counts,
                        const AssignmentVerifier* rules = nullptr)
        : complete_(complete),
          pairs_(pairs),
          policy_(policy),
          draw_counts_(draw_counts),
          rules_(rules) {}

    unsigned verify(PositionKey key, bool claimant_turn) {
        PositionKey tagged = key;
        if (claimant_turn) {
            tagged.first |= 1ULL << 40;
        }
        constexpr unsigned kActive = ~0U;
        const auto [entry, inserted] = visits_.emplace(tagged, kActive);
        if (!inserted) {
            if (entry->second == kActive) {
                if (!draw_counts_) {
                    throw std::runtime_error("Winning strategy contains a cycle");
                }
                ++cycles;
                return 0;
            }
            return entry->second;
        }

        unsigned bound = 0;
        const auto position = from_key(key);
        if (rules_ != nullptr) {
            rules_->compare(position);
        }

        const int d = complete_.eligible(position) ? complete_.distance(position)
                                                   : pairs_.lookup(position);
        if (d != PairOracle::kUnresolved) {
            if (!(d == 0 ? draw_counts_ : ((d > 0) == claimant_turn))) {
                throw std::runtime_error("Strategy enters an unfavorable tablebase position");
            }
            bound = static_cast<unsigned>(std::abs(d));
            ++terminals;
        } else if (has_winning_capture(position)) {
            if (!claimant_turn) {
                throw std::runtime_error("Opponent can capture the lion");
            }
            bound = 1;
            ++terminals;
        } else {
            const auto options = children(position);
            if (options.empty()) {
                if (!draw_counts_) {
                    throw std::runtime_error("Winning strategy stalls");
                }
                ++terminals;
            } else if (claimant_turn) {
                const auto selected = policy_.find(key);
                if (selected == policy_.end() ||
                    std::find(options.begin(), options.end(), selected->second) == options.end()) {
                    throw std::runtime_error("Missing or illegal strategy move");
                }
                required_moves.emplace_back(key, selected->second);
                ++branches;
                bound = 1 + verify(selected->second, false);
            } else {
                branches += options.size();
                for (auto child : options) {
                    bound = std::max(bound, 1 + verify(child, true));
                }
            }
        }

        // Re-lookup because recursive insertion may have rehashed visits_.
        visits_.find(tagged)->second = bound;
        return bound;
    }

    std::size_t states() const { return visits_.size(); }

private:
    static std::vector<PositionKey> children(const Position& position) {
        Successor moves[kMaxSuccessors];
        const auto count = generate_successors(position, moves);
        std::vector<PositionKey> result;
        result.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            if (moves[i].wins) {
                throw std::logic_error("Capture disagrees with immediate test");
            }
            result.push_back(strategy_key(moves[i].position));
        }
        return result;
    }

    const ResolvedTablebase& complete_;
    const PairTables& pairs_;
    const CertificateMoves& policy_;
    bool draw_counts_ = false;
    const AssignmentVerifier* rules_ = nullptr;
    std::unordered_map<PositionKey, unsigned, CertificateHash> visits_;
};

} // namespace quantum
