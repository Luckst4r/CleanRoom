#!/usr/bin/env python3
"""Recover the freq_pll tables from an AntRouter R3 cgminer binary.

The tables are arrays of

    struct freq_pll { const char *freq; uint32 fildiv1, fildiv2, vilpll; };

which is 16 bytes per entry on 32-bit MIPS. Entries are located by scanning
for words that dereference to a short numeric string ("100", "112.5", ...),
then walking forward while that keeps holding.

Usage:  extract_pll_tables.py <path-to-cgminer> [--start 0x10af6c]

Verified against usr/bin/cgminer from AntRouterR3LTCSIADASH20180815.bin
(md5 of the enclosing image is in ../README.md).
"""

import argparse
import json
import re
import struct
import sys

# ELF p_vaddr of the first PT_LOAD is 0x400000 with p_offset 0, so
# vaddr == file offset + 0x400000 for everything in the text/rodata image.
LOAD_BASE = 0x400000

# Chip type -> table, as dispatched by get_plldata(). See README.
CHIPTYPES = {1387: 0, 1485: 0, 1720: 1, 1760: 2}

FREQ_LABEL = re.compile(rb"[0-9]{2,4}(\.[0-9])?\Z")


def label_at(data, vaddr):
    """Return the freq label string at vaddr, or None if it isn't one."""
    off = vaddr - LOAD_BASE
    if off < 0 or off >= len(data) - 1:
        return None
    end = data.find(b"\x00", off)
    if end < 0 or end - off > 6 or end == off:
        return None
    s = data[off:end]
    return s.decode() if FREQ_LABEL.match(s) else None


def find_first_entry(data):
    """Scan for the first plausible struct freq_pll (ptr to a freq label)."""
    for off in range(0, len(data) - 16, 4):
        ptr = struct.unpack_from(">I", data, off)[0]
        if label_at(data, ptr) is None:
            continue
        # Require three more consecutive entries to reject stray matches.
        if all(
            label_at(data, struct.unpack_from(">I", data, off + 16 * k)[0])
            for k in range(1, 4)
        ):
            return off
    raise SystemExit("no freq_pll table found")


def walk(data, start):
    """Walk the contiguous run of struct freq_pll entries beginning at start."""
    rows, off = [], start
    while off <= len(data) - 16:
        ptr, fildiv1, fildiv2, vilpll = struct.unpack_from(">IIII", data, off)
        label = label_at(data, ptr)
        if label is None:
            break
        rows.append((LOAD_BASE + off, label, fildiv1, fildiv2, vilpll))
        off += 16
    return rows


def split_tables(rows):
    """Split the run into tables; each table restarts at a lower frequency."""
    tables, cur = [], []
    for row in rows:
        if cur and float(row[1]) < float(cur[-1][1]):
            tables.append(cur)
            cur = []
        cur.append(row)
    if cur:
        tables.append(cur)
    return tables


def decode(vilpll):
    """Split a vilpll word into its PLL dividers."""
    return {
        "fbdiv": (vilpll >> 16) & 0xFF,
        "refdiv": (vilpll >> 8) & 0xFF,
        "postdiv1": (vilpll >> 4) & 0xF,
        "postdiv2": vilpll & 0xF,
    }


def verify(table, ref_clk=25.0, tol=1.0):
    """Check the decoded dividers reproduce the labelled frequency."""
    bad = []
    for _, label, fildiv1, fildiv2, vilpll in table:
        d = decode(vilpll)
        fout = ref_clk * d["fbdiv"] / (d["refdiv"] * d["postdiv1"] * d["postdiv2"])
        if abs(fout - float(label)) >= tol:
            bad.append((label, "fout", round(fout, 2)))
        if fildiv1 != ((d["fbdiv"] << 12) | 0x40):
            bad.append((label, "fildiv1", hex(fildiv1)))
        if fildiv2 != ((d["postdiv1"] << 8) | 0x20):
            bad.append((label, "fildiv2", hex(fildiv2)))
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary")
    ap.add_argument("--start", type=lambda s: int(s, 0), default=None)
    ap.add_argument("--json", help="write the tables here")
    ap.add_argument("--chip", type=int, default=1720)
    args = ap.parse_args()

    data = open(args.binary, "rb").read()
    start = args.start if args.start is not None else find_first_entry(data)
    tables = split_tables(walk(data, start))

    for i, t in enumerate(tables):
        chips = [c for c, idx in CHIPTYPES.items() if idx == i]
        bad = verify(t)
        print(
            "table %d @0x%06x  entries=%3d  %s..%s MHz  chiptype=%s  encoding %s"
            % (
                i,
                t[0][0],
                len(t),
                t[0][1],
                t[-1][1],
                ",".join(str(c) for c in chips) or "?",
                "OK" if not bad else "MISMATCH %r" % bad[:3],
            )
        )

    idx = CHIPTYPES.get(args.chip)
    if idx is not None and idx < len(tables):
        print("\n/* chiptype %d */" % args.chip)
        for _, label, fildiv1, fildiv2, vilpll in tables[idx]:
            print('    { "%s", 0x%06x, 0x%04x, 0x%06x },' % (label, fildiv1, fildiv2, vilpll))

    if args.json:
        with open(args.json, "w") as fh:
            json.dump(tables, fh, indent=1)


if __name__ == "__main__":
    sys.exit(main())
