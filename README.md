# Quantum Dobutsu Shogi Proof

Exact computer proofs that the initial position of Quantum Dobutsu Shogi (3×4 board, unlimited plies, draw on second repetition) is a **first-player win** across all three try-rule variants—**no try rule**, **certain-lion try**, and **candidate-lion try**—together with the **exact shortest forced-win ply counts (exact DTM)** from the initial position. Implemented in C++20.

## Results

All three variants are first-player wins opening with `B3→B2` (capturing the opposing center piece). Each standalone proof has zero cycles, achieves the exact minimum forced-win ply count, and is verified independently against explicit 24-permutation quantum rules (`--explicit-assignments`):

| Rule variant | Winner | Exact shortest plies | Non-terminal states | Checked edges | Capture / Try leaves | Standalone proof |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| **No try** (capture only) | First (`B3→B2`) | **37** | 117,957 | 569,947 | 437,575 / 0 | [first-win.qproof](proofs/first-win.qproof) (61,839 B) |
| **Certain-lion try** | First (`B3→B2`) | **30** | 65,826 | 347,636 | 207,897 / 67,247 | [try-certain-first-win.qproof](proofs/try-certain-first-win.qproof) (34,061 B) |
| **Candidate-lion try** | First (`B3→B2`) | **30** | 64,566 | 341,232 | 196,651 / 73,333 | [try-candidate-first-win.qproof](proofs/try-candidate-first-win.qproof) (33,419 B) |

