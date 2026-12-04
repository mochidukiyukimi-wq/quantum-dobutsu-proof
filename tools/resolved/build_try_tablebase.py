"""Build the fully observed quantum endgame tablebase WITH try rule enabled."""

import argparse
import shutil
import subprocess
from pathlib import Path

PINNED_REVISION = "dfcf133355c80ccc85ae61b9c8ed864b316ac809"


def replace_once(text: str, old: str, new: str) -> str:
    if text.count(old) != 1:
        raise ValueError(f"Unexpected reference source near {old!r}")
    return text.replace(old, new)


def configure(reference: Path, output: Path) -> None:
    revision = subprocess.check_output(
        ["git", "-C", str(reference), "rev-parse", "HEAD"], text=True
    ).strip()
    if revision != PINNED_REVISION:
        raise ValueError(f"Expected clausecker/dobutsu revision {PINNED_REVISION}")

    output.mkdir(parents=True, exist_ok=True)
    for name in [
        "gentb.c", "atomics.h", "dobutsu.h", "rules.h", "tablebase.h", "poscode.c", "COPYING"
    ]:
        shutil.copyfile(reference / name, output / name)

    # Keep LIONPOS_COUNT = 21 and POSITION_TOTAL_COUNT = 255280704 (try rule active!).
    # Store all 64 ownerships and use 16-bit entries for format parity with ResolvedTablebase.
    header = (reference / "dobutsutable.h").read_text()
    for old, new in [
        ("OWNERSHIP_COUNT = 42", "OWNERSHIP_COUNT = 64"),
        ("atomic_schar positions", "_Atomic(short) positions"),
    ]:
        header = replace_once(header, old, new)
    (output / "dobutsutable.h").write_text(header)

    # Forbid dropping an unpromoted chick onto the farthest rank (quantum rule),
    # while KEEPING the try rule (`can ascend?`).
    moves = (reference / "moves.c").read_text()
    moves = replace_once(
        moves,
        "dst &= ~swap_colors(p->map);",
        "dst &= ~swap_colors(p->map);\n\tif (pc <= CHCK_G) dst &= ~(PROMZ_G | PROMZ_S);",
    )
    (output / "moves.c").write_text(moves)

    unmoves = (reference / "unmoves.c").read_text()
    unmoves = replace_once(
        unmoves,
        "pc != LION_S && pc != LION_G && !is_promoted(pc, p)",
        "pc != LION_S && pc != LION_G && !is_promoted(pc, p)\n"
        "\t    && !(pc <= CHCK_G && piece_in(PROMZ_S | PROMZ_G, p->pieces[pc]))",
    )
    (output / "unmoves.c").write_text(unmoves)

    rules = (
        (output / "rules.h")
        .read_text()
        .replace("MAX_MOVES = 40", "MAX_MOVES = 96")
        .replace("MAX_UNMOVES = 77", "MAX_UNMOVES = 256")
    )
    (output / "rules.h").write_text(rules)

    tbgen = (reference / "tbgenerate.c").read_text()
    tbgen = replace_once(
        tbgen, "calloc(POSITION_TOTAL_COUNT, 1)", "calloc(1, sizeof(struct tablebase))"
    )
    tbgen = replace_once(
        tbgen,
        "nmove = generate_moves(moves, &p);",
        "nmove = generate_moves(moves, &p);\n\tif (!nmove) return;",
    )
    # Replace byte-level memset with 16-bit element fill.
    tbgen = replace_once(
        tbgen,
        "memset((char*)tb->positions + position_offset(pc), 2, size * LIONPOS_COUNT);",
        "for (size_t k = 0; k < (size_t)size * LIONPOS_COUNT; k++) tb->positions[position_offset(pc) + k] = 2;",
    )
    (output / "tbgenerate.c").write_text(tbgen)
    print("Configured try-rule tablebase (255,280,704 positions, 510,561,408 bytes)", flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("bridge", type=Path)
    args = parser.parse_args()

    configure(args.reference, args.output)
    subprocess.run(
        [
            "gcc", "-O3", "-std=gnu11", "-march=native",
            "gentb.c", "poscode.c", "unmoves.c", "moves.c", "tbgenerate.c",
            "-pthread", "-o", "generate-try-resolved",
        ],
        cwd=args.output,
        check=True,
    )
    subprocess.run(
        [
            "gcc", "-O3", "-std=gnu11", "-march=native", "-fPIC", "-shared",
            "-I.", str(args.bridge), "poscode.c",
            "-o", "libtry_index.so",
        ],
        cwd=args.output,
        check=True,
    )


if __name__ == "__main__":
    main()
