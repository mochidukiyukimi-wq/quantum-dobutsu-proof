#include "quantum_dobutsu/board.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace quantum {
namespace {

std::array<std::uint16_t, 65536> g_candidate_closure{};
std::uint32_t g_move_options[64][16]{};
std::uint8_t g_compatible_roles[64][12][2]{};
std::uint16_t g_transformed_piece[2][2][64][16]{};
std::array<std::uint8_t, 65536> g_linked_roles{};
std::array<std::array<unsigned char, 4>, 64> g_exchangeable_blocks{};

unsigned current_side(const Position& position) {
    return (position.occupancy_and_turn >> 12) & 1U;
}

std::uint16_t restrict_piece(std::uint16_t group, unsigned slot, unsigned roles) {
    const unsigned shift = slot * 4;
    return g_candidate_closure[(group & ~(15U << shift)) | (roles << shift)];
}

void build_tables() {
    // If two roles co-occur in any piece, their assignments are coupled.
    // Any connected component not containing the lion may swap origin groups
    // without changing legal continuations or capture rules.
    constexpr std::array<unsigned, 6> kPairs{3, 5, 9, 6, 10, 12};
    for (unsigned packed = 0; packed < g_linked_roles.size(); ++packed) {
        for (unsigned slot = 0; slot < 4; ++slot) {
            const unsigned roles = (packed >> (4 * slot)) & 15U;
            for (unsigned i = 0; i < kPairs.size(); ++i) {
                if ((roles & kPairs[i]) == kPairs[i]) {
                    g_linked_roles[packed] |= static_cast<std::uint8_t>(1U << i);
                }
            }
        }
    }

    for (unsigned edges = 0; edges < 64; ++edges) {
        unsigned remaining = 15;
        unsigned used = 0;
        while (remaining != 0) {
            unsigned block = remaining & (~remaining + 1U);
            for (unsigned pass = 0; pass < 3; ++pass) {
                for (unsigned i = 0; i < kPairs.size(); ++i) {
                    if ((edges & (1U << i)) != 0 && (block & kPairs[i]) != 0) {
                        block |= kPairs[i];
                    }
                }
            }
            remaining &= ~block;
            if ((block & 1U) == 0) {
                g_exchangeable_blocks[edges][used++] = static_cast<unsigned char>(block);
            }
        }
    }

    for (unsigned mask = 0; mask < g_candidate_closure.size(); ++mask) {
        std::array<unsigned, 4> assignment{1, 2, 4, 8};
        do {
            bool allowed = true;
            for (unsigned slot = 0; slot < 4; ++slot) {
                allowed &= (mask & (assignment[slot] << (4 * slot))) != 0;
            }
            if (allowed) {
                for (unsigned slot = 0; slot < 4; ++slot) {
                    g_candidate_closure[mask] |=
                        static_cast<std::uint16_t>(assignment[slot] << (4 * slot));
                }
            }
        } while (std::next_permutation(assignment.begin(), assignment.end()));
    }

    for (unsigned piece = 0; piece < 64; ++piece) {
        const unsigned source = piece & 15U;
        if (source > kHandSquare) {
            continue;
        }
        const bool second = (piece & kOwnerBit) != 0;
        const bool promoted = (piece & kPromotionBit) != 0;

        for (unsigned destination = 0; destination < 12; ++destination) {
            const int dx = static_cast<int>(destination % 3) - static_cast<int>(source % 3);
            const int forward =
                (static_cast<int>(source / 3) - static_cast<int>(destination / 3)) *
                (second ? -1 : 1);
            const bool adjacent = std::max(std::abs(dx), std::abs(forward)) == 1;
            const bool target_far_rank = second ? destination >= 9 : destination < 3;
            const bool source_far_rank = source < 12 && (second ? source >= 9 : source < 3);

            for (unsigned promote = 0; promote < 2; ++promote) {
                if (promote != 0 &&
                    (promoted || source == kHandSquare || !(source_far_rank || target_far_rank))) {
                    continue;
                }
                unsigned roles = 0;
                for (unsigned role : {1U, 2U, 4U, 8U}) {
                    if (promote != 0 && role != 8U) {
                        continue;
                    }
                    if (promote == 0 && !promoted && target_far_rank && role == 8U) {
                        continue;
                    }
                    const bool step =
                        role == 1U || (role == 2U && (dx == 0 || forward == 0)) ||
                        (role == 4U && dx != 0 && forward != 0) ||
                        (role == 8U &&
                         (promoted ? (dx == 0 || forward >= 0) : (dx == 0 && forward == 1)));
                    if (source == kHandSquare || (adjacent && step)) {
                        roles |= role;
                    }
                }
                g_compatible_roles[piece][destination][promote] = static_cast<std::uint8_t>(roles);
                for (unsigned candidates = 1; candidates < 16; ++candidates) {
                    if ((candidates & roles) != 0) {
                        g_move_options[piece][candidates] |= 1U << (destination + 16 * promote);
                    }
                }
            }
        }

        for (unsigned turn = 0; turn < 2; ++turn) {
            for (unsigned reflect = 0; reflect < 2; ++reflect) {
                for (unsigned roles = 0; roles < 16; ++roles) {
                    unsigned square = source;
                    if (turn != 0 && square < 12) {
                        square = 11 - square;
                    }
                    if (reflect != 0 && square < 12) {
                        square = 3 * (square / 3) + 2 - square % 3;
                    }
                    g_transformed_piece[turn][reflect][piece][roles] = static_cast<std::uint16_t>(
                        roles | (square << 4) | ((static_cast<unsigned>(second) ^ turn) << 8) |
                        (static_cast<unsigned>(promoted) << 9));
                }
            }
        }
    }
}

// 5-comparator sorting network for 4 elements, packed into 40 bits.
std::uint64_t sorted_group(std::array<std::uint16_t, 4> pieces) {
    auto order = [&](unsigned first, unsigned second) {
        const auto lower = std::min(pieces[first], pieces[second]);
        const auto upper = std::max(pieces[first], pieces[second]);
        pieces[first] = lower;
        pieces[second] = upper;
    };
    order(0, 1);
    order(2, 3);
    order(0, 2);
    order(1, 3);
    order(1, 2);
    return static_cast<std::uint64_t>(pieces[0]) | (static_cast<std::uint64_t>(pieces[1]) << 10) |
           (static_cast<std::uint64_t>(pieces[2]) << 20) |
           (static_cast<std::uint64_t>(pieces[3]) << 30);
}

template <unsigned kSide>
std::size_t generate_for_side(const Position& parent, Successor* output) {
    constexpr unsigned kEnemy = kSide ^ 1U;
    const unsigned own_occupancy = (parent.occupancy_and_turn >> (kSide * 16)) & kBoardMask;
    const unsigned enemy_occupancy = (parent.occupancy_and_turn >> (kEnemy * 16)) & kBoardMask;

    std::uint64_t piece_locations = 0;
    std::memcpy(&piece_locations, parent.pieces.data(), sizeof(piece_locations));
    piece_locations &= 0x1f1f1f1f1f1f1f1fULL;

    std::size_t count = 0;
    for (unsigned mover = 0; mover < 8; ++mover) {
        const unsigned piece = parent.pieces[mover];
        if (((piece >> 4) & 1U) != kSide) {
            continue;
        }
        const unsigned group = mover / 4;
        const unsigned roles = (parent.candidates[group] >> ((mover % 4) * 4)) & 15U;
        const bool dropping = (piece & 15U) == kHandSquare;
        const unsigned occupied = own_occupancy | (dropping ? enemy_occupancy : 0U);

        unsigned destinations = g_move_options[piece][roles] & ~(occupied | (occupied << 16));
        while (destinations != 0) {
            const unsigned option = static_cast<unsigned>(std::countr_zero(destinations));
            const unsigned destination = option & 15U;
            const unsigned promote = option >> 4;
            destinations &= destinations - 1U;

            auto& child = output[count++];
            child = {
                parent,
                static_cast<std::uint8_t>(mover),
                static_cast<std::uint8_t>(destination),
                promote != 0,
                false,
            };

            const unsigned remaining_roles = roles & g_compatible_roles[piece][destination][promote];
            if (remaining_roles != roles) {
                child.position.candidates[group] =
                    restrict_piece(parent.candidates[group], mover % 4, remaining_roles);
            }

            // Movement can collapse a captured piece from the same origin into a lion,
            // so capture resolution must read the updated candidate mask.
            if ((enemy_occupancy & (1U << destination)) != 0) {
                const unsigned target_location = destination | (kEnemy << 4);
                const auto difference = piece_locations ^ (target_location * 0x0101010101010101ULL);
                const auto matching_bytes =
                    (difference - 0x0101010101010101ULL) & ~difference & 0x8080808080808080ULL;
                const unsigned target = static_cast<unsigned>(std::countr_zero(matching_bytes)) / 8;
                const unsigned target_group = target / 4;
                const auto target_candidates = child.position.candidates[target_group];
                const unsigned target_roles = (target_candidates >> ((target % 4) * 4)) & 15U;

                child.wins = (target_roles == 1U);
                if (!child.wins && (target_roles & 1U) != 0) {
                    child.position.candidates[target_group] =
                        restrict_piece(target_candidates, target % 4, target_roles & 14U);
                }
                child.position.pieces[target] =
                    static_cast<std::uint8_t>(kHandSquare | (kSide << 4));
            }

            child.position.pieces[mover] = static_cast<std::uint8_t>(
                destination | (kSide << 4) | (piece & kPromotionBit) | (promote << 5));

            std::uint32_t occupancy = parent.occupancy_and_turn ^ kTurnBit;
            if (!dropping) {
                occupancy &= ~(1U << (piece & 31U));
            }
            occupancy &= ~(1U << (destination | (kEnemy << 4)));
            occupancy |= 1U << (destination | (kSide << 4));
            child.position.occupancy_and_turn = occupancy;
        }
    }

    assert(count <= kMaxSuccessors);
    return count;
}

} // namespace

