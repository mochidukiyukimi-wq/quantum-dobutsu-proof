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
    AssignmentVerifier() : consistent_group_masks_(1U << 24) {
        std::array<unsigned, kPiecesPerOrigin> role_permutation{
            kLionBit, kGiraffeBit, kElephantBit, kChickBit};
        unsigned permutation_index = 0;
        do {
            for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                for (unsigned mask = 1; mask <= kAllRolesMask; ++mask) {
                    if ((role_permutation[slot] & mask) != 0) {
                        worlds_matching_role_[slot][mask] |= 1U << permutation_index;
                    }
                }
            }
            ++permutation_index;
        } while (std::next_permutation(role_permutation.begin(), role_permutation.end()));

        constexpr unsigned kAll24Worlds = (1U << 24) - 1U;
        for (unsigned packed_group = 0; packed_group < 65536; ++packed_group) {
            unsigned compatible_worlds = kAll24Worlds;
            for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                const unsigned slot_roles = (packed_group >> (4 * slot)) & kAllRolesMask;
                compatible_worlds &= worlds_matching_role_[slot][slot_roles];
            }
            worlds_for_group_mask_[packed_group] = compatible_worlds;
            if (compatible_worlds == 0 || consistent_group_masks_[compatible_worlds] != 0) {
                continue;
            }
            for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                for (unsigned role : {kLionBit, kGiraffeBit, kElephantBit, kChickBit}) {
                    if ((compatible_worlds & worlds_matching_role_[slot][role]) != 0) {
                        consistent_group_masks_[compatible_worlds] |=
                            static_cast<std::uint16_t>(role << (4 * slot));
                    }
                }
            }
        }
    }

    std::size_t generate(const Position& position,
                         std::span<Successor> moves,
                         bool capture_only = false) const {
        const unsigned mover_side = side_to_move(position);
        std::array<int, kBoardSquares> occupant_slot;
        occupant_slot.fill(-1);
        for (unsigned slot = 0; slot < kTotalPieces; ++slot) {
            const unsigned square = piece_square(position.pieces[slot]);
            if (square != kHandSquare) {
                occupant_slot[square] = static_cast<int>(slot);
            }
        }

        std::size_t move_count = 0;
        for (unsigned mover_slot = 0; mover_slot < kTotalPieces; ++mover_slot) {
            const unsigned encoded_piece = position.pieces[mover_slot];
            if (piece_owner(encoded_piece) != mover_side) {
                continue;
            }
            const unsigned mover_origin = mover_slot / kPiecesPerOrigin;
            const unsigned mover_slot_in_group = mover_slot % kPiecesPerOrigin;

            for (bool promote : {false, true}) {
                for (unsigned destination = 0; destination < kBoardSquares; ++destination) {
                    const int captured_slot = occupant_slot[destination];
                    if (captured_slot < 0 && capture_only) {
                        continue;
                    }
                    if (captured_slot >= 0 &&
                        (piece_square(encoded_piece) == kHandSquare ||
                         piece_owner(position.pieces[captured_slot]) == mover_side)) {
                        continue;
                    }

                    unsigned remaining_worlds[2] = {
                        worlds_for_group_mask_[position.candidates[0]],
                        worlds_for_group_mask_[position.candidates[1]],
                    };
                    const unsigned allowed_roles =
                        roles_able_to_move(encoded_piece, destination, promote);
                    remaining_worlds[mover_origin] &=
                        worlds_matching_role_[mover_slot_in_group][allowed_roles];
                    if (remaining_worlds[mover_origin] == 0) {
                        continue;
                    }

                    bool captures_certain_lion = false;
                    if (captured_slot >= 0) {
                        const unsigned captured_origin =
                            static_cast<unsigned>(captured_slot) / kPiecesPerOrigin;
                        const unsigned captured_slot_in_group =
                            static_cast<unsigned>(captured_slot) % kPiecesPerOrigin;
                        const unsigned non_lion_worlds =
                            remaining_worlds[captured_origin] &
                            worlds_matching_role_[captured_slot_in_group][kNonLionMask];
                        if (non_lion_worlds != 0) {
                            remaining_worlds[captured_origin] = non_lion_worlds;
                        } else {
                            captures_certain_lion = true;
                        }
                    }

                    if (capture_only) {
                        if (captures_certain_lion) {
                            return 1;
                        }
                        continue;
                    }

                    auto& successor = moves[move_count++];
                    successor = Successor{
                        .position = position,
                        .piece = static_cast<std::uint8_t>(mover_slot),
                        .destination = static_cast<std::uint8_t>(destination),
                        .promotes = promote,
                        .wins = captures_certain_lion,
                    };

                    auto& next_position = successor.position;
                    next_position.candidates = {
                        consistent_group_masks_[remaining_worlds[0]],
                        consistent_group_masks_[remaining_worlds[1]],
                    };
                    next_position.pieces[mover_slot] = static_cast<std::uint8_t>(
                        destination | (encoded_piece & (kPromotionBit | kOwnerBit)) |
                        (promote ? kPromotionBit : 0U));
                    if (captured_slot >= 0) {
                        next_position.pieces[captured_slot] =
                            static_cast<std::uint8_t>(kHandSquare | (encoded_piece & kOwnerBit));
                    }
                    next_position.occupancy_and_turn = (mover_side != 0) ? 0U : kTurnBit;
                    for (auto token : next_position.pieces) {
                        if (piece_square(token) != kHandSquare) {
                            next_position.occupancy_and_turn |= 1U << (token & 31U);
                        }
                    }
                }
            }
        }
        return move_count;
    }

    void compare(const Position& position) const {
        Successor reference_moves[kMaxSuccessors];
        Successor fast_moves[kMaxSuccessors];
        const auto move_count = generate(position, reference_moves);
        if (move_count != generate_successors(position, fast_moves)) {
            throw std::runtime_error("Move counts disagree");
        }
        bool any_winning_capture = false;
        for (std::size_t i = 0; i < move_count; ++i) {
            const auto& expected = reference_moves[i];
            const auto& actual = fast_moves[i];
            any_winning_capture |= expected.wins;
            if (expected.piece != actual.piece || expected.destination != actual.destination ||
                expected.promotes != actual.promotes || expected.wins != actual.wins ||
                std::memcmp(&expected.position, &actual.position, sizeof(Position)) != 0) {
                throw std::runtime_error("Explicit assignments disagree with native move generator");
            }
        }
        if (any_winning_capture != has_winning_capture(position)) {
            throw std::runtime_error("Immediate lion capture differs");
        }
    }

