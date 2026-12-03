#pragma once

#include "quantum_dobutsu/board.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdlib>
#include <immintrin.h>
#include <stdexcept>
#include <vector>

namespace quantum {

// Bijective dense indexing for one-pair quantum endgames, where exactly two
// pieces share a two-role ambiguity mask and all remaining six pieces are resolved.
//
// When the lion is ambiguous (mask includes kLionBit), both candidates and the
// opposing lion must be on the board and form the anchor triple. Otherwise the
// two certain lions form the anchor pair. Remaining tokens of each role group
// are ranked as unordered board sets plus hand ownership counts.
class OnePairIndex {
public:
    explicit OnePairIndex(unsigned ambiguous_role_mask)
        : ambiguous_role_mask_(ambiguous_role_mask),
          cohort_count_((ambiguous_role_mask & kLionBit) != 0 ? 18U : 36U),
          lion_is_ambiguous_((ambiguous_role_mask & kLionBit) != 0) {
        if (ambiguous_role_mask >= 16 || std::popcount(ambiguous_role_mask) != 2) {
            throw std::runtime_error("Expected a two-role ambiguity mask");
        }

        const unsigned lowest_role = ambiguous_role_mask & (~ambiguous_role_mask + 1U);
        group_role_masks_[0] = ambiguous_role_mask;
        group_role_masks_[1] = kNonLionMask ^ ambiguous_role_mask;
        group_role_masks_[2] = lowest_role;
        group_role_masks_[3] = ambiguous_role_mask ^ lowest_role;

        if (lion_is_ambiguous_) {
            const unsigned remaining_roles = kAllRolesMask ^ ambiguous_role_mask;
            group_role_masks_[0] = remaining_roles & (~remaining_roles + 1U);
            group_role_masks_[1] = remaining_roles ^ group_role_masks_[0];
            group_role_masks_[2] = ambiguous_role_mask ^ kLionBit;
            group_role_masks_[3] = 0;
            group_capacities_[3] = 0;
            group_piece_slots_ = {{{{2, 5}}, {{3, 6}}, {{4, 4}}, {{0, 0}}}};
            template_position_.candidates[0] =
                static_cast<std::uint16_t>(ambiguous_role_mask | (ambiguous_role_mask << 4));
        }

        for (unsigned role_group = 0; role_group < 4; ++role_group) {
            group_for_role_mask_[group_role_masks_[role_group]] = role_group;
            for (unsigned i = 0; i < group_capacities_[role_group]; ++i) {
                const unsigned piece_slot = group_piece_slots_[role_group][i];
                const unsigned origin = piece_slot / kPiecesPerOrigin;
                const unsigned slot_in_origin = piece_slot % kPiecesPerOrigin;
                template_position_.candidates[origin] |=
                    static_cast<std::uint16_t>(group_role_masks_[role_group] << (slot_in_origin * 4));
            }
        }
        template_position_.candidates[1] |= static_cast<std::uint16_t>(kLionBit << 12);
        if (!lion_is_ambiguous_) {
            template_position_.candidates[0] |= static_cast<std::uint16_t>(kLionBit << 12);
        }

        unsigned combination_counts[3]{};
        for (unsigned square_subset = 0; square_subset < 4096; ++square_subset) {
            const unsigned set_size = static_cast<unsigned>(std::popcount(square_subset));
            if (set_size <= 2) {
                combination_rank_[square_subset] =
                    static_cast<unsigned short>(combination_counts[set_size]);
                combination_from_rank_[set_size][combination_counts[set_size]++] =
                    static_cast<unsigned short>(square_subset);
            }
        }

        for (auto& row : lion_pair_anchor_ids_) {
            row.fill(-1);
        }
        unsigned anchor_pair_count = 0;
        for (unsigned own_lion_sq = 0; own_lion_sq < kBoardSquares; ++own_lion_sq) {
            mirrored_square_[0][own_lion_sq] = own_lion_sq;
            mirrored_square_[1][own_lion_sq] = mirror_square_horizontally(own_lion_sq);
            for (unsigned enemy_lion_sq = 0; enemy_lion_sq < kBoardSquares; ++enemy_lion_sq) {
                if (own_lion_sq % 3 == 2 || (own_lion_sq % 3 == 1 && enemy_lion_sq % 3 == 0)) {
                    continue;
                }
                const int file_diff = std::abs(static_cast<int>(own_lion_sq % 3) -
                                               static_cast<int>(enemy_lion_sq % 3));
                const int rank_diff = std::abs(static_cast<int>(own_lion_sq / 3) -
                                               static_cast<int>(enemy_lion_sq / 3));
                if (file_diff <= 1 && rank_diff <= 1) {
                    continue;
                }
                lion_pair_anchors_[anchor_pair_count] = {own_lion_sq, enemy_lion_sq};
                lion_pair_anchor_ids_[own_lion_sq][enemy_lion_sq] =
                    static_cast<int>(anchor_pair_count++);
            }
        }
        assert(anchor_pair_count == 40);

        if (lion_is_ambiguous_) {
            const auto& mirror = mirrored_square_[1];
            for (unsigned first_cand = 0; first_cand < kBoardSquares; ++first_cand) {
                for (unsigned second_cand = first_cand + 1; second_cand < kBoardSquares;
                     ++second_cand) {
                    for (unsigned enemy_lion = 0; enemy_lion < kBoardSquares; ++enemy_lion) {
                        if (enemy_lion == first_cand || enemy_lion == second_cand) {
                            continue;
                        }
                        const unsigned mirror_first = std::min(mirror[first_cand], mirror[second_cand]);
                        const unsigned mirror_second = std::max(mirror[first_cand], mirror[second_cand]);
                        const unsigned raw_code = (first_cand * 12 + second_cand) * 12 + enemy_lion;
                        const unsigned mirror_code =
                            (mirror_first * 12 + mirror_second) * 12 + mirror[enemy_lion];
                        if (raw_code > mirror_code) {
                            continue;
                        }
                        const unsigned triple_id = static_cast<unsigned>(lion_triples_.size());
                        lion_triples_.push_back({first_cand, second_cand, enemy_lion});
                        if (raw_code != mirror_code) {
                            triple_anchor_code_[mirror_code] = 2 * triple_id + 1;
                        }
                        triple_anchor_code_[raw_code] = 2 * triple_id;
                    }
                }
            }
        }

        for (unsigned cohort_index = 0; cohort_index < cohort_count_; ++cohort_index) {
            auto& cohort = cohorts_[cohort_index];
            unsigned remaining_digits = cohort_index;
            unsigned free_squares = lion_is_ambiguous_ ? 9U : 10U;
            unsigned cohort_size = 1;
            for (unsigned role_group = 0; role_group < 4; ++role_group) {
                const unsigned on_board_count =
                    remaining_digits % (group_capacities_[role_group] + 1);
                remaining_digits /= group_capacities_[role_group] + 1;
                cohort.on_board_counts[role_group] = on_board_count;

                const unsigned bits_per_piece =
                    1U + (group_role_masks_[role_group] == kChickBit ? 1U : 0U);
                const unsigned owner_and_promo_states = 1U << (on_board_count * bits_per_piece);
                const unsigned hand_owner_states =
                    1 + group_capacities_[role_group] - on_board_count;
                cohort.group_radices[role_group] =
                    choose(free_squares, on_board_count) * owner_and_promo_states *
                    hand_owner_states;
                cohort_size *= cohort.group_radices[role_group];
                free_squares -= on_board_count;
            }
            cohort.offset = states_per_anchor_;
            cohort.size = cohort_size;
            states_per_anchor_ += cohort_size;
        }
    }

