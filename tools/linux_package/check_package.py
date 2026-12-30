#!/usr/bin/env python3
"""Shows that the package holds nothing of the game. Usage: check_package.py <package> (needs both extracted discs in orig/)

- No file is a file of a disc or made by the translator (SHA-1).
- No 32 bytes in a row, at any position, come from main.dol or the stage modules. Left out are dull pieces (fewer than 12
  different bytes, even number rows) and what free() lists; machine code has no exceptions.
- No image format of the disc, no name or folder of this computer's user, no AMD DLL or library made from it.
"""
import hashlib
import multiprocessing
import re
import struct
import sys
from pathlib import Path

import numpy

ROOT = Path(__file__).resolve().parent.parent.parent
WINDOW = 32
MAGIC = (b"WBFS", b"RVZ\x01", b"WIA\x01", b"CISO", b"RSAR", b"Yaz0", b"MComprHD")


def dull(piece):
    if len(set(piece)) < 12:
        return True
    for form in (">8I", ">16H", "32B"):
        numbers = struct.unpack(form, piece)
        if len({b - a for a, b in zip(numbers, numbers[1:])}) <= 2:
            return True
    return False


def code(path, data):
    """Where machine code is: the text sections of main.dol, section 3 (.text) of a stage module."""
    if path.suffix == ".dol":
        starts, sizes = struct.unpack_from(">7I", data, 0), struct.unpack_from(">7I", data, 0x90)
        return [(start, start + size) for start, size in zip(starts, sizes) if size]
    start, size = struct.unpack_from(">II", data, struct.unpack_from(">I", data, 0xC)[0] + 3 * 8)
    assert size > 1 << 16, f"{path}: no code found"
    return [(start & ~1, (start & ~1) + size)]


def pieces(paths):
    """Pieces of the game at 32-byte steps, with their place. Every copy of 63 bytes or more holds one of them."""
    found = {}
    for path in paths:
        data = path.read_bytes()
        ranges = code(path, data)
        for at in range(0, len(data) - WINDOW + 1, WINDOW):
            piece = data[at:at + WINDOW]
            inside = any(start <= at < end for start, end in ranges)
            if (piece not in found or inside) and not dull(piece):
                found[piece] = (f"{path.relative_to(ROOT / 'orig')}+{at:#x}", inside)
    return found


def free(name, piece):
    """Data (never machine code) that is not from the game although it also stands there."""
    text = piece.strip(b"\0")
    if all(0x20 <= byte < 0x7F or byte in b"\t\n\r\x7f" for byte in text):
        return True   # alphabets, messages and function names, as in free software and in this repository
    if name.endswith("System.Text.Encoding.CodePages.dll") or "/lib-dynload/_codecs_" in name:
        return True   # tables of Japanese and Korean characters by Microsoft and Python
    if re.fullmatch(rb"(\x85.\x95.\x09\x01[\x81\x91]\x00)+", piece, re.S):
        return True   # every Wii Remote describes itself to a computer like this; also in Dolphin (GPL)
    return piece in free.extension   # encryption of the Wii Remote's extensions, from Dolphin (GPL)


def scan(data):
    hits, seen = [], set()
    if len(data) < WINDOW:
        return hits
    for shift in range(8):
        view = numpy.frombuffer(data, dtype="<u8", offset=shift, count=max(0, (len(data) - shift) // 8))
        index = numpy.searchsorted(scan.keys, view)
        index[index == len(scan.keys)] = 0
        for word in numpy.nonzero(scan.keys[index] == view)[0]:
            at = int(word) * 8 + shift
            piece = data[at:at + WINDOW]
            if piece in scan.pieces and piece not in seen:
                seen.add(piece)
                hits.append((at, piece))
    return hits


def inspect(name):
    path = scan.package / name
    data, problems = path.read_bytes(), []
    digest = hashlib.sha1(data).digest()
    if len(data) > 64 and digest in scan.disc:
        problems.append("a file of the disc")
    if len(data) > 64 and digest in scan.made:
        problems.append("made by the translator")
    if any(data.startswith(magic) for magic in MAGIC) or data[0x18:0x1C] == b"\x5D\x1C\x9E\xA3":
        problems.append("a disc format")
    if re.search(r"\.(iso|wbfs|rvz|wia|dol|rso|rel)$|amd_fidelityfx.*\.dll$|libsin_fsr4", name, re.I):
        problems.append("forbidden name")
    for private in (str(Path.home()), Path.home().name):
        if any(private.encode(form) in data for form in ("utf-8", "utf-16le")):
            problems.append(f"names the user of this computer: {private}")
            break
    for at, piece in scan(data):
        place, inside = scan.pieces[piece]
        if inside or not free(name, piece):
            problems.append(f"{at:#x} like {'code' if inside else 'data'} of {place}: {piece.hex()}")
    return [f"{name}: {text}" for text in problems[:12]], len(data)


def main(package):
    discs = [ROOT / "orig/R2VE01", ROOT / "orig/R2VP01"]
    scan.package = package
    scan.pieces = pieces([p for disc in discs for p in (disc / "sys/main.dol", *sorted((disc / "files").glob("stg0*.rso")))])
    source = "".join(p.read_text(errors="replace") for p in (ROOT / "runtime/src").rglob("*ext_crypto*.cpp"))
    free.extension = bytes(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{2})\b", source))
    scan.keys = numpy.array(sorted({struct.unpack("<Q", piece[:8])[0] for piece in scan.pieces}), dtype="<u8")
    names = sorted((str(p.relative_to(package)) for p in package.rglob("*") if p.is_file() and not p.is_symlink()),
                   key=lambda name: -(package / name).stat().st_size)
    sizes = {(package / name).stat().st_size for name in names}
    # A file can only be the same as one of the game if the size is the same.
    def digests(folders):
        return {hashlib.sha1(p.read_bytes()).digest() for folder in folders for p in folder.rglob("*") if p.is_file() and p.stat().st_size in sizes}
    scan.disc = digests(discs)
    scan.made = digests([ROOT / "generated", ROOT / "build/eu/generated"])
    with multiprocessing.get_context("fork").Pool(8) as pool:
        results = pool.map(inspect, names, chunksize=1)
    problems = [text for texts, _ in results for text in texts]
    print(*problems, sep="\n")
    print(f"{len(names)} files, {sum(size for _, size in results) / 1e6:.0f} MB against {len(scan.pieces)} pieces of the game: "
          + (f"{len(problems)} findings" if problems else "nothing of the game"))
    return bool(problems)


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1]).resolve()) if len(sys.argv) == 2 else __doc__)
