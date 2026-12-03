#include "quantum_dobutsu/capture_proof.hpp"
#include "quantum_dobutsu/opening_certificate.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    using namespace quantum;

    const bool compact = argc > 1 && std::string(argv[argc - 1]) == "--compact";
    if (compact) {
        --argc;
    }
    if (argc < 6 || (argc - 6) % 2 != 0) {
        std::cerr << "Usage: export_capture_proof PREFIX_POLICY INDEX TABLE OUTPUT BITS "
                     "[MASK VERIFIED_PAIR]... [--compact]\n";
        return 2;
    }

    initialize_tables();
    std::ifstream in(argv[1]);
    std::string magic;
    std::string side;
    std::string goal;
    std::size_t policy_size = 0;
    if (!(in >> magic >> side >> goal >> policy_size) || magic != "QDO_POLICY_1" || goal != "win" ||
        side != "first") {
        throw std::runtime_error("Expected a first-player winning policy");
    }

    CertificateMoves policy;
    PositionKey parent;
    PositionKey child;
    while (in >> parent.first >> parent.second >> child.first >> child.second) {
        policy.emplace(parent, child);
    }
    if (policy.size() != policy_size) {
        throw std::runtime_error("Policy entry count differs");
    }

    ResolvedTablebase table(argv[2], argv[3]);
    PairTables pairs;
    for (int i = 6; i < argc; i += 2) {
        pairs.add(static_cast<unsigned>(std::stoul(argv[i])), argv[i + 1], true);
    }

    const unsigned bits = static_cast<unsigned>(std::stoul(argv[5]));
    if (bits < 8 || bits > 28) {
        throw std::runtime_error("Unsupported cache size (expected 8..28)");
    }

    CaptureDepths cache(bits);
    const std::filesystem::path output(argv[4]);
    const std::filesystem::path temporary(output.string() + ".partial");
    std::ofstream out(temporary, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << (compact ? "QDO_CAPTURE_2 FIRST\n" : "QDO_CAPTURE_1 FIRST\n");

    std::uint64_t decisions = 0;
    std::uint64_t captures = 0;
    std::uint64_t edges = 0;

    auto distance = [&](const Position& position) {
        if (table.eligible(position)) {
            return table.distance(position);
        }
        const int ordinary = pairs.lookup(position);
        if (ordinary == PairOracle::kUnresolved || ordinary == 0) {
            return ordinary;
        }
        // Symmetry orbits can store mirror images with different valid upper bounds.
        // Pick the canonical orbit bound so ranks strictly decrease after reorientation.
        Position mirrored = position;
        mirrored.occupancy_and_turn &= kTurnBit;
        for (auto& piece : mirrored.pieces) {
            const unsigned sq = piece & 15U;
            if (sq == kHandSquare) {
                continue;
            }
            piece = static_cast<std::uint8_t>((piece & ~15U) | (3 * (sq / 3) + 2 - sq % 3));
            mirrored.occupancy_and_turn |= 1U << (piece & 31U);
        }
        const int reflected = pairs.lookup(mirrored);
        if ((reflected > 0) != (ordinary > 0) || (reflected < 0) != (ordinary < 0)) {
            throw std::runtime_error("One-pair WDL differs under reflection");
        }
        return ordinary > 0 ? std::min(ordinary, reflected) : std::max(ordinary, reflected);
    };

    auto choose = [&](const Position& position, const Successor* moves, std::size_t count) {
        std::size_t chosen = count;
        const int current = distance(position);
        if (current != PairOracle::kUnresolved) {
            if (current <= 0) {
                throw std::runtime_error("Endgame is not a claimant win");
            }
            int shortest = 32768;
            for (std::size_t i = 0; i < count; ++i) {
                const int d = distance(moves[i].position);
                if (d != PairOracle::kUnresolved && d < 0 && -d < shortest) {
                    shortest = -d;
                    chosen = i;
                }
            }
            if (shortest >= current) {
                throw std::runtime_error("Endgame proof rank did not decrease");
            }
        } else {
            const auto stored = policy.find(strategy_key(position));
            if (stored == policy.end()) {
                throw std::runtime_error("Missing quantum opening move");
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (strategy_key(moves[i].position) == stored->second) {
                    chosen = i;
                    break;
                }
            }
        }
        if (chosen == count) {
            throw std::runtime_error("Cannot select a winning move");
        }

        out.put(static_cast<char>(chosen));
        if (++decisions % 1000000 == 0) {
            std::cout << "decisions=" << decisions << " states=" << cache.count << std::endl;
        }
        return chosen;
    };

    const unsigned bound =
        check_capture_strategy(initial_position(), true, cache, choose, edges, captures, compact);
    out.close();
    std::filesystem::rename(temporary, output);
    std::cout << "exported decisions=" << decisions << " nonterminal_states=" << cache.count
              << " edges=" << edges << " capture_leaves=" << captures << " max_plies=" << bound
              << '\n';
    return 0;
}