    std::uint64_t size() const {
        const std::uint64_t anchor_count =
            lion_is_ambiguous_ ? (2 * lion_triples_.size()) : lion_pair_anchors_.size();
        return static_cast<std::uint64_t>(states_per_anchor_) * anchor_count;
    }

    unsigned ambiguous_role_mask() const { return ambiguous_role_mask_; }

    bool eligible(const Position& position) const {
        unsigned ambiguous_count = 0;
        for (unsigned slot = 0; slot < kTotalPieces; ++slot) {
            const unsigned role_mask = role_candidates_of(position, slot);
            if ((role_mask & (role_mask - 1U)) != 0) {
                if (role_mask != ambiguous_role_mask_) {
                    return false;
                }
                ++ambiguous_count;
            }
        }
        return ambiguous_count == 2;
    }

    // Returns -1 when opposing lions are adjacent (immediate winning capture).
    int rank(const Position& position) const {
        const unsigned mover_side = side_to_move(position);
        unsigned reference_side = mover_side;
        unsigned lion_squares[3]{};
        unsigned non_anchor_pieces[6]{};
        unsigned non_anchor_groups[6]{};
        unsigned non_anchor_count = 0;
        unsigned ambiguous_lion_count = 0;

        for (unsigned slot = 0; slot < kTotalPieces; ++slot) {
            const unsigned role_mask = role_candidates_of(position, slot);
            const unsigned encoded_piece = position.pieces[slot];
            if (lion_is_ambiguous_ && role_mask == ambiguous_role_mask_) {
                lion_squares[ambiguous_lion_count++] = piece_square(encoded_piece);
                reference_side = piece_owner(encoded_piece);
            } else if (role_mask == kLionBit) {
                const unsigned anchor_slot =
                    lion_is_ambiguous_ ? 2U : (piece_owner(encoded_piece) ^ reference_side);
                lion_squares[anchor_slot] = piece_square(encoded_piece);
            } else {
                non_anchor_pieces[non_anchor_count] = encoded_piece;
                non_anchor_groups[non_anchor_count++] = group_for_role_mask_[role_mask];
            }
        }

        if (reference_side != 0) {
            const unsigned anchor_pieces = lion_is_ambiguous_ ? 3U : 2U;
            for (unsigned i = 0; i < anchor_pieces; ++i) {
                lion_squares[i] = 11U - lion_squares[i];
            }
        }

        bool is_mirrored = false;
        unsigned anchor_id = 0;
        if (lion_is_ambiguous_) {
            if (lion_squares[1] < lion_squares[0]) {
                std::swap(lion_squares[0], lion_squares[1]);
            }
            const unsigned triple_key =
                (lion_squares[0] * 12 + lion_squares[1]) * 12 + lion_squares[2];
            const unsigned code = triple_anchor_code_[triple_key];
            is_mirrored = (code & 1U) != 0;
            anchor_id =
                code / 2 + (reference_side ^ mover_side) * static_cast<unsigned>(lion_triples_.size());
        } else {
            is_mirrored = lion_squares[0] % 3 == 2 ||
                          (lion_squares[0] % 3 == 1 && lion_squares[1] % 3 == 0);
            const auto& mirror_table = mirrored_square_[is_mirrored ? 1 : 0];
            const int pair_id =
                lion_pair_anchor_ids_[mirror_table[lion_squares[0]]][mirror_table[lion_squares[1]]];
            if (pair_id < 0) {
                return -1;
            }
            anchor_id = static_cast<unsigned>(pair_id);
        }

        const auto& mirror_table = mirrored_square_[is_mirrored ? 1 : 0];
        const unsigned first_anchor_sq = mirror_table[lion_squares[0]];
        const unsigned second_anchor_sq = mirror_table[lion_squares[1]];

        unsigned group_square_masks[4]{};
        unsigned hand_enemy_counts[4]{};
        unsigned enemy_square_mask = 0;
        unsigned promoted_square_mask = 0;

        for (unsigned i = 0; i < non_anchor_count; ++i) {
            const unsigned encoded_piece = non_anchor_pieces[i];
            const unsigned role_group = non_anchor_groups[i];
            const unsigned square = piece_square(encoded_piece);
            const unsigned is_enemy = piece_owner(encoded_piece) ^ reference_side;
            if (square == kHandSquare) {
                hand_enemy_counts[role_group] += is_enemy;
            } else {
                const unsigned oriented_square =
                    mirror_table[reference_side != 0 ? (11U - square) : square];
                const unsigned square_bit = 1U << oriented_square;
                group_square_masks[role_group] |= square_bit;
                if (is_enemy != 0) {
                    enemy_square_mask |= square_bit;
                }
                if (is_piece_promoted(encoded_piece)) {
                    promoted_square_mask |= square_bit;
                }
            }
        }

        const unsigned cohort_index =
            static_cast<unsigned>(std::popcount(group_square_masks[0])) +
            3U * static_cast<unsigned>(std::popcount(group_square_masks[1])) +
            9U * static_cast<unsigned>(std::popcount(group_square_masks[2])) +
            18U * static_cast<unsigned>(std::popcount(group_square_masks[3]));
        const auto& cohort = cohorts_[cohort_index];

        unsigned free_squares_mask =
            kBoardOccupancyMask ^ (1U << first_anchor_sq) ^ (1U << second_anchor_sq);
        if (lion_is_ambiguous_) {
            free_squares_mask ^= 1U << mirror_table[lion_squares[2]];
        }

        unsigned cohort_ordinal = 0;
        for (unsigned role_group = 0; role_group < 4; ++role_group) {
            const unsigned occupied_set = group_square_masks[role_group];
            const unsigned on_board_count = cohort.on_board_counts[role_group];
            unsigned group_digit =
                combination_rank_[extract_bits(occupied_set, free_squares_mask)];
            group_digit = (group_digit << on_board_count) |
                          extract_bits(enemy_square_mask, occupied_set);
            if (group_role_masks_[role_group] == kChickBit) {
                group_digit = (group_digit << on_board_count) |
                              extract_bits(promoted_square_mask, occupied_set);
            }
            const unsigned hand_radix = 1 + group_capacities_[role_group] - on_board_count;
            group_digit = group_digit * hand_radix + hand_enemy_counts[role_group];
            cohort_ordinal = cohort_ordinal * cohort.group_radices[role_group] + group_digit;
            free_squares_mask ^= occupied_set;
        }
        return static_cast<int>(anchor_id * states_per_anchor_ + cohort.offset + cohort_ordinal);
    }

