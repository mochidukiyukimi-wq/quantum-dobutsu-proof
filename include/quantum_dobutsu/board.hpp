#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace quantum {

constexpr unsigned kBoardSquares = 12;
constexpr unsigned kHandSquare = 12;
constexpr unsigned kSquareMask = 0x0fU;
constexpr unsigned kOwnerBit = 16;
constexpr unsigned kPromotionBit = 32;
constexpr unsigned kTurnBit = 1U << 12;
constexpr unsigned kBoardOccupancyMask = 0x0fffU;

// 4-bit animal role bitmask used in Position::candidates nibbles.
constexpr unsigned kLionBit = 1U << 0;
constexpr unsigned kGiraffeBit = 1U << 1;
constexpr unsigned kElephantBit = 1U << 2;
constexpr unsigned kChickBit = 1U << 3;
constexpr unsigned kAllRolesMask = kLionBit | kGiraffeBit | kElephantBit | kChickBit;
constexpr unsigned kNonLionMask = kAllRolesMask & ~kLionBit;

constexpr unsigned kPiecesPerOrigin = 4;
constexpr unsigned kTotalPieces = 8;

// At most 8 pieces, 12 destinations, and 2 promotion choices.
constexpr std::size_t kMaxSuccessors = kTotalPieces * kBoardSquares * 2;

// Compact 16-byte representation of a quantum Dobutsu Shogi position.
//
// Slots 0..3 and 4..7 retain their original side even after capture.
// Each 4-bit role nibble encodes a subset of {lion, giraffe, elephant, chick}.
// Occupancy stores side 0 in bits 0..11, side-to-move in bit 12, and side 1 in bits 16..27.
struct Position {
    std::array<std::uint8_t, kTotalPieces> pieces;
    std::array<std::uint16_t, 2> candidates;
    std::uint32_t occupancy_and_turn;
};
static_assert(sizeof(Position) == 16);

struct Successor {
    Position position;
    std::uint8_t piece;
    std::uint8_t destination;
    bool promotes;
    bool wins;
};

struct PositionKey {
    std::uint64_t first = 0;
    std::uint64_t second = 0;

    bool operator==(const PositionKey& other) const = default;
    bool operator<(const PositionKey& other) const {
        return first < other.first || (first == other.first && second < other.second);
    }
};

// Self-documenting accessors for packed piece bytes and candidate nibbles.
constexpr unsigned piece_square(unsigned encoded_piece) {
    return encoded_piece & kSquareMask;
}

constexpr unsigned piece_owner(unsigned encoded_piece) {
    return (encoded_piece & kOwnerBit) != 0 ? 1U : 0U;
}

constexpr bool is_piece_promoted(unsigned encoded_piece) {
    return (encoded_piece & kPromotionBit) != 0;
}

constexpr unsigned side_to_move(const Position& position) {
    return (position.occupancy_and_turn & kTurnBit) != 0 ? 1U : 0U;
}

constexpr unsigned role_candidates_of(const Position& position, unsigned piece_slot) {
    const unsigned origin_group = piece_slot / kPiecesPerOrigin;
    const unsigned slot_in_group = piece_slot % kPiecesPerOrigin;
    return (position.candidates[origin_group] >> (slot_in_group * 4)) & kAllRolesMask;
}

constexpr unsigned mirror_square_horizontally(unsigned square) {
    return 3U * (square / 3U) + 2U - (square % 3U);
}

// Initializes lookup tables once before any worker threads run.
void initialize_tables();

Position initial_position();
std::size_t generate_successors(const Position& parent, Successor* output);
bool has_winning_capture(const Position& parent);

// Canonical key removing turn orientation, horizontal reflection, and slot labels
// within each original side.
PositionKey canonical_key(const Position& position);

// Bisimulation key for a fresh game from this position, additionally folding
// origin-independent animal blocks disconnected from the lion.
PositionKey strategy_key(const Position& position);

Position from_key(PositionKey key);

} // namespace quantum