void initialize_tables() {
    static std::once_flag initialized;
    std::call_once(initialized, build_tables);
}

Position initial_position() {
    Position position{{9, 10, 11, 7, 18, 17, 16, 20}, {65535, 65535}, 0};
    for (auto piece : position.pieces) {
        position.occupancy_and_turn |= 1U << piece;
    }
    return position;
}

std::size_t generate_successors(const Position& parent, Successor* output) {
    return current_side(parent) != 0 ? generate_for_side<1>(parent, output)
                                     : generate_for_side<0>(parent, output);
}

bool has_winning_capture(const Position& parent) {
    const unsigned side = current_side(parent);
    for (unsigned target = 0; target < 8; ++target) {
        const unsigned target_piece = parent.pieces[target];
        const unsigned destination = target_piece & 15U;
        if (destination == kHandSquare || ((target_piece >> 4) & 1U) == side) {
            continue;
        }
        const unsigned target_group = target / 4;
        if ((parent.candidates[target_group] & (1U << ((target % 4) * 4))) == 0) {
            continue;
        }
        const unsigned destination_bit = 1U << destination;
        for (unsigned mover = 0; mover < 8; ++mover) {
            const unsigned piece = parent.pieces[mover];
            if ((piece & 15U) == kHandSquare || ((piece >> 4) & 1U) != side) {
                continue;
            }
            const unsigned group = mover / 4;
            const unsigned roles = (parent.candidates[group] >> ((mover % 4) * 4)) & 15U;
            const auto options =
                g_move_options[piece][roles] & (destination_bit | (destination_bit << 16));
            if (options == 0) {
                continue;
            }
            if (((parent.candidates[target_group] >> ((target % 4) * 4)) & 15U) == 1U) {
                return true;
            }
            if (group != target_group) {
                continue;
            }
            for (unsigned promote = 0; promote < 2; ++promote) {
                if ((options & (destination_bit << (16 * promote))) == 0) {
                    continue;
                }
                const auto after = restrict_piece(
                    parent.candidates[group],
                    mover % 4,
                    roles & g_compatible_roles[piece][destination][promote]);
                if (((after >> ((target % 4) * 4)) & 15U) == 1U) {
                    return true;
                }
            }
        }
    }
    return false;
}

