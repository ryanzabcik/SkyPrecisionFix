# Copyright (c) 2026 DuduPhudu
# SPDX-License-Identifier: MIT
"""Minimal reader for Address Library for SKSE Plugins .bin files (format 1 = SE, 2 = AE).

Used by tools/ae_analysis.py to check the IDs SkyPrecisionFix uses against a real SkyrimSE.exe.
"""
import struct


def load(path):
    b = open(path, "rb").read()
    pos = 0

    def rd(fmt):
        nonlocal pos
        v = struct.unpack_from(fmt, b, pos)
        pos += struct.calcsize(fmt)
        return v if len(v) > 1 else v[0]

    fmt = rd("<I")
    if fmt not in (1, 2):
        raise ValueError(f"unsupported format {fmt}")
    rd("<4I")
    name_len = rd("<I")
    pos += name_len
    ptr_size = rd("<i")
    count = rd("<i")
    id2off = {}
    prev_id = prev_off = 0
    for _ in range(count):
        t = rd("<B")
        lo, hi = t & 0xF, t >> 4
        if lo == 0: i = rd("<Q")
        elif lo == 1: i = prev_id + 1
        elif lo == 2: i = prev_id + rd("<B")
        elif lo == 3: i = prev_id - rd("<B")
        elif lo == 4: i = prev_id + rd("<H")
        elif lo == 5: i = prev_id - rd("<H")
        elif lo == 6: i = rd("<H")
        elif lo == 7: i = rd("<I")
        else: raise ValueError("bad id tag")
        base = prev_off // ptr_size if hi & 8 else prev_off
        h = hi & 7
        if h == 0: o = rd("<Q")
        elif h == 1: o = base + 1
        elif h == 2: o = base + rd("<B")
        elif h == 3: o = base - rd("<B")
        elif h == 4: o = base + rd("<H")
        elif h == 5: o = base - rd("<H")
        elif h == 6: o = rd("<H")
        elif h == 7: o = rd("<I")
        if hi & 8:
            o *= ptr_size
        id2off[i] = o
        prev_id, prev_off = i, o
    return id2off
