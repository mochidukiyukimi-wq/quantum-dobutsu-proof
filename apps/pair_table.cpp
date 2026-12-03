#include "quantum_dobutsu/one_pair_index.hpp"
#include "quantum_dobutsu/resolved_tablebase.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr std::int16_t kUnknownEntry = -32768;

// File entries initialize to 0 (unknown). Draw uses the distinct code -32768;
// positive/negative values certify winning/losing upper bounds in plies.
int read_signed_plies(const std::int16_t* table_data, unsigned state_id) {
    const int raw = __atomic_load_n(table_data + state_id, __ATOMIC_RELAXED);
    return raw == 0 ? kUnknownEntry : (raw == kUnknownEntry ? 0 : raw);
}

int evaluate_state(const quantum::Position& position,
                   const quantum::OnePairIndex& index,
                   const quantum::ResolvedTablebase& resolved_table,
                   const std::int16_t* table_data,
                   bool is_verify_mode,
                   int claimed_plies) {
    using namespace quantum;

    if (has_winning_capture(position)) {
        return 1;
    }
    Successor moves[kMaxSuccessors];
    const auto move_count = generate_successors(position, moves);
    bool has_unknown_child = false;
    bool has_draw_child = (move_count == 0);
    unsigned longest_loss_plies = 0;
    unsigned shortest_win_plies = 0;

    for (std::size_t i = 0; i < move_count; ++i) {
        const auto& move = moves[i];
        if (move.wins) {
            return 1;
        }
        int child_signed_plies = kUnknownEntry;
        if (resolved_table.eligible(move.position)) {
            child_signed_plies = resolved_table.signed_plies_to_capture(move.position);
        } else {
            const int child_id = index.rank(move.position);
            child_signed_plies =
                child_id < 0 ? 1 : read_signed_plies(table_data, static_cast<unsigned>(child_id));
            if (is_verify_mode && child_signed_plies == kUnknownEntry) {
                child_signed_plies = 0;
            }
        }

        if (child_signed_plies == kUnknownEntry) {
            has_unknown_child = true;
        } else if (child_signed_plies < 0) {
            const unsigned win_plies = static_cast<unsigned>(1 - child_signed_plies);
            if (shortest_win_plies == 0 || win_plies < shortest_win_plies) {
                shortest_win_plies = win_plies;
            }
            if (!is_verify_mode ||
                (claimed_plies > 0 && static_cast<int>(win_plies) <= claimed_plies)) {
                return static_cast<int>(win_plies);
            }
        } else if (child_signed_plies == 0) {
            has_draw_child = true;
        } else {
            longest_loss_plies =
                std::max(longest_loss_plies, static_cast<unsigned>(child_signed_plies));
        }
    }

    if (shortest_win_plies != 0) {
        return static_cast<int>(shortest_win_plies);
    }
    if (has_unknown_child) {
        return kUnknownEntry;
    }
    return has_draw_child ? 0 : -static_cast<int>(1 + longest_loss_plies);
}

} // namespace

