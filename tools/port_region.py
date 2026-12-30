#!/usr/bin/env python3
"""Build a workspace for another release of the game from the US sources.

All guest addresses in this repository are US addresses. This script copies the sources to a workspace and replaces
each address by its counterpart, measured by region_map.py from both game programs. An address in code without a
counterpart stops the script; nothing is guessed.

  port_region.py <workspace>             uses the measured addresses in projects/r2vp01, needs no game data
  port_region.py <workspace> --measure   measures them again and updates projects/r2vp01

Measuring is only needed when the US sources name a new address. It expects both games in orig/R2VE01 and orig/R2VP01
and the linked stage modules of both releases (tools/rso_link.py):
  build/modules/stgNN.{bin,json,map} (US) and <workspace>/build/modules/stgNN.{bin,json,map}
"""
import bisect
import hashlib
import json
import pathlib
import re
import struct
import sys

import region_map

ROOT = pathlib.Path(__file__).resolve().parents[1]
US, EU = "R2VE01", "R2VP01"
# Limits of address ranges, not places in the game.
RANGE_LIMITS = {0x80150000, 0x801F0000, 0x80300000, 0x80400000}
CODE_DIRS = ["runtime/src", "runtime/include", "runtime/game", "tools"]
CODE_FILES = {"translator/src/Translator.Core/Build/StarSuccessorCoop.cs",
              "translator/src/Translator.Core/Build/StarSuccessorCheats.cs"}
# Structure fields that moved. Measured by comparing the aligned load/store instructions of the functions that use
# them: Player has one more word before +384, the stage globals one word less before +736.
# file: {pattern with the number as last group: {US offset: other offset}}
ACTOR = {384: 388, 388: 392, 392: 396, 456: 460, 668: 672, 696: 700, 700: 704, 1232: 1236}
FIELDS = {
    "runtime/src/hle/sin_coop.cpp": [
        (r"\b(players\.lead|players\.partner|actor|other) \+ (\d+)", ACTOR, 15),
        (r"(Contains\(other), (392)", ACTOR, 1), (r"\b(stage) \+ (760)", {760: 756}, 3),
        (r"(gpr\[3\] =) (1264)", {1264: 1268}, 1)],
    "runtime/src/hle/sin_cheats.cpp": [
        (r"(player) \+ (668|456)", ACTOR, 2),
        (r"(player) \+ 0x(2B8|2BC|4D0)", {0x2B8: 0x2BC, 0x2BC: 0x2C0, 0x4D0: 0x4D4}, 3),
        (r"(sg) \+ 0x(2E4)", {0x2E4: 0x2E0}, 1)],
    "runtime/src/wiimote/trailer_bot.cpp": [
        (r"(lead|partner|p|- 668) \+ (668|384|388)\b", ACTOR, 5), (r"(g_playerHit\[i\]) - (668)", ACTOR, 2)],
    "translator/src/Translator.Core/Build/StarSuccessorCheats.cs": [
        (r"(\(r4|\(r27) \+ (696|700|1232)\)", ACTOR, 7)],
}
SKIP_FILES = {"region_map.py", "port_region.py", "disc_import.cpp"}  # disc_import holds measured layouts of its own
MODULE_OF = {"runtime/src/hle/sin_coop.cpp": "stg07", "runtime/src/hle/os/sin_debug_watch.cpp": "stg02"}
COPY = ["runtime", "tools", "translator", "third_party", "projects", "aurora-main", "README.md", "LICENSE",
        "recomplauncher.json"]
TOKEN = re.compile(r"(?<![0-9A-Za-z_])(0x|fn_|loc_|sub_)([89][0-9A-Fa-f]{7})(?=u?U?L*\b)"
                   r"|(?<=MKW_GADDR\()()([89][0-9A-Fa-f]{7})(?=\))"
                   r"|(?<=MKW_GADDR_CT\()()([89][0-9A-Fa-f]{7})(?=\))"
                   r"|(?<=MKW_GUEST_FUNC\()()([89][0-9A-Fa-f]{7})(?=\))"
                   r"|(?<=MKW_GUEST_NEXT\()()([89][0-9A-Fa-f]{7})(?=\))"
                   r"|(?<=NATIVE_OVERRIDE\()()([89][0-9A-Fa-f]{7})(?=,)"
                   r"|(?<=NATIVE_OVERRIDE_VOID\()()([89][0-9A-Fa-f]{7})(?=,)")


