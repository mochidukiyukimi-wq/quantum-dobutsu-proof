#include "quantum_dobutsu/board.hpp"
#include "quantum_dobutsu/move_ordering.hpp"
#include "quantum_dobutsu/pair_oracle.hpp"
#include "quantum_dobutsu/resolved_tablebase.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using namespace quantum;

enum class TryRule { CertainLion, CandidateLion };

struct KeyHash {
    std::size_t operator()(PositionKey key) const {
        const auto h = (key.first ^ (key.second * 0x9e3779b97f4a7c15ULL)) * 0xbf58476d1ce4e5b9ULL;
        return static_cast<std::size_t>(h ^ (h >> 31));
    }
};

bool side_on_try_rank(const Position& pos, unsigned side, TryRule rule) {
    const unsigned target_rank = (side == 0) ? 0U : 3U;
    for (unsigned slot = 0; slot < kTotalPieces; ++slot) {
        const unsigned piece = pos.pieces[slot];
        const unsigned sq = piece_square(piece);
        if (sq == kHandSquare || piece_owner(piece) != side || sq / 3U != target_rank) {
            continue;
        }
        const unsigned roles = role_candidates_of(pos, slot);
        if (rule == TryRule::CertainLion ? (roles == kLionBit) : ((roles & kLionBit) != 0)) {
            return true;
        }
    }
    return false;
}

bool safe_for_try_table(const Position& pos) {
    if (!ResolvedTablebase::eligible(pos)) {
        return false;
    }
    for (unsigned slot = 0; slot < kTotalPieces; ++slot) {
        if (role_candidates_of(pos, slot) != kLionBit) {
            continue;
        }
        const unsigned piece = pos.pieces[slot];
        const unsigned sq = piece_square(piece);
        if (sq == kHandSquare) {
            return false;
        }
        const unsigned enemy_rank = (piece_owner(piece) == 0) ? 0U : 3U;
        if (sq / 3U == enemy_rank) {
            return false;
        }
    }
    return true;
}

class TryOpeningProver {
public:
    std::uint64_t calls = 0;
    std::unordered_map<PositionKey, PositionKey, KeyHash> policy;

    TryOpeningProver(const ResolvedTablebase& resolved,
                     const PairTables& pairs,
                     TryRule rule,
                     unsigned bits)
        : buckets_(std::size_t{1} << (bits - 1)), resolved_(resolved), pairs_(pairs), rule_(rule) {}

    bool can_force(const Position& pos, unsigned remaining, bool claimant_turn, bool draw_counts) {
        ++calls;
        if (side_on_try_rank(pos, side_to_move(pos), rule_) || has_winning_capture(pos)) {
            return claimant_turn;
        }
        if (safe_for_try_table(pos)) {
            const int d = resolved_.signed_plies_to_capture(pos);
            return d == 0 ? draw_counts : ((d > 0) == claimant_turn);
        }
        if (const auto d = pairs_.lookup_signed_plies(pos)) {
            return *d == 0 ? draw_counts : ((*d > 0) == claimant_turn);
        }
        if (remaining == 0) {
            return false;
        }

        const unsigned goal =
            static_cast<unsigned>(claimant_turn) | (static_cast<unsigned>(draw_counts) << 1);
        Entry* slot = nullptr;
        PositionKey key{};
        if (remaining >= 2) {
            key = strategy_key(pos);
            const auto h =
                (key.first ^ (key.second * 0x9e3779b97f4a7c15ULL)) * 0xbf58476d1ce4e5b9ULL;
            auto& bucket = buckets_[(h ^ (h >> 31)) & (buckets_.size() - 1)];
            slot = select_slot(bucket, key);
            if (slot->key == key && !is_empty(*slot)) {
                if ((slot->proven & (1U << goal)) != 0) return true;
                if ((slot->proven & (1U << (goal ^ 3U))) != 0 ||
                    slot->failed[goal] >= remaining) {
                    return false;
                }
            }
        }

        auto store = [&](bool ok) {
            if (slot != nullptr) {
                if (!(slot->key == key) || is_empty(*slot)) {
                    *slot = {};
                    slot->key = key;
                }
                if (ok) {
                    slot->proven |= static_cast<std::uint8_t>((1U << goal) | (1U << (goal | 2U)));
                } else {
                    slot->failed[goal] =
                        static_cast<std::uint8_t>(std::max<unsigned>(slot->failed[goal], remaining));
                }
            }
            return ok;
        };

        Successor move_buf[kMaxSuccessors];
        const auto count = generate_successors(pos, move_buf);
        const std::span<Successor> moves{move_buf, count};
        if (moves.empty()) {
            return store(draw_counts);
        }
        for (const auto& m : moves) {
            if (m.wins) return store(claimant_turn);
        }

        ordering_.prefer(pos, moves, remaining);
        for (const auto& m : moves) {
            if (can_force(m.position, remaining - 1, !claimant_turn, draw_counts) ==
                claimant_turn) {
                if (claimant_turn) {
                    policy.try_emplace(strategy_key(pos), strategy_key(m.position));
                }
                return store(claimant_turn);
            }
        }
        return store(!claimant_turn);
    }

private:
    struct Entry {
        PositionKey key{};
        std::uint8_t proven = 0;
        std::array<std::uint8_t, 4> failed{};
    };
    struct Bucket {
        Entry slots[2];
    };

