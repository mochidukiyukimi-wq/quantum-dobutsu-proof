#include "quantum_dobutsu/board.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace quantum {
namespace {

constexpr unsigned kAllRolePairsCount = 6;
constexpr unsigned kEncodedPieceStates = 64;
constexpr unsigned kRoleMaskCount = 16;

// Maps any 16-bit packed 4-piece candidate mask to its bijection-consistent closure.
std::array<std::uint16_t, 65536> g_candidate_closure{};

// Bitmask of legal (destination + 16 * promote) options indexed by [encoded_piece][role_mask].
std::uint32_t g_move_options[kEncodedPieceStates][kRoleMaskCount]{};

// Subset of roles that can legally execute [encoded_piece][destination][promote].
std::uint8_t g_compatible_roles[kEncodedPieceStates][kBoardSquares][2]{};

// Pre-encoded 10-bit canonical piece token indexed by [flip_turn][mirror_x][piece][role_mask].
std::uint16_t g_transformed_piece[2][2][kEncodedPieceStates][kRoleMaskCount]{};

// 6-bit edge mask of role pairs that co-occur in at least one piece of an origin group.
std::array<std::uint8_t, 65536> g_linked_role_edges{};

// Connected role blocks disconnected from kLionBit for each 6-bit role-coupling graph.
std::array<std::array<unsigned char, kPiecesPerOrigin>, 64> g_exchangeable_role_blocks{};

std::uint16_t restrict_piece_roles(std::uint16_t group_candidates,
                                   unsigned slot_in_group,
                                   unsigned allowed_roles) {
    const unsigned nibble_shift = slot_in_group * 4;
    const unsigned updated = (group_candidates & ~(kAllRolesMask << nibble_shift)) |
                             (allowed_roles << nibble_shift);
    return g_candidate_closure[updated];
}

void build_tables() {
    // If two roles co-occur in any piece, their assignments are coupled.
    // Any connected component not containing the lion may swap origin groups
    // without changing legal continuations or capture rules.
    constexpr std::array<unsigned, kAllRolePairsCount> kRolePairs{
        kLionBit | kGiraffeBit,
        kLionBit | kElephantBit,
        kLionBit | kChickBit,
        kGiraffeBit | kElephantBit,
        kGiraffeBit | kChickBit,
        kElephantBit | kChickBit,
    };

    for (unsigned packed_group = 0; packed_group < g_linked_role_edges.size(); ++packed_group) {
        for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
            const unsigned roles = (packed_group >> (4 * slot)) & kAllRolesMask;
            for (unsigned pair_index = 0; pair_index < kRolePairs.size(); ++pair_index) {
                if ((roles & kRolePairs[pair_index]) == kRolePairs[pair_index]) {
                    g_linked_role_edges[packed_group] |=
                        static_cast<std::uint8_t>(1U << pair_index);
                }
            }
        }
    }

    for (unsigned coupling_edges = 0; coupling_edges < 64; ++coupling_edges) {
        unsigned unassigned_roles = kAllRolesMask;
        unsigned block_count = 0;
        while (unassigned_roles != 0) {
            unsigned component = unassigned_roles & (~unassigned_roles + 1U);
            for (unsigned pass = 0; pass < 3; ++pass) {
                for (unsigned pair_index = 0; pair_index < kRolePairs.size(); ++pair_index) {
                    if ((coupling_edges & (1U << pair_index)) != 0 &&
                        (component & kRolePairs[pair_index]) != 0) {
                        component |= kRolePairs[pair_index];
                    }
                }
            }
            unassigned_roles &= ~component;
            if ((component & kLionBit) == 0) {
                g_exchangeable_role_blocks[coupling_edges][block_count++] =
                    static_cast<unsigned char>(component);
            }
        }
    }

