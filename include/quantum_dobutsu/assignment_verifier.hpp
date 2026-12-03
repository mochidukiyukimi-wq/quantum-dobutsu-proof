#pragma once

#include "quantum_dobutsu/board.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace quantum {

// Independent move generator enumerating all 24 explicit permutations of the
// four animals per origin group. Used to cross-check the fast bitboard rules.
class AssignmentVerifier {
public:
    AssignmentVerifier() : domains_(1U << 24) {
        std::array<unsigned, 4> permutation{1, 2, 4, 8};
        unsigned index = 0;
        do {
            for (unsigned slot = 0; slot < 4; ++slot) {
                for (unsigned mask = 1; mask <= 15; ++mask) {
                    if ((permutation[slot] & mask) != 0) {
                        allowed_[slot][mask] |= 1U << index;
                    }
                }
            }
            ++index;
        } while (std::next_permutation(permutation.begin(), permutation.end()));

        for (unsigned packed = 0; packed < 65536; ++packed) {
            unsigned worlds = (1U << 24) - 1U;
            for (unsigned slot = 0; slot < 4; ++slot) {
                worlds &= allowed_[slot][(packed >> (4 * slot)) & 15U];
            }
            assignments_[packed] = worlds;
            if (worlds == 0 || domains_[worlds] != 0) {
                continue;
            }
            for (unsigned slot = 0; slot < 4; ++slot) {
                for (unsigned role : {1U, 2U, 4U, 8U}) {
                    if ((worlds & allowed_[slot][role]) != 0) {
                        domains_[worlds] |= static_cast<std::uint16_t>(role << (4 * slot));
                    }
                }
            }
        }
    }

    std::size_t generate(const Position& position,
                         Successor* moves,
                         bool capture_only = false) const {
        const bool side = (position.occupancy_and_turn & kTurnBit) != 0;
        std::array<int, 12> occupant;
        occupant.fill(-1);
        for (unsigned i = 0; i < 8; ++i) {
            if ((position.pieces[i] & 15U) != kHandSquare) {
                occupant[position.pieces[i] & 15U] = static_cast<int>(i);
            }
        }

        std::size_t count = 0;
        for (unsigned i = 0; i < 8; ++i) {
            const unsigned piece = position.pieces[i];
            if (((piece & kOwnerBit) != 0) != side) {
                continue;
            }
            for (bool promote : {false, true}) {
                for (unsigned dest = 0; dest < 12; ++dest) {
                    const int target = occupant[dest];
                    if (target < 0 && capture_only) {
                        continue;
                    }
                    if (target >= 0 &&
                        ((piece & 15U) == kHandSquare ||
                         ((position.pieces[target] & kOwnerBit) != 0) == side)) {
                        continue;
                    }
                    unsigned worlds[2] = {
                        assignments_[position.candidates[0]],
                        assignments_[position.candidates[1]],
                    };
                    worlds[i / 4] &= allowed_[i % 4][moving_roles(piece, dest, promote)];
                    if (worlds[i / 4] == 0) {
                        continue;
                    }

                    bool win = false;
                    if (target >= 0) {
                        const unsigned surviving = worlds[target / 4] & allowed_[target % 4][14];
                        if (surviving != 0) {
                            worlds[target / 4] = surviving;
                        } else {
                            win = true;
                        }
                    }

                    if (capture_only) {
                        if (win) {
                            return 1;
                        }
                        continue;
                    }

                    auto& move = moves[count++];
                    move = {
                        position,
                        static_cast<std::uint8_t>(i),
                        static_cast<std::uint8_t>(dest),
                        promote,
                        win,
                    };
                    auto& child = move.position;
                    child.candidates = {domains_[worlds[0]], domains_[worlds[1]]};
                    child.pieces[i] = static_cast<std::uint8_t>(
                        dest | (piece & (kPromotionBit | kOwnerBit)) |
                        (promote ? kPromotionBit : 0U));
                    if (target >= 0) {
                        child.pieces[target] =
                            static_cast<std::uint8_t>(kHandSquare | (piece & kOwnerBit));
                    }
                    child.occupancy_and_turn = side ? 0U : kTurnBit;
                    for (auto token : child.pieces) {
                        if ((token & 15U) != kHandSquare) {
                            child.occupancy_and_turn |= 1U << (token & 31U);
                        }
                    }
                }
            }
        }
        return count;
    }

    void compare(const Position& position) const {
        Successor reference[kMaxSuccessors];
        Successor fast[kMaxSuccessors];
        const auto size = generate(position, reference);
        if (size != generate_successors(position, fast)) {
            throw std::runtime_error("Move counts disagree");
        }
        bool capture = false;
        for (std::size_t i = 0; i < size; ++i) {
            const auto& a = reference[i];
            const auto& b = fast[i];
            capture |= a.wins;
            if (a.piece != b.piece || a.destination != b.destination || a.promotes != b.promotes ||
                a.wins != b.wins || std::memcmp(&a.position, &b.position, sizeof(Position)) != 0) {
                throw std::runtime_error("Explicit assignments disagree with native move generator");
            }
        }
        if (capture != has_winning_capture(position)) {
            throw std::runtime_error("Immediate lion capture differs");
        }
    }

private:
    static unsigned moving_roles(unsigned piece, unsigned dest, bool promote) {
        const bool second = (piece & kOwnerBit) != 0;
        const bool promoted = (piece & kPromotionBit) != 0;
        const unsigned src = piece & 15U;
        const bool far = dest / 3 == (second ? 3U : 0U);
        unsigned roles = 15U;

        if (src == kHandSquare) {
            if (promote) {
                return 0;
            }
        } else {
            const int dx = static_cast<int>(dest % 3) - static_cast<int>(src % 3);
            const int dy = static_cast<int>(dest / 3) - static_cast<int>(src / 3);
            const int forward = second ? dy : -dy;
            if (std::max(std::abs(dx), std::abs(dy)) != 1) {
                return 0;
            }
            roles = 1U;
            if (dx == 0 || dy == 0) {
                roles |= 2U;
            }
            if (dx != 0 && dy != 0) {
                roles |= 4U;
            }
            if (promoted ? (dx == 0 || forward >= 0) : (dx == 0 && forward == 1)) {
                roles |= 8U;
            }
            if (promote && (promoted || (!far && src / 3 != (second ? 3U : 0U)))) {
                return 0;
            }
        }

        if (promote) {
            roles &= 8U;
        } else if (!promoted && far) {
            roles &= 7U;
        }
        return roles;
    }

    std::uint32_t allowed_[4][16]{};
    std::array<std::uint32_t, 65536> assignments_{};
    std::vector<std::uint16_t> domains_;
};

} // namespace quantum
