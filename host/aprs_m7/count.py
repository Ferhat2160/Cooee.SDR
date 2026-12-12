#!/usr/bin/env python3
"""Count Cortex-M7 instructions of aprs_rx_push() (host/aprs_m7/bench.c) in
Unicorn. usage: count.py bench.elf bench.bin audio.f32
Prints instructions per second of audio and the largest single push."""
import struct, subprocess, sys
from unicorn import *
from unicorn.arm_const import *

elf, binf, audiof = sys.argv[1:4]
syms = {}
for line in subprocess.check_output(['arm-none-eabi-nm', elf], text=True).splitlines():
    p = line.split()
    if len(p) == 3: syms[p[2]] = int(p[0], 16)
img = open(binf, 'rb').read()
audio = open(audiof, 'rb').read()[:40 * 16000 * 4]
RAM, RAMSZ = 0x20000000, 32 << 20
mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
mu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M7)
mu.mem_map(RAM, RAMSZ)
mu.mem_map(0xE0000000, 0x100000)
mu.mem_write(RAM, img)
mu.mem_write(syms['g_audio'], audio)
mu.mem_write(syms['g_n'], struct.pack('<i', len(audio) // 4))
mu.reg_write(UC_ARM_REG_SP, RAM + RAMSZ - 16)
def is32(hw): return (hw >> 11) in (0x1D, 0x1E, 0x1F)
cache, count = {}, [0]
def on_block(uc, addr, size, ud):
    n = cache.get((addr, size))
    if n is None:
        code = bytes(uc.mem_read(addr, size)); n = 0; i = 0
        while i < size:
            hw = code[i] | (code[i + 1] << 8); i += 4 if is32(hw) else 2; n += 1
        cache[(addr, size)] = n
    count[0] += n
mu.hook_add(UC_HOOK_BLOCK, on_block)
mark = syms['mark'] & ~1
per = []
def on_mark(uc, addr, size, ud):
    k = uc.reg_read(UC_ARM_REG_R0)
    per.append((k, count[0])); count[0] = 0
    if k == 2: uc.emu_stop()
mu.hook_add(UC_HOOK_CODE, on_mark, begin=mark, end=mark)
mu.emu_start(syms['Reset_Handler'] | 1, 0xFFFFFFFF)
init = per[0][1]
pushes = [c for k, c in per[1:] if k == 1]
secs = len(pushes) * 1024 / 16000
tot = sum(pushes)
npk = struct.unpack('<i', mu.mem_read(syms['g_npk'], 4))[0]
mem = struct.unpack('<I', mu.mem_read(syms['g_mem'], 4))[0]
print(f'aprs_rx (default cfg) on M7 (Unicorn): {secs:.1f} s audio, {npk} packets, heap {mem} B')
print(f'  create {init / 1e6:.2f} M instr; push {tot / secs / 1e6:.2f} M instr per s of audio '
      f'-> {tot / secs / 480e6 * 100:.2f} % of 480 MHz at CPI 1')
print(f'  largest push {max(pushes) / 1e6:.2f} M instr -> {max(pushes) / 480e3:.2f} ms at 480 MHz CPI 1 '
      f'({max(pushes) * 1.5 / 480e3:.2f} ms at CPI 1.5)')