    for (unsigned packed_mask = 0; packed_mask < g_candidate_closure.size(); ++packed_mask) {
        std::array<unsigned, kPiecesPerOrigin> role_assignment{
            kLionBit, kGiraffeBit, kElephantBit, kChickBit};
        do {
            bool consistent = true;
            for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                consistent &= (packed_mask & (role_assignment[slot] << (4 * slot))) != 0;
            }
            if (consistent) {
                for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                    g_candidate_closure[packed_mask] |=
                        static_cast<std::uint16_t>(role_assignment[slot] << (4 * slot));
                }
            }
        } while (std::next_permutation(role_assignment.begin(), role_assignment.end()));
    }

    for (unsigned encoded_piece = 0; encoded_piece < kEncodedPieceStates; ++encoded_piece) {
        const unsigned source = piece_square(encoded_piece);
        if (source > kHandSquare) {
            continue;
        }
        const bool is_second_player = piece_owner(encoded_piece) != 0;
        const bool is_promoted = is_piece_promoted(encoded_piece);

        for (unsigned destination = 0; destination < kBoardSquares; ++destination) {
            const int file_delta =
                static_cast<int>(destination % 3) - static_cast<int>(source % 3);
            const int forward_delta =
                (static_cast<int>(source / 3) - static_cast<int>(destination / 3)) *
                (is_second_player ? -1 : 1);
            const bool is_adjacent = std::max(std::abs(file_delta), std::abs(forward_delta)) == 1;
            const bool target_in_enemy_rank =
                is_second_player ? (destination >= 9) : (destination < 3);
            const bool source_in_enemy_rank =
                source < kBoardSquares && (is_second_player ? (source >= 9) : (source < 3));

            for (unsigned promote = 0; promote < 2; ++promote) {
                if (promote != 0 && (is_promoted || source == kHandSquare ||
                                     !(source_in_enemy_rank || target_in_enemy_rank))) {
                    continue;
                }

                unsigned allowed_roles = 0;
                for (unsigned role : {kLionBit, kGiraffeBit, kElephantBit, kChickBit}) {
                    if (promote != 0 && role != kChickBit) {
                        continue;
                    }
                    if (promote == 0 && !is_promoted && target_in_enemy_rank && role == kChickBit) {
                        continue;
                    }
                    const bool legal_step =
                        role == kLionBit ||
                        (role == kGiraffeBit && (file_delta == 0 || forward_delta == 0)) ||
                        (role == kElephantBit && file_delta != 0 && forward_delta != 0) ||
                        (role == kChickBit &&
                         (is_promoted ? (file_delta == 0 || forward_delta >= 0)
                                      : (file_delta == 0 && forward_delta == 1)));
                    if (source == kHandSquare || (is_adjacent && legal_step)) {
                        allowed_roles |= role;
                    }
                }

                g_compatible_roles[encoded_piece][destination][promote] =
                    static_cast<std::uint8_t>(allowed_roles);
                for (unsigned role_mask = 1; role_mask < kRoleMaskCount; ++role_mask) {
                    if ((role_mask & allowed_roles) != 0) {
                        g_move_options[encoded_piece][role_mask] |=
                            1U << (destination + 16 * promote);
                    }
                }
            }
        }

        for (unsigned flip_turn = 0; flip_turn < 2; ++flip_turn) {
            for (unsigned mirror_x = 0; mirror_x < 2; ++mirror_x) {
                for (unsigned role_mask = 0; role_mask < kRoleMaskCount; ++role_mask) {
                    unsigned square = source;
                    if (flip_turn != 0 && square < kBoardSquares) {
                        square = 11U - square;
                    }
                    if (mirror_x != 0 && square < kBoardSquares) {
                        square = mirror_square_horizontally(square);
                    }
                    const unsigned oriented_owner =
                        static_cast<unsigned>(is_second_player) ^ flip_turn;
                    g_transformed_piece[flip_turn][mirror_x][encoded_piece][role_mask] =
                        static_cast<std::uint16_t>(role_mask | (square << 4) |
                                                   (oriented_owner << 8) |
                                                   (static_cast<unsigned>(is_promoted) << 9));
                }
            }
        }
    }
}

