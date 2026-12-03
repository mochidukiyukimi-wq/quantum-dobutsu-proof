#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace quantum {

constexpr unsigned kHandSquare = 12;
constexpr unsigned kOwnerBit = 16;
constexpr unsigned kPromotionBit = 32;
constexpr unsigned kTurnBit = 1U << 12;
constexpr unsigned kBoardMask = 0x0fffU;

// At most 8 pieces, 12 destinations, and 2 promotion choices.
constexpr std::size_t kMaxSuccessors = 8 * 12 * 2;

// Compact 16-byte representation of a quantum Dobutsu Shogi position.
//
// Slots 0..3 and 4..7 retain their original side even after capture.
// Each 4-bit role nibble encodes: lion=1, giraffe=2, elephant=4, chick=8.
// Occupancy stores side 0 in bits 0..11, turn in bit 12, and side 1 in bits 16..27.
struct Position {
    std::array<std::uint8_t, 8> pieces;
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
