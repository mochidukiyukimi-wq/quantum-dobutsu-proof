#pragma once

#include "quantum_dobutsu/board.hpp"
#include "quantum_dobutsu/move_ordering.hpp"
#include "quantum_dobutsu/one_pair_index.hpp"
#include "quantum_dobutsu/try_proof.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <dlfcn.h>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace quantum {

// Exact-ply DTM encoding shared by Q=0 and Q=2 tables:
//   -32768 : unknown (only during retrograde solving; converted to 0 at completion)
//        0 : draw
//   +32766 : side to move already won by try at start of turn (0 plies)
//   +d     : side to move wins in exact d plies (d >= 1)
//   -d     : side to move loses in exact d plies (d >= 1)
inline constexpr std::int16_t kDtmUnknown = -32768;
inline constexpr std::int16_t kDtmTryNow = 32766;
inline constexpr std::uint8_t kUnboundedPlies = 255;
inline constexpr std::uint8_t kNoBestMove = 255;

struct ExactKeyHash {
    std::size_t operator()(PositionKey key) const noexcept {
        const auto h = (key.first ^ (key.second * 0x9e3779b97f4a7c15ULL)) * 0xbf58476d1ce4e5b9ULL;
        return static_cast<std::size_t>(h ^ (h >> 31));
    }
};

// Memory-mapped exact-ply Q=0 tablebase reader.
class ExactResolvedTable {
public:
    ExactResolvedTable(const std::string& index_library_path, const std::string& table_path) {
        handle_ = dlopen(index_library_path.c_str(), RTLD_NOW);
        if (!handle_) {
            throw std::runtime_error(dlerror());
        }
        offset_fn_ = reinterpret_cast<OffsetFn>(dlsym(handle_, "resolved_offset"));
        auto entries_fn = reinterpret_cast<std::size_t (*)()>(dlsym(handle_, "resolved_entries"));
        if (!offset_fn_ || !entries_fn) {
            dlclose(handle_);
            throw std::runtime_error("Incompatible resolved index library");
        }
        bytes_ = entries_fn() * sizeof(std::int16_t);
        const int fd = open(table_path.c_str(), O_RDONLY);
        if (fd < 0) {
            dlclose(handle_);
            throw std::runtime_error("Cannot open exact resolved table: " + table_path);
        }
        struct stat st{};
        if (fstat(fd, &st) != 0 || static_cast<std::size_t>(st.st_size) != bytes_) {
            close(fd);
            dlclose(handle_);
            throw std::runtime_error("Unexpected exact resolved table size");
        }
        void* mapping = mmap(nullptr, bytes_, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (mapping == MAP_FAILED) {
            dlclose(handle_);
            throw std::runtime_error("Cannot mmap exact resolved table");
        }
        data_ = static_cast<const std::int16_t*>(mapping);
    }

    ~ExactResolvedTable() {
        if (data_ != nullptr) {
            munmap(const_cast<std::int16_t*>(data_), bytes_);
        }
        if (handle_ != nullptr) {
            dlclose(handle_);
        }
    }

    ExactResolvedTable(const ExactResolvedTable&) = delete;
    ExactResolvedTable& operator=(const ExactResolvedTable&) = delete;

    int max_abs_dtm() const {
        const std::size_t count = bytes_ / sizeof(std::int16_t);
        int best = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const int v = data_[i];
            if (v != kDtmTryNow && v != kDtmUnknown) {
                best = std::max(best, std::abs(v));
            }
        }
        return best;
    }

    int exact_plies(const Position& position) const {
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
        const int off = offset_fn_(classical_pieces, status_flags);
        if (off < 0) {
            return 1;
        }
        return data_[off];
    }

private:
    using OffsetFn = int (*)(const unsigned char*, unsigned);

    void* handle_ = nullptr;
    OffsetFn offset_fn_ = nullptr;
    const std::int16_t* data_ = nullptr;
    std::size_t bytes_ = 0;
};

