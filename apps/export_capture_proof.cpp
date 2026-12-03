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

    const bool use_compact_symmetry = argc > 1 && std::string(argv[argc - 1]) == "--compact";
    if (use_compact_symmetry) {
        --argc;
    }
    if (argc < 6 || (argc - 6) % 2 != 0) {
        std::cerr << "Usage: export_capture_proof PREFIX_POLICY INDEX TABLE OUTPUT BITS "
                     "[MASK VERIFIED_PAIR]... [--compact]\n";
        return 2;
    }

    initialize_tables();
    std::ifstream policy_file(argv[1]);
    std::string magic;
    std::string side;
    std::string goal;
    std::size_t expected_policy_entries = 0;
    if (!(policy_file >> magic >> side >> goal >> expected_policy_entries) ||
        magic != "QDO_POLICY_1" || goal != "win" || side != "first") {
        throw std::runtime_error("Expected a first-player winning policy");
    }

    CertificateMoves opening_policy;
    PositionKey parent_key;
    PositionKey child_key;
    while (policy_file >> parent_key.first >> parent_key.second >> child_key.first >>
           child_key.second) {
        opening_policy.emplace(parent_key, child_key);
    }
    if (opening_policy.size() != expected_policy_entries) {
        throw std::runtime_error("Policy entry count differs");
    }

    ResolvedTablebase resolved_table(argv[2], argv[3]);
    PairTables pair_tables;
    for (int i = 6; i < argc; i += 2) {
        pair_tables.add(static_cast<unsigned>(std::stoul(argv[i])), argv[i + 1], true);
    }

    const unsigned cache_index_bits = static_cast<unsigned>(std::stoul(argv[5]));
    if (cache_index_bits < 8 || cache_index_bits > 28) {
        throw std::runtime_error("Unsupported cache size (expected 8..28)");
    }

    CaptureDepths verified_depths(cache_index_bits);
    const std::filesystem::path output_path(argv[4]);
    const std::filesystem::path partial_path(output_path.string() + ".partial");
    std::ofstream proof_stream(partial_path, std::ios::binary);
    proof_stream.exceptions(std::ios::badbit | std::ios::failbit);
    proof_stream << (use_compact_symmetry ? "QDO_CAPTURE_2 FIRST\n" : "QDO_CAPTURE_1 FIRST\n");

    std::uint64_t written_decisions = 0;
    std::uint64_t capture_leaves = 0;
    std::uint64_t checked_edges = 0;

    auto orbit_signed_plies = [&](const Position& position) {
        if (resolved_table.eligible(position)) {
            return resolved_table.signed_plies_to_capture(position);
        }
        const int ordinary_plies = pair_tables.lookup_signed_plies(position);
        if (ordinary_plies == PairOracle::kUnresolved || ordinary_plies == 0) {
            return ordinary_plies;
        }
        // Symmetry orbits can store mirror images with different valid upper bounds.
        // Pick the canonical orbit bound so ranks strictly decrease after reorientation.
        Position mirrored = position;
        mirrored.occupancy_and_turn &= kTurnBit;
        for (auto& encoded_piece : mirrored.pieces) {
            const unsigned square = piece_square(encoded_piece);
            if (square == kHandSquare) {
                continue;
            }
            encoded_piece = static_cast<std::uint8_t>(
                (encoded_piece & ~kSquareMask) | mirror_square_horizontally(square));
            mirrored.occupancy_and_turn |= 1U << (encoded_piece & 31U);
        }
        const int mirrored_plies = pair_tables.lookup_signed_plies(mirrored);
        if ((mirrored_plies > 0) != (ordinary_plies > 0) ||
            (mirrored_plies < 0) != (ordinary_plies < 0)) {
            throw std::runtime_error("One-pair WDL differs under reflection");
        }
        return ordinary_plies > 0 ? std::min(ordinary_plies, mirrored_plies)
                                  : std::max(ordinary_plies, mirrored_plies);
    };

    auto choose_winning_move = [&](const Position& position,
                                   const Successor* moves,
                                   std::size_t move_count) {
        std::size_t chosen_index = move_count;
        const int parent_signed_plies = orbit_signed_plies(position);
        if (parent_signed_plies != PairOracle::kUnresolved) {
            if (parent_signed_plies <= 0) {
                throw std::runtime_error("Endgame is not a claimant win");
            }
            int shortest_opponent_loss_plies = 32768;
            for (std::size_t i = 0; i < move_count; ++i) {
                const int child_signed_plies = orbit_signed_plies(moves[i].position);
                if (child_signed_plies != PairOracle::kUnresolved && child_signed_plies < 0 &&
                    -child_signed_plies < shortest_opponent_loss_plies) {
                    shortest_opponent_loss_plies = -child_signed_plies;
                    chosen_index = i;
                }
            }
            if (shortest_opponent_loss_plies >= parent_signed_plies) {
                throw std::runtime_error("Endgame proof rank did not decrease");
            }
        } else {
            const auto stored = opening_policy.find(strategy_key(position));
            if (stored == opening_policy.end()) {
                throw std::runtime_error("Missing quantum opening move");
            }
            for (std::size_t i = 0; i < move_count; ++i) {
                if (strategy_key(moves[i].position) == stored->second) {
                    chosen_index = i;
                    break;
                }
            }
        }
        if (chosen_index == move_count) {
            throw std::runtime_error("Cannot select a winning move");
        }

        proof_stream.put(static_cast<char>(chosen_index));
        if (++written_decisions % 1000000 == 0) {
            std::cout << "decisions=" << written_decisions
                      << " states=" << verified_depths.count << std::endl;
        }
        return chosen_index;
    };

    const unsigned max_plies = check_capture_strategy(initial_position(),
                                                      true,
                                                      verified_depths,
                                                      choose_winning_move,
                                                      checked_edges,
                                                      capture_leaves,
                                                      use_compact_symmetry);
    proof_stream.close();
    std::filesystem::rename(partial_path, output_path);
    std::cout << "exported decisions=" << written_decisions
              << " nonterminal_states=" << verified_depths.count << " edges=" << checked_edges
              << " capture_leaves=" << capture_leaves << " max_plies=" << max_plies << '\n';
    return 0;
}