int main(int argc, char** argv) {
    using namespace quantum;

    if (argc != 7) {
        std::cerr << "Usage: pair_table MASK INDEX FULL_TABLE PAIR_FILE THREADS solve|verify|test\n";
        return 2;
    }

    initialize_tables();
    OnePairIndex index(static_cast<unsigned>(std::stoul(argv[1])));
    ResolvedTablebase resolved_table(argv[2], argv[3]);
    const unsigned thread_count = static_cast<unsigned>(std::stoul(argv[5]));
    const std::string action = argv[6];
    if (thread_count == 0 || (action != "test" && action != "solve" && action != "verify")) {
        throw std::runtime_error("Invalid table operation or thread count");
    }

    if (action == "test") {
        std::mt19937 rng(974112);
        for (unsigned sample = 0; sample < 200000; ++sample) {
            const unsigned state_id = static_cast<unsigned>(rng() % index.size());
            const auto position = index.decode(state_id);
            if (!index.eligible(position) || index.rank(position) != static_cast<int>(state_id)) {
                throw std::runtime_error("Rank/decode mismatch");
            }
            Successor moves[kMaxSuccessors];
            const auto move_count = generate_successors(position, moves);
            for (std::size_t j = 0; j < move_count; ++j) {
                if (moves[j].wins || resolved_table.eligible(moves[j].position)) {
                    continue;
                }
                const auto& child = moves[j].position;
                if (!index.eligible(child)) {
                    throw std::runtime_error("Unexpected observation phase");
                }
                const int child_id = index.rank(child);
                if (child_id < 0) {
                    if (!has_winning_capture(child)) {
                        throw std::runtime_error("Adjacent lions missed");
                    }
                } else if (!(strategy_key(index.decode(static_cast<unsigned>(child_id))) ==
                             strategy_key(child))) {
                    throw std::runtime_error("Successor changed under endgame index");
                }
            }
        }
        std::cout << "verified_parent_indices=200000 positions=" << index.size() << '\n';
        return 0;
    }

    const bool is_verify_mode = (action == "verify");
    const auto table_bytes = index.size() * sizeof(std::int16_t);
    const int fd = open(argv[4], is_verify_mode ? O_RDONLY : (O_RDWR | O_CREAT), 0644);
    struct stat file_stat{};
    if (fd < 0 || fstat(fd, &file_stat) != 0) {
        throw std::runtime_error("Cannot access pair table");
    }
    if (!is_verify_mode && file_stat.st_size == 0) {
        if (ftruncate(fd, static_cast<off_t>(table_bytes)) != 0) {
            close(fd);
            throw std::runtime_error("Cannot size pair table");
        }
    } else if (static_cast<std::uint64_t>(file_stat.st_size) != table_bytes) {
        close(fd);
        throw std::runtime_error("Unexpected pair table size");
    }

    auto* table_data = static_cast<std::int16_t*>(mmap(
        nullptr, table_bytes, is_verify_mode ? PROT_READ : (PROT_READ | PROT_WRITE), MAP_SHARED,
        fd, 0));
    close(fd);
    if (table_data == MAP_FAILED) {
        throw std::runtime_error("Cannot mmap pair table");
    }

    const auto start_time = std::chrono::steady_clock::now();
    for (unsigned pass = 1;; ++pass) {
        std::atomic<unsigned> next_state_id{0};
        std::atomic<unsigned> error_count{0};
        std::atomic<std::uint64_t> updated_count{0};
        std::atomic<std::uint64_t> examined_count{0};

        auto worker = [&] {
            std::uint64_t local_updated = 0;
            std::uint64_t local_examined = 0;
            for (;;) {
                const unsigned chunk_begin = next_state_id.fetch_add(4096);
                if (chunk_begin >= index.size() || error_count.load() != 0) {
                    break;
                }
                const unsigned chunk_end = static_cast<unsigned>(
                    std::min<std::uint64_t>(chunk_begin + 4096, index.size()));
                for (unsigned state_id = chunk_begin; state_id < chunk_end; ++state_id) {
                    int stored_plies = read_signed_plies(table_data, state_id);
                    if (!is_verify_mode && stored_plies != kUnknownEntry) {
                        continue;
                    }
                    if (is_verify_mode && stored_plies == kUnknownEntry) {
                        stored_plies = 0;
                    }
                    ++local_examined;
                    const int backed_up_plies = evaluate_state(
                        index.decode(state_id), index, resolved_table, table_data, is_verify_mode,
                        stored_plies);
                    if (is_verify_mode) {
                        const bool is_consistent =
                            stored_plies > 0
                                ? (backed_up_plies > 0 && backed_up_plies <= stored_plies)
                                : (stored_plies < 0
                                       ? (backed_up_plies < 0 && backed_up_plies >= stored_plies)
                                       : (backed_up_plies == 0));
                        if (!is_consistent && error_count.fetch_add(1) == 0) {
                            std::cerr << "Inconsistent proof id=" << state_id
                                      << " stored=" << stored_plies
                                      << " backed_up=" << backed_up_plies << '\n';
                        }
                    } else if (backed_up_plies != kUnknownEntry) {
                        if (std::abs(backed_up_plies) >= 32767) {
                            throw std::runtime_error("Proof rank overflow");
                        }
                        __atomic_store_n(table_data + state_id,
                                         static_cast<std::int16_t>(
                                             backed_up_plies != 0 ? backed_up_plies
                                                                  : kUnknownEntry),
                                         __ATOMIC_RELAXED);
                        ++local_updated;
                    }
                }
            }
            updated_count += local_updated;
            examined_count += local_examined;
        };

        std::vector<std::thread> pool;
        pool.reserve(thread_count);
        for (unsigned i = 0; i < thread_count; ++i) {
            pool.emplace_back(worker);
        }
        for (auto& thread : pool) {
            thread.join();
        }

        const double elapsed_seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time).count();
        std::cout << "pass=" << pass << " examined=" << examined_count
                  << " updated=" << updated_count << " errors=" << error_count
                  << " seconds=" << elapsed_seconds << std::endl;
        if (error_count.load() != 0) {
            munmap(table_data, table_bytes);
            return 1;
        }
        if (is_verify_mode || updated_count.load() == 0) {
            break;
        }
    }

    if (!is_verify_mode && msync(table_data, table_bytes, MS_SYNC) != 0) {
        munmap(table_data, table_bytes);
        throw std::runtime_error("Cannot flush pair table");
    }
    munmap(table_data, table_bytes);
    return 0;
}
