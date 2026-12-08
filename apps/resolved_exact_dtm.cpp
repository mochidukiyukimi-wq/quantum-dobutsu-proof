#include "quantum_dobutsu/exact_dtm.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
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

using EntriesFn = std::size_t (*)();
using OffsetFn = int (*)(const unsigned char*, unsigned);
using CohortMapsFn = unsigned (*)(unsigned);
using LionPairsFn = unsigned (*)();
using DecodeFn = int (*)(unsigned, unsigned, unsigned, unsigned, unsigned char*, unsigned*, unsigned*);

struct ResolvedIndexApi {
    void* handle = nullptr;
    EntriesFn entries = nullptr;
    OffsetFn offset = nullptr;
    CohortMapsFn cohort_maps = nullptr;
    LionPairsFn lion_pairs = nullptr;
    DecodeFn decode = nullptr;

    explicit ResolvedIndexApi(const std::string& path) {
        handle = dlopen(path.c_str(), RTLD_NOW);
        if (!handle) {
            throw std::runtime_error(dlerror());
        }
        entries = reinterpret_cast<EntriesFn>(dlsym(handle, "resolved_entries"));
        offset = reinterpret_cast<OffsetFn>(dlsym(handle, "resolved_offset"));
        cohort_maps = reinterpret_cast<CohortMapsFn>(dlsym(handle, "resolved_cohort_maps"));
        lion_pairs = reinterpret_cast<LionPairsFn>(dlsym(handle, "resolved_lion_pairs"));
        decode = reinterpret_cast<DecodeFn>(dlsym(handle, "resolved_decode"));
        if (!entries || !offset || !cohort_maps || !lion_pairs || !decode) {
            dlclose(handle);
            throw std::runtime_error("Missing symbols in resolved index library");
        }
    }

    ~ResolvedIndexApi() {
        if (handle) {
            dlclose(handle);
        }
    }

    ResolvedIndexApi(const ResolvedIndexApi&) = delete;
    ResolvedIndexApi& operator=(const ResolvedIndexApi&) = delete;
};

Position to_quantum_position(const unsigned char pieces[8], unsigned status) {
    Position p{};
    constexpr unsigned kTypes[] = {8, 2, 4, 1};
    for (unsigned index = 0; index < 8; ++index) {
        const unsigned group = index % 2;
        const unsigned slot = index / 2;
        const unsigned square = pieces[index] & 15U;
        const unsigned piece =
            (pieces[index] & kOwnerBit) | (square == kHandSquare ? square : 11U - square);
        p.pieces[group * 4 + slot] = static_cast<std::uint8_t>(
            piece | (((status & (1U << index)) != 0) ? kPromotionBit : 0U));
        p.candidates[group] |= static_cast<std::uint16_t>(kTypes[slot] << (4 * slot));
        if (square != kHandSquare) {
            p.occupancy_and_turn |= 1U << piece;
        }
    }
    return p;
}

int lookup_offset(const ResolvedIndexApi& api, const Position& position) {
    unsigned char classical_pieces[kTotalPieces];
    unsigned status_flags = side_to_move(position) != 0 ? 256U : 0U;
    constexpr unsigned kBaseSlotForRoleBit[] = {6, 2, 4, 0};
    for (unsigned slot = 0; slot < kTotalPieces; ++slot) {
        const unsigned role_bit = role_candidates_of(position, slot);
        const unsigned origin_group = slot / kPiecesPerOrigin;
        const unsigned classical_slot =
            kBaseSlotForRoleBit[std::countr_zero(role_bit)] + origin_group;
        const unsigned encoded_piece = position.pieces[slot];
        const unsigned square = piece_square(encoded_piece);
        const unsigned flipped_square = (square == kHandSquare) ? square : (11U - square);
        classical_pieces[classical_slot] =
            static_cast<unsigned char>((encoded_piece & kOwnerBit) | flipped_square);
        if (is_piece_promoted(encoded_piece)) {
            status_flags |= 1U << classical_slot;
        }
    }
    return api.offset(classical_pieces, status_flags);
}

int child_exact_dtm(const Position& child,
                    TryRule rule,
                    const ResolvedIndexApi& api,
                    const std::int16_t* table,
                    bool treat_unknown_as_draw) {
    return resolved_child_exact_dtm(
        child,
        rule,
        [&](const Position& pos) -> int {
            const int off = lookup_offset(api, pos);
            if (off < 0) {
                return 1;
            }
            return __atomic_load_n(table + static_cast<std::size_t>(off), __ATOMIC_RELAXED);
        },
        treat_unknown_as_draw);
}

struct TaskChunk {
    unsigned ownership;
    unsigned cohort;
    unsigned lion;
    unsigned maps;
};

} // namespace