// 5-comparator sorting network for 4 piece tokens, packed into 40 bits.
std::uint64_t pack_sorted_origin_group(std::array<std::uint16_t, kPiecesPerOrigin> tokens) {
    auto compare_swap = [&](unsigned first_index, unsigned second_index) {
        const auto lower = std::min(tokens[first_index], tokens[second_index]);
        const auto upper = std::max(tokens[first_index], tokens[second_index]);
        tokens[first_index] = lower;
        tokens[second_index] = upper;
    };
    compare_swap(0, 1);
    compare_swap(2, 3);
    compare_swap(0, 2);
    compare_swap(1, 3);
    compare_swap(1, 2);
    return static_cast<std::uint64_t>(tokens[0]) | (static_cast<std::uint64_t>(tokens[1]) << 10) |
           (static_cast<std::uint64_t>(tokens[2]) << 20) |
           (static_cast<std::uint64_t>(tokens[3]) << 30);
}

template <unsigned kMoverSide>
std::size_t generate_moves_for_side(const Position& parent, std::span<Successor> output) {
    constexpr unsigned kEnemySide = kMoverSide ^ 1U;
    const unsigned own_occupancy =
        (parent.occupancy_and_turn >> (kMoverSide * 16)) & kBoardOccupancyMask;
    const unsigned enemy_occupancy =
        (parent.occupancy_and_turn >> (kEnemySide * 16)) & kBoardOccupancyMask;

    // Pack the 8 (square | owner_bit) bytes into one 64-bit word for SWAR capture lookup.
    std::uint64_t piece_locations_word = 0;
    std::memcpy(&piece_locations_word, parent.pieces.data(), sizeof(piece_locations_word));
    piece_locations_word &= 0x1f1f1f1f1f1f1f1fULL;

    std::size_t move_count = 0;
    for (unsigned mover_slot = 0; mover_slot < kTotalPieces; ++mover_slot) {
        const unsigned encoded_piece = parent.pieces[mover_slot];
        if (piece_owner(encoded_piece) != kMoverSide) {
            continue;
        }
        const unsigned mover_origin = mover_slot / kPiecesPerOrigin;
        const unsigned mover_slot_in_group = mover_slot % kPiecesPerOrigin;
        const unsigned mover_roles = role_candidates_of(parent, mover_slot);
        const bool is_drop = piece_square(encoded_piece) == kHandSquare;
        const unsigned blocked_squares = own_occupancy | (is_drop ? enemy_occupancy : 0U);

        unsigned destination_options =
            g_move_options[encoded_piece][mover_roles] &
            ~(blocked_squares | (blocked_squares << 16));

        while (destination_options != 0) {
            const unsigned option_bit = static_cast<unsigned>(std::countr_zero(destination_options));
            const unsigned destination = option_bit & kSquareMask;
            const unsigned promote = option_bit >> 4;
            destination_options &= destination_options - 1U;

            auto& successor = output[move_count++];
            successor = Successor{
                .position = parent,
                .piece = static_cast<std::uint8_t>(mover_slot),
                .destination = static_cast<std::uint8_t>(destination),
                .promotes = (promote != 0),
                .wins = false,
            };

            const unsigned remaining_roles =
                mover_roles & g_compatible_roles[encoded_piece][destination][promote];
            if (remaining_roles != mover_roles) {
                successor.position.candidates[mover_origin] = restrict_piece_roles(
                    parent.candidates[mover_origin], mover_slot_in_group, remaining_roles);
            }

            // Movement can collapse a captured piece from the same origin into a lion,
            // so capture resolution must inspect the updated candidate mask.
            if ((enemy_occupancy & (1U << destination)) != 0) {
                const unsigned captured_location = destination | (kEnemySide << 4);
                const std::uint64_t xor_diff =
                    piece_locations_word ^ (captured_location * 0x0101010101010101ULL);
                const std::uint64_t zero_byte_mask =
                    (xor_diff - 0x0101010101010101ULL) & ~xor_diff & 0x8080808080808080ULL;
                const unsigned captured_slot =
                    static_cast<unsigned>(std::countr_zero(zero_byte_mask)) / 8;
                const unsigned captured_origin = captured_slot / kPiecesPerOrigin;
                const unsigned captured_slot_in_group = captured_slot % kPiecesPerOrigin;
                const std::uint16_t captured_group_candidates =
                    successor.position.candidates[captured_origin];
                const unsigned captured_roles =
                    (captured_group_candidates >> (captured_slot_in_group * 4)) & kAllRolesMask;

                successor.wins = (captured_roles == kLionBit);
                if (!successor.wins && (captured_roles & kLionBit) != 0) {
                    successor.position.candidates[captured_origin] = restrict_piece_roles(
                        captured_group_candidates, captured_slot_in_group,
                        captured_roles & kNonLionMask);
                }
                successor.position.pieces[captured_slot] =
                    static_cast<std::uint8_t>(kHandSquare | (kMoverSide << 4));
            }

            successor.position.pieces[mover_slot] = static_cast<std::uint8_t>(
                destination | (kMoverSide << 4) | (encoded_piece & kPromotionBit) | (promote << 5));

            std::uint32_t next_occupancy = parent.occupancy_and_turn ^ kTurnBit;
            if (!is_drop) {
                next_occupancy &= ~(1U << (encoded_piece & 31U));
            }
            next_occupancy &= ~(1U << (destination | (kEnemySide << 4)));
            next_occupancy |= 1U << (destination | (kMoverSide << 4));
            successor.position.occupancy_and_turn = next_occupancy;
        }
    }

    assert(move_count <= kMaxSuccessors);
    return move_count;
}

} // namespace

