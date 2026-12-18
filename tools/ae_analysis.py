# Copyright (c) 2026 DuduPhudu
# SPDX-License-Identifier: MIT
"""Offline check of SkyPrecisionFix's addresses against an AE SkyrimSE.exe + its Address Library bin.

usage: python tools/ae_analysis.py <SkyrimSE.exe> <versionlib-1-6-XXXX-0.bin> [po3_MoonMod.dll]

Prints, for this exe: Stars/Moon vtables and their Update functions (with the IDs that resolve to them),
the Calendar singleton reads inside Stars::Update, which float it reads as fStarsRotateDays, the bytes
po3_MoonMod hooks inside Moon::Update, and whether po3_MoonMod.dll contains the pattern SkyPrecisionFix
patches.
"""
import struct
import sys

import capstone
import pefile

import addrlib

VTABLE_Stars_AE = 196521
VTABLE_Moon_AE = 196437
Calendar_AE = 400447

exe_path, bin_path = sys.argv[1], sys.argv[2]
po3_path = sys.argv[3] if len(sys.argv) > 3 else None

pe = pefile.PE(exe_path, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXCEPTION"]])
image_base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()
ids = addrlib.load(bin_path)
off2id = {}
for k, v in ids.items():
    off2id.setdefault(v, k)

funcs = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)


def func_range(rva):
    for b, e in funcs:
        if b == rva:
            return b, e
    return None


def q(rva):
    return struct.unpack_from("<Q", img, rva)[0]


def cstr(rva, n=64):
    s = img[rva:rva + n]
    return s.split(b"\0")[0].decode("latin1", "replace")


md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
md.detail = True


def disasm(rva, size):
    return list(md.disasm(bytes(img[rva:rva + size]), image_base + rva))


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp - image_base
    return None


cal_rva = ids[Calendar_AE]
print(f"Calendar singleton id {Calendar_AE} -> RVA 0x{cal_rva:X}")

for label, vid in (("Stars", VTABLE_Stars_AE), ("Moon", VTABLE_Moon_AE)):
    vt = ids[vid]
    upd = q(vt + 3 * 8) - image_base
    fr = func_range(upd)
    nxt = None
    if fr:
        # next function start in .pdata order
        later = [b for b, _ in funcs if b >= fr[1]]
        nxt = later[0] if later else None
    print(f"\n{label}: vtable id {vid} RVA 0x{vt:X}; vfunc[3] RVA 0x{upd:X} id {off2id.get(upd)}; "
          f".pdata range {fr and (hex(fr[0]), hex(fr[1]))}; next fn 0x{nxt or 0:X} id {off2id.get(nxt)}")
    if label == "Stars":
        size = (nxt - upd) if nxt else 0x440
        cal_reads = 0
        for ins in disasm(upd, size):
            t = rip_target(ins)
            if t is None:
                continue
            note = ""
            if t == cal_rva:
                cal_reads += 1
                note = "  <-- Calendar singleton"
            elif ins.mnemonic in ("movss", "mulss", "divss", "addss", "subss", "comiss", "cvtss2sd"):
                # A Setting: { vtable, value(+8), name(+0x10) }; the float read points at value
                name_ptr = q(t + 8) if t + 16 <= len(img) else 0
                name = cstr(name_ptr - image_base) if image_base <= name_ptr < image_base + len(img) else ""
                fid = off2id.get(t)
                note = f"  float@RVA 0x{t:X} id {fid} setting-name {name!r}"
            print(f"  +0x{ins.address - image_base - upd:03X} {ins.mnemonic} {ins.op_str}{note}")
        print(f"  Calendar reads in Stars::Update: {cal_reads}  (size used 0x{size:X})")
    else:
        for ins in disasm(upd, 0x180):
            off = ins.address - image_base - upd
            if 0x100 <= off <= 0x170:
                print(f"  +0x{off:03X} {ins.bytes.hex()} {ins.mnemonic} {ins.op_str}")

if po3_path:
    po3 = pefile.PE(po3_path, fast_load=True)
    data = po3.get_memory_mapped_image()
    prefix = bytes.fromhex("488B08 488B4128 4885C0 7407 F30F104034 EB08 F30F1005".replace(" ", ""))
    suffix = bytes.fromhex("0F5AF0")
    hits = [i for i in range(len(data) - 30) if data[i:i + 23] == prefix and data[i + 27:i + 30] == suffix]
    print(f"\npo3_MoonMod inline pattern hits: {[hex(h) for h in hits]}")
