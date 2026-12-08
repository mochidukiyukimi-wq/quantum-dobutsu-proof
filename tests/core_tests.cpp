#include "quantum_dobutsu/assignment_verifier.hpp"
#include "quantum_dobutsu/board.hpp"
#include "quantum_dobutsu/lower_proof.hpp"
#include "quantum_dobutsu/move_ordering.hpp"
#include "quantum_dobutsu/one_pair_index.hpp"
#include "quantum_dobutsu/try_proof.hpp"

#include <iostream>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using namespace quantum;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(std::string("Test failed: ") + message);
    }
}

std::pair<bool, std::set<PositionKey>> transitions(const Position& position) {
    Successor moves[kMaxSuccessors];
    const auto count = generate_successors(position, moves);
    std::pair<bool, std::set<PositionKey>> result{false, {}};
    for (std::size_t i = 0; i < count; ++i) {
        if (moves[i].wins) {
            result.first = true;
        } else {
            result.second.insert(strategy_key(moves[i].position));
        }
    }
    return result;
}

void test_rules_and_bisimulation() {
    AssignmentVerifier verifier;
    std::mt19937 rng(20261203);

    unsigned checked = 0;
    for (unsigned game = 0; game < 60; ++game) {
        Position pos = initial_position();
        for (unsigned ply = 0; ply < 24; ++ply) {
            verifier.compare(pos);

            const auto canonical = canonical_key(pos);
            require(canonical_key(from_key(canonical)) == canonical, "canonical_key round-trip");

            const auto representative = strategy_key(pos);
            const auto normalized = from_key(representative);
            require(strategy_key(normalized) == representative, "strategy_key idempotence");
            require(transitions(pos) == transitions(normalized), "strategy_key bisimulation");
            ++checked;

            Successor moves[kMaxSuccessors];
            const auto count = generate_successors(pos, moves);
            if (count == 0) {
                break;
            }
            const auto& chosen = moves[rng() % count];
            if (chosen.wins) {
                break;
            }
            pos = chosen.position;
        }
    }
    std::cout << "[PASS] rules_and_bisimulation checked=" << checked << '\n';
}

void test_one_pair_indices() {
    constexpr std::pair<unsigned, std::uint64_t> kExpected[] = {
        {3, 685751616ULL},
        {5, 685751616ULL},
        {10, 512348640ULL},
    };
    std::mt19937 rng(42);
    for (const auto& [mask, expected_size] : kExpected) {
        OnePairIndex index(mask);
        require(index.size() == expected_size, "one-pair table size");
        for (unsigned sample = 0; sample < 2000; ++sample) {
            const unsigned id = static_cast<unsigned>(rng() % index.size());
            const auto pos = index.decode(id);
            require(index.eligible(pos), "one-pair decode eligible");
            require(index.rank(pos) == static_cast<int>(id), "one-pair rank/decode round-trip");
        }
    }
    std::cout << "[PASS] one_pair_indices masks={3,5,10}\n";
}

void test_move_ordering() {
    const Position pos = initial_position();
    Successor moves[kMaxSuccessors];
    const auto count = generate_successors(pos, moves);
    require(count > 1, "initial position has multiple moves");

    MoveOrdering ordering;
    ordering.prefer(pos, std::span<Successor>{moves, count}, 10);
    const unsigned enemy_squares = (pos.occupancy_and_turn >> 16) & kBoardOccupancyMask;
    const int top_score = tactical_score(moves[0], 0, enemy_squares);
    for (std::size_t i = 1; i < count; ++i) {
        require(top_score >= tactical_score(moves[i], 0, enemy_squares),
                "top move has maximum tactical score");
    }
    std::cout << "[PASS] move_ordering top_score=" << top_score << '\n';
}

void test_resolved_child_dtm_and_lower_rules() {
    // Regression: First certain lion on A1 (sq=0, First's try rank), Second certain lion on C1
    // (sq=2, Second's home rank), remaining 6 pieces in Second's hand, Second to move.
    // Under TryRule::None this is NOT a 1-ply loss (must query the Q=0 table);
    // under TryRule::CertainLion it IS a 1-ply loss (-1).
    Position pos{};
    // Origin 0: slot 0 = Lion at A1 (owner 0); slots 1,2,3 = G,E,C in Second's hand (owner 1)
    pos.pieces[0] = 0U;
    pos.pieces[1] = kOwnerBit | kHandSquare;
    pos.pieces[2] = kOwnerBit | kHandSquare;
    pos.pieces[3] = kOwnerBit | kHandSquare;
    pos.candidates[0] = static_cast<std::uint16_t>(
        kLionBit | (kGiraffeBit << 4) | (kElephantBit << 8) | (kChickBit << 12));
    // Origin 1: slot 4 = Lion at C1 (owner 1); slots 5,6,7 = G,E,C in Second's hand (owner 1)
    pos.pieces[4] = kOwnerBit | 2U;
    pos.pieces[5] = kOwnerBit | kHandSquare;
    pos.pieces[6] = kOwnerBit | kHandSquare;
    pos.pieces[7] = kOwnerBit | kHandSquare;
    pos.candidates[1] = pos.candidates[0];
    pos.occupancy_and_turn = kTurnBit | (1U << 0) | (1U << (16 + 2));

    Successor moves[kMaxSuccessors];
    const auto legal_count = generate_successors(pos, moves);
    require(legal_count >= 30, "A1/C4 regression position has >= 30 legal moves");
    require(!has_winning_capture(pos), "A1/C4 regression position has no immediate capture");

    bool table_queried = false;
    auto stub_lookup = [&](const Position&) {
        table_queried = true;
        return 7;
    };
    const int none_dtm = resolved_child_exact_dtm(pos, TryRule::None, stub_lookup, true);
    require(table_queried && none_dtm == 7,
            "TryRule::None must query resolved table instead of returning try loss -1");

    table_queried = false;
    const int try_dtm = resolved_child_exact_dtm(pos, TryRule::CertainLion, stub_lookup, true);
    require(!table_queried && try_dtm == -1,
            "TryRule::CertainLion must return -1 when opponent lion survives on try rank");

    // Verify check_lower_strategy respects the rule parameter (First lion on A1, First to move).
    Position first_on_a1 = pos;
    first_on_a1.occupancy_and_turn &= ~kTurnBit;
    AssignmentVerifier verifier;
    RefutedHorizons verified;
    std::uint64_t replies = 0;
    auto dummy_reply = [](const Position&, std::span<const Successor>, unsigned) -> std::size_t {
        return 0;
    };
    check_lower_strategy(first_on_a1, 0, TryRule::None, verifier, verified, replies, dummy_reply);
    bool threw = false;
    try {
        RefutedHorizons verified_try;
        check_lower_strategy(
            first_on_a1, 0, TryRule::CertainLion, verifier, verified_try, replies, dummy_reply);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    require(threw, "check_lower_strategy must reject First lion on A1 under CertainLion");
    std::cout << "[PASS] resolved_child_dtm_and_lower_rules\n";
}

} // namespace

int main() {
    quantum::initialize_tables();
    test_rules_and_bisimulation();
    test_one_pair_indices();
    test_move_ordering();
    test_resolved_child_dtm_and_lower_rules();
    return 0;
}
