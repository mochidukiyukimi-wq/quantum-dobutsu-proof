#pragma once

#include "quantum_dobutsu/assignment_verifier.hpp"
#include "quantum_dobutsu/board.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace quantum {

// Exact 81-bit state table (80-bit key + 1-bit claimant-turn flag).
// Open addressing with full key equality ensures hash collisions never alias.
class CaptureDepths {
public:
    static constexpr unsigned kActive = 65535;
    std::size_t count = 0;

    explicit CaptureDepths(unsigned bits) : slots_(std::size_t{1} << bits) {}

    std::uint16_t& find(PositionKey key, bool claimant_turn) {
        const std::uint64_t low = key.first | (key.second << 40);
        const unsigned high = static_cast<unsigned>(key.second >> 24) |
                              (static_cast<unsigned>(claimant_turn) << 16);
        const auto hash =
            (low ^ (static_cast<std::uint64_t>(high) * 0x9e3779b97f4a7c15ULL)) *
            0xbf58476d1ce4e5b9ULL;
        std::size_t slot = static_cast<std::size_t>(hash ^ (hash >> 31)) & (slots_.size() - 1);

        while (slots_[slot].depth != 0 &&
               (slots_[slot].low != low || slots_[slot].high != high)) {
            slot = (slot + 1) & (slots_.size() - 1);
        }

        auto& entry = slots_[slot];
        if (entry.depth == 0) {
            if (count >= slots_.size() * 7 / 8) {
                throw std::runtime_error("Increase verifier table bits");
            }
            ++count;
            entry.low = low;
            entry.high = high;
        }
        return entry.depth;
    }

private:
    struct Slot {
        std::uint64_t low = 0;
        std::uint32_t high = 0;
        std::uint16_t depth = 0;
    };

    std::vector<Slot> slots_;
};

// Recursively verifies a standalone capture proof without any endgame tablebase.
// The strategy stream supplies one move index per newly visited claimant state,
// while every legal opponent response is checked until an immediate lion capture.
template <class Choose>
unsigned check_capture_strategy(const Position& position,
                                bool claimant_turn,
                                CaptureDepths& cache,
                                Choose& choose,
                                std::uint64_t& edges,
                                std::uint64_t& captures,
                                bool fold_independent_origins = false,
                                const AssignmentVerifier* reference = nullptr) {
    const bool capture = reference != nullptr ? reference->generate(position, nullptr, true) != 0
                                              : has_winning_capture(position);
    if (capture) {
        if (!claimant_turn) {
            throw std::runtime_error("Opponent can capture the lion");
        }
        ++captures;
        return 1;
    }

    const auto key = fold_independent_origins ? strategy_key(position) : canonical_key(position);
    auto& rank = cache.find(key, claimant_turn);
    if (rank == CaptureDepths::kActive) {
        throw std::runtime_error("Winning strategy permits a cycle");
    }
    if (rank != 0) {
        return rank;
    }

    rank = CaptureDepths::kActive;
    const auto normalized = from_key(key);
    Successor moves[kMaxSuccessors];
    const auto count = reference != nullptr ? reference->generate(normalized, moves)
                                            : generate_successors(normalized, moves);
    if (count == 0) {
        throw std::runtime_error("Winning strategy permits stalemate");
    }

    const auto first = claimant_turn ? choose(normalized, moves, count) : std::size_t{0};
    if (first >= count) {
        throw std::runtime_error("Strategy byte does not select a legal move");
    }
    const auto end = claimant_turn ? first + 1 : count;

    unsigned longest = 0;
    for (std::size_t i = first; i < end; ++i) {
        if (moves[i].wins) {
            throw std::logic_error("Terminal and move generation disagree");
        }
        ++edges;
        longest = std::max(longest,
                           check_capture_strategy(moves[i].position,
                                                  !claimant_turn,
                                                  cache,
                                                  choose,
                                                  edges,
                                                  captures,
                                                  fold_independent_origins,
                                                  reference));
    }

    if (longest + 1 >= CaptureDepths::kActive) {
        throw std::runtime_error("Capture bound overflow");
    }
    rank = static_cast<std::uint16_t>(1 + longest);
    return rank;
}

} // namespace quantum
