# Quantum Dobutsu Shogi Proof

Exact computer proofs that the initial position of Quantum Dobutsu Shogi (3×4 board, unlimited plies, draw on second repetition) is a **first-player win** across all three try-rule variants—**no try rule**, **certain-lion try**, and **candidate-lion try**. Implemented in C++20.

## Results

All three variants are first-player wins opening with `B3→B2` (capturing the opposing center piece), with zero cycles in every standalone proof:

| Rule variant | Winner | Max plies | Non-terminal states | Checked edges | Capture / Try leaves | Standalone proof |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| **No try** (capture only) | First (`B3→B2`) | 153 | 14,231,025 | 49,968,607 | 26,512,970 / 0 | [first-win.qproof](proofs/first-win.qproof) (8,946,571 B) |
| **Certain-lion try** | First (`B3→B2`) | 182 | 8,127,391 | 31,680,142 | 13,461,212 / 5,231,780 | [try-certain-first-win.qproof](proofs/try-certain-first-win.qproof) (4,947,050 B) |
| **Candidate-lion try** | First (`B3→B2`) | 182 | 7,927,301 | 30,829,877 | 12,861,250 / 5,304,637 | [try-candidate-first-win.qproof](proofs/try-candidate-first-win.qproof) (4,824,931 B) |

SHA-256 checksums:
- `proofs/first-win.qproof`: `0c7fd06dc22760d2de5a1b336cf8ba3481faab60c5c79347883499cf695e96a1`
- `proofs/try-certain-first-win.qproof`: `314306c293a01f09ab8def03bc352a229f165d6f499c0c0c8001a4d0b8afc163`
- `proofs/try-candidate-first-win.qproof`: `068c8af9f2919a88d4bec4185fa039f1691ba43e94ef5686c87cccc6e694ccda`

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
2. **Retrograde endgame tablebases** ([resolved_tablebase.hpp](include/quantum_dobutsu/resolved_tablebase.hpp), [one_pair_index.hpp](include/quantum_dobutsu/one_pair_index.hpp), [pair_table.cpp](apps/pair_table.cpp))
   Because candidate sets only shrink, the fully observed endgame (475,129,080 states) and three one-pair ambiguous endgames—lion/giraffe (685,751,616), lion/elephant (685,751,616), and giraffe/chick (512,348,640)—are solved exactly by retrograde analysis.
3. **Bounded opening search** ([opening_search.hpp](include/quantum_dobutsu/opening_search.hpp), [prove_opening.cpp](apps/prove_opening.cpp))
   An iterative-deepening AND/OR search with tactical move ordering (`6·capture + 2·promotion + 3·Δlion_candidates`) proves forced entry into the verified winning tablebases within **19 plies** from the initial position.
4. **Standalone capture certificate** ([capture_proof.hpp](include/quantum_dobutsu/capture_proof.hpp), [verify_capture_proof.cpp](apps/verify_capture_proof.cpp))
   The winning strategy is expanded all the way to forced lion captures so it can be verified without any endgame tablebase. An independent rule engine ([assignment_verifier.hpp](include/quantum_dobutsu/assignment_verifier.hpp)) enumerating all 24 explicit permutations per origin group cross-checks the proof.

## Build & Verify

Requires CMake 3.20+ and a C++20 compiler (Linux/WSL recommended for full tablebase tools; `verify_capture_proof` and `core_tests` are portable).

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Verify the standalone proofs directly (no tablebase required):

```bash
./build/verify_capture_proof proofs/first-win.qproof 24
./build/verify_capture_proof proofs/first-win.qproof 24 --explicit-assignments

./build/verify_try_proof proofs/try-certain-first-win.qproof 24
./build/verify_try_proof proofs/try-candidate-first-win.qproof 24
```

## Full Reproduction

To rebuild the fully observed tablebase, one-pair tables, opening certificate, and standalone proof from scratch (using pinned `clausecker/dobutsu` revision `dfcf133355c80ccc85ae61b9c8ed864b316ac809`):

```bash
python3 tools/resolved/build_tablebase.py "$REFERENCE" build/resolved
build/resolved/generate-resolved -j 4 build/resolved/capture-only.tb
build/resolved/verify-resolved build/resolved/libresolved_index.so build/resolved/capture-only.tb 4 1

for mask in 3 5 10; do
    ./build/pair_table "$mask" build/resolved/libresolved_index.so build/resolved/capture-only.tb "build/resolved/pair-$mask.tb" 6 solve
    ./build/pair_table "$mask" build/resolved/libresolved_index.so build/resolved/capture-only.tb "build/resolved/pair-$mask.tb" 6 verify
done

./build/prove_opening first win \
    build/resolved/libresolved_index.so build/resolved/capture-only.tb \
    build/first-win.policy 22 24 \
    3 build/resolved/pair-3.tb 5 build/resolved/pair-5.tb 10 build/resolved/pair-10.tb

./build/export_capture_proof build/first-win.policy \
    build/resolved/libresolved_index.so build/resolved/capture-only.tb \
    proofs/first-win.qproof 24 \
    3 build/resolved/pair-3.tb 5 build/resolved/pair-5.tb 10 build/resolved/pair-10.tb --compact
```

## Layout

- `include/quantum_dobutsu/` — Board rules, independent verifier, tablebase/index readers, opening search, and proof verifiers.
- `src/board.cpp` — Bitboard move generation, quantum constraint closure, and symmetry canonicalization.
- `apps/` — CLI tools (`pair_table`, `prove_opening`, `verify_opening`, `export_capture_proof`, `verify_capture_proof`, `pair_table_try`, `prove_try_opening`, `export_try_proof`, `verify_try_proof`).
- `tools/resolved/` — Tablebase builders and forward verifier for the fully observed endgame (no-try and try-rule variants).
- `tests/core_tests.cpp` — Rule agreement, bisimulation invariance, one-pair indexing, and move ordering tests.
- `proofs/` — Verified standalone first-player winning proofs (`first-win.qproof`, `try-certain-first-win.qproof`, `try-candidate-first-win.qproof`).
