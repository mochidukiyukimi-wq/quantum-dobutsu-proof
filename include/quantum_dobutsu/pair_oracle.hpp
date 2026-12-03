#pragma once

#include "quantum_dobutsu/one_pair_index.hpp"
#include "quantum_dobutsu/resolved_tablebase.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace quantum {

// Memory-mapped lookup table for a single two-role ambiguity mask.
class PairOracle {
public:
    static constexpr int kUnresolved = -32768;

    PairOracle(unsigned mask, const char* path, bool verified)
        : index_(mask), verified_(verified) {
        const int fd = open(path, O_RDONLY);
        if (fd < 0) {
            throw std::runtime_error(std::string("Cannot open one-pair table: ") + path);
        }
        struct stat info{};
        const auto bytes = index_.size() * sizeof(*values_);
        if (fstat(fd, &info) != 0 || static_cast<std::uint64_t>(info.st_size) != bytes) {
            close(fd);
            throw std::runtime_error("Unexpected one-pair table size");
        }
        const auto* mapping = mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (mapping == MAP_FAILED) {
            throw std::runtime_error("Cannot mmap one-pair table");
        }
        values_ = static_cast<const std::int16_t*>(mapping);
    }

    ~PairOracle() {
        if (values_ != nullptr) {
            munmap(const_cast<std::int16_t*>(values_), index_.size() * sizeof(*values_));
        }
    }

    PairOracle(const PairOracle&) = delete;
    PairOracle& operator=(const PairOracle&) = delete;

    int lookup(const Position& position) const {
        if (!index_.eligible(position)) {
            return kUnresolved;
        }
        const int id = index_.rank(position);
        if (id < 0) {
            return 1;
        }
        const int value = __atomic_load_n(values_ + id, __ATOMIC_RELAXED);
        if (value == 0) {
            return verified_ ? 0 : kUnresolved;
        }
        return value == kUnresolved ? 0 : value;
    }

private:
    OnePairIndex index_;
    bool verified_ = false;
    const std::int16_t* values_ = nullptr;
};

// Dispatcher over multiple loaded one-pair endgame tables.
class PairTables {
public:
    PairTables() {
        signature_.fill(255);
        for (unsigned masks = 0; masks < 65536; ++masks) {
            unsigned pair = 0;
            unsigned ambiguous = 0;
            bool valid = true;
            for (unsigned slot = 0; slot < 4; ++slot) {
                const unsigned mask = (masks >> (slot * 4)) & 15U;
                if (mask == 0) {
                    valid = false;
                }
                if ((mask & (mask - 1U)) != 0) {
                    if ((pair != 0 && mask != pair) || std::popcount(mask) != 2) {
                        valid = false;
                    }
                    pair = mask;
                    ++ambiguous;
                }
            }
            if (valid && (ambiguous == 0 || ambiguous == 2)) {
                signature_[masks] = static_cast<unsigned char>(pair);
            }
        }
    }

    void add(unsigned mask, const char* path, bool complete) {
        if (mask >= pairs_.size() || pairs_[mask]) {
            throw std::runtime_error("Invalid or duplicate pair mask");
        }
        pairs_[mask] = std::make_unique<PairOracle>(mask, path, complete);
    }

    int lookup(const Position& position) const {
        const unsigned a = signature_[position.candidates[0]];
        const unsigned b = signature_[position.candidates[1]];
        if (a != 0 && b != 0) {
            return PairOracle::kUnresolved;
        }
        const unsigned mask = a | b;
        return (mask < pairs_.size() && pairs_[mask]) ? pairs_[mask]->lookup(position)
                                                      : PairOracle::kUnresolved;
    }

private:
    std::array<std::unique_ptr<PairOracle>, 16> pairs_;
    // Maps each 16-bit origin-group candidate state to 0 (resolved), the shared
    // 2-bit pair mask, or 255 (ineligible).
    std::array<unsigned char, 65536> signature_{};
};

} // namespace quantum
