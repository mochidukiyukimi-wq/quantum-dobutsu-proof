#pragma once

#include "quantum_dobutsu/one_pair_index.hpp"
#include "quantum_dobutsu/resolved_tablebase.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace quantum {

// Memory-mapped lookup table for a single two-role ambiguity mask.
class PairOracle {
public:
    PairOracle(unsigned ambiguous_role_mask, const char* table_path, bool is_complete_table)
        : index_(ambiguous_role_mask), is_complete_table_(is_complete_table) {
        const int fd = open(table_path, O_RDONLY);
        if (fd < 0) {
            throw std::runtime_error(std::string("Cannot open one-pair table: ") + table_path);
        }
        struct stat file_stat{};
        const auto expected_bytes = index_.size() * sizeof(*distances_);
        if (fstat(fd, &file_stat) != 0 ||
            static_cast<std::uint64_t>(file_stat.st_size) != expected_bytes) {
            close(fd);
            throw std::runtime_error("Unexpected one-pair table size");
        }
        const auto* mapping = mmap(nullptr, expected_bytes, PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (mapping == MAP_FAILED) {
            throw std::runtime_error("Cannot mmap one-pair table");
        }
        distances_ = static_cast<const std::int16_t*>(mapping);
    }

    ~PairOracle() {
        if (distances_ != nullptr) {
            munmap(const_cast<std::int16_t*>(distances_), index_.size() * sizeof(*distances_));
        }
    }

    PairOracle(const PairOracle&) = delete;
    PairOracle& operator=(const PairOracle&) = delete;

    // Signed plies to capture (>0 win, <0 loss, 0 draw), or std::nullopt if ineligible/unsolved.
    std::optional<int> lookup_signed_plies(const Position& position) const {
        if (!index_.eligible(position)) {
            return std::nullopt;
        }
        const int state_id = index_.rank(position);
        if (state_id < 0) {
            return 1;
        }
        const int raw_entry = __atomic_load_n(distances_ + state_id, __ATOMIC_RELAXED);
        if (raw_entry == 0) {
            return is_complete_table_ ? std::optional<int>{0} : std::nullopt;
        }
        return raw_entry == kDrawFileCode ? 0 : raw_entry;
    }

private:
    static constexpr int kDrawFileCode = -32768;

    OnePairIndex index_;
    bool is_complete_table_ = false;
    const std::int16_t* distances_ = nullptr;
};

// Dispatcher over multiple loaded one-pair endgame tables.
class PairTables {
public:
    PairTables() {
        constexpr unsigned char kIneligibleGroup = 255;
        group_pair_signature_.fill(kIneligibleGroup);

        for (unsigned packed_group = 0; packed_group < 65536; ++packed_group) {
            unsigned shared_pair_mask = 0;
            unsigned ambiguous_piece_count = 0;
            bool is_valid_shape = true;
            for (unsigned slot = 0; slot < kPiecesPerOrigin; ++slot) {
                const unsigned role_mask = (packed_group >> (slot * 4)) & kAllRolesMask;
                if (role_mask == 0) {
                    is_valid_shape = false;
                }
                if ((role_mask & (role_mask - 1U)) != 0) {
                    if ((shared_pair_mask != 0 && role_mask != shared_pair_mask) ||
                        std::popcount(role_mask) != 2) {
                        is_valid_shape = false;
                    }
                    shared_pair_mask = role_mask;
                    ++ambiguous_piece_count;
                }
            }
            if (is_valid_shape && (ambiguous_piece_count == 0 || ambiguous_piece_count == 2)) {
                group_pair_signature_[packed_group] = static_cast<unsigned char>(shared_pair_mask);
            }
        }
    }

    void add(unsigned ambiguous_role_mask, const char* table_path, bool is_complete_table) {
        if (ambiguous_role_mask >= oracles_by_mask_.size() ||
            oracles_by_mask_[ambiguous_role_mask]) {
            throw std::runtime_error("Invalid or duplicate pair mask");
        }
        oracles_by_mask_[ambiguous_role_mask] =
            std::make_unique<PairOracle>(ambiguous_role_mask, table_path, is_complete_table);
    }

    std::optional<int> lookup_signed_plies(const Position& position) const {
        const unsigned group0_pair = group_pair_signature_[position.candidates[0]];
        const unsigned group1_pair = group_pair_signature_[position.candidates[1]];
        if (group0_pair != 0 && group1_pair != 0) {
            return std::nullopt;
        }
        const unsigned active_pair_mask = group0_pair | group1_pair;
        if (active_pair_mask >= oracles_by_mask_.size() || !oracles_by_mask_[active_pair_mask]) {
            return std::nullopt;
        }
        return oracles_by_mask_[active_pair_mask]->lookup_signed_plies(position);
    }

private:
    std::array<std::unique_ptr<PairOracle>, 16> oracles_by_mask_;
    // Maps each 16-bit origin-group candidate state to 0 (fully resolved),
    // the shared 2-bit pair mask, or 255 (ineligible).
    std::array<unsigned char, 65536> group_pair_signature_{};
};

} // namespace quantum
