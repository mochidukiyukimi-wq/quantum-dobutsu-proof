#include "quantum_dobutsu/opening_certificate.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    using namespace quantum;

    if (argc < 4 || (argc - 4) % 2 != 0) {
        std::cerr << "Usage: verify_opening CERTIFICATE INDEX TABLE [MASK VERIFIED_PAIR]...\n";
        return 2;
    }

    initialize_tables();
    std::ifstream input(argv[1]);
    std::string magic;
    std::string side;
    std::string goal;
    std::size_t count = 0;
    if (!(input >> magic >> side >> goal >> count) || magic != "QDO_POLICY_1" ||
        (side != "first" && side != "second") || (goal != "win" && goal != "safe")) {
        throw std::runtime_error("Invalid opening certificate");
    }

    CertificateMoves moves;
    PositionKey parent;
    PositionKey child;
    for (std::size_t i = 0; i < count; ++i) {
        if (!(input >> parent.first >> parent.second >> child.first >> child.second) ||
            !moves.emplace(parent, child).second) {
            throw std::runtime_error("Invalid strategy entry");
        }
    }
    if (input >> magic) {
        throw std::runtime_error("Trailing certificate data");
    }

    ResolvedTablebase table(argv[2], argv[3]);
    PairTables pairs;
    for (int i = 4; i < argc; i += 2) {
        pairs.add(static_cast<unsigned>(std::stoul(argv[i])), argv[i + 1], true);
    }

    AssignmentVerifier rules;
    CertificateVerifier checker(table, pairs, moves, goal == "safe", &rules);
    const unsigned bound = checker.verify(strategy_key(initial_position()), side == "first");
    if (checker.required_moves.size() != count) {
        throw std::runtime_error("Unreachable strategy entries");
    }

    std::cout << "VERIFIED side=" << side << " goal=" << goal << " states=" << checker.states()
              << " strategy_moves=" << count << " checked_edges=" << checker.branches
              << " favorable_terminals=" << checker.terminals << " cycles=" << checker.cycles
              << " assignment_generator_checked=" << checker.states();
    if (goal == "win") {
        std::cout << " capture_upper_bound_plies=" << bound;
    }
    std::cout << '\n';
    return 0;
}
