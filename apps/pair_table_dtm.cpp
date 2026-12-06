#include "quantum_dobutsu/exact_dtm.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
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

constexpr int kMaxDtm = 30000;

int resolved_exact_dtm(const Position& pos, const ExactResolvedTable& resolved, TryRule rule) {
    if (side_on_try_rank(pos, side_to_move(pos), rule)) {
        return kDtmTryNow;
    }
    if (has_winning_capture(pos)) {
        return 1;
    }
    if (rule == TryRule::None || safe_for_try_table(pos)) {
        return resolved.exact_plies(pos);
    }
    Successor moves[kMaxSuccessors];
    return generate_successors(pos, moves) == 0 ? 0 : -1;
}

inline int child_exact_dtm(const Position& child,
                           const OnePairIndex& index,
                           const ExactResolvedTable& resolved,
                           const std::int16_t* table,
                           TryRule rule,
                           bool treat_unknown_as_draw) {
    if (side_on_try_rank(child, side_to_move(child), rule)) {
        return kDtmTryNow;
    }
    if (has_winning_capture(child)) {
        return 1;
    }
    if (ResolvedTablebase::eligible(child)) {
        return resolved_exact_dtm(child, resolved, rule);
    }
    const int id = index.rank(child);
    if (id < 0) {
        throw std::runtime_error("Child escaped one-pair table without resolving");
    }
    const int v = __atomic_load_n(table + static_cast<unsigned>(id), __ATOMIC_RELAXED);
    return (treat_unknown_as_draw && v == kDtmUnknown) ? 0 : v;
}

} // namespace