void initialize_tables() {
    static std::once_flag initialized;
    std::call_once(initialized, build_tables);
}

Position initial_position() {
    Position position{{9, 10, 11, 7, 18, 17, 16, 20}, {0xFFFFU, 0xFFFFU}, 0};
    for (auto encoded_piece : position.pieces) {
        position.occupancy_and_turn |= 1U << encoded_piece;
    }
    return position;
}

std::size_t generate_successors(const Position& parent, std::span<Successor> output) {
    assert(output.size() >= kMaxSuccessors);
    return side_to_move(parent) != 0 ? generate_moves_for_side<1>(parent, output)
                                     : generate_moves_for_side<0>(parent, output);
}

bool has_winning_capture(const Position& parent) {
    const unsigned mover_side = side_to_move(parent);
    for (unsigned target_slot = 0; target_slot < kTotalPieces; ++target_slot) {
        const unsigned target_piece = parent.pieces[target_slot];
        const unsigned destination = piece_square(target_piece);
        if (destination == kHandSquare || piece_owner(target_piece) == mover_side) {
            continue;
        }
        const unsigned target_origin = target_slot / kPiecesPerOrigin;
        const unsigned target_slot_in_group = target_slot % kPiecesPerOrigin;
        const unsigned target_roles = role_candidates_of(parent, target_slot);
        if ((target_roles & kLionBit) == 0) {
            continue;
        }

        const unsigned destination_bit = 1U << destination;
        for (unsigned mover_slot = 0; mover_slot < kTotalPieces; ++mover_slot) {
            const unsigned mover_piece = parent.pieces[mover_slot];
            if (piece_square(mover_piece) == kHandSquare || piece_owner(mover_piece) != mover_side) {
                continue;
            }
            const unsigned mover_origin = mover_slot / kPiecesPerOrigin;
            const unsigned mover_roles = role_candidates_of(parent, mover_slot);
            const unsigned reaching_options =
                g_move_options[mover_piece][mover_roles] &
                (destination_bit | (destination_bit << 16));
            if (reaching_options == 0) {
                continue;
            }
            if (target_roles == kLionBit) {
                return true;
            }
            if (mover_origin != target_origin) {
                continue;
            }
            for (unsigned promote = 0; promote < 2; ++promote) {
                if ((reaching_options & (destination_bit << (16 * promote))) == 0) {
                    continue;
                }
                const auto updated_group = restrict_piece_roles(
                    parent.candidates[mover_origin], mover_slot % kPiecesPerOrigin,
                    mover_roles & g_compatible_roles[mover_piece][destination][promote]);
                const unsigned updated_target_roles =
                    (updated_group >> (target_slot_in_group * 4)) & kAllRolesMask;
                if (updated_target_roles == kLionBit) {
                    return true;
                }
            }
        }
    }
    return false;
}