    Position decode(unsigned state_id) const {
        Position position = template_position_;
        unsigned free_squares_mask = kBoardOccupancyMask;
        const unsigned anchor_id = state_id / states_per_anchor_;

        if (lion_is_ambiguous_) {
            const auto& triple = lion_triples_[anchor_id % lion_triples_.size()];
            position.pieces[0] = static_cast<std::uint8_t>(triple[0]);
            position.pieces[1] = static_cast<std::uint8_t>(triple[1]);
            position.pieces[7] = static_cast<std::uint8_t>(triple[2] | kOwnerBit);
            position.occupancy_and_turn =
                (1U << triple[0]) | (1U << triple[1]) | (1U << (16 + triple[2]));
            if (anchor_id >= lion_triples_.size()) {
                position.occupancy_and_turn |= kTurnBit;
            }
            free_squares_mask ^= (1U << triple[0]) | (1U << triple[1]) | (1U << triple[2]);
        } else {
            const auto& pair = lion_pair_anchors_[anchor_id];
            position.pieces[3] = static_cast<std::uint8_t>(pair[0]);
            position.pieces[7] = static_cast<std::uint8_t>(pair[1] | kOwnerBit);
            position.occupancy_and_turn = (1U << pair[0]) | (1U << (16 + pair[1]));
            free_squares_mask ^= (1U << pair[0]) | (1U << pair[1]);
        }

        unsigned cohort_ordinal = state_id % states_per_anchor_;
        unsigned cohort_index = 0;
        while (cohort_index + 1 < cohort_count_ &&
               cohorts_[cohort_index + 1].offset <= cohort_ordinal) {
            ++cohort_index;
        }
        const auto& cohort = cohorts_[cohort_index];
        cohort_ordinal -= cohort.offset;

        unsigned group_digits[4]{};
        for (int role_group = 3; role_group >= 0; --role_group) {
            group_digits[role_group] = cohort_ordinal % cohort.group_radices[role_group];
            cohort_ordinal /= cohort.group_radices[role_group];
        }

        for (unsigned role_group = 0; role_group < 4; ++role_group) {
            unsigned digit = group_digits[role_group];
            const unsigned on_board_count = cohort.on_board_counts[role_group];
            const unsigned hand_radix = 1 + group_capacities_[role_group] - on_board_count;
            const unsigned hand_enemy_count = digit % hand_radix;
            digit /= hand_radix;

            const unsigned bit_mask = (1U << on_board_count) - 1U;
            unsigned promoted_bits = 0;
            if (group_role_masks_[role_group] == kChickBit) {
                promoted_bits = digit & bit_mask;
                digit >>= on_board_count;
            }
            const unsigned enemy_bits = digit & bit_mask;
            unsigned occupied_squares =
                deposit_bits(combination_from_rank_[on_board_count][digit >> on_board_count],
                             free_squares_mask);
            free_squares_mask ^= occupied_squares;

            for (unsigned i = 0; i < group_capacities_[role_group]; ++i) {
                unsigned encoded_piece = 0;
                if (i >= on_board_count) {
                    const bool owned_by_enemy = (i - on_board_count) < hand_enemy_count;
                    encoded_piece = kHandSquare | (owned_by_enemy ? kOwnerBit : 0U);
                } else {
                    const unsigned square = static_cast<unsigned>(std::countr_zero(occupied_squares));
                    occupied_squares &= occupied_squares - 1U;
                    encoded_piece = square | (((enemy_bits & (1U << i)) != 0) ? kOwnerBit : 0U);
                    position.occupancy_and_turn |= 1U << encoded_piece;
                    if ((promoted_bits & (1U << i)) != 0) {
                        encoded_piece |= kPromotionBit;
                    }
                }
                position.pieces[group_piece_slots_[role_group][i]] =
                    static_cast<std::uint8_t>(encoded_piece);
            }
        }
        return position;
    }

private:
    struct Cohort {
        unsigned offset = 0;
        unsigned size = 0;
        std::array<unsigned, 4> on_board_counts{};
        std::array<unsigned, 4> group_radices{};
    };

