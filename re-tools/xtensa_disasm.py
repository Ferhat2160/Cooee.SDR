#!/usr/bin/env python3
"""
Xtensa (ESP32 LX6) disassembler for GoldenRadio firmware segments.
Uses capstone 6 (CS_ARCH_XTENSA). Operates on segments carved from the
ESP32 app image at their real load addresses, so addresses printed match
what the firmware sees.

Usage:
  pip install --break-system-packages --pre capstone   # capstone >= 6.0.0
  python3 xtensa_disasm.py <load_addr_hex> [num_bytes]
      e.g.  python3 xtensa_disasm.py 0x400d0060 128

Segment map (carve with the loader below if seg_*.bin are absent):
  drom  0x3f400020  irom 0x400d0020  iram0 0x40080000
  dram  0x3ffbdb60  iram1 0x40087ab0
"""
import sys, struct
from capstone import Cs, CS_ARCH_XTENSA, CS_MODE_XTENSA_ESP32

SEGS = [  # name, load_addr, file_offset_in_app.bin, length
    ("drom",  0x3f400020, 0x000018, 0xa0528),
    ("dram",  0x3ffbdb60, 0x0a0548, 0x08010),
    ("iram0", 0x40080000, 0x0a8560, 0x07ab0),
    ("irom",  0x400d0020, 0x0b0018, 0x11983c),
    ("iram1", 0x40087ab0, 0x1c985c, 0x0e020),
]

def carve(app="app.bin"):
    d = open(app, "rb").read()
    for n, la, fo, ln in SEGS:
        open(f"seg_{n}.bin", "wb").write(d[fo:fo+ln])

def seg_for(addr):
    for n, la, fo, ln in SEGS:
        if la <= addr < la + ln:
            return n, la
    return None, None

def disasm(addr, nbytes=128):
    name, la = seg_for(addr)
    if not name:
        print(f"address {addr:#x} not in any segment"); return
    data = open(f"seg_{name}.bin", "rb").read()
    off = addr - la
    md = Cs(CS_ARCH_XTENSA, CS_MODE_XTENSA_ESP32)
    for ins in md.disasm(data[off:off+nbytes], addr):
        print(f"{ins.address:#010x}: {ins.bytes.hex():<12} {ins.mnemonic:<10} {ins.op_str}")

if __name__ == "__main__":
    import os
    if not os.path.exists("seg_irom.bin") and os.path.exists("app.bin"):
        carve()
    a = int(sys.argv[1], 16)
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 128
    disasm(a, n)
