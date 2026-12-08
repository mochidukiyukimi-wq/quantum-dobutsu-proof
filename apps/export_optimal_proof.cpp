#include "quantum_dobutsu/exact_dtm.hpp"
#include "quantum_dobutsu/lower_proof.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

int main(int argc, char** argv) try {
    using namespace quantum;

    if (argc < 8 || (argc - 8) % 2 != 0) {
        std::cerr << "Usage: export_optimal_proof win|block none|certain|candidate PLIES INDEX "
                     "EXACT_RES BITS OUT [MASK PAIR]...\n";
        return 2;
    }

    const std::string_view mode = argv[1];
    const TryRule rule = parse_try_rule(argv[2]);
    const unsigned plies = static_cast<unsigned>(std::stoul(argv[3]));
    const unsigned bits = static_cast<unsigned>(std::stoul(argv[6]));
    const std::filesystem::path output_path(argv[7]);

    initialize_tables();
    ExactResolvedTable resolved(argv[4], argv[5]);
    ExactPairTables pairs;
    for (int i = 8; i < argc; i += 2) {
        pairs.add(static_cast<unsigned>(std::stoul(argv[i])), argv[i + 1]);
    }
    ExactDtmSearch oracle(resolved, pairs, rule, bits);
    const auto t0 = std::chrono::steady_clock::now();

    if (mode == "win") {
        const unsigned warm_start = (rule == TryRule::None && plies > 28) ? 28U : 24U;
        for (unsigned h = warm_start; h <= plies; ++h) {
            const bool ok = oracle.can_win_within(initial_position(), h, true);
            if (ok && h == plies) break;
        }
        if (!oracle.can_win_within(initial_position(), plies, true)) {
            throw std::runtime_error("Cannot prove win within requested plies");
        }

        CaptureDepths verified_depths(24);
        auto partial = output_path;
        partial += ".partial";
        std::ofstream proof(partial, std::ios::binary);
        proof.exceptions(std::ios::badbit | std::ios::failbit);
        if (rule == TryRule::None) {
            proof << "QDO_CAPTURE_2 FIRST\n";
        } else {
            proof << "QDO_TRY_2 " << try_rule_name(rule) << " FIRST\n";
        }

        std::uint64_t written = 0, edges = 0, captures = 0, tries = 0;
        auto choose_move = [&](const Position& normalized, std::span<const Successor> moves) {
            const unsigned parent_d = oracle.exact_win_plies(normalized, plies, true);
            if (parent_d == kUnboundedPlies || parent_d == 0) {
                throw std::runtime_error("Claimant state is not a forced win within bound");
            }
            std::size_t best_idx = moves.size();
            unsigned best_child_d = parent_d;
            for (std::size_t i = 0; i < moves.size(); ++i) {
                const unsigned cd = oracle.exact_win_plies(moves[i].position, best_child_d - 1, false);
                if (cd < best_child_d) {
                    best_child_d = cd;
                    best_idx = i;
                    if (best_child_d == 0) break;
                }
            }
            if (best_idx == moves.size()) {
                throw std::runtime_error("No strictly decreasing winning move found");
            }
            proof.put(static_cast<char>(best_idx));
            ++written;
            return best_idx;
        };

        const unsigned max_plies = check_try_strategy(initial_position(),
                                                      true,
                                                      rule,
                                                      verified_depths,
                                                      choose_move,
                                                      edges,
                                                      captures,
                                                      tries,
                                                      true);
        proof.close();
        std::filesystem::rename(partial, output_path);
        const double sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "EXPORTED_WIN rule=" << try_rule_name(rule) << " max_plies=" << max_plies
                  << " decisions=" << written << " nonterminal_states=" << verified_depths.count
                  << " edges=" << edges << " capture_leaves=" << captures
                  << " try_leaves=" << tries << " elapsed=" << sec << "s" << std::endl;
        return 0;
    }

    if (mode == "block") {
        for (unsigned h = 24; h <= plies; ++h) {
            if (oracle.can_win_within(initial_position(), h, true)) {
                throw std::runtime_error("First wins within requested block horizon");
            }
        }
        AssignmentVerifier rules;
        RefutedHorizons verified;
        auto partial = output_path;
        partial += ".partial";
        std::ofstream proof(partial, std::ios::binary);
        proof.exceptions(std::ios::badbit | std::ios::failbit);
        proof << kLowerHeader << ' ' << try_rule_name(rule) << ' ' << plies << '\n';

        std::uint64_t replies = 0;
        auto choose_reply = [&](const Position& position,
                                std::span<const Successor> legal,
                                unsigned remaining) {
            const unsigned mover = side_to_move(position);
            const unsigned enemy_occ =
                (position.occupancy_and_turn >> (16 * (mover ^ 1U))) & kBoardOccupancyMask;
            std::vector<std::size_t> order(legal.size());
            for (std::size_t i = 0; i < legal.size(); ++i) order[i] = i;
            std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
                return try_tactical_score(legal[a], mover, enemy_occ, rule) >
                       try_tactical_score(legal[b], mover, enemy_occ, rule);
            });
            for (std::size_t idx : order) {
                if (!oracle.can_win_within(legal[idx].position, remaining, true)) {
                    proof.put(static_cast<char>(idx));
                    return idx;
                }
            }
            throw std::runtime_error("No blocking defender reply found");
        };

        check_lower_strategy(initial_position(), plies, rule, rules, verified, replies, choose_reply);
        proof.close();
        std::filesystem::rename(partial, output_path);
        const double sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "EXPORTED_BLOCK rule=" << try_rule_name(rule) << " blocked_through=" << plies
                  << " replies=" << replies << " states=" << verified.size()
                  << " elapsed=" << sec << "s" << std::endl;
        return 0;
    }

    throw std::runtime_error("Expected mode win|block");
} catch (const std::exception& e) {
    std::cerr << "ERROR: " << e.what() << '\n';
    return 1;
}
