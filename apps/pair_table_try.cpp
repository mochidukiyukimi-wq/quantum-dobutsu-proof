#include "quantum_dobutsu/board.hpp"
#include "quantum_dobutsu/one_pair_index.hpp"
#include "quantum_dobutsu/resolved_tablebase.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace quantum;

enum class TryRule { CertainLion, CandidateLion };

constexpr std::int16_t kUnknownEntry = -32768;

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

// Resolve a fully observed position even if one lion is currently on its try rank.
int resolved_try_plies(const Position& pos, const ResolvedTablebase& resolved, TryRule rule) {
    const unsigned mover = side_to_move(pos);
    if (side_on_try_rank(pos, mover, rule) || has_winning_capture(pos)) {
        return 1;
    }
    if (safe_for_try_table(pos)) {
        return resolved.signed_plies_to_capture(pos);
    }
    // Opponent lion is on its try rank: mover must capture it or win immediately.
    Successor moves[kMaxSuccessors];
    const auto count = generate_successors(pos, moves);
    unsigned shortest_win = 0;
    unsigned longest_loss = 0;
    bool has_draw = (count == 0);
    for (std::size_t i = 0; i < count; ++i) {
        if (moves[i].wins) {
            return 1;
        }
        const auto& child = moves[i].position;
        int d = 0;
        if (side_on_try_rank(child, side_to_move(child), rule) || has_winning_capture(child)) {
            d = 1;
        } else if (safe_for_try_table(child)) {
            d = resolved.signed_plies_to_capture(child);
        } else {
            // Both lions on try ranks -> opponent's turn next means opponent wins by try.
            d = 1;
        }
        if (d < 0) {
            const unsigned w = static_cast<unsigned>(1 - d);
            if (shortest_win == 0 || w < shortest_win) shortest_win = w;
        } else if (d == 0) {
            has_draw = true;
        } else {
            longest_loss = std::max(longest_loss, static_cast<unsigned>(d));
        }
    }
    if (shortest_win != 0) return static_cast<int>(shortest_win);
    return has_draw ? 0 : -static_cast<int>(1 + longest_loss);
}

int read_signed_plies(const std::int16_t* data, unsigned id) {
    const int raw = __atomic_load_n(data + id, __ATOMIC_RELAXED);
    return raw == 0 ? kUnknownEntry : (raw == kUnknownEntry ? 0 : raw);
}

int evaluate_state(const Position& pos,
                   const OnePairIndex& index,
                   const ResolvedTablebase& resolved,
                   const std::int16_t* data,
                   TryRule rule,
                   bool verify,
                   int claimed) {
    if (side_on_try_rank(pos, side_to_move(pos), rule) || has_winning_capture(pos)) {
        return 1;
    }
    Successor moves[kMaxSuccessors];
    const auto count = generate_successors(pos, moves);
    bool has_unknown = false;
    bool has_draw = (count == 0);
    unsigned longest_loss = 0;
    unsigned shortest_win = 0;

    for (std::size_t i = 0; i < count; ++i) {
        if (moves[i].wins) {
            return 1;
        }
        const auto& child = moves[i].position;
        int d = kUnknownEntry;
        if (side_on_try_rank(child, side_to_move(child), rule)) {
            d = 1;
        } else if (resolved.eligible(child)) {
            d = resolved_try_plies(child, resolved, rule);
        } else {
            const int id = index.rank(child);
            d = id < 0 ? 1 : read_signed_plies(data, static_cast<unsigned>(id));
            if (verify && d == kUnknownEntry) {
                d = 0;
            }
        }

        if (d == kUnknownEntry) {
            has_unknown = true;
        } else if (d < 0) {
            const unsigned w = static_cast<unsigned>(1 - d);
            if (shortest_win == 0 || w < shortest_win) shortest_win = w;
            if (!verify || (claimed > 0 && static_cast<int>(w) <= claimed)) {
                return static_cast<int>(w);
            }
        } else if (d == 0) {
            has_draw = true;
        } else {
            longest_loss = std::max(longest_loss, static_cast<unsigned>(d));
        }
    }

    if (shortest_win != 0) return static_cast<int>(shortest_win);
    if (has_unknown) return kUnknownEntry;
    return has_draw ? 0 : -static_cast<int>(1 + longest_loss);
}

} // namespace