int main(int argc, char** argv) try {
    using namespace quantum;

    if (argc != 6) {
        std::cerr << "Usage: resolved_exact_dtm none|certain|candidate INDEX_SO OUTPUT_TB THREADS "
                     "solve|verify\n";
        return 2;
    }
    const TryRule rule = parse_try_rule(argv[1]);
    const unsigned threads = static_cast<unsigned>(std::stoul(argv[4]));
    const std::string action = argv[5];
    if (threads == 0 || (action != "solve" && action != "verify")) {
        throw std::runtime_error("Invalid threads or action");
    }

    initialize_tables();
    ResolvedIndexApi api(argv[2]);
    const std::size_t total_entries = api.entries();
    if (rule == TryRule::None && total_entries == 255280704ULL) {
        throw std::runtime_error("Try-rule index library passed with rule=none");
    }
    if (rule != TryRule::None && total_entries == 475129080ULL) {
        throw std::runtime_error("No-try index library passed with try rule");
    }
    const std::size_t bytes = total_entries * sizeof(std::int16_t);
    const bool verify = (action == "verify");

    const int fd = open(argv[3], verify ? O_RDONLY : (O_RDWR | O_CREAT | O_TRUNC), 0644);
    if (fd < 0) {
        throw std::runtime_error("Cannot open resolved exact table");
    }
    if (!verify) {
        if (ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
            close(fd);
            throw std::runtime_error("Cannot resize resolved exact table");
        }
    } else {
        struct stat st{};
        if (fstat(fd, &st) != 0 || static_cast<std::size_t>(st.st_size) != bytes) {
            close(fd);
            throw std::runtime_error("Unexpected resolved exact table size");
        }
    }
    auto* table = static_cast<std::int16_t*>(
        mmap(nullptr, bytes, verify ? PROT_READ : (PROT_READ | PROT_WRITE), MAP_SHARED, fd, 0));
    close(fd);
    if (table == MAP_FAILED) {
        throw std::runtime_error("Cannot mmap resolved exact table");
    }

    const unsigned lions = api.lion_pairs();
    std::vector<TaskChunk> chunks;
    chunks.reserve(64 * 63 * lions);
    for (unsigned o = 0; o < 64; ++o) {
        for (unsigned c = 0; c < 63; ++c) {
            const unsigned maps = api.cohort_maps(c);
            for (unsigned l = 0; l < lions; ++l) {
                chunks.push_back({o, c, l, maps});
            }
        }
    }

    const auto t0 = std::chrono::steady_clock::now();

    if (verify) {
        std::atomic<std::size_t> next_chunk{0};
        std::atomic<std::uint64_t> errors{0}, checked{0}, wins{0}, losses{0}, draws{0};
        auto worker = [&] {
            std::uint64_t lc = 0, lw = 0, ll = 0, ld = 0;
            for (;;) {
                const std::size_t idx = next_chunk.fetch_add(1);
                if (idx >= chunks.size() || errors.load() != 0) {
                    break;
                }
                const auto ch = chunks[idx];
                unsigned char pieces[8];
                unsigned status = 0, off = 0;
                for (unsigned m = 0; m < ch.maps; ++m) {
                    if (!api.decode(ch.ownership, ch.cohort, ch.lion, m, pieces, &status, &off)) {
                        continue;
                    }
                    const Position pos = to_quantum_position(pieces, status);
                    const int stored = table[off];
                    int exact = 0;
                    if (has_winning_capture(pos)) {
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
                                const int cd = child_exact_dtm(moves[i].position, rule, api, table, true);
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
                            std::cerr << "MISMATCH off=" << off << " stored=" << stored
                                      << " exact=" << exact << '\n';
                        }
                        return;
                    }
                    ++lc;
                    if (stored > 0) ++lw;
                    else if (stored < 0) ++ll;
                    else ++ld;
                }
            }
            checked.fetch_add(lc);
            wins.fetch_add(lw);
            losses.fetch_add(ll);
            draws.fetch_add(ld);
        };
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < threads; ++t) pool.emplace_back(worker);
        for (auto& th : pool) th.join();
        const double sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "VERIFY_RESOLVED_EXACT checked=" << checked.load()
                  << " wins=" << wins.load() << " losses=" << losses.load()
                  << " draws=" << draws.load() << " errors=" << errors.load()
                  << " seconds=" << sec << std::endl;
        munmap(table, bytes);
        return errors.load() == 0 ? 0 : 1;
    }

    std::fill_n(table, total_entries, kDtmUnknown);

    {
        std::atomic<std::size_t> next_chunk{0};
        std::atomic<std::uint64_t> c1{0}, c2{0}, c0{0};
        auto worker = [&] {
            std::uint64_t l1 = 0, l2 = 0, l0 = 0;
            for (;;) {
                const std::size_t idx = next_chunk.fetch_add(1);
                if (idx >= chunks.size()) break;
                const auto ch = chunks[idx];
                unsigned char pieces[8];
                unsigned status = 0, off = 0;
                for (unsigned m = 0; m < ch.maps; ++m) {
                    if (!api.decode(ch.ownership, ch.cohort, ch.lion, m, pieces, &status, &off)) {
                        continue;
                    }
                    const Position pos = to_quantum_position(pieces, status);
                    if (has_winning_capture(pos)) {
                        table[off] = 1;
                        ++l1;
                    } else {
                        Successor moves[kMaxSuccessors];
                        const auto count = generate_successors(pos, moves);
                        if (count == 0) {
                            table[off] = 0;
                            ++l0;
                        } else if (rule != TryRule::None) {
                            for (std::size_t i = 0; i < count; ++i) {
                                const auto& child = moves[i].position;
                                if (!safe_for_try_table(child) &&
                                    !side_on_try_rank(child, side_to_move(child), rule) &&
                                    !has_winning_capture(child)) {
                                    Successor replies[kMaxSuccessors];
                                    if (generate_successors(child, replies) > 0) {
                                        table[off] = 2;
                                        ++l2;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            c1.fetch_add(l1);
            c2.fetch_add(l2);
            c0.fetch_add(l0);
        };
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < threads; ++t) pool.emplace_back(worker);
        for (auto& th : pool) th.join();
        const double sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "init cap1=" << c1.load() << " try2=" << c2.load()
                  << " stale0=" << c0.load() << " seconds=" << sec << std::endl;
    }

    std::vector<std::uint8_t> chunk_active(chunks.size(), 1);
    for (int d = 2; d <= kMaxDtm; ++d) {
        std::atomic<std::size_t> next_chunk{0};
        std::atomic<std::uint64_t> new_wins{0}, new_losses{0};
        auto worker = [&] {
            std::uint64_t lw = 0, ll = 0;
            for (;;) {
                const std::size_t idx = next_chunk.fetch_add(1);
                if (idx >= chunks.size()) break;
                if (!chunk_active[idx]) continue;
                const auto ch = chunks[idx];
                unsigned char pieces[8];
                unsigned status = 0, off = 0;
                bool any_unknown = false;
                for (unsigned m = 0; m < ch.maps; ++m) {
                    if (!api.decode(ch.ownership, ch.cohort, ch.lion, m, pieces, &status, &off)) {
                        continue;
                    }
                    if (__atomic_load_n(table + off, __ATOMIC_RELAXED) != kDtmUnknown) continue;
                    const Position pos = to_quantum_position(pieces, status);
                    Successor moves[kMaxSuccessors];
                    const auto count = generate_successors(pos, moves);
                    bool found_win = false;
                    bool all_win = (count > 0);
                    for (std::size_t i = 0; i < count; ++i) {
                        const int cd = child_exact_dtm(moves[i].position, rule, api, table, false);
                        if (d >= 3 && cd == -(d - 1)) {
                            found_win = true;
                            break;
                        }
                        if (!(cd == kDtmTryNow || (cd > 0 && cd <= d - 1))) {
                            all_win = false;
                        }
                    }
                    if (found_win) {
                        __atomic_store_n(table + off, static_cast<std::int16_t>(d), __ATOMIC_RELAXED);
                        ++lw;
                    } else if (all_win) {
                        __atomic_store_n(table + off, static_cast<std::int16_t>(-d), __ATOMIC_RELAXED);
                        ++ll;
                    } else {
                        any_unknown = true;
                    }
                }
                if (!any_unknown) chunk_active[idx] = 0;
            }
            new_wins.fetch_add(lw);
            new_losses.fetch_add(ll);
        };
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < threads; ++t) pool.emplace_back(worker);
        for (auto& th : pool) th.join();

        const auto nw = new_wins.load();
        const auto nl = new_losses.load();
        if (nw != 0 || nl != 0 || d <= 20 || d % 20 == 0) {
            const double sec =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::cout << "ply=" << d << " wins=" << nw << " losses=" << nl
                      << " seconds=" << sec << std::endl;
        }
        if (nw == 0 && nl == 0) {
            break;
        }
    }

    std::uint64_t draws = 0;
    for (std::size_t i = 0; i < total_entries; ++i) {
        if (table[i] == kDtmUnknown) {
            table[i] = 0;
            ++draws;
        }
    }
    msync(table, bytes, MS_SYNC);
    munmap(table, bytes);
    const double total_sec =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << "DONE_RESOLVED_EXACT draws=" << draws << " total_seconds=" << total_sec
              << std::endl;
    return 0;
} catch (const std::exception& e) {
    std::cerr << "ERROR: " << e.what() << '\n';
    return 1;
}
