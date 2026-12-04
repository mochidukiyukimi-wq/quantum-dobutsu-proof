#include "quantum_dobutsu/opening_certificate.hpp"
#include "quantum_dobutsu/pair_oracle.hpp"
#include "quantum_dobutsu/resolved_tablebase.hpp"
#include "quantum_dobutsu/try_proof.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) try {
    using namespace quantum;

    if (argc < 6 || (argc - 6) % 2 != 0) {
        std::cerr << "Usage: export_try_proof PREFIX_POLICY INDEX TABLE OUTPUT BITS "
                     "[MASK VERIFIED_PAIR]...\n";
        return 2;
    }

    initialize_tables();
    std::ifstream policy_file(argv[1]);
    std::string magic;
    std::string rule_str;
    std::string side;
    std::size_t expected_policy_entries = 0;
    if (!(policy_file >> magic >> rule_str >> side >> expected_policy_entries) ||
        magic != "QDO_TRY_POLICY_1" || side != "first") {
        throw std::runtime_error("Expected a QDO_TRY_POLICY_1 first-player winning policy");
    }
    const TryRule rule = parse_try_rule(rule_str);

    CertificateMoves opening_policy;
    opening_policy.reserve(expected_policy_entries);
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
    proof_stream << "QDO_TRY_2 " << try_rule_name(rule) << " FIRST\n";

    std::uint64_t written_decisions = 0;
    std::uint64_t capture_leaves = 0;
    std::uint64_t try_leaves = 0;
    std::uint64_t checked_edges = 0;

    auto orbit_signed_plies = [&](const Position& position) -> std::optional<int> {
        if (safe_for_try_table(position)) {
            return resolved_table.signed_plies_to_capture(position);
        }
        const auto ordinary_plies = pair_tables.lookup_signed_plies(position);
        if (!ordinary_plies || *ordinary_plies == 0) {
            return ordinary_plies;
        }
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
        const auto mirrored_plies = pair_tables.lookup_signed_plies(mirrored);
        if (!mirrored_plies || (*mirrored_plies > 0) != (*ordinary_plies > 0) ||
            (*mirrored_plies < 0) != (*ordinary_plies < 0)) {
            throw std::runtime_error("One-pair WDL differs under reflection");
        }
        return *ordinary_plies > 0 ? std::min(*ordinary_plies, *mirrored_plies)
                                   : std::max(*ordinary_plies, *mirrored_plies);
    };

    // Returns positive plies for opponent loss (claimant win) from an opponent-to-move position,
    // including positions where claimant's lion/candidate just stepped onto the try rank.
    auto opponent_loss_plies = [&](const Position& child) -> std::optional<int> {
        if (side_on_try_rank(child, side_to_move(child), rule) || has_winning_capture(child)) {
            return std::nullopt;
        }
        if (const auto d = orbit_signed_plies(child)) {
            return (*d < 0) ? std::optional<int>(-*d) : std::nullopt;
        }
        Successor replies[kMaxSuccessors];
        const auto reply_count = generate_successors(child, replies);
        if (reply_count == 0) {
            return std::nullopt;
        }
        int worst_reply_plies = 0;
        for (std::size_t r = 0; r < reply_count; ++r) {
            const Position& grand = replies[r].position;
            int g_plies = 0;
            if (side_on_try_rank(grand, side_to_move(grand), rule)) {
                g_plies = 0;
            } else if (has_winning_capture(grand)) {
                g_plies = 1;
            } else if (const auto gd = orbit_signed_plies(grand); gd && *gd > 0) {
                g_plies = *gd;
            } else {
                return std::nullopt;
            }
            worst_reply_plies = std::max(worst_reply_plies, g_plies);
        }
        return 1 + worst_reply_plies;
    };

    auto choose_winning_move = [&](const Position& position, std::span<const Successor> moves) {
        std::size_t chosen_index = moves.size();
        const auto parent_signed_plies = orbit_signed_plies(position);
        if (parent_signed_plies.has_value()) {
            if (*parent_signed_plies <= 0) {
                throw std::runtime_error("Endgame is not a claimant win");
            }
            int shortest_opponent_loss_plies = 32768;
            for (std::size_t i = 0; i < moves.size(); ++i) {
                const auto loss_plies = opponent_loss_plies(moves[i].position);
                if (loss_plies && *loss_plies < shortest_opponent_loss_plies) {
                    shortest_opponent_loss_plies = *loss_plies;
                    chosen_index = i;
                }
            }
            if (shortest_opponent_loss_plies >= *parent_signed_plies) {
                throw std::runtime_error("Endgame proof rank did not decrease");
            }
        } else {
            const auto stored = opening_policy.find(strategy_key(position));
            if (stored != opening_policy.end()) {
                for (std::size_t i = 0; i < moves.size(); ++i) {
                    if (strategy_key(moves[i].position) == stored->second) {
                        chosen_index = i;
                        break;
                    }
                }
            } else {
                // Fallback if a resolved position had opponent lion on try rank or similar
                int shortest_opponent_loss_plies = 32768;
                for (std::size_t i = 0; i < moves.size(); ++i) {
                    const auto loss_plies = opponent_loss_plies(moves[i].position);
                    if (loss_plies && *loss_plies < shortest_opponent_loss_plies) {
                        shortest_opponent_loss_plies = *loss_plies;
                        chosen_index = i;
                    }
                }
            }
        }
        if (chosen_index == moves.size()) {
            throw std::runtime_error("Cannot select a winning move");
        }

        proof_stream.put(static_cast<char>(chosen_index));
        if (++written_decisions % 1000000 == 0) {
            std::cout << "decisions=" << written_decisions
                      << " states=" << verified_depths.count << std::endl;
        }
        return chosen_index;
    };

    const unsigned max_plies = check_try_strategy(initial_position(),
                                                  true,
                                                  rule,
                                                  verified_depths,
                                                  choose_winning_move,
                                                  checked_edges,
                                                  capture_leaves,
                                                  try_leaves,
                                                  true);
    proof_stream.close();
    std::filesystem::rename(partial_path, output_path);
    std::cout << "exported rule=" << try_rule_name(rule)
              << " decisions=" << written_decisions
              << " nonterminal_states=" << verified_depths.count
              << " edges=" << checked_edges
              << " capture_leaves=" << capture_leaves
              << " try_leaves=" << try_leaves
              << " max_plies=" << max_plies << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << "ERROR: " << e.what() << '\n';
    return 1;
}