    static unsigned extract_bits(unsigned value, unsigned mask) {
#ifdef __BMI2__
        return _pext_u32(value, mask);
#else
        unsigned result = 0;
        unsigned out_bit = 1;
        while (mask != 0) {
            const unsigned lowest = mask & (~mask + 1U);
            if ((value & lowest) != 0) {
                result |= out_bit;
            }
            mask ^= lowest;
            out_bit <<= 1;
        }
        return result;
#endif
    }

    static unsigned deposit_bits(unsigned value, unsigned mask) {
#ifdef __BMI2__
        return _pdep_u32(value, mask);
#else
        unsigned result = 0;
        while (mask != 0) {
            const unsigned lowest = mask & (~mask + 1U);
            if ((value & 1U) != 0) {
                result |= lowest;
            }
            mask ^= lowest;
            value >>= 1;
        }
        return result;
#endif
    }

    static unsigned choose(unsigned n, unsigned k) {
        return k == 0 ? 1 : (k == 1 ? n : n * (n - 1) / 2);
    }

    std::array<unsigned, 4> group_capacities_{2, 2, 1, 1};
    std::array<std::array<unsigned, 2>, 4> group_piece_slots_{
        {{{0, 1}}, {{2, 6}}, {{4, 4}}, {{5, 5}}}};
    unsigned ambiguous_role_mask_ = 0;
    unsigned cohort_count_ = 0;
    bool lion_is_ambiguous_ = false;
    unsigned group_role_masks_[4]{};
    unsigned group_for_role_mask_[16]{};
    unsigned states_per_anchor_ = 0;
    std::array<Cohort, 36> cohorts_{};
    std::array<unsigned short, 4096> combination_rank_{};
    std::array<std::array<unsigned short, 66>, 3> combination_from_rank_{};
    std::array<std::array<int, kBoardSquares>, kBoardSquares> lion_pair_anchor_ids_{};
    std::array<std::array<unsigned, 2>, 40> lion_pair_anchors_{};
    std::vector<std::array<unsigned, 3>> lion_triples_;
    std::array<unsigned, 1728> triple_anchor_code_{};
    std::array<std::array<unsigned, kBoardSquares>, 2> mirrored_square_{};
    Position template_position_{};
};

} // namespace quantum
