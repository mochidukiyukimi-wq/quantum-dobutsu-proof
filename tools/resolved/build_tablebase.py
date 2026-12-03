"""Build the fully observed quantum endgame tablebase from pinned clausecker/dobutsu."""

import argparse
import re
import shutil
import subprocess
from pathlib import Path

PINNED_REVISION = "dfcf133355c80ccc85ae61b9c8ed864b316ac809"


def replace_once(text: str, old: str, new: str) -> str:
    if text.count(old) != 1:
        raise ValueError(f"Unexpected reference source near {old!r}")
    return text.replace(old, new)


def replace_section(text: str, begin: str, end: str, replacement: str) -> str:
    start = text.index(begin)
    stop = text.index(end, start)
    return text[:start] + replacement + text[stop:]


def configure(reference: Path, output: Path) -> None:
    revision = subprocess.check_output(
        ["git", "-C", str(reference), "rev-parse", "HEAD"], text=True
    ).strip()
    if revision != PINNED_REVISION:
        raise ValueError(f"Expected clausecker/dobutsu revision {PINNED_REVISION}")

    output.mkdir(parents=True, exist_ok=True)
    for name in ["gentb.c", "atomics.h", "dobutsu.h", "rules.h", "tablebase.h", "COPYING"]:
        shutil.copyfile(reference / name, output / name)

    # The lion on move may occupy any rank; adjacent lions win immediately on lookup.
    pairs = [
        (own, enemy)
        for own in range(12)
        for enemy in range(12)
        if own != enemy and own % 3 != 2 and not (own % 3 == 1 and enemy % 3 == 0)
    ]

    def adjacent(pair: tuple[int, int]) -> bool:
        a, b = pair
        return abs(a % 3 - b % 3) <= 1 and abs(a // 3 - b // 3) <= 1

    pairs.sort(key=adjacent)
    stored = sum(not adjacent(pair) for pair in pairs)
    index = {pair: i for i, pair in enumerate(pairs)}
    offsets = ",\n".join(
        "{" + ", ".join(str(index.get((a, b), 255)) for b in range(12)) + "}"
        for a in range(12)
    )
    inverse = ", ".join("{" + f"{a},{b}" + "}" for a, b in pairs)

    poscode = (reference / "poscode.c").read_text()
    poscode = replace_once(poscode, "piece_in(00444,", "piece_in(04444,")
    poscode = replace_section(
        poscode,
        "static const unsigned char lionpos_map",
        "/*\n * The following table encodes",
        f"static const unsigned char lionpos_map[12][12] = {{\n{offsets}\n}};\n"
        f"static const unsigned char lionpos_inverse[{len(pairs)}][2] = {{{inverse}}};\n\n",
    )
    poscode = replace_once(
        poscode,
        "lionpos_map[p->pieces[LION_S]][p->pieces[LION_G] - 3]",
        "lionpos_map[p->pieces[LION_S]][p->pieces[LION_G]]",
    )
    pattern = r"(const struct cohort_size cohort_size\[COHORT_COUNT\] = \{)(.*?)(\};)"

    def scale_offsets(match: re.Match[str]) -> str:
        body = re.sub(
            r"(\d+),\s*(\d+),",
            lambda m: f"{int(m[1]) // 21 * stored}, {m[2]},",
            match[2],
        )
        return match[1] + body + match[3]

    poscode = re.sub(pattern, scale_offsets, poscode, flags=re.S)
    (output / "poscode.c").write_text(poscode)

    header = (reference / "dobutsutable.h").read_text()
    for old, new in [
        ("LIONPOS_COUNT = 21", f"LIONPOS_COUNT = {stored}"),
        ("LIONPOS_TOTAL_COUNT = 41", f"LIONPOS_TOTAL_COUNT = {len(pairs)}"),
        ("OWNERSHIP_COUNT = 42", "OWNERSHIP_COUNT = 64"),
        (
            "POSITION_TOTAL_COUNT = 255280704",
            f"POSITION_TOTAL_COUNT = {255280704 // 21 * stored}",
        ),
        ("atomic_schar positions", "_Atomic(short) positions"),
    ]:
        header = replace_once(header, old, new)
    (output / "dobutsutable.h").write_text(header)

    moves = (reference / "moves.c").read_text()
    moves = replace_once(
        moves,
        "dst &= ~swap_colors(p->map);",
        "dst &= ~swap_colors(p->map);\n\tif (pc <= CHCK_G) dst &= ~(PROMZ_G | PROMZ_S);",
    )
    for _ in range(2):
        start = moves.index("/* can ascend? */")
        end = moves.index("return (0);", start)
        moves = moves[:start] + moves[end:]
    moves = replace_section(moves, "\t\t/* did an ascension happen?", "\n\t}", "")
    (output / "moves.c").write_text(moves)

    unmoves = (reference / "unmoves.c").read_text()
    start = unmoves.index("\t[LION_S/2] = {")
    stop = unmoves.index("\n};", start)
    unmoves = (
        unmoves[:start]
        + "\t[LION_S/2] = MOVETAB_ENTRY(00032,00075,00062,00323,00757,00626,"
        "03230,07570,06260,02300,05700,02600)"
        + unmoves[stop:]
    )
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
    tbgen = replace_once(
        tbgen,
        "memset((char*)tb->positions + position_offset(pc), 2, size * LIONPOS_COUNT);",
        "",
    )
    tbgen = replace_once(tbgen, "if (e == 1)\n\t\t\t\t\t\ttb->positions[offset] = 2;", "")
    (output / "tbgenerate.c").write_text(tbgen)
    print(f"stored_lion_pairs={stored} table_bytes={2 * (255280704 // 21 * stored)}", flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path, help="Path to clausecker/dobutsu checkout")
    parser.add_argument("output", type=Path, help="Output build directory")
    args = parser.parse_args()

    configure(args.reference, args.output)
    here = Path(__file__).resolve().parent
    repo_root = here.parent.parent

    subprocess.run(
        [
            "gcc", "-O3", "-std=gnu11", "-march=native",
            "gentb.c", "poscode.c", "unmoves.c", "moves.c", "tbgenerate.c",
            "-pthread", "-o", "generate-resolved",
        ],
        cwd=args.output,
        check=True,
    )
    subprocess.run(
        [
            "gcc", "-O3", "-std=gnu11", "-march=native", "-fPIC", "-shared",
            "-I.", str(here / "index_bridge.c"), "poscode.c",
            "-o", "libresolved_index.so",
        ],
        cwd=args.output,
        check=True,
    )
    subprocess.run(
        [
            "g++", "-O3", "-std=c++20", "-march=native",
            f"-I{repo_root / 'include'}",
            str(here / "verify_tablebase.cpp"),
            str(repo_root / "src" / "board.cpp"),
            "-L.", "-lresolved_index", "-Wl,-rpath,$ORIGIN", "-ldl", "-pthread",
            "-o", "verify-resolved",
        ],
        cwd=args.output,
        check=True,
    )


if __name__ == "__main__":
    main()