def words(data):
    return struct.unpack(">%dI" % (len(data) // 4), data[:len(data) // 4 * 4])


def symbols(path):
    """Unique module symbols by name; far jumps are named after their US or other target."""
    out, twice = {}, set()
    for line in path.read_text().split("\n"):
        part = line.split()
        if len(part) >= 2:
            twice.update({part[1]} & out.keys())
            out[part[1]] = int(part[0], 16)
    return {k: v for k, v in out.items() if k not in twice}


def module_map(us_bin, us_json, eu_bin, eu_json, full):
    a, b = us_bin.read_bytes(), eu_bin.read_bytes()
    ja, jb = json.loads(us_json.read_text()), json.loads(eu_json.read_text())
    out = {}
    for k, (start, size) in ja["sections"].items():
        if k not in jb["sections"]:
            continue
        s2, n2 = jb["sections"][k]
        x = words(a[start - ja["base"]:start - ja["base"] + size])
        y = words(b[s2 - jb["base"]:s2 - jb["base"] + n2])
        if not x or not y:
            continue
        code = size > 100000 and k == min(ja["sections"], key=int)
        ptr = lambda w: 0x80000000 if 0x80004000 <= w < 0x80800000 or 0x97000000 <= w < 0x98000000 else w
        f = region_map.mask_code if code else ptr
        for i, j in region_map.align(tuple(map(f, x)), tuple(map(f, y))).items():
            out[start + 4 * i] = s2 + 4 * j
    na, nb = symbols(us_bin.with_suffix(".map")), symbols(eu_bin.with_suffix(".map"))
    for name, x in na.items():
        if name.startswith("farjump_"):
            name = "farjump_%08X" % full.get(int(name[8:], 16), 0)
        elif re.match(r"(fn|sub|lbl)_", name):
            continue
        if name in nb:
            out[x] = nb[name]
    return out


def main():
    ws = pathlib.Path(sys.argv[1]).resolve()
    measure = "--measure" in sys.argv[2:]
    pdir = ROOT / "projects/r2vp01"
    ws.mkdir(parents=True, exist_ok=True)
    pdir.mkdir(parents=True, exist_ok=True)
    usdol, eudol = ROOT / "orig" / US / "sys/main.dol", ROOT / "orig" / EU / "sys/main.dol"
    stages = [f"stg{n:02d}" for n in range(8)]
    if measure:
        sys.argv = ["region_map.py", str(usdol), str(eudol), str(ROOT / "projects/r2ve01/MAP.txt"),
                    str(pdir / "MAP.txt"), str(ws / "address_map.txt"),
                    *(str(ws / f"build/modules/{n}.map") for n in stages)]
        full, _, _ = region_map.main()
        usections, us_info = region_map.load(usdol)
        sa, sb = region_map.sda_bases(usections), region_map.sda_bases(region_map.load(eudol)[0])
        full.update({sa[k]: sb[k] for k in sa})
        us, eu = ROOT / "build/modules", ws / "build/modules"
        modules = {n: module_map(us / f"{n}.bin", us / f"{n}.json", eu / f"{n}.bin", eu / f"{n}.json", full)
                   for n in stages}
        bss = (us_info[0], us_info[0] + us_info[1])
        ussha, sha = (hashlib.sha256(d.read_bytes()).hexdigest() for d in (usdol, eudol))
    else:
        saved = json.loads((pdir / "addresses.json").read_text())
        numbers = lambda d: {int(k, 16): int(v, 16) for k, v in d.items()}
        full, modules = numbers(saved["program"]), {n: numbers(saved["modules"].get(n, {})) for n in stages}
        sa, sb = ({int(k): int(v, 16) for k, v in saved[n].items()} for n in ("sda_us", "sda"))
        ussha, sha, bss = saved["sha256_us"], saved["sha256"], (0, 0)
    keys = sorted(full)
    problems, count, leftovers, used, used_modules = [], 0, set(), {}, {n: {} for n in stages}

    def lookup(x):
        y = find(x)
        if y is not None:
            used[x] = y
        return y

    def find(x):
        if x in full or not measure:
            return full.get(x)
        # Between two neighbours moved by the same distance, at most 256 bytes apart.
        i = bisect.bisect(keys, x)
        if 0 < i < len(keys) and keys[i] - keys[i - 1] <= 256 and full[keys[i]] - keys[i] == full[keys[i - 1]] - keys[i - 1]:
            return x + full[keys[i]] - keys[i]
        # Constants left over from the game the runtime was first written for (Mario Kart Wii) point into unrelated
        # objects of the bss. Keep the place inside the object, so both releases behave the same.
        if bss[0] <= x < bss[1]:
            leftovers.add(x)
            return x + full[keys[i - 1]] - keys[i - 1]
        return x if x >= bss[1] else None

    def convert(path, text, module=None):
        nonlocal count
        lines = text.split("\n")
        for ln, line in enumerate(lines):
            comment = min([p for p in (line.find("//"), line.find("# ")) if p >= 0], default=len(line))
            if line.lstrip().startswith(("//", "*", "/*", "#")) and not line.lstrip().startswith(("#define", "#if")):
                comment = 0

            def sub(m):
                nonlocal count
                hexa = next(g for g in m.groups() if g and len(g) == 8)
                x = int(hexa, 16)
                if x in RANGE_LIMITS:
                    return m[0]
                if 0x80004000 <= x < 0x80800000:
                    y = lookup(x)
                elif 0x97DC0004 <= x < 0x97FC0000:
                    stage = module or MODULE_OF.get(path) or next(iter(re.findall(r"stg0\d", "\n".join(lines[max(0, ln - 30):ln + 1]))[-1:]), None)
                    hits = {n: modules[n][x] for n in ([stage] if stage else stages) if x in modules[n]}
                    y = next(iter(hits.values())) if len(set(hits.values())) == 1 else None
                    if y is not None:
                        for n in hits:
                            used_modules[n][x] = y
                else:
                    return m[0]
                if y is None:
                    if m.start() < comment:
                        problems.append(f"{path}:{ln + 1}: {m[0]}: {line.strip()[:110]}")
                    return m[0]
                count += 1
                new = f"{y:08x}" if hexa.islower() else f"{y:08X}"
                return m[0].replace(hexa, new)

            lines[ln] = TOKEN.sub(sub, line)
        return "\n".join(lines)

    import subprocess
    listed = subprocess.run(["git", "ls-files", "-co", "--exclude-standard"], cwd=ROOT, text=True, check=True,
                            capture_output=True).stdout.split("\n")
    files = {}
    for rel in filter(None, listed):
        src = ROOT / rel
        if rel == "runtime/native-index.json" or rel.split("/")[0] not in COPY or not src.is_file() or rel.startswith(("projects/", "tools/tests")):
            continue
        data = src.read_bytes()
        if rel in CODE_FILES or any(rel.startswith(d + "/") for d in CODE_DIRS) and \
                src.suffix in (".cpp", ".h", ".inc", ".py") and src.name not in SKIP_FILES:
            data = convert(rel, data.decode()).encode()
        files[rel] = data
    for yml in sorted((ROOT / "projects/r2ve01").glob("*.yml")):
        module = yml.stem if yml.stem.startswith("stg") else None
        text = yml.read_text()
        # Module entries are seeds that module_seeds.py finds again; keep those with a counterpart.
        keep = [l for l in text.split("\n") if not (m := re.match(r"\s+- 0x(97[0-9A-F]{6})", l)) or
                int(m[1], 16) in modules[module]]
        text = convert(yml.name, "\n".join(keep), module)
        assert ussha in text
        text = text.replace(ussha, sha).replace(US, EU).replace("r2ve01", "r2vp01").replace("(USA)", "(Europe)")
        files["projects/r2vp01/" + yml.name] = text.replace("region: E", "region: P").encode()
    files["projects/r2vp01/MAP.txt"] = (pdir / "MAP.txt").read_bytes()

    def patch(rel, *pairs):
        text = files[rel].decode()
        for old, new in pairs:
            if text.count(old) != 1:
                sys.exit(f"{rel}: expected once: {old}")
            text = text.replace(old, new)
        files[rel] = text.encode()

    for rel, rules in FIELDS.items():
        text = files[rel].decode()
        for pattern, moves, expected in rules:
            hits = 0

            def move(m):
                nonlocal hits
                base = 16 if m[0][:m.start(m.lastindex) - m.start()].endswith("0x") else 10
                old = int(m[m.lastindex], base)
                if old not in moves:
                    return m[0]
                hits += 1
                new = f"{moves[old]:X}" if base == 16 else str(moves[old])
                return m[0][:m.start(m.lastindex) - m.start()] + new + m[0][m.end(m.lastindex) - m.start():]

            text = re.sub(pattern, move, text)
            if hits != expected:
                sys.exit(f"{rel}: {pattern}: {hits} fields moved, expected {expected}")
        files[rel] = text.encode()
    # Offsets from the small-data base written as decimal numbers.
    for rel, number, times in (("runtime/src/hle/sin_coop.cpp", 23904, 6), ("runtime/src/hle/sc.cpp", 21408, 1)):
        text, other = files[rel].decode(), sb[13] - lookup(sa[13] - number)
        if len(re.findall(rf"- {number}(?!\d)", text)) != times:
            sys.exit(f"{rel}: expected {number} {times} times")
        files[rel] = re.sub(rf"- {number}(?!\d)", f"- {other}", text).encode()

    patch("runtime/include/disc_import.h", ('kGameId = "R2VE01"', 'kGameId = "R2VP01"'),
          ('kRegionName = "North American"', 'kRegionName = "European"'),
          ('{"R2VE01", "Sin & Punishment: Star Successor (USA)", "gs2.sel"}',
           '{"R2VP01", "Sin & Punishment: Successor of the Skies (Europe)", "gs2.sel"}'))
    # The inserts for co-op, cheats and the game-over jingle are only applied to the audited release.
    patch("translator/src/Translator.Cli/Program.cs", ('GameId == "R2VE01"', 'GameId == "R2VP01"'))
    # GunSight1P vtable 0x802F9270, searched byte by byte.
    patch("runtime/src/hle/sin_cheats.cpp",
          ("mem[off + 1] == 0x2F && mem[off + 2] == 0x92 && mem[off + 3] == 0x70",
           "mem[off + 1] == 0x{:02X} && mem[off + 2] == 0x{:02X} && mem[off + 3] == 0x{:02X}".format(
               *lookup(0x802F9270).to_bytes(4, "big")[1:])))
    # The button symbols: texture_eu.arc has the same sheet with "START/PAUSE" instead of "START".
    patch("runtime/src/button_prompts.cpp", ("Exact R2VE01 texture.arc", "Exact R2VP01 texture_eu.arc"),
          ("0x7d9cbe2a23379258ull", "0x8bdfd479d674729full"))
    patch("runtime/src/first_run_launcher.cpp", ("North American (USA) Star Successor", "European Star Successor"))
    facts = files["runtime/include/guest_abi/guest_region.h"].decode()
    rows = re.findall(r'    \{"R2V[EPJ]01", .*\n', facts)
    facts = facts.replace("".join(rows), rows[1] + rows[0] + rows[2])  # row 0 is the translated release
    files["runtime/include/guest_abi/guest_region.h"] = facts.encode()

    if problems:
        print("\n".join(problems))
        sys.exit(f"{len(problems)} addresses without counterpart; run with --measure")
    if measure:
        hexes = lambda d: {f"{k:08X}": f"{v:08X}" for k, v in sorted(d.items())}
        (pdir / "addresses.json").write_text(json.dumps({
            "comment": "US address -> address in this release; written by tools/port_region.py --measure",
            "sha256_us": ussha, "sha256": sha,
            "sda_us": {k: f"{v:08X}" for k, v in sa.items()}, "sda": {k: f"{v:08X}" for k, v in sb.items()},
            "program": hexes(used), "modules": {n: hexes(m) for n, m in used_modules.items() if m}}, indent=1) + "\n")
    print("leftover constants kept in place:", " ".join(f"{x:08X}" for x in sorted(leftovers)))
    written = 0
    for rel, data in files.items():
        dst = ws / rel
        if not dst.is_file() or dst.read_bytes() != data:  # unchanged files keep their time stamp
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(data)
            dst.chmod((ROOT / rel).stat().st_mode & 0o777 if (ROOT / rel).exists() else 0o644)
            written += 1
    print(f"{ws}: {count} addresses replaced, {written} of {len(files)} files written")


if __name__ == "__main__":
    main()