// Memory-mapped exact-ply Q=2 tablebase reader for a single two-role ambiguity mask.
class ExactPairTable {
public:
    ExactPairTable(unsigned mask, const std::string& path) : index_(mask) {
        bytes_ = index_.size() * sizeof(std::int16_t);
        const int fd = open(path.c_str(), O_RDONLY);
        if (fd < 0) {
            throw std::runtime_error("Cannot open exact pair table: " + path);
        }
        struct stat st{};
        if (fstat(fd, &st) != 0 || static_cast<std::uint64_t>(st.st_size) != bytes_) {
            close(fd);
            throw std::runtime_error("Unexpected exact pair table size: " + path);
        }
        void* mapping = mmap(nullptr, bytes_, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (mapping == MAP_FAILED) {
            throw std::runtime_error("Cannot mmap exact pair table: " + path);
        }
        data_ = static_cast<const std::int16_t*>(mapping);
    }

    ~ExactPairTable() {
        if (data_ != nullptr) {
            munmap(const_cast<std::int16_t*>(data_), bytes_);
        }
    }

    ExactPairTable(const ExactPairTable&) = delete;
    ExactPairTable& operator=(const ExactPairTable&) = delete;

    std::optional<int> lookup(const Position& pos) const {
        if (!index_.eligible(pos)) {
            return std::nullopt;
        }
        const int id = index_.rank(pos);
        if (id < 0) {
            return 1;
        }
        return static_cast<int>(data_[static_cast<unsigned>(id)]);
    }

private:
    OnePairIndex index_;
    const std::int16_t* data_ = nullptr;
    std::size_t bytes_ = 0;
};

// O(1) dispatcher across all loaded Q=2 exact-DTM tablebases.
class ExactPairTables {
public:
    ExactPairTables() {
        group_signature_.fill(255);
        for (unsigned packed = 0; packed < 65536; ++packed) {
            unsigned shared_mask = 0;
            unsigned ambiguous_count = 0;
            bool valid = true;
            for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                const unsigned role_mask = (packed >> (slot * 4)) & kAllRolesMask;
                if (role_mask == 0) {
                    valid = false;
                }
                if ((role_mask & (role_mask - 1U)) != 0) {
                    if ((shared_mask != 0 && role_mask != shared_mask) ||
                        std::popcount(role_mask) != 2) {
                        valid = false;
                    }
                    shared_mask = role_mask;
                    ++ambiguous_count;
                }
            }
            if (valid && (ambiguous_count == 0 || ambiguous_count == 2)) {
                group_signature_[packed] = static_cast<unsigned char>(shared_mask);
            }
        }
    }

    void add(unsigned mask, const std::string& path) {
        if (mask >= tables_by_mask_.size() || tables_by_mask_[mask]) {
            throw std::runtime_error("Invalid or duplicate pair mask");
        }
        tables_by_mask_[mask] = std::make_unique<ExactPairTable>(mask, path);
    }

    std::optional<int> lookup(const Position& pos) const {
        const unsigned g0 = group_signature_[pos.candidates[0]];
        const unsigned g1 = group_signature_[pos.candidates[1]];
        if (g0 != 0 && g1 != 0) {
            return std::nullopt;
        }
        const unsigned mask = g0 | g1;
        if (mask >= tables_by_mask_.size() || !tables_by_mask_[mask]) {
            return std::nullopt;
        }
        return tables_by_mask_[mask]->lookup(pos);
    }

private:
    std::array<std::unique_ptr<ExactPairTable>, 16> tables_by_mask_;
    std::array<unsigned char, 65536> group_signature_{};
};

inline bool exact_dtm_wins_within(int dtm, bool claimant_turn, unsigned remaining) {
    if (dtm == 0) {
        return false;
    }
    if (dtm == kDtmTryNow) {
        return claimant_turn;
    }
    if ((dtm > 0) != claimant_turn) {
        return false;
    }
    return static_cast<unsigned>(std::abs(dtm)) <= remaining;
}

inline int try_tactical_score(const Successor& move,
                              unsigned mover,
                              unsigned enemy_occupied,
                              TryRule rule) {
    int score = tactical_score(move, mover, enemy_occupied);
    if (side_on_try_rank(move.position, mover, rule)) {
        score += 10;
    }
    return score;
}

// Exact bounded AND/OR search backed by exact-ply Q=0 and Q=2 tablebases,
// a 2-way set-associative transposition table with 1-byte best-move hints,
// and lazy try-aware move ordering.
class ExactDtmSearch {
public:
    enum class Outcome { Blocked, Won, Budget };

    std::uint64_t calls = 0;
    std::uint64_t tt_hits = 0;
    std::uint64_t tb_hits = 0;
    std::uint64_t best_move_cutoffs = 0;

