#pragma once

#include "quantum_dobutsu/board.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdlib>
#include <immintrin.h>
#include <stdexcept>
#include <vector>

namespace quantum {

// Bijective dense indexing for one-pair quantum endgames, where exactly two
// pieces share a two-role ambiguity mask and all remaining six pieces are resolved.
//
// When the lion is ambiguous (mask has bit 0), both candidates and the opposing
// lion must be on the board and form the anchor triple. Otherwise the two certain
// lions form the anchor pair. Remaining tokens of each role are ranked as unordered
// board sets plus hand ownership counts.
class OnePairIndex {
public:
    explicit OnePairIndex(unsigned pair)
        : pair_(pair), cohort_count_((pair & 1U) != 0 ? 18U : 36U), royal_((pair & 1U) != 0) {
        if (pair >= 16 || std::popcount(pair) != 2) {
            throw std::runtime_error("Expected a two-role ambiguity mask");
        }

        const unsigned first = pair & (~pair + 1U);
        roles_[0] = pair;
        roles_[1] = 14U ^ pair;
        roles_[2] = first;
        roles_[3] = pair ^ first;

        if (royal_) {
            const unsigned others = 15U ^ pair;
            roles_[0] = others & (~others + 1U);
            roles_[1] = others ^ roles_[0];
            roles_[2] = pair ^ 1U;
            roles_[3] = 0;
            capacities_[3] = 0;
            slots_ = {{{2, 5}, {3, 6}, {4, 4}, {0, 0}}};
            template_.candidates[0] = static_cast<std::uint16_t>(pair | (pair << 4));
        }

        for (unsigned g = 0; g < 4; ++g) {
            role_group_[roles_[g]] = g;
            for (unsigned i = 0; i < capacities_[g]; ++i) {
                const unsigned slot = slots_[g][i];
                template_.candidates[slot / 4] |=
                    static_cast<std::uint16_t>(roles_[g] << ((slot % 4) * 4));
            }
        }
        template_.candidates[1] |= static_cast<std::uint16_t>(1U << 12);
        if (!royal_) {
            template_.candidates[0] |= static_cast<std::uint16_t>(1U << 12);
        }

        unsigned count[3]{};
        for (unsigned bits = 0; bits < 4096; ++bits) {
            const unsigned k = static_cast<unsigned>(std::popcount(bits));
            if (k <= 2) {
                combination_rank_[bits] = static_cast<unsigned short>(count[k]);
                combination_[k][count[k]++] = static_cast<unsigned short>(bits);
            }
        }

        for (auto& row : lion_ids_) {
            row.fill(-1);
        }
        unsigned anchor_count = 0;
        for (unsigned a = 0; a < 12; ++a) {
            reflected_square_[0][a] = a;
            reflected_square_[1][a] = 3 * (a / 3) + 2 - a % 3;
            for (unsigned b = 0; b < 12; ++b) {
                if (a % 3 == 2 || (a % 3 == 1 && b % 3 == 0)) {
                    continue;
                }
                if (std::abs(static_cast<int>(a % 3) - static_cast<int>(b % 3)) <= 1 &&
                    std::abs(static_cast<int>(a / 3) - static_cast<int>(b / 3)) <= 1) {
                    continue;
                }
                anchors_[anchor_count] = {a, b};
                lion_ids_[a][b] = static_cast<int>(anchor_count++);
            }
        }
        assert(anchor_count == 40);

        if (royal_) {
            const auto& mirror = reflected_square_[1];
            for (unsigned a = 0; a < 12; ++a) {
                for (unsigned b = a + 1; b < 12; ++b) {
                    for (unsigned enemy = 0; enemy < 12; ++enemy) {
                        if (enemy == a || enemy == b) {
                            continue;
                        }
                        const unsigned reflected_a = std::min(mirror[a], mirror[b]);
                        const unsigned reflected_b = std::max(mirror[a], mirror[b]);
                        const unsigned ordinary = (a * 12 + b) * 12 + enemy;
                        const unsigned reflected =
                            (reflected_a * 12 + reflected_b) * 12 + mirror[enemy];
                        if (ordinary > reflected) {
                            continue;
                        }
                        const unsigned id = static_cast<unsigned>(triples_.size());
                        triples_.push_back({a, b, enemy});
                        if (ordinary != reflected) {
                            triple_code_[reflected] = 2 * id + 1;
                        }
                        triple_code_[ordinary] = 2 * id;
                    }
                }
            }
        }

        for (unsigned c = 0; c < cohort_count_; ++c) {
            auto& cohort = cohorts_[c];
            unsigned digits = c;
            unsigned available = royal_ ? 9U : 10U;
            unsigned size = 1;
            for (unsigned g = 0; g < 4; ++g) {
                const unsigned k = digits % (capacities_[g] + 1);
                digits /= capacities_[g] + 1;
                cohort.present[g] = k;
                const unsigned owners_and_promotions = 1U << (k * (1U + (roles_[g] == 8U ? 1U : 0U)));
                cohort.radix[g] =
                    choose(available, k) * owners_and_promotions * (1 + capacities_[g] - k);
                size *= cohort.radix[g];
                available -= k;
            }
            cohort.offset = stride_;
            cohort.size = size;
            stride_ += size;
        }
    }