int main(int argc, char** argv) try {
    using namespace quantum;

    if (argc != 8) {
        std::cerr << "Usage: pair_table_dtm none|certain|candidate MASK INDEX EXACT_RESOLVED_TB "
                     "PAIR_FILE THREADS solve|verify\n";
        return 2;
    }

    const TryRule rule = parse_try_rule(argv[1]);
    const unsigned mask = static_cast<unsigned>(std::stoul(argv[2]));
    const unsigned threads = static_cast<unsigned>(std::stoul(argv[6]));
    const std::string action = argv[7];
    if (threads == 0 || (action != "solve" && action != "verify")) {
        throw std::runtime_error("Invalid threads or action");
    }

    initialize_tables();
    OnePairIndex index(mask);
    ExactResolvedTable resolved(argv[3], argv[4]);

    const bool verify = (action == "verify");
    const auto total_states = index.size();
    const auto bytes = total_states * sizeof(std::int16_t);

    const int fd = open(argv[5], verify ? O_RDONLY : (O_RDWR | O_CREAT | O_TRUNC), 0644);
    if (fd < 0) {
        throw std::runtime_error("Cannot open pair file");
    }
    if (!verify) {
        if (ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
            close(fd);
            throw std::runtime_error("Cannot resize pair file");
        }
    } else {
        struct stat st{};
        if (fstat(fd, &st) != 0 || static_cast<std::uint64_t>(st.st_size) != bytes) {
            close(fd);
            throw std::runtime_error("Unexpected pair file size");
        }
    }

    auto* table = static_cast<std::int16_t*>(
        mmap(nullptr, bytes, verify ? PROT_READ : (PROT_READ | PROT_WRITE), MAP_SHARED, fd, 0));
    close(fd);
    if (table == MAP_FAILED) {
        throw std::runtime_error("Cannot mmap pair file");
    }

    const auto t0 = std::chrono::steady_clock::now();

    if (verify) {
        std::atomic<unsigned> next_id{0};
        std::atomic<std::uint64_t> errors{0}, wins{0}, losses{0}, draws{0}, tries{0};
        auto worker = [&] {
            std::uint64_t lw = 0, ll = 0, ld = 0, lt = 0;
            for (;;) {
                const unsigned begin = next_id.fetch_add(8192);
                if (begin >= total_states || errors.load() != 0) break;
                const unsigned end =
                    static_cast<unsigned>(std::min<std::uint64_t>(begin + 8192, total_states));
                for (unsigned id = begin; id < end; ++id) {
                    const int stored = table[id];
                    const Position pos = index.decode(id);
                    int exact = 0;
                    if (side_on_try_rank(pos, side_to_move(pos), rule)) {
                        exact = kDtmTryNow;
                    } else if (has_winning_capture(pos)) {
                        exact = 1;
                    } else {
                        Successor moves[kMaxSuccessors];
                        const auto count = generate_successors(pos, moves);
                        if (count == 0) {
                            exact = 0;
                        } else {
                            int shortest_win = 0;
                            int longest_loss = 0;
                            bool has_draw = false;
                            for (std::size_t i = 0; i < count; ++i) {
                                if (moves[i].wins) {
                                    shortest_win = 1;
                                    break;
                                }
                                const int cd = child_exact_dtm(
                                    moves[i].position, index, resolved, table, rule, true);
                                if (cd < 0) {
                                    const int w = 1 - cd;
                                    if (shortest_win == 0 || w < shortest_win) shortest_win = w;
                                } else if (cd == 0) {
                                    has_draw = true;
                                } else {
                                    const int opp = (cd == kDtmTryNow) ? 0 : cd;
                                    longest_loss = std::max(longest_loss, 1 + opp);
                                }
                            }
                            exact = shortest_win != 0 ? shortest_win : (has_draw ? 0 : -longest_loss);
                        }
                    }
                    if (stored != exact) {
                        if (errors.fetch_add(1) == 0) {
                            std::cerr << "MISMATCH id=" << id << " stored=" << stored
                                      << " exact=" << exact << '\n';
                        }
                        return;
                    }
                    if (stored == kDtmTryNow) ++lt;
                    else if (stored > 0) ++lw;
                    else if (stored < 0) ++ll;
                    else ++ld;
                }
            }
            wins.fetch_add(lw);
            losses.fetch_add(ll);
            draws.fetch_add(ld);
            tries.fetch_add(lt);
        };
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < threads; ++t) pool.emplace_back(worker);
        for (auto& th : pool) th.join();
        const double sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "VERIFY_EXACT_DTM mask=" << mask << " states=" << total_states
                  << " tries=" << tries.load() << " wins=" << wins.load()
                  << " losses=" << losses.load() << " draws=" << draws.load()
                  << " errors=" << errors.load() << " seconds=" << sec << std::endl;
        munmap(table, bytes);
        return errors.load() == 0 ? 0 : 1;
    }

    const int min_stop_ply = resolved.max_abs_dtm() + 2;
    std::fill_n(table, total_states, kDtmUnknown);

    constexpr unsigned kBlockSize = 4096;
    const std::size_t num_blocks = (total_states + kBlockSize - 1) / kBlockSize;
    std::vector<std::uint8_t> block_active(num_blocks, 1);

    {
        std::atomic<std::size_t> next_blk{0};
        std::atomic<std::uint64_t> init_count{0};
        auto worker = [&] {
            std::uint64_t local = 0;
            for (;;) {
                const std::size_t blk = next_blk.fetch_add(1);
                if (blk >= num_blocks) break;
                const unsigned begin = static_cast<unsigned>(blk * kBlockSize);
                const unsigned end = static_cast<unsigned>(
                    std::min<std::uint64_t>(begin + kBlockSize, total_states));
                bool any_unknown = false;
                for (unsigned id = begin; id < end; ++id) {
                    const Position pos = index.decode(id);
                    if (side_on_try_rank(pos, side_to_move(pos), rule)) {
                        table[id] = kDtmTryNow;
                        ++local;
                    } else if (has_winning_capture(pos)) {
                        table[id] = 1;
                        ++local;
                    } else {
                        Successor moves[kMaxSuccessors];
                        if (generate_successors(pos, moves) == 0) {
                            table[id] = 0;
                            ++local;
                        } else {
                            any_unknown = true;
                        }
                    }
                }
                if (!any_unknown) block_active[blk] = 0;
            }
            init_count.fetch_add(local);
        };
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < threads; ++t) pool.emplace_back(worker);
        for (auto& th : pool) th.join();
    }

    std::vector<unsigned> active_ids;
    bool using_active_list = false;
    for (int d = 1; d <= kMaxDtm; ++d) {
        std::atomic<std::uint64_t> new_wins{0}, new_losses{0}, still_unknown{0};
        auto eval_id = [&](unsigned id, std::uint64_t& lw, std::uint64_t& ll, std::uint64_t& lu,
                           bool& any_unknown) {
            if (__atomic_load_n(table + id, __ATOMIC_RELAXED) != kDtmUnknown) return;
            const Position pos = index.decode(id);
            Successor moves[kMaxSuccessors];
            const auto count = generate_successors(pos, moves);
            bool found_win = false;
            bool all_win = (count > 0);
            for (std::size_t i = 0; i < count; ++i) {
                const int cd = child_exact_dtm(moves[i].position, index, resolved, table, rule, false);
                if (d >= 2 && cd == -(d - 1)) {
                    found_win = true;
                    break;
                }
                if (!(cd == kDtmTryNow || (cd > 0 && cd <= d - 1))) {
                    all_win = false;
                }
            }
            if (found_win) {
                __atomic_store_n(table + id, static_cast<std::int16_t>(d), __ATOMIC_RELAXED);
                ++lw;
            } else if (all_win) {
                __atomic_store_n(table + id, static_cast<std::int16_t>(-d), __ATOMIC_RELAXED);
                ++ll;
            } else {
                any_unknown = true;
                ++lu;
            }
        };

        if (!using_active_list) {
            std::atomic<std::size_t> next_blk{0};
            auto worker = [&] {
                std::uint64_t lw = 0, ll = 0, lu = 0;
                for (;;) {
                    const std::size_t blk = next_blk.fetch_add(1);
                    if (blk >= num_blocks) break;
                    if (!block_active[blk]) continue;
                    const unsigned begin = static_cast<unsigned>(blk * kBlockSize);
                    const unsigned end = static_cast<unsigned>(
                        std::min<std::uint64_t>(begin + kBlockSize, total_states));
                    bool any_unknown = false;
                    for (unsigned id = begin; id < end; ++id) {
                        eval_id(id, lw, ll, lu, any_unknown);
                    }
                    if (!any_unknown) block_active[blk] = 0;
                }
                new_wins.fetch_add(lw);
                new_losses.fetch_add(ll);
                still_unknown.fetch_add(lu);
            };
            std::vector<std::thread> pool;
            for (unsigned t = 0; t < threads; ++t) pool.emplace_back(worker);
            for (auto& th : pool) th.join();
        } else {
            std::atomic<std::size_t> next_pos{0};
            const std::size_t n = active_ids.size();
            auto worker = [&] {
                std::uint64_t lw = 0, ll = 0, lu = 0;
                bool dummy = false;
                for (;;) {
                    const std::size_t begin = next_pos.fetch_add(4096);
                    if (begin >= n) break;
                    const std::size_t end = std::min(begin + 4096, n);
                    for (std::size_t k = begin; k < end; ++k) {
                        eval_id(active_ids[k], lw, ll, lu, dummy);
                    }
                }
                new_wins.fetch_add(lw);
                new_losses.fetch_add(ll);
                still_unknown.fetch_add(lu);
            };
            std::vector<std::thread> pool;
            for (unsigned t = 0; t < threads; ++t) pool.emplace_back(worker);
            for (auto& th : pool) th.join();
        }

        const auto nw = new_wins.load();
        const auto nl = new_losses.load();
        const auto unk = still_unknown.load();
        if ((!using_active_list && unk < total_states / 7) ||
            (using_active_list && unk * 2 < active_ids.size() && active_ids.size() > 1000000)) {
            std::vector<unsigned> compacted;
            compacted.reserve(unk);
            if (!using_active_list) {
                for (std::size_t blk = 0; blk < num_blocks; ++blk) {
                    if (!block_active[blk]) continue;
                    const unsigned begin = static_cast<unsigned>(blk * kBlockSize);
                    const unsigned end = static_cast<unsigned>(
                        std::min<std::uint64_t>(begin + kBlockSize, total_states));
                    for (unsigned id = begin; id < end; ++id) {
                        if (table[id] == kDtmUnknown) compacted.push_back(id);
                    }
                }
            } else {
                for (unsigned id : active_ids) {
                    if (table[id] == kDtmUnknown) compacted.push_back(id);
                }
            }
            active_ids.swap(compacted);
            using_active_list = true;
        }
        if (unk == 0 || (d >= min_stop_ply && nw == 0 && nl == 0)) {
            break;
        }
    }

    std::uint64_t remaining_draws = 0;
    for (std::uint64_t id = 0; id < total_states; ++id) {
        if (table[id] == kDtmUnknown) {
            table[id] = 0;
            ++remaining_draws;
        }
    }
    msync(table, bytes, MS_SYNC);
    munmap(table, bytes);
    const double total_sec =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << "DONE_EXACT_DTM mask=" << mask << " draws=" << remaining_draws
              << " total_seconds=" << total_sec << std::endl;
    return 0;
} catch (const std::exception& e) {
    std::cerr << "ERROR: " << e.what() << '\n';
    return 1;
}