Each ply is one half-move (one player's move). A position with an already-completed try win at turn start has distance 0, an immediate lion capture has distance 1, and a safe try move that survives the opponent's reply has distance 2. Thus both try-rule variants terminate in an even number of plies (30: First's 29th ply advances a certain lion to the farthest rank, and after Second's 30th ply it survives into First's turn).

Lower bounds matching each upper bound (`36` plies blocked for no-try; `29` plies blocked for both certain-lion try and candidate-lion try) were proven by exact bounded search, and the 29-ply defender blocking strategy for certain-lion try (`184,061,098` defender replies, `233,019,216` visited states) was additionally exported and independently verified with `verify_lower_proof` (using `AssignmentVerifier`).

SHA-256 checksums:
- `proofs/first-win.qproof`: `61583793c89466c5bdb7a68d9b0cd0eaf1a0059f95ccaeb9acdb182a1dbdeda1`
- `proofs/try-certain-first-win.qproof`: `5859106b8a9ea11a414094407d83be3283e8268677491544bc2b99823ff7b6e5`
- `proofs/try-candidate-first-win.qproof`: `a77215ea681a451006e539f3e73f3735150ead69cbfb683eb9bd94628dd93bff`

## Rules

These proofs assume the following 3×4 Quantum Dobutsu Shogi ruleset (applying [Quantum Shogi detailed rules (2025-10-31)](https://na2hiro.hatenablog.com/entry/2025/10/31/%E9%87%8F%E5%AD%90%E5%B0%86%E6%A3%8B%E3%81%AE%E3%83%AB%E3%83%BC%E3%83%AB%E8%A9%B3%E8%A7%A3) to the 3×4 board):

- **Pieces & superposition**: Each side starts with 4 pieces whose roles are a bijection onto `{lion, giraffe, elephant, chick}` within their original side. Captured pieces change owner but retain their original side's bijection constraint.
- **Movement & promotion**: Standard Dobutsu Shogi steps (lion: 8 neighbors; giraffe: 4 orthogonal; elephant: 4 diagonal; chick: 1 forward; hen: 6 directions excluding rear diagonals). A piece may promote to a hen on moves entering or leaving the opponent's farthest rank (collapsing it to a chick); moving unpromoted into or dropping onto the farthest rank eliminates the chick candidate. Drops cannot promote. Two-chicks-on-same-file is allowed.
- **Capture resolution**: Move legality and constraint propagation for the moving piece are applied **before** resolving the capture. If the captured piece is collapsed to a lion after that update, the mover wins immediately; otherwise the lion candidate is removed from the captured piece and it enters the mover's hand (unpromoted).
- **Try rule variants** (evaluated at the start of a player's turn, i.e., after surviving the opponent's reply):
  - **No try**: only capturing a certain lion wins.
  - **Certain-lion try**: having a piece collapsed to a lion (`roles == {lion}`) on the opponent's farthest rank at the start of one's turn wins immediately.
  - **Candidate-lion try**: having any piece retaining the lion candidate (`lion ∈ roles`) on the opponent's farthest rank at the start of one's turn wins immediately.
- **Draw**: No ply limit. A game is drawn immediately upon the **second occurrence** of an identical position (board, hands, owners, promotions, per-origin candidate masks, and side to move; mirror reflections are not treated as repetitions) or when the side to move has no legal moves.

## Proof Architecture

1. **Compact board & exact quantum rules** ([board.hpp](include/quantum_dobutsu/board.hpp), [board.cpp](src/board.cpp))
   A position occupies 16 bytes. Move generation uses bitmasks and table-driven bijection closure over each origin group's 4-piece candidate masks. Canonicalization folds turn orientation, horizontal reflection, and origin-independent animal blocks disconnected from the lion (`strategy_key`).
2. **Exact-DTM retrograde endgame tablebases** ([resolved_exact_dtm.cpp](apps/resolved_exact_dtm.cpp), [pair_table_dtm.cpp](apps/pair_table_dtm.cpp), [exact_dtm.hpp](include/quantum_dobutsu/exact_dtm.hpp))
   Because candidate sets only shrink, ambiguity $Q(s) = \sum_{i=1}^8 (|C_i(s)| - 1)$ is monotonically non-increasing. The fully resolved layer ($Q=0$, ~249M reachable try-rule / ~475M no-try states) and all six one-pair ambiguous tables ($Q=2$, masks `3, 5, 6, 9, 10, 12`, ~3.71B states total) are solved directly in exact plies (`int16_t` per state, ~7.6 GB total) via a lock-free single-pass forward wavefront solver, and independently checked for zero Bellman-equation violations.
3. **Exact bounded AND/OR search** ([exact_dtm.hpp](include/quantum_dobutsu/exact_dtm.hpp), [prove_exact_bounds.cpp](apps/prove_exact_bounds.cpp))
   Iterative-deepening bounded AND/OR search from the initial position ($Q=24$) into the $Q \le 2$ exact-DTM tables using an $O(1)$ pair-mask dispatcher, 2-way transposition table with 1-byte best-move hints, and lazy move ordering. Proves both the exact shortest winning horizon $H = N$ and that $H = N - 1$ is blocked.
4. **Standalone optimal certificates & independent verification** ([capture_proof.hpp](include/quantum_dobutsu/capture_proof.hpp), [lower_proof.hpp](include/quantum_dobutsu/lower_proof.hpp), [export_optimal_proof.cpp](apps/export_optimal_proof.cpp), [assignment_verifier.hpp](include/quantum_dobutsu/assignment_verifier.hpp))
   Each winning strategy is expanded all the way to forced lion captures or try wins so it can be verified without any endgame tablebase. An independent rule engine (`AssignmentVerifier`) enumerating all 24 explicit permutations per origin group cross-checks both upper-bound winning proofs (`verify_capture_proof`, `verify_try_proof`) and lower-bound blocking proofs (`verify_lower_proof`).

## Build & Verify

Requires CMake 3.20+ and a C++20 compiler (Linux/WSL recommended for full tablebase tools; `verify_capture_proof`, `verify_try_proof`, `verify_lower_proof`, and `core_tests` are portable).

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Verify all three standalone optimal proofs directly (no tablebase required, < 1 second each on a single core):

```bash
./build/verify_capture_proof proofs/first-win.qproof 24 --explicit-assignments
./build/verify_try_proof proofs/try-certain-first-win.qproof 24 --explicit-assignments
./build/verify_try_proof proofs/try-candidate-first-win.qproof 24 --explicit-assignments
```

## Full Reproduction

To rebuild the exact-DTM $Q=0$ and $Q=2$ tablebases, verify exact ply bounds, and export a standalone optimal proof from scratch (using pinned `clausecker/dobutsu` revision `dfcf133355c80ccc85ae61b9c8ed864b316ac809` for the $Q=0$ index library):

```bash
# 1. Build Q=0 try-rule index library (libtry_index.so) and exact-DTM Q=0 tablebase (example: certain-lion try)
python3 tools/resolved/build_try_tablebase.py "$REFERENCE" build/resolved "$PWD/tools/resolved/index_bridge.c"
./build/resolved_exact_dtm certain build/resolved/libtry_index.so build/resolved/try-resolved-exact.tb 16 solve
./build/resolved_exact_dtm certain build/resolved/libtry_index.so build/resolved/try-resolved-exact.tb 16 verify

# 2. Build and verify all six Q=2 exact-DTM tables
for mask in 3 5 6 9 10 12; do
    ./build/pair_table_dtm certain "$mask" build/resolved/libtry_index.so build/resolved/try-resolved-exact.tb "build/resolved/pair-$mask-certain-dtm.tb" 16 solve
    ./build/pair_table_dtm certain "$mask" build/resolved/libtry_index.so build/resolved/try-resolved-exact.tb "build/resolved/pair-$mask-certain-dtm.tb" 16 verify
done

# 3. Prove exact lower and upper ply bounds (START_H=24, END_H=30, BUDGET=0 unlimited)
./build/prove_exact_bounds certain \
    build/resolved/libtry_index.so build/resolved/try-resolved-exact.tb 28 24 30 0 \
    3 build/resolved/pair-3-certain-dtm.tb 5 build/resolved/pair-5-certain-dtm.tb \
    6 build/resolved/pair-6-certain-dtm.tb 9 build/resolved/pair-9-certain-dtm.tb \
    10 build/resolved/pair-10-certain-dtm.tb 12 build/resolved/pair-12-certain-dtm.tb

# 4. Export standalone optimal proof and verify independently
./build/export_optimal_proof win certain 30 \
    build/resolved/libtry_index.so build/resolved/try-resolved-exact.tb 28 \
    proofs/try-certain-first-win.qproof \
    3 build/resolved/pair-3-certain-dtm.tb 5 build/resolved/pair-5-certain-dtm.tb \
    6 build/resolved/pair-6-certain-dtm.tb 9 build/resolved/pair-9-certain-dtm.tb \
    10 build/resolved/pair-10-certain-dtm.tb 12 build/resolved/pair-12-certain-dtm.tb

./build/verify_try_proof proofs/try-certain-first-win.qproof 24 --explicit-assignments
```

Replace `certain` with `candidate` to reproduce the candidate-lion try variant (reusing `libtry_index.so`, `try-resolved-exact.tb`, and masks `6, 10, 12`). For the no-try (`none`) variant, build the no-try index library (`libresolved_index.so`) with `python3 tools/resolved/build_tablebase.py "$REFERENCE" build/resolved` and pass `none` with `build/resolved/libresolved_index.so` to `resolved_exact_dtm`, `pair_table_dtm`, `prove_exact_bounds`, and `export_optimal_proof`.

## Layout

- `include/quantum_dobutsu/` — Board rules, independent verifier, tablebase/index readers, WDL opening search, exact-DTM search (`exact_dtm.hpp`), and upper/lower proof verifiers (`capture_proof.hpp`, `lower_proof.hpp`).
- `src/board.cpp` — Bitboard move generation, quantum constraint closure, and symmetry canonicalization.
- `apps/` — CLI tools for exact-DTM tablebases (`resolved_exact_dtm`, `pair_table_dtm`), exact bound proofs and exports (`prove_exact_bounds`, `export_optimal_proof`), WDL proofs (`pair_table`, `prove_opening`, `export_capture_proof`, `pair_table_try`, `prove_try_opening`, `export_try_proof`), and standalone verifiers (`verify_capture_proof`, `verify_try_proof`, `verify_lower_proof`).
- `tools/resolved/` — Reference index library and fully observed tablebase builders.
- `tests/core_tests.cpp` — Rule agreement, bisimulation invariance, one-pair indexing, and move ordering tests.
- `proofs/` — Verified standalone optimal first-player winning proofs (`first-win.qproof`, `try-certain-first-win.qproof`, `try-candidate-first-win.qproof`).
