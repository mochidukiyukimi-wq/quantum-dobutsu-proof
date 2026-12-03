#include "quantum_dobutsu/assignment_verifier.hpp"
#include "quantum_dobutsu/board.hpp"
#include "quantum_dobutsu/move_ordering.hpp"
#include "quantum_dobutsu/one_pair_index.hpp"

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

} // namespace

int main() {
    quantum::initialize_tables();
    test_rules_and_bisimulation();
    test_one_pair_indices();
    test_move_ordering();
    return 0;
}