    std::uint64_t size() const {
        return static_cast<std::uint64_t>(stride_) * (royal_ ? 2 * triples_.size() : anchors_.size());
    }

    unsigned pair() const { return pair_; }

    bool eligible(const Position& position) const {
        unsigned ambiguous = 0;
        for (unsigned slot = 0; slot < 8; ++slot) {
            const unsigned mask = (position.candidates[slot / 4] >> (4 * (slot % 4))) & 15U;
            if ((mask & (mask - 1U)) != 0) {
                if (mask != pair_) {
                    return false;
                }
                ++ambiguous;
            }
        }
        return ambiguous == 2;
    }

    // Returns -1 when opposing lions are adjacent (immediate winning capture).
    int rank(const Position& position) const {
        const unsigned mover = (position.occupancy_and_turn & kTurnBit) != 0 ? 1U : 0U;
        unsigned turn = mover;
        unsigned lions[3]{};
        unsigned tokens[6]{};
        unsigned groups[6]{};
        unsigned used = 0;
        unsigned candidates = 0;

        for (unsigned slot = 0; slot < 8; ++slot) {
            const unsigned mask = (position.candidates[slot / 4] >> (4 * (slot % 4))) & 15U;
            const unsigned piece = position.pieces[slot];
            if (royal_ && mask == pair_) {
                lions[candidates++] = piece & 15U;
                turn = (piece & kOwnerBit) != 0 ? 1U : 0U;
            } else if (mask == 1U) {
                const unsigned index =
                    royal_ ? 2U : ((((piece & kOwnerBit) != 0) ? 1U : 0U) ^ turn);
                lions[index] = piece & 15U;
            } else {
                tokens[used] = piece;
                groups[used++] = role_group_[mask];
            }
        }

        if (turn != 0) {
            for (unsigned i = 0; i < (royal_ ? 3U : 2U); ++i) {
                lions[i] = 11U - lions[i];
            }
        }

        bool reflect = false;
        unsigned anchor = 0;
        if (royal_) {
            if (lions[1] < lions[0]) {
                std::swap(lions[0], lions[1]);
            }
            const unsigned code = triple_code_[(lions[0] * 12 + lions[1]) * 12 + lions[2]];
            reflect = (code & 1U) != 0;
            anchor = code / 2 + (turn ^ mover) * static_cast<unsigned>(triples_.size());
        } else {
            reflect = lions[0] % 3 == 2 || (lions[0] % 3 == 1 && lions[1] % 3 == 0);
            const auto& t = reflected_square_[reflect ? 1 : 0];
            const int id = lion_ids_[t[lions[0]]][t[lions[1]]];
            if (id < 0) {
                return -1;
            }
            anchor = static_cast<unsigned>(id);
        }

        const auto& transform = reflected_square_[reflect ? 1 : 0];
        const unsigned a = transform[lions[0]];
        const unsigned b = transform[lions[1]];
        unsigned squares[4]{};
        unsigned hand_enemies[4]{};
        unsigned enemies = 0;
        unsigned promoted = 0;

        for (unsigned i = 0; i < used; ++i) {
            const unsigned piece = tokens[i];
            const unsigned group = groups[i];
            const unsigned sq = piece & 15U;
            const unsigned enemy = (((piece & kOwnerBit) != 0) ? 1U : 0U) ^ turn;
            if (sq == kHandSquare) {
                hand_enemies[group] += enemy;
            } else {
                const unsigned bit = 1U << transform[turn != 0 ? 11U - sq : sq];
                squares[group] |= bit;
                if (enemy != 0) {
                    enemies |= bit;
                }
                if ((piece & kPromotionBit) != 0) {
                    promoted |= bit;
                }
            }
        }

        const unsigned c = static_cast<unsigned>(std::popcount(squares[0])) +
                           3U * static_cast<unsigned>(std::popcount(squares[1])) +
                           9U * static_cast<unsigned>(std::popcount(squares[2])) +
                           18U * static_cast<unsigned>(std::popcount(squares[3]));
        const auto& cohort = cohorts_[c];
        unsigned available = kBoardMask ^ (1U << a) ^ (1U << b);
        if (royal_) {
            available ^= 1U << transform[lions[2]];
        }

        unsigned ordinal = 0;
        for (unsigned g = 0; g < 4; ++g) {
            const unsigned set = squares[g];
            const unsigned k = cohort.present[g];
            unsigned digit = combination_rank_[extract(set, available)];
            digit = (digit << k) | extract(enemies, set);
            if (roles_[g] == 8U) {
                digit = (digit << k) | extract(promoted, set);
            }
            digit = digit * (1 + capacities_[g] - k) + hand_enemies[g];
            ordinal = ordinal * cohort.radix[g] + digit;
            available ^= set;
        }
        return static_cast<int>(anchor * stride_ + cohort.offset + ordinal);
    }