    ExactDtmSearch(const ExactResolvedTable& resolved,
                   const ExactPairTables& pairs,
                   TryRule rule,
                   unsigned table_bits)
        : buckets_(std::size_t{1} << (table_bits - 1)),
          resolved_(resolved),
          pairs_(pairs),
          rule_(rule) {}

    Outcome test_horizon(unsigned horizon, std::uint64_t call_budget = 0) {
        if (horizon >= kUnboundedPlies) {
            throw std::runtime_error("Horizon exceeds 254");
        }
        calls = tt_hits = tb_hits = best_move_cutoffs = 0;
        budget_ = call_budget;
        return search(initial_position(), horizon, true);
    }

    bool can_win_within(const Position& pos, unsigned remaining, bool claimant_turn) {
        budget_ = 0;
        return search(pos, remaining, claimant_turn) == Outcome::Won;
    }

    unsigned exact_win_plies(const Position& pos, unsigned max_plies, bool claimant_turn) {
        if (side_on_try_rank(pos, side_to_move(pos), rule_)) {
            return claimant_turn ? 0U : kUnboundedPlies;
        }
        if (has_winning_capture(pos)) {
            return (claimant_turn && max_plies >= 1) ? 1U : kUnboundedPlies;
        }
        if (rule_ == TryRule::None ? ResolvedTablebase::eligible(pos) : safe_for_try_table(pos)) {
            const int d = resolved_.exact_plies(pos);
            if (d == 0 || ((d > 0) != claimant_turn)) {
                return kUnboundedPlies;
            }
            const unsigned p = (d == kDtmTryNow) ? 0U : static_cast<unsigned>(std::abs(d));
            return p <= max_plies ? p : kUnboundedPlies;
        }
        if (const auto d = pairs_.lookup(pos)) {
            if (*d == 0 || ((*d > 0) != claimant_turn)) {
                return kUnboundedPlies;
            }
            const unsigned p = (*d == kDtmTryNow) ? 0U : static_cast<unsigned>(std::abs(*d));
            return p <= max_plies ? p : kUnboundedPlies;
        }
        if (!can_win_within(pos, max_plies, claimant_turn)) {
            return kUnboundedPlies;
        }
        unsigned lo = 0;
        unsigned hi = max_plies;
        while (lo < hi) {
            const unsigned mid = lo + (hi - lo) / 2;
            if (can_win_within(pos, mid, claimant_turn)) {
                hi = mid;
            } else {
                lo = mid + 1;
            }
        }
        return hi;
    }

private:
    struct Entry {
        PositionKey key{};
        std::uint8_t lower[2]{0, 0};
        std::uint8_t upper[2]{kUnboundedPlies, kUnboundedPlies};
        std::uint8_t best_move[2]{kNoBestMove, kNoBestMove};
    };
    static_assert(sizeof(Entry) == 24);
    using Bucket = std::array<Entry, 2>;

    static bool is_empty(const Entry& e) {
        return e.lower[0] == 0 && e.lower[1] == 0 && e.upper[0] == kUnboundedPlies &&
               e.upper[1] == kUnboundedPlies;
    }

    Entry* select_slot(Bucket& bucket, PositionKey key) {
        if (bucket[0].key == key && !is_empty(bucket[0])) return &bucket[0];
        if (bucket[1].key == key && !is_empty(bucket[1])) return &bucket[1];
        if (is_empty(bucket[0])) return &bucket[0];
        if (is_empty(bucket[1])) return &bucket[1];
        const bool w0 = bucket[0].upper[0] != kUnboundedPlies || bucket[0].upper[1] != kUnboundedPlies;
        const bool w1 = bucket[1].upper[0] != kUnboundedPlies || bucket[1].upper[1] != kUnboundedPlies;
        if (w0 != w1) return w0 ? &bucket[1] : &bucket[0];
        const unsigned d0 = std::max(bucket[0].lower[0], bucket[0].lower[1]);
        const unsigned d1 = std::max(bucket[1].lower[0], bucket[1].lower[1]);
        return d0 >= d1 ? &bucket[1] : &bucket[0];
    }

