#include "quantum_dobutsu/resolved_tablebase.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

extern "C" {
unsigned resolved_cohort_maps(unsigned);
unsigned resolved_lion_pairs();
int resolved_decode(unsigned, unsigned, unsigned, unsigned, unsigned char*, unsigned*, unsigned*);
}

namespace {

quantum::Position to_quantum_position(const unsigned char pieces[8], unsigned status) {
    using namespace quantum;

    Position p{};
    // Each group stores its four fully observed roles in this fixed order.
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

int forward_value(const quantum::Position& position, const quantum::ResolvedTablebase& table) {
    using namespace quantum;

    if (has_winning_capture(position)) {
        return 1;
    }
    Successor moves[kMaxSuccessors];
    const auto size = generate_successors(position, moves);
    unsigned quickest_win = 0;
    unsigned longest_loss = 0;
    bool can_draw = (size == 0);

    for (std::size_t i = 0; i < size; ++i) {
        if (moves[i].wins) {
            throw std::logic_error("Immediate capture check failed");
        }
        const int child = table.signed_plies_to_capture(moves[i].position);
        if (child < 0) {
            const unsigned win_plies = static_cast<unsigned>(1 - child);
            if (quickest_win == 0 || win_plies < quickest_win) {
                quickest_win = win_plies;
            }
        } else if (child == 0) {
            can_draw = true;
        } else {
            longest_loss = std::max(longest_loss, static_cast<unsigned>(1 + child));
        }
    }

    if (quickest_win != 0) {
        return static_cast<int>(quickest_win);
    }
    return can_draw ? 0 : -static_cast<int>(longest_loss);
}

} // namespace

int main(int argc, char** argv) {
    using namespace quantum;

    if (argc != 5) {
        std::cerr << "Usage: verify_resolved INDEX TABLE THREADS STRIDE\n";
        return 2;
    }

    initialize_tables();
    const ResolvedTablebase table(argv[1], argv[2]);
    const unsigned threads = static_cast<unsigned>(std::stoul(argv[3]));
    const unsigned stride = static_cast<unsigned>(std::stoul(argv[4]));
    if (threads == 0 || stride == 0) {
        throw std::runtime_error("Positive threads and stride required");
    }

    const unsigned lions = resolved_lion_pairs();
    std::atomic<unsigned> next_chunk{0};
    std::atomic<unsigned> errors{0};
    std::atomic<std::uint64_t> checked{0};

    auto verify = [&] {
        std::uint64_t local_count = 0;
        for (;;) {
            const unsigned chunk = next_chunk.fetch_add(1);
            if (chunk >= 64 * 63 * lions || errors.load() != 0) {
                break;
            }
            const unsigned ownership = chunk / (63 * lions);
            const unsigned cohort = (chunk / lions) % 63;
            const unsigned lion = chunk % lions;

            for (unsigned map = (chunk * 2654435761U) % stride; map < resolved_cohort_maps(cohort);
                 map += stride) {
                unsigned char pieces[8];
                unsigned status = 0;
                unsigned offset = 0;
                if (resolved_decode(ownership, cohort, lion, map, pieces, &status, &offset) == 0) {
                    break;
                }
                const auto position = to_quantum_position(pieces, status);
                const int value = table.signed_plies_to_capture(position);
                const int expected = forward_value(position, table);
                if (value != expected) {
                    if (errors.fetch_add(1) == 0) {
                        std::cerr << "Mismatch ownership=" << ownership << " cohort=" << cohort
                                  << " lion=" << lion << " map=" << map << " offset=" << offset
                                  << " value=" << value << " expected=" << expected << '\n';
                    }
                    break;
                }
                ++local_count;
            }
        }
        checked.fetch_add(local_count);
    };

    std::vector<std::thread> workers;
    workers.reserve(threads);
    for (unsigned i = 0; i < threads; ++i) {
        workers.emplace_back(verify);
    }
    for (auto& worker : workers) {
        worker.join();
    }

    std::cout << "checked=" << checked << " errors=" << errors << " stride=" << stride << '\n';
    return (errors.load() != 0 || checked.load() == 0) ? 1 : 0;
}
