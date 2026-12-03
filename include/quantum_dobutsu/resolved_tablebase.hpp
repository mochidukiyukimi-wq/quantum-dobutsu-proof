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
    ResolvedTablebase(const std::string& index_library_path, const std::string& table_path) {
        index_library_ = dlopen(index_library_path.c_str(), RTLD_NOW);
        if (!index_library_) {
            throw std::runtime_error(dlerror());
        }
        compute_offset_ = reinterpret_cast<OffsetFn>(dlsym(index_library_, "resolved_offset"));
        auto entry_count_fn =
            reinterpret_cast<std::size_t (*)()>(dlsym(index_library_, "resolved_entries"));
        if (!compute_offset_ || !entry_count_fn) {
            dlclose(index_library_);
            throw std::runtime_error("Incompatible resolved index library");
        }

        mapped_bytes_ = entry_count_fn() * sizeof(*distances_);
        const int fd = open(table_path.c_str(), O_RDONLY);
        if (fd < 0) {
            dlclose(index_library_);
            throw std::runtime_error("Cannot open resolved table: " + table_path);
        }
        struct stat file_stat{};
        if (fstat(fd, &file_stat) != 0 || static_cast<std::size_t>(file_stat.st_size) != mapped_bytes_) {
            close(fd);
            dlclose(index_library_);
            throw std::runtime_error("Unexpected resolved table size");
        }

        const auto* mapping = mmap(nullptr, mapped_bytes_, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (mapping == MAP_FAILED) {
            dlclose(index_library_);
            throw std::runtime_error("Cannot mmap resolved table");
        }
        distances_ = static_cast<const std::int16_t*>(mapping);
    }

    ResolvedTablebase(const ResolvedTablebase&) = delete;
    ResolvedTablebase& operator=(const ResolvedTablebase&) = delete;

    ~ResolvedTablebase() {
        if (distances_ != nullptr) {
            munmap(const_cast<std::int16_t*>(distances_), mapped_bytes_);
        }
        if (index_library_ != nullptr) {
            dlclose(index_library_);
        }
    }

    static bool eligible(const Position& position) {
        const unsigned all_candidate_bits =
            static_cast<unsigned>(position.candidates[0]) |
            (static_cast<unsigned>(position.candidates[1]) << 16);
        return std::popcount(all_candidate_bits) == static_cast<int>(kTotalPieces);
    }

    // Signed plies to capture from the side-to-move's perspective:
    //   > 0 : forced win in this many plies
    //   < 0 : forced loss in abs(value) plies
    //     0 : exact draw
    int signed_plies_to_capture(const Position& position) const {
        unsigned char classical_pieces[kTotalPieces];
        unsigned status_flags = side_to_move(position) != 0 ? 256U : 0U;
        // Maps role bit index {lion=0, giraffe=1, elephant=2, chick=3} to dobutsu piece slots.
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

        const int table_offset = compute_offset_(classical_pieces, status_flags);
        if (table_offset < 0) {
            return 1;
        }
        const int stored_moves = distances_[table_offset];
        return stored_moves > 0 ? (2 * stored_moves - 1) : (2 * stored_moves);
    }

private:
    using OffsetFn = int (*)(const unsigned char*, unsigned);

    OffsetFn compute_offset_ = nullptr;
    void* index_library_ = nullptr;
    const std::int16_t* distances_ = nullptr;
    std::size_t mapped_bytes_ = 0;
};

} // namespace quantum