    Outcome search(const Position& pos, unsigned remaining, bool claimant_turn) {
        if (budget_ != 0 && calls >= budget_) {
            return Outcome::Budget;
        }
        ++calls;

        if (side_on_try_rank(pos, side_to_move(pos), rule_)) {
            return claimant_turn ? Outcome::Won : Outcome::Blocked;
        }
        if (remaining == 0) {
            return Outcome::Blocked;
        }
        if (has_winning_capture(pos)) {
            return claimant_turn ? Outcome::Won : Outcome::Blocked;
        }
        if (remaining == 1 && claimant_turn) {
            return Outcome::Blocked;
        }

        if (rule_ == TryRule::None ? ResolvedTablebase::eligible(pos) : safe_for_try_table(pos)) {
            ++tb_hits;
            return exact_dtm_wins_within(resolved_.exact_plies(pos), claimant_turn, remaining)
                       ? Outcome::Won
                       : Outcome::Blocked;
        }
        if (const auto d = pairs_.lookup(pos)) {
            ++tb_hits;
            return exact_dtm_wins_within(*d, claimant_turn, remaining) ? Outcome::Won
                                                                       : Outcome::Blocked;
        }

        const unsigned side = claimant_turn ? 1U : 0U;
        Entry* slot = nullptr;
        PositionKey key{};
        std::uint8_t hint = kNoBestMove;
        if (remaining >= 2) {
            key = strategy_key(pos);
            const auto h = ExactKeyHash{}(key);
            auto& bucket = buckets_[h & (buckets_.size() - 1)];
            slot = select_slot(bucket, key);
            if (slot->key == key && !is_empty(*slot)) {
                if (slot->upper[side] <= remaining) {
                    ++tt_hits;
                    return Outcome::Won;
                }
                if (slot->lower[side] > remaining) {
                    ++tt_hits;
                    return Outcome::Blocked;
                }
                hint = slot->best_move[side];
            }
        }

        auto store = [&](Outcome out, std::uint8_t cutoff_move) {
            if (slot == nullptr || out == Outcome::Budget) {
                return;
            }
            if (!(slot->key == key) || is_empty(*slot)) {
                *slot = {};
                slot->key = key;
            }
            if (out == Outcome::Won) {
                slot->upper[side] =
                    std::min(slot->upper[side], static_cast<std::uint8_t>(remaining));
            } else {
                slot->lower[side] =
                    std::max(slot->lower[side], static_cast<std::uint8_t>(remaining + 1));
            }
            if (cutoff_move != kNoBestMove) {
                slot->best_move[side] = cutoff_move;
            }
        };

        Successor moves[kMaxSuccessors];
        const auto count = generate_successors(pos, moves);
        if (count == 0) {
            store(Outcome::Blocked, kNoBestMove);
            return Outcome::Blocked;
        }

        const Outcome stop = claimant_turn ? Outcome::Won : Outcome::Blocked;
        if (hint < count) {
            const auto child = search(moves[hint].position, remaining - 1, !claimant_turn);
            if (child == Outcome::Budget) {
                return Outcome::Budget;
            }
            if (child == stop) {
                ++best_move_cutoffs;
                store(stop, hint);
                return stop;
            }
        }

        std::uint8_t order[kMaxSuccessors];
        int scores[kMaxSuccessors];
        const unsigned mover = side_to_move(pos);
        const unsigned enemy_occ =
            (pos.occupancy_and_turn >> (16 * (mover ^ 1U))) & kBoardOccupancyMask;
        std::size_t n = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (i == hint) {
                continue;
            }
            order[n] = static_cast<std::uint8_t>(i);
            scores[n] = try_tactical_score(moves[i], mover, enemy_occ, rule_);
            ++n;
        }
        for (std::size_t i = 1; i < n; ++i) {
            const auto idx = order[i];
            const int sc = scores[i];
            std::size_t j = i;
            while (j > 0 && scores[j - 1] < sc) {
                order[j] = order[j - 1];
                scores[j] = scores[j - 1];
                --j;
            }
            order[j] = idx;
            scores[j] = sc;
        }

        for (std::size_t k = 0; k < n; ++k) {
            const auto idx = order[k];
            const auto child = search(moves[idx].position, remaining - 1, !claimant_turn);
            if (child == Outcome::Budget) {
                return Outcome::Budget;
            }
            if (child == stop) {
                store(stop, idx);
                return stop;
            }
        }
        const Outcome all_out = claimant_turn ? Outcome::Blocked : Outcome::Won;
        store(all_out, kNoBestMove);
        return all_out;
    }

    std::vector<Bucket> buckets_;
    const ExactResolvedTable& resolved_;
    const ExactPairTables& pairs_;
    TryRule rule_;
    std::uint64_t budget_ = 0;
};

} // namespace quantum