    static unsigned deepest(const Entry& e) {
        return std::max({e.failed[0], e.failed[1], e.failed[2], e.failed[3]});
    }
    static bool is_empty(const Entry& e) { return e.proven == 0 && deepest(e) == 0; }

    Entry* select_slot(Bucket& b, PositionKey key) {
        if (b.slots[0].key == key && !is_empty(b.slots[0])) return &b.slots[0];
        if (b.slots[1].key == key && !is_empty(b.slots[1])) return &b.slots[1];
        if (is_empty(b.slots[0])) return &b.slots[0];
        if (is_empty(b.slots[1])) return &b.slots[1];
        const bool p0 = b.slots[0].proven != 0;
        const bool p1 = b.slots[1].proven != 0;
        if (p0 != p1) return p0 ? &b.slots[1] : &b.slots[0];
        return deepest(b.slots[0]) <= deepest(b.slots[1]) ? &b.slots[0] : &b.slots[1];
    }

    std::vector<Bucket> buckets_;
    const ResolvedTablebase& resolved_;
    const PairTables& pairs_;
    TryRule rule_;
    MoveOrdering ordering_;
};

} // namespace

int main(int argc, char** argv) {
    using namespace quantum;

    if (argc < 8 || (argc - 8) % 2 != 0) {
        std::cerr << "Usage: prove_try_opening certain|candidate first|second INDEX TABLE OUTPUT "
                     "BITS MAX_DEPTH [MASK PAIR]...\n";
        return 2;
    }

    const std::string rule_str = argv[1];
    const std::string side_str = argv[2];
    const TryRule rule = (rule_str == "certain") ? TryRule::CertainLion : TryRule::CandidateLion;
    const bool first_claimant = (side_str == "first");
    const unsigned bits = static_cast<unsigned>(std::stoul(argv[6]));
    const unsigned max_depth = static_cast<unsigned>(std::stoul(argv[7]));

    initialize_tables();
    ResolvedTablebase resolved(argv[3], argv[4]);
    PairTables pairs;
    for (int i = 8; i < argc; i += 2) {
        pairs.add(static_cast<unsigned>(std::stoul(argv[i])), argv[i + 1], true);
    }

    TryOpeningProver prover(resolved, pairs, rule, bits);
    const auto t0 = std::chrono::steady_clock::now();
    for (unsigned d = 1; d <= max_depth; ++d) {
        const bool ok = prover.can_force(initial_position(), d, first_claimant, false);
        const double sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "rule=" << rule_str << " side=" << side_str << " depth=" << d
                  << " proved=" << ok << " calls=" << prover.calls << " elapsed=" << sec << "s"
                  << std::endl;
        if (!ok) continue;

        std::ofstream out(argv[5]);
        out << "QDO_TRY_POLICY_1 " << rule_str << ' ' << side_str << ' ' << prover.policy.size()
            << '\n';
        for (const auto& [parent, child] : prover.policy) {
            out << parent.first << ' ' << parent.second << ' ' << child.first << ' ' << child.second
                << '\n';
        }
        out.close();
        std::cout << "PROVED " << rule_str << " " << side_str
                  << "_WIN policy_entries=" << prover.policy.size() << std::endl;
        return 0;
    }
    std::cout << "UNRESOLVED\n";
    return 1;
}