PositionKey canonical_key(const Position& position) {
    const unsigned turn = current_side(position);
    std::uint64_t words[2][2]{};
    for (unsigned reflect = 0; reflect < 2; ++reflect) {
        for (unsigned group = 0; group < 2; ++group) {
            std::array<std::uint16_t, 4> pieces{};
            for (unsigned slot = 0; slot < 4; ++slot) {
                const unsigned roles = (position.candidates[group] >> (slot * 4)) & 15U;
                pieces[slot] =
                    g_transformed_piece[turn][reflect][position.pieces[group * 4 + slot]][roles];
            }
            words[reflect][group ^ turn] = sorted_group(pieces);
        }
    }
    const PositionKey ordinary{words[0][0], words[0][1]};
    const PositionKey reflected{words[1][0], words[1][1]};
    return reflected < ordinary ? reflected : ordinary;
}

PositionKey strategy_key(const Position& position) {
    const auto& blocks = g_exchangeable_blocks[g_linked_roles[position.candidates[0]] |
                                               g_linked_roles[position.candidates[1]]];
    if (blocks[0] == 0) {
        return canonical_key(position);
    }

    const unsigned turn = current_side(position);
    PositionKey variants[2];
    for (unsigned reflect = 0; reflect < 2; ++reflect) {
        std::array<std::uint16_t, 4> pieces[2]{};
        for (unsigned group = 0; group < 2; ++group) {
            for (unsigned slot = 0; slot < 4; ++slot) {
                const unsigned roles = (position.candidates[group] >> (4 * slot)) & 15U;
                pieces[group ^ turn][slot] =
                    g_transformed_piece[turn][reflect][position.pieces[group * 4 + slot]][roles];
            }
        }
        for (const unsigned block : blocks) {
            if (block == 0) {
                break;
            }
            std::array<std::uint16_t, 4> members[2]{};
            unsigned indices[2][4]{};
            unsigned count[2]{};
            for (unsigned group = 0; group < 2; ++group) {
                for (unsigned slot = 0; slot < 4; ++slot) {
                    if ((pieces[group][slot] & block) != 0) {
                        indices[group][count[group]] = slot;
                        members[group][count[group]++] = pieces[group][slot];
                    }
                }
            }
            assert(count[0] == count[1] && count[0] > 0);
            const bool swap = count[0] == 1 ? members[1][0] < members[0][0]
                                            : sorted_group(members[1]) < sorted_group(members[0]);
            if (swap) {
                for (unsigned i = 0; i < count[0]; ++i) {
                    std::swap(pieces[0][indices[0][i]], pieces[1][indices[1][i]]);
                }
            }
        }
        variants[reflect] = {sorted_group(pieces[0]), sorted_group(pieces[1])};
    }
    return variants[1] < variants[0] ? variants[1] : variants[0];
}

Position from_key(PositionKey key) {
    Position position{};
    for (unsigned group = 0; group < 2; ++group) {
        for (unsigned slot = 0; slot < 4; ++slot) {
            const unsigned encoded =
                static_cast<unsigned>(((group != 0 ? key.second : key.first) >> (slot * 10)) &
                                      1023ULL);
            const unsigned piece = encoded >> 4;
            position.pieces[group * 4 + slot] = static_cast<std::uint8_t>(piece);
            position.candidates[group] |= static_cast<std::uint16_t>((encoded & 15U) << (slot * 4));
            if ((piece & 15U) < kHandSquare) {
                position.occupancy_and_turn |= 1U << (piece & 31U);
            }
        }
    }
    return position;
}

} // namespace quantum