PositionKey canonical_key(const Position& position) {
    const unsigned turn = side_to_move(position);
    std::uint64_t packed_groups[2][2]{};
    for (unsigned mirror_x = 0; mirror_x < 2; ++mirror_x) {
        for (unsigned origin_group = 0; origin_group < 2; ++origin_group) {
            std::array<std::uint16_t, kPiecesPerOrigin> tokens{};
            for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                const unsigned piece_slot = origin_group * kPiecesPerOrigin + slot;
                const unsigned roles = role_candidates_of(position, piece_slot);
                tokens[slot] =
                    g_transformed_piece[turn][mirror_x][position.pieces[piece_slot]][roles];
            }
            packed_groups[mirror_x][origin_group ^ turn] = pack_sorted_origin_group(tokens);
        }
    }
    const PositionKey unmirrored{packed_groups[0][0], packed_groups[0][1]};
    const PositionKey mirrored{packed_groups[1][0], packed_groups[1][1]};
    return mirrored < unmirrored ? mirrored : unmirrored;
}

PositionKey strategy_key(const Position& position) {
    const unsigned coupling_edges =
        g_linked_role_edges[position.candidates[0]] | g_linked_role_edges[position.candidates[1]];
    const auto& exchangeable_blocks = g_exchangeable_role_blocks[coupling_edges];
    if (exchangeable_blocks[0] == 0) {
        return canonical_key(position);
    }

    const unsigned turn = side_to_move(position);
    PositionKey oriented_keys[2];
    for (unsigned mirror_x = 0; mirror_x < 2; ++mirror_x) {
        std::array<std::uint16_t, kPiecesPerOrigin> group_tokens[2]{};
        for (unsigned origin_group = 0; origin_group < 2; ++origin_group) {
            for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                const unsigned piece_slot = origin_group * kPiecesPerOrigin + slot;
                const unsigned roles = role_candidates_of(position, piece_slot);
                group_tokens[origin_group ^ turn][slot] =
                    g_transformed_piece[turn][mirror_x][position.pieces[piece_slot]][roles];
            }
        }

        for (const unsigned role_block : exchangeable_blocks) {
            if (role_block == 0) {
                break;
            }
            std::array<std::uint16_t, kPiecesPerOrigin> block_members[2]{};
            unsigned member_indices[2][kPiecesPerOrigin]{};
            unsigned member_counts[2]{};
            for (unsigned group = 0; group < 2; ++group) {
                for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                    if ((group_tokens[group][slot] & role_block) != 0) {
                        member_indices[group][member_counts[group]] = slot;
                        block_members[group][member_counts[group]++] = group_tokens[group][slot];
                    }
                }
            }
            assert(member_counts[0] == member_counts[1] && member_counts[0] > 0);
            const bool should_swap =
                member_counts[0] == 1
                    ? (block_members[1][0] < block_members[0][0])
                    : (pack_sorted_origin_group(block_members[1]) <
                       pack_sorted_origin_group(block_members[0]));
            if (should_swap) {
                for (unsigned i = 0; i < member_counts[0]; ++i) {
                    std::swap(group_tokens[0][member_indices[0][i]],
                              group_tokens[1][member_indices[1][i]]);
                }
            }
        }
        oriented_keys[mirror_x] = {
            pack_sorted_origin_group(group_tokens[0]),
            pack_sorted_origin_group(group_tokens[1]),
        };
    }
    return oriented_keys[1] < oriented_keys[0] ? oriented_keys[1] : oriented_keys[0];
}

Position from_key(PositionKey key) {
    Position position{};
    for (unsigned origin_group = 0; origin_group < 2; ++origin_group) {
        const std::uint64_t packed_group = (origin_group != 0) ? key.second : key.first;
        for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
            const unsigned token = static_cast<unsigned>((packed_group >> (slot * 10)) & 1023ULL);
            const unsigned encoded_piece = token >> 4;
            const unsigned roles = token & kAllRolesMask;
            position.pieces[origin_group * kPiecesPerOrigin + slot] =
                static_cast<std::uint8_t>(encoded_piece);
            position.candidates[origin_group] |= static_cast<std::uint16_t>(roles << (slot * 4));
            if (piece_square(encoded_piece) < kHandSquare) {
                position.occupancy_and_turn |= 1U << (encoded_piece & 31U);
            }
        }
    }
    return position;
}

} // namespace quantum
