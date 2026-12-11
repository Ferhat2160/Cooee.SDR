#!/usr/bin/env python3
"""Count Cortex-M7 instructions spent by wspr_decode_iq() on captured slots.

usage: count.py bench.elf bench.bin slot*.iq
The .iq files are wspr_iq_t images written by `WSPR_DUMP_DIR=dir ./test_wspr`.
Runs the bare-metal bench (wspr_m7/bench.c) in Unicorn in chunks of 1 M
instructions and reports the total (+-1 M). Unicorn has no cycle model: on the
M7 at 480 MHz expect roughly 1.0-1.5 clocks per instruction (I/D caches on,
code in flash, data in AXI SRAM/DTCM). The bench is built with the
single-precision FPU (Unicorn lacks double VFP), so the few double operations
are soft-float here.
"""
import struct, subprocess, sys
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_PC

elf, binf = sys.argv[1], sys.argv[2]
syms = {}
for line in subprocess.check_output(['arm-none-eabi-nm', elf], text=True).splitlines():
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)
img = open(binf, 'rb').read()
CHUNK = 1_000_000
for iqf in sys.argv[3:]:
    mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    mu.mem_map(0x20000000, 0x400000)
    mu.mem_map(0xE0000000, 0x100000)
    mu.mem_write(0x20000000, img)
    mu.mem_write(syms['g_iq'], open(iqf, 'rb').read())
    mu.reg_write(UC_ARM_REG_SP, 0x20400000 - 64)
    pc, done, total = syms['bench_entry'] | 1, syms['bench_done'], 0
    while True:
        mu.emu_start(pc, done, count=CHUNK)
        pc = mu.reg_read(UC_ARM_REG_PC)
        if pc == done:
            break
        total += CHUNK
        pc |= 1
    nd = struct.unpack('<i', mu.mem_read(syms['g_ndec'], 4))[0]
    fc = struct.unpack('<I', mu.mem_read(syms['g_fano_cycles'], 4))[0]
    texts = [bytes(mu.mem_read(syms['g_text'] + 24 * i, 24)).split(b'\0')[0].decode() for i in range(min(nd, 32))]
    mi = (total + CHUNK / 2) / 1e6
    print(f"{iqf.split('/')[-1]}: {mi:.0f} M instructions (~{mi / 480:.2f}-{mi * 1.5 / 480:.2f} s at 480 MHz), "
          f"{nd} decodes, Fano {fc / 1e6:.1f} Mcycles: {', '.join(texts)}")
