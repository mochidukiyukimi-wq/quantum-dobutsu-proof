#pragma once

#include "quantum_dobutsu/board.hpp"

#include <bit>
#include <cstdint>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace quantum {

// Memory-mapped tablebase for fully observed (all 8 pieces collapsed) endgames.
class ResolvedTablebase {
public:
    ResolvedTablebase(const std::string& index_library, const std::string& table_path) {
        index_ = dlopen(index_library.c_str(), RTLD_NOW);
        if (!index_) {
            throw std::runtime_error(dlerror());
        }
        offset_ = reinterpret_cast<OffsetFn>(dlsym(index_, "resolved_offset"));
        auto entries = reinterpret_cast<std::size_t (*)()>(dlsym(index_, "resolved_entries"));
        if (!offset_ || !entries) {
            dlclose(index_);
            throw std::runtime_error("Incompatible resolved index library");
        }

        bytes_ = entries() * sizeof(*values_);
        const int fd = open(table_path.c_str(), O_RDONLY);
        if (fd < 0) {
            dlclose(index_);
            throw std::runtime_error("Cannot open resolved table: " + table_path);
        }
        struct stat info{};
        if (fstat(fd, &info) != 0 || static_cast<std::size_t>(info.st_size) != bytes_) {
            close(fd);
            dlclose(index_);
            throw std::runtime_error("Unexpected resolved table size");
        }

        const auto* mapping = mmap(nullptr, bytes_, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (mapping == MAP_FAILED) {
            dlclose(index_);
            throw std::runtime_error("Cannot mmap resolved table");
        }
        values_ = static_cast<const std::int16_t*>(mapping);
    }

    ResolvedTablebase(const ResolvedTablebase&) = delete;
    ResolvedTablebase& operator=(const ResolvedTablebase&) = delete;

    ~ResolvedTablebase() {
        if (values_ != nullptr) {
            munmap(const_cast<std::int16_t*>(values_), bytes_);
        }
        if (index_ != nullptr) {
            dlclose(index_);
        }
    }

    static bool eligible(const Position& position) {
        const unsigned combined = static_cast<unsigned>(position.candidates[0]) |
                                  (static_cast<unsigned>(position.candidates[1]) << 16);
        return std::popcount(combined) == 8;
    }

    // Positive distance = side-to-move win (plies to capture),
    // negative distance = opponent win, zero = exact draw.
    int distance(const Position& position) const {
        unsigned char pieces[8];
        unsigned status = (position.occupancy_and_turn & kTurnBit) != 0 ? 256U : 0U;
        constexpr unsigned kFirstSlot[] = {6, 2, 4, 0}; // lion, giraffe, elephant, chick

        for (unsigned slot = 0; slot < 8; ++slot) {
            const unsigned role = (position.candidates[slot / 4] >> ((slot % 4) * 4)) & 15U;
            const unsigned index = kFirstSlot[std::countr_zero(role)] + slot / 4;
            const unsigned piece = position.pieces[slot];
            const unsigned square = piece & 15U;
            pieces[index] = static_cast<unsigned char>(
                (piece & kOwnerBit) | (square == kHandSquare ? square : 11U - square));
            if ((piece & kPromotionBit) != 0) {
                status |= 1U << index;
            }
        }

        const int offset = offset_(pieces, status);
        if (offset < 0) {
            return 1;
        }
        const int stored = values_[offset];
        return stored > 0 ? 2 * stored - 1 : 2 * stored;
    }

private:
    using OffsetFn = int (*)(const unsigned char*, unsigned);

    OffsetFn offset_ = nullptr;
    void* index_ = nullptr;
    const std::int16_t* values_ = nullptr;
    std::size_t bytes_ = 0;
};

} // namespace quantum
