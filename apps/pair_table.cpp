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

constexpr std::int16_t kUnknown = -32768;

// File entries initialize to 0 (unknown). Draw uses the distinct code -32768;
// positive/negative values certify winning/losing upper bounds in plies.
int read_distance(const std::int16_t* data, unsigned id) {
    const int raw = __atomic_load_n(data + id, __ATOMIC_RELAXED);
    return raw == 0 ? kUnknown : (raw == kUnknown ? 0 : raw);
}

int evaluate_node(const quantum::Position& position,
                  const quantum::OnePairIndex& index,
                  const quantum::ResolvedTablebase& resolved,
                  const std::int16_t* data,
                  bool verify,
                  int claimed) {
    using namespace quantum;

    if (has_winning_capture(position)) {
        return 1;
    }
    Successor moves[kMaxSuccessors];
    const auto count = generate_successors(position, moves);
    bool open = false;
    bool draw = (count == 0);
    unsigned longest_loss = 0;
    unsigned shortest_win = 0;

    for (std::size_t i = 0; i < count; ++i) {
        const auto& move = moves[i];
        if (move.wins) {
            return 1;
        }
        int d = kUnknown;
        if (resolved.eligible(move.position)) {
            d = resolved.distance(move.position);
        } else {
            const int id = index.rank(move.position);
            d = id < 0 ? 1 : read_distance(data, static_cast<unsigned>(id));
            if (verify && d == kUnknown) {
                d = 0;
            }
        }

        if (d == kUnknown) {
            open = true;
        } else if (d < 0) {
            const unsigned length = static_cast<unsigned>(1 - d);
            if (shortest_win == 0 || length < shortest_win) {
                shortest_win = length;
            }
            if (!verify || (claimed > 0 && static_cast<int>(length) <= claimed)) {
                return static_cast<int>(length);
            }
        } else if (d == 0) {
            draw = true;
        } else {
            longest_loss = std::max(longest_loss, static_cast<unsigned>(d));
        }
    }

    if (shortest_win != 0) {
        return static_cast<int>(shortest_win);
    }
    if (open) {
        return kUnknown;
    }
    return draw ? 0 : -static_cast<int>(1 + longest_loss);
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
    ResolvedTablebase resolved(argv[2], argv[3]);
    const unsigned threads = static_cast<unsigned>(std::stoul(argv[5]));
    const std::string action = argv[6];
    if (threads == 0 || (action != "test" && action != "solve" && action != "verify")) {
        throw std::runtime_error("Invalid table operation or thread count");
    }

    if (action == "test") {
        std::mt19937 rng(974112);
        for (unsigned i = 0; i < 200000; ++i) {
            const unsigned id = static_cast<unsigned>(rng() % index.size());
            const auto position = index.decode(id);
            if (!index.eligible(position) || index.rank(position) != static_cast<int>(id)) {
                throw std::runtime_error("Rank/decode mismatch");
            }
            Successor moves[kMaxSuccessors];
            const auto count = generate_successors(position, moves);
            for (std::size_t j = 0; j < count; ++j) {
                if (moves[j].wins || resolved.eligible(moves[j].position)) {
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

    const bool verify = (action == "verify");
    const auto bytes = index.size() * sizeof(std::int16_t);
    const int fd = open(argv[4], verify ? O_RDONLY : (O_RDWR | O_CREAT), 0644);
    struct stat info{};
    if (fd < 0 || fstat(fd, &info) != 0) {
        throw std::runtime_error("Cannot access pair table");
    }
    if (!verify && info.st_size == 0) {
        if (ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
            close(fd);
            throw std::runtime_error("Cannot size pair table");
        }
    } else if (static_cast<std::uint64_t>(info.st_size) != bytes) {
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
        std::atomic<unsigned> next{0};
        std::atomic<unsigned> errors{0};
        std::atomic<std::uint64_t> changed{0};
        std::atomic<std::uint64_t> examined{0};

        auto worker = [&] {
            std::uint64_t local_changes = 0;
            std::uint64_t local_examined = 0;
            for (;;) {
                const unsigned begin = next.fetch_add(4096);
                if (begin >= index.size() || errors.load() != 0) {
                    break;
                }
                const unsigned end = static_cast<unsigned>(
                    std::min<std::uint64_t>(begin + 4096, index.size()));
                for (unsigned id = begin; id < end; ++id) {
                    int old = read_distance(table, id);
                    if (!verify && old != kUnknown) {
                        continue;
                    }
                    if (verify && old == kUnknown) {
                        old = 0;
                    }
                    ++local_examined;
                    const int d = evaluate_node(index.decode(id), index, resolved, table, verify, old);
                    if (verify) {
                        const bool ok =
                            old > 0 ? (d > 0 && d <= old) : (old < 0 ? (d < 0 && d >= old) : d == 0);
                        if (!ok && errors.fetch_add(1) == 0) {
                            std::cerr << "Inconsistent proof id=" << id << " stored=" << old
                                      << " backed_up=" << d << '\n';
                        }
                    } else if (d != kUnknown) {
                        if (std::abs(d) >= 32767) {
                            throw std::runtime_error("Proof rank overflow");
                        }
                        __atomic_store_n(table + id,
                                         static_cast<std::int16_t>(d != 0 ? d : kUnknown),
                                         __ATOMIC_RELAXED);
                        ++local_changes;
                    }
                }
            }
            changed += local_changes;
            examined += local_examined;
        };

        std::vector<std::thread> pool;
        pool.reserve(threads);
        for (unsigned i = 0; i < threads; ++i) {
            pool.emplace_back(worker);
        }
        for (auto& t : pool) {
            t.join();
        }

        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cout << "pass=" << pass << " examined=" << examined << " updated=" << changed
                  << " errors=" << errors << " seconds=" << elapsed << std::endl;
        if (errors.load() != 0) {
            munmap(table, bytes);
            return 1;
        }
        if (verify || changed.load() == 0) {
            break;
        }
    }

    if (!verify && msync(table, bytes, MS_SYNC) != 0) {
        munmap(table, bytes);
        throw std::runtime_error("Cannot flush pair table");
    }
    munmap(table, bytes);
    return 0;
}
