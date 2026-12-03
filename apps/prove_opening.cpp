#include "quantum_dobutsu/opening_certificate.hpp"
#include "quantum_dobutsu/opening_search.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

class PolicyRecorder final : public quantum::WinningMoveRecorder {
public:
    quantum::CertificateMoves choices;

    void remember(const quantum::Position& parent, const quantum::Position& child) override {
        choices.try_emplace(quantum::strategy_key(parent), quantum::strategy_key(child));
    }
};

} // namespace

int main(int argc, char** argv) {
    using namespace quantum;

    if (argc < 8 || (argc - 8) % 2 != 0) {
        std::cerr << "Usage: prove_opening first|second win|safe INDEX TABLE OUTPUT BITS MAX_DEPTH "
                     "[MASK VERIFIED_PAIR]...\n";
        return 2;
    }

    const std::string side = argv[1];
    const std::string goal = argv[2];
    if ((side != "first" && side != "second") || (goal != "safe" && goal != "win")) {
        throw std::runtime_error("Unknown claimant or goal");
    }

    const unsigned bits = static_cast<unsigned>(std::stoul(argv[6]));
    const unsigned max_depth = static_cast<unsigned>(std::stoul(argv[7]));
    if (bits < 4 || bits > 27 || max_depth > 192) {
        throw std::runtime_error("Invalid proof limits");
    }

    initialize_tables();
    ResolvedTablebase table(argv[3], argv[4]);
    PairTables pairs;
    for (int i = 8; i < argc; i += 2) {
        pairs.add(static_cast<unsigned>(std::stoul(argv[i])), argv[i + 1], true);
    }

    PolicyRecorder recorder;
    OpeningSearch search(table, &pairs, bits, &recorder);
    for (unsigned depth = 1; depth <= max_depth; ++depth) {
        const bool success =
            search.can_force(initial_position(), depth, side == "first", goal == "safe");
        std::cout << "depth=" << depth << " proved=" << success << " calls=" << search.calls
                  << std::endl;
        if (!success) {
            continue;
        }

        CertificateVerifier checker(table, pairs, recorder.choices, goal == "safe");
        const unsigned bound = checker.verify(strategy_key(initial_position()), side == "first");

        std::ofstream out(argv[5]);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << "QDO_POLICY_1 " << side << ' ' << goal << ' ' << checker.required_moves.size()
            << '\n';
        for (const auto& [parent, child] : checker.required_moves) {
            out << parent.first << ' ' << parent.second << ' ' << child.first << ' ' << child.second
                << '\n';
        }
        out.close();

        std::cout << "certificate_states=" << checker.states()
                  << " strategy_moves=" << checker.required_moves.size()
                  << " terminals=" << checker.terminals << " cycles=" << checker.cycles
                  << " capture_upper_bound_plies=" << bound << std::endl;
        return 0;
    }

    std::cout << "UNRESOLVED\n";
    return 1;
}
