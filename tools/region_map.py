#!/usr/bin/env python3
"""Map addresses of the US game program (R2VE01) to another release of the same game.

Both main.dol files are aligned instruction by instruction (addresses masked). Every aligned instruction that forms an
address then yields one US -> other pair, so data and bss addresses are measured, not guessed. Reads the user's own
files; the result holds addresses only, no game content.

  region_map.py <us main.dol> <other main.dol> <us MAP.txt> <out MAP.txt> <out address map> [other stage module .map ...]
"""
import bisect
import collections
import difflib
import re
import struct
import sys


def load(path):
    d = open(path, "rb").read()
    off = struct.unpack_from(">18I", d, 0)
    adr = struct.unpack_from(">18I", d, 0x48)
    siz = struct.unpack_from(">18I", d, 0x90)
    bss = struct.unpack_from(">2I", d, 0xD8)
    sec = [(adr[i], struct.unpack(">%dI" % (siz[i] // 4), d[off[i]:off[i] + siz[i] // 4 * 4]), i < 7)
           for i in range(18) if siz[i]]
    return sorted(sec), bss


def mask_code(w):
    op = w >> 26
    if op == 18:
        return w & 0xFC000003
    if op == 16:
        return w & 0xFFFF0003
    if op in (14, 15, 24, 25) or 32 <= op <= 57:
        return w & 0xFFFF0000
    return w


def mask_data(w):
    return 0x80000000 if 0x80004000 <= w < 0x80800000 else w


def lis(pairs):
    tails, idx, prev = [], [], [None] * len(pairs)
    for k, (_, b) in enumerate(pairs):
        p = bisect.bisect_left(tails, b)
        if p == len(tails):
            tails.append(b); idx.append(k)
        else:
            tails[p] = b; idx[p] = k
        prev[k] = idx[p - 1] if p else None
    out, k = [], idx[-1] if idx else None
    while k is not None:
        out.append(pairs[k]); k = prev[k]
    return out[::-1]


def align(a, b, n=8):
    """Index map a -> b from unique n-grams in common order, extended, gaps filled with difflib."""
    m = {}

    def grams(s):
        seen = {}
        for i in range(len(s) - n + 1):
            g = s[i:i + n]
            seen[g] = -1 if g in seen else i
        return {g: i for g, i in seen.items() if i >= 0 and len(set(g)) > 2}

    ga, gb = grams(a), grams(b)
    for i, j in lis(sorted((i, gb[g]) for g, i in ga.items() if g in gb)):
        for k in range(n):
            m.setdefault(i + k, j + k)
    pts = sorted(m.items())
    good, last = [], -1
    for i, j in pts:
        if j > last:
            good.append((i, j)); last = j
    m = dict(good)
    prev = (-1, -1)
    for i, j in good + [(len(a), len(b))]:
        (pi, pj), x, y = prev, a[prev[0] + 1:i], b[prev[1] + 1:j]
        if x and y:
            if x == y:
                for k in range(len(x)):
                    m[pi + 1 + k] = pj + 1 + k
            elif len(x) * len(y) < 40_000_000:
                for p, q, l in difflib.SequenceMatcher(None, x, y, autojunk=False).get_matching_blocks():
                    for k in range(l):
                        m[pi + 1 + p + k] = pj + 1 + q + k
        prev = (i, j)
    return m


def sx(v):
    return v - 0x10000 if v & 0x8000 else v


def refs(base, words, sda, start_set):
    """{index: address} of every address an instruction forms: branches, lis pairs, small data."""
    out, hi = {}, {}
    for i, w in enumerate(words):
        pc = base + 4 * i
        if pc in start_set:
            hi = {}
        op, d, a = w >> 26, w >> 21 & 31, w >> 16 & 31
        if op == 18 and not w & 2:
            t = w & 0x03FFFFFC
            out[i] = pc + (t - 0x04000000 if t & 0x02000000 else t)
        elif op == 15:
            hi.pop(d, None)
            if a == 0:
                hi[d] = (w & 0xFFFF) << 16
        elif op == 14 or 32 <= op <= 55:
            if a in hi and hi[a] >= 0x80000000:
                out[i] = hi[a] + sx(w & 0xFFFF)
            elif a in sda and w & 0xFFFF:
                out[i] = sda[a] + sx(w & 0xFFFF)
            if op == 14 or (op < 36 or 40 <= op < 44):
                hi.pop(d, None)
        elif op == 24 and d in hi:
            out[i] = hi[d] | w & 0xFFFF
        elif op == 31:
            hi.pop(d, None); hi.pop(a, None)
        elif op in (20, 21, 23, 24, 25, 28):
            hi.pop(a, None)
    return out


def sda_bases(sec):
    """r13 and r2 from the lis/ori pairs of __init_registers."""
    b = {}
    for base, w, text in sec:
        if text:
            for x, y in zip(w, w[1:]):
                for r in (2, 13):
                    if r not in b and x >> 16 == 0x3C00 | r << 5 and y >> 16 == 0x6000 | r << 5 | r:
                        b[r] = (x & 0xFFFF) << 16 | y & 0xFFFF
    return b


def main():
    us, usbss = load(sys.argv[1])
    eu, eubss = load(sys.argv[2])
    names = {int(l.split()[0], 16): l.split()[1:] for l in open(sys.argv[3]) if l.strip()}
    starts = set(names)
    sa, sb = sda_bases(us), sda_bases(eu)
    print("sda", {k: hex(v) for k, v in sa.items()}, {k: hex(v) for k, v in sb.items()})
    if len(us) != len(eu):
        sys.exit("different section count")
    amap, votes = {}, collections.defaultdict(collections.Counter)
    for (ab, aw, text), (bb, bw, _) in zip(us, eu):
        f = mask_code if text else mask_data
        m = align(tuple(map(f, aw)), tuple(map(f, bw)))
        print("%08X %08X %s words %d/%d aligned %.2f%%" % (ab, bb, "text" if text else "data", len(aw), len(bw),
                                                          100 * len(m) / len(aw)))
        for i, j in m.items():
            amap[ab + 4 * i] = bb + 4 * j
            if not text and mask_data(aw[i]) != aw[i]:
                votes[aw[i]][bw[j]] += 1
        if text:
            ra = refs(ab, aw, sa, starts)
            rb = refs(bb, bw, sb, {bb + 4 * m[(s - ab) // 4] for s in starts if (s - ab) // 4 in m})
            for i, t in ra.items():
                if i in m and m[i] in rb:
                    votes[t][rb[m[i]]] += 1
    text = [(b, b + 4 * len(w)) for b, w, t in us if t]
    is_text = lambda x: any(l <= x < h for l, h in text)
    split = 0
    refmap = {}
    for t, c in votes.items():
        (best, n), total = c.most_common(1)[0], sum(c.values())
        if n * 4 >= total * 3:
            refmap[t] = best
        else:
            split += 1
    bad = [(t, e, amap[t]) for t, e in refmap.items() if t in amap and amap[t] != e]
    print("references %d, undecided %d, contradict alignment %d" % (len(refmap), split, len(bad)))
    full = dict(amap)
    full.update({t: e for t, e in refmap.items() if t not in amap or votes[t].total() > 1 or not is_text(t)})
    # functions
    fn, lost = {}, []
    for s in sorted(starts):
        (fn.__setitem__(s, full[s]) if s in full else lost.append(s))
    inv = collections.Counter(fn.values())
    print("functions %d mapped %d lost %d double %d order breaks %d" % (
        len(starts), len(fn), len(lost), sum(v > 1 for v in inv.values()),
        sum(a > b for a, b in zip(list(fn.values()), list(fn.values())[1:]))))
    # Functions only the other release has: call targets and pointers to code that no mapped function covers.
    have, extra_fn = set(fn.values()), set()
    code = {bb + 4 * k: w for bb, bw, t in eu if t for k, w in enumerate(bw)}
    known = sorted(have)
    inner = lambda v: v % 4 == 0 and v & 0xFFFF and code.get(v) and v not in have
    for bb, bw, t in eu:
        if t:
            found = {(v, False) for i, v in refs(bb, bw, sb, have).items() if bw[i] >> 26 == 18 and bw[i] & 1}
        else:
            # Constructor and destructor lists hold nothing but functions. Elsewhere a pointer next to another pointer
            # into the same function belongs to a jump table.
            listed = len(bw) > 1 and all(w == 0 or w in code for w in bw)
            same = lambda v, near: any(inner(n) and bisect.bisect(known, n) == bisect.bisect(known, v) for n in near)
            found = {(v, listed) for i, v in enumerate(bw) if inner(v) and (
                listed or code[v] >> 16 == 0x9421 or code[v] == 0x4E800020 or
                not same(v, bw[max(0, i - 1):i] + bw[i + 1:i + 2]))}
        for v, sure in found:
            before = code.get(v - 4)
            # A start follows a return, a jump or padding.
            if inner(v) and (sure or before in (0, 0x4E800020, 0x4E800420, 0x4C000064) or
                             before is not None and before >> 26 == 18 and not before & 1):
                extra_fn.add(v)
    # Functions only the stage modules call: tools/rso_link.py names its far jumps after the target.
    for path in sys.argv[6:]:
        with open(path) as f:
            extra_fn.update(v for v in (int(x, 16) for x in re.findall(r"farjump_([0-9A-Fa-f]{8})", f.read()))
                            if v in code and v not in have)
    print("extra functions", len(extra_fn))
    with open(sys.argv[4], "w") as o:
        for s, e in sorted(list(fn.items()) + [(None, v) for v in extra_fn], key=lambda t: t[1]):
            if s is None:
                o.write("%08x fn_%08X\n" % (e, e))
                continue
            extra = [re.sub("%08X" % s, "%08X" % e, x, flags=re.I) for x in names[s]]
            o.write(" ".join(["%08x" % e] + extra) + "\n")
    # Run-length form: from this US address on, up to the next line, the difference is constant.
    with open(sys.argv[5], "w") as o:
        o.write("# US address, other address: measured pairs where the difference changes\n")
        o.write("S %08X %08X\nS %08X %08X\n" % (sa[13], sb[13], sa[2], sb[2]))
        last = None
        for s, e in sorted(full.items()):
            if e - s != last:
                o.write("%08X %08X\n" % (s, e)); last = e - s
            end = s
        o.write("E %08X\n" % end)
    print("lost", [hex(x) for x in lost[:40]])
    return full, votes, amap


if __name__ == "__main__":
    main()