    Position decode(unsigned id) const {
        Position p = template_;
        unsigned available = kBoardMask;
        const unsigned anchor = id / stride_;

        if (royal_) {
            const auto& sq = triples_[anchor % triples_.size()];
            p.pieces[0] = static_cast<std::uint8_t>(sq[0]);
            p.pieces[1] = static_cast<std::uint8_t>(sq[1]);
            p.pieces[7] = static_cast<std::uint8_t>(sq[2] | kOwnerBit);
            p.occupancy_and_turn = (1U << sq[0]) | (1U << sq[1]) | (1U << (16 + sq[2]));
            if (anchor >= triples_.size()) {
                p.occupancy_and_turn |= kTurnBit;
            }
            available ^= (1U << sq[0]) | (1U << sq[1]) | (1U << sq[2]);
        } else {
            const auto& sq = anchors_[anchor];
            p.pieces[3] = static_cast<std::uint8_t>(sq[0]);
            p.pieces[7] = static_cast<std::uint8_t>(sq[1] | kOwnerBit);
            p.occupancy_and_turn = (1U << sq[0]) | (1U << (16 + sq[1]));
            available ^= (1U << sq[0]) | (1U << sq[1]);
        }

        unsigned ordinal = id % stride_;
        unsigned c = 0;
        while (c + 1 < cohort_count_ && cohorts_[c + 1].offset <= ordinal) {
            ++c;
        }
        const auto& cohort = cohorts_[c];
        ordinal -= cohort.offset;

        unsigned digits[4]{};
        for (int g = 3; g >= 0; --g) {
            digits[g] = ordinal % cohort.radix[g];
            ordinal /= cohort.radix[g];
        }

        for (unsigned g = 0; g < 4; ++g) {
            unsigned digit = digits[g];
            const unsigned k = cohort.present[g];
            const unsigned hand_radix = 1 + capacities_[g] - k;
            const unsigned hand_enemies = digit % hand_radix;
            digit /= hand_radix;

            const unsigned mask = (1U << k) - 1U;
            unsigned promoted = 0;
            if (roles_[g] == 8U) {
                promoted = digit & mask;
                digit >>= k;
            }
            const unsigned enemies = digit & mask;
            unsigned squares = deposit(combination_[k][digit >> k], available);
            available ^= squares;

            for (unsigned i = 0; i < capacities_[g]; ++i) {
                unsigned piece = 0;
                if (i >= k) {
                    piece = kHandSquare | ((i - k < hand_enemies) ? kOwnerBit : 0U);
                } else {
                    piece = static_cast<unsigned>(std::countr_zero(squares)) |
                            (((enemies & (1U << i)) != 0) ? kOwnerBit : 0U);
                    squares &= squares - 1U;
                    p.occupancy_and_turn |= 1U << piece;
                    if ((promoted & (1U << i)) != 0) {
                        piece |= kPromotionBit;
                    }
                }
                p.pieces[slots_[g][i]] = static_cast<std::uint8_t>(piece);
            }
        }
        return p;
    }

private:
    struct Cohort {
        unsigned offset = 0;
        unsigned size = 0;
        std::array<unsigned, 4> present{};
        std::array<unsigned, 4> radix{};
    };

    static unsigned extract(unsigned value, unsigned mask) {
#ifdef __BMI2__
        return _pext_u32(value, mask);
#else
        unsigned result = 0;
        unsigned bit = 1;
        while (mask != 0) {
            const unsigned lowest = mask & (~mask + 1U);
            if ((value & lowest) != 0) {
                result |= bit;
            }
            mask ^= lowest;
            bit <<= 1;
        }
        return result;
#endif
    }

    static unsigned deposit(unsigned value, unsigned mask) {
#ifdef __BMI2__
        return _pdep_u32(value, mask);
#else
        unsigned result = 0;
        while (mask != 0) {
            const unsigned lowest = mask & (~mask + 1U);
            if ((value & 1U) != 0) {
                result |= lowest;
            }
            mask ^= lowest;
            value >>= 1;
        }
        return result;
#endif
    }

    static unsigned choose(unsigned n, unsigned k) {
        return k == 0 ? 1 : (k == 1 ? n : n * (n - 1) / 2);
    }

    std::array<unsigned, 4> capacities_{2, 2, 1, 1};
    std::array<std::array<unsigned, 2>, 4> slots_{{{{0, 1}}, {{2, 6}}, {{4, 4}}, {{5, 5}}}};
    unsigned pair_ = 0;
    unsigned cohort_count_ = 0;
    bool royal_ = false;
    unsigned roles_[4]{};
    unsigned role_group_[16]{};
    unsigned stride_ = 0;
    std::array<Cohort, 36> cohorts_{};
    std::array<unsigned short, 4096> combination_rank_{};
    std::array<std::array<unsigned short, 66>, 3> combination_{};
    std::array<std::array<int, 12>, 12> lion_ids_{};
    std::array<std::array<unsigned, 2>, 40> anchors_{};
    std::vector<std::array<unsigned, 3>> triples_;
    std::array<unsigned, 1728> triple_code_{};
    std::array<std::array<unsigned, 12>, 2> reflected_square_{};
    Position template_{};
};

} // namespace quantum