private:
    static unsigned roles_able_to_move(unsigned encoded_piece, unsigned destination, bool promote) {
        const bool is_second_player = piece_owner(encoded_piece) != 0;
        const bool is_promoted = is_piece_promoted(encoded_piece);
        const unsigned source = piece_square(encoded_piece);
        const unsigned enemy_promotion_rank = is_second_player ? 3U : 0U;
        const bool target_in_promotion_rank = (destination / 3U) == enemy_promotion_rank;
        unsigned allowed_roles = kAllRolesMask;

        if (source == kHandSquare) {
            if (promote) {
                return 0;
            }
        } else {
            const int file_delta =
                static_cast<int>(destination % 3) - static_cast<int>(source % 3);
            const int rank_delta =
                static_cast<int>(destination / 3) - static_cast<int>(source / 3);
            const int forward_delta = is_second_player ? rank_delta : -rank_delta;
            if (std::max(std::abs(file_delta), std::abs(rank_delta)) != 1) {
                return 0;
            }

            allowed_roles = kLionBit;
            if (file_delta == 0 || rank_delta == 0) {
                allowed_roles |= kGiraffeBit;
            }
            if (file_delta != 0 && rank_delta != 0) {
                allowed_roles |= kElephantBit;
            }
            if (is_promoted ? (file_delta == 0 || forward_delta >= 0)
                            : (file_delta == 0 && forward_delta == 1)) {
                allowed_roles |= kChickBit;
            }
            const bool source_in_promotion_rank = (source / 3U) == enemy_promotion_rank;
            if (promote && (is_promoted || (!target_in_promotion_rank && !source_in_promotion_rank))) {
                return 0;
            }
        }

        if (promote) {
            allowed_roles &= kChickBit;
        } else if (!is_promoted && target_in_promotion_rank) {
            allowed_roles &= ~kChickBit;
        }
        return allowed_roles;
    }

    std::uint32_t worlds_matching_role_[kPiecesPerOrigin][16]{};
    std::array<std::uint32_t, 65536> worlds_for_group_mask_{};
    std::vector<std::uint16_t> consistent_group_masks_;
};

} // namespace quantum
