#!/usr/bin/env python3
"""Compares the code a setup from the package translated with that of the normal build. Both must be the same.

  setup.py --target DIR --disc IMAGE --keep          leaves DIR/<release>/work
  compare_code.py DIR/R2VE01/work .                  US
  compare_code.py DIR/R2VP01/work build/eu           Europe (made by tools/port_region.py and tools/build_linux.sh --eu)
"""
import re
import sys
from pathlib import Path

FOLDERS = ("generated/build_shards", "generated/module_shards", "generated/data_sections_init_blobs")
FILES = ("generated/data_sections_init.cpp", "generated/data_sections_init_blobs.S", "generated/guest_symbol_table.cpp")


def main(made, normal):
    # Absolute paths in comments and includes are the only difference allowed.
    plain = lambda path: re.sub(rb"(?<=\")/[^\"\n]*/(?=(?:generated|runtime)/)", b"", path.read_bytes())
    names = [{str(p.relative_to(root)) for folder in FOLDERS for p in (root / folder).rglob("*") if p.is_file()} | set(FILES) for root in (made, normal)]
    # Lists for CMake are not code.
    names = [{n for n in found if not n.endswith((".cmake", ".json", ".txt", ".stamp"))} for found in names]
    # The same functions can be divided among the shards in another way, then the names of the files differ.
    code = lambda root, found: sorted(line for n in found if n.endswith(".cpp") for line in plain(root / n).splitlines() if not line.startswith((b"#include", b"//")))
    alone = names[0] - names[1], names[1] - names[0]
    problems = []
    if code(made, alone[0]) != code(normal, alone[1]):
        problems = [f"only in {root}: {n}" for root, found in zip((made, normal), alone) for n in sorted(found)]
    elif alone[0]:
        print(f"{len(alone[0])} files are divided in another way, their code is the same")
    both = names[0] & names[1]
    problems += [f"different: {n}" for n in sorted(both) if plain(made / n) != plain(normal / n)]
    print(*problems[:20], sep="\n")
    hooks = sum(b"SinCoop" in (made / n).read_bytes() or b"SinCheat" in (made / n).read_bytes() for n in both)
    print(f"{len(both)} files compared, {len(problems)} problems, {hooks} files with the inserts for co-op and cheats")
    return 1 if problems or not hooks else 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    sys.exit(main(*(Path(a).resolve() for a in sys.argv[1:])))
