#include "quantum_dobutsu/lower_proof.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) try {
    using namespace quantum;

    if (argc != 2) {
        std::cerr << "Usage: verify_lower_proof REFUTATION\n";
        return 2;
    }

    std::ifstream input(argv[1], std::ios::binary);
    std::string header;
    std::getline(input, header);
    std::istringstream fields(header);
    std::string magic;
    TryRule rule = TryRule::CertainLion;
    unsigned plies = 0;
    if (!(fields >> magic)) {
        throw std::runtime_error("Invalid refutation header");
    }
    if (magic == kLowerHeader) {
        std::string rule_name;
        if (!(fields >> rule_name >> plies) || plies > 200) {
            throw std::runtime_error("Invalid refutation header");
        }
        rule = parse_try_rule(rule_name);
    } else if (magic == kTryLowerHeader) {
        if (!(fields >> plies) || plies > 200) {
            throw std::runtime_error("Invalid refutation header");
        }
        rule = TryRule::CertainLion;
    } else {
        throw std::runtime_error("Invalid refutation header");
    }

    initialize_tables();
    AssignmentVerifier rules;
    RefutedHorizons verified;
    std::uint64_t replies = 0;
    auto read_reply = [&](const Position&, std::span<const Successor>, unsigned) {
        const int choice = input.get();
        if (choice == EOF) {
            throw std::runtime_error("Missing defender reply");
        }
        return static_cast<std::size_t>(choice);
    };

    check_lower_strategy(initial_position(), plies, rule, rules, verified, replies, read_reply);
    if (input.peek() != EOF) {
        throw std::runtime_error("Unconsumed defender replies");
    }

    std::cout << "VERIFIED rule=" << try_rule_name(rule)
              << " first_win_blocked_through=" << plies << " lower_bound=" << (plies + 1)
              << " defender_replies=" << replies << " states=" << verified.size()
              << " rules=explicit_assignments\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
