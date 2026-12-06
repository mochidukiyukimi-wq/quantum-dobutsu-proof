#include "quantum_dobutsu/exact_dtm.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) try {
    using namespace quantum;

    if (argc < 8 || (argc - 8) % 2 != 0) {
        std::cerr << "Usage: prove_exact_bounds none|certain|candidate INDEX EXACT_RES BITS "
                     "START_H END_H BUDGET [MASK PAIR]...\n";
        return 2;
    }

    const TryRule rule = parse_try_rule(argv[1]);
    const unsigned bits = static_cast<unsigned>(std::stoul(argv[4]));
    const unsigned start_h = static_cast<unsigned>(std::stoul(argv[5]));
    const unsigned end_h = static_cast<unsigned>(std::stoul(argv[6]));
    const std::uint64_t budget = std::stoull(argv[7]);
    if (bits < 8 || bits > 28 || start_h > end_h) {
        throw std::runtime_error("Invalid arguments");
    }

    initialize_tables();
    ExactResolvedTable resolved(argv[2], argv[3]);
    ExactPairTables pairs;
    for (int i = 8; i < argc; i += 2) {
        pairs.add(static_cast<unsigned>(std::stoul(argv[i])), argv[i + 1]);
    }

    ExactDtmSearch solver(resolved, pairs, rule, bits);
    for (unsigned h = start_h; h <= end_h; ++h) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto out = solver.test_horizon(h, budget);
        const double sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const char* label = out == ExactDtmSearch::Outcome::Won     ? "FIRST_WIN"
                          : out == ExactDtmSearch::Outcome::Blocked ? "BLOCKED"
                                                                    : "BUDGET";
        std::cout << "rule=" << try_rule_name(rule) << " plies=" << h << " result=" << label
                  << " calls=" << solver.calls << " tt_hits=" << solver.tt_hits
                  << " tb_hits=" << solver.tb_hits << " bm_cutoffs=" << solver.best_move_cutoffs
                  << " elapsed=" << sec << "s" << std::endl;
        if (out != ExactDtmSearch::Outcome::Blocked) {
            break;
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "ERROR: " << e.what() << '\n';
    return 1;
}