int main(int argc, char** argv) {
    using namespace quantum;

    if (argc != 8) {
        std::cerr << "Usage: pair_table_try certain|candidate MASK INDEX FULL_TABLE PAIR_FILE "
                     "THREADS solve|verify\n";
        return 2;
    }

    const std::string rule_str = argv[1];
    if (rule_str != "certain" && rule_str != "candidate") {
        throw std::runtime_error("Expected rule certain|candidate");
    }
    const TryRule rule = (rule_str == "certain") ? TryRule::CertainLion : TryRule::CandidateLion;

    initialize_tables();
    OnePairIndex index(static_cast<unsigned>(std::stoul(argv[2])));
    ResolvedTablebase resolved(argv[3], argv[4]);
    const unsigned threads = static_cast<unsigned>(std::stoul(argv[6]));
    const std::string action = argv[7];
    if (threads == 0 || (action != "solve" && action != "verify")) {
        throw std::runtime_error("Invalid action or threads");
    }

    const bool verify = (action == "verify");
    const auto bytes = index.size() * sizeof(std::int16_t);
    const int fd = open(argv[5], verify ? O_RDONLY : (O_RDWR | O_CREAT), 0644);
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) != 0) {
        throw std::runtime_error("Cannot open pair table");
    }
    if (!verify && st.st_size == 0) {
        if (ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
            close(fd);
            throw std::runtime_error("Cannot resize pair table");
        }
    } else if (static_cast<std::uint64_t>(st.st_size) != bytes) {
        close(fd);
        throw std::runtime_error("Unexpected pair table size");
    }

    auto* table = static_cast<std::int16_t*>(
        mmap(nullptr, bytes, verify ? PROT_READ : (PROT_READ | PROT_WRITE), MAP_SHARED, fd, 0));
    close(fd);
    if (table == MAP_FAILED) {
        throw std::runtime_error("Cannot mmap pair table");
    }

    const auto start = std::chrono::steady_clock::now();
    for (unsigned pass = 1;; ++pass) {
        std::atomic<unsigned> next_id{0};
        std::atomic<unsigned> errors{0};
        std::atomic<std::uint64_t> updated{0};
        std::atomic<std::uint64_t> examined{0};

        auto worker = [&] {
            std::uint64_t local_upd = 0;
            std::uint64_t local_ex = 0;
            for (;;) {
                const unsigned begin = next_id.fetch_add(4096);
                if (begin >= index.size() || errors.load() != 0) break;
                const unsigned end =
                    static_cast<unsigned>(std::min<std::uint64_t>(begin + 4096, index.size()));
                for (unsigned id = begin; id < end; ++id) {
                    int old = read_signed_plies(table, id);
                    if (!verify && old != kUnknownEntry) continue;
                    if (verify && old == kUnknownEntry) old = 0;
                    ++local_ex;
                    const int d =
                        evaluate_state(index.decode(id), index, resolved, table, rule, verify, old);
                    if (verify) {
                        const bool ok =
                            old > 0 ? (d > 0 && d <= old) : (old < 0 ? (d < 0 && d >= old) : d == 0);
                        if (!ok && errors.fetch_add(1) == 0) {
                            std::cerr << "Inconsistent id=" << id << " stored=" << old
                                      << " backed_up=" << d << '\n';
                        }
                    } else if (d != kUnknownEntry) {
                        if (std::abs(d) >= 32767) throw std::runtime_error("Rank overflow");
                        __atomic_store_n(table + id,
                                         static_cast<std::int16_t>(d != 0 ? d : kUnknownEntry),
                                         __ATOMIC_RELAXED);
                        ++local_upd;
                    }
                }
            }
            updated += local_upd;
            examined += local_ex;
        };

        std::vector<std::thread> pool;
        for (unsigned i = 0; i < threads; ++i) pool.emplace_back(worker);
        for (auto& t : pool) t.join();

        const double sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cout << "pass=" << pass << " examined=" << examined << " updated=" << updated
                  << " errors=" << errors << " seconds=" << sec << std::endl;
        if (errors.load() != 0) {
            munmap(table, bytes);
            return 1;
        }
        if (verify || updated.load() == 0) break;
    }

    if (!verify && msync(table, bytes, MS_SYNC) != 0) {
        munmap(table, bytes);
        throw std::runtime_error("msync failed");
    }
    munmap(table, bytes);
    return 0;
}
