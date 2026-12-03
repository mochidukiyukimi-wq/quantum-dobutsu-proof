#include "quantum_dobutsu/capture_proof.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    using namespace quantum;

    std::unique_ptr<AssignmentVerifier> reference;
    if (argc > 2 && std::string(argv[argc - 1]) == "--explicit-assignments") {
        reference = std::make_unique<AssignmentVerifier>();
        --argc;
    }
    if (argc < 2 || argc > 3) {
        std::cerr << "Usage: verify_capture_proof PROOF [CACHE_BITS] [--explicit-assignments]\n";
        return 2;
    }

    const unsigned bits = argc == 3 ? static_cast<unsigned>(std::stoul(argv[2])) : 24U;
    if (bits < 8 || bits > 28) {
        throw std::runtime_error("Unsupported cache size (expected 8..28)");
    }

    initialize_tables();
    std::ifstream input(argv[1], std::ios::binary);
    std::string header;
    if (!std::getline(input, header) ||
        (header != "QDO_CAPTURE_1 FIRST" && header != "QDO_CAPTURE_2 FIRST")) {
        throw std::runtime_error("Invalid capture proof header");
    }

    CaptureDepths cache(bits);
    std::uint64_t moves = 0;
    std::uint64_t captures = 0;
    std::uint64_t edges = 0;
    auto read_move = [&](const Position&, const Successor*, std::size_t) {
        const int move = input.get();
        if (move == EOF) {
            throw std::runtime_error("Missing strategy byte");
        }
        ++moves;
        return static_cast<std::size_t>(move);
    };

    const unsigned bound = check_capture_strategy(initial_position(),
                                                  true,
                                                  cache,
                                                  read_move,
                                                  edges,
                                                  captures,
                                                  header == "QDO_CAPTURE_2 FIRST",
                                                  reference.get());
    if (input.peek() != EOF) {
        throw std::runtime_error("Unconsumed strategy bytes");
    }

    std::cout << "VERIFIED FIRST_WIN strategy_moves=" << moves
              << " nonterminal_states=" << cache.count << " checked_edges=" << edges
              << " capture_leaves=" << captures << " max_plies=" << bound
              << " rules=" << (reference ? "explicit_assignments" : "native") << '\n';
    return 0;
}
