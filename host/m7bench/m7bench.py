#!/usr/bin/env python3
"""Count Cortex-M7 instructions of the FT8/FT4 decode (new ftx_rx vs the old
receiver ftx0_*) by running host/m7bench/bench.c in Unicorn.

usage: m7bench.py bench.elf bench.bin audio.f32 ft8|ft4 [passes=N] [fine=N] [--profile]
The audio file is float32 16 kHz mono starting 0.3 s before a slot
(test_ftx_sens dump). Prints instructions for the capture (push) phase and the
decode, and decodes found, for both receivers.
"""
import struct, subprocess, sys
from unicorn import *
from unicorn.arm_const import *

elf, binf, audiof, proto = sys.argv[1:5]
opt = dict(a.split('=') for a in sys.argv[5:] if '=' in a)     # passes=N fine=N
passes, fine = int(opt.get('passes', 0)), int(opt.get('fine', 0))
syms, fsyms = {}, []
for line in subprocess.check_output(['arm-none-eabi-nm', elf], text=True).splitlines():
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)
        if p[1] in 'Tt': fsyms.append((int(p[0], 16) & ~1, p[2]))
img = open(binf, 'rb').read()
audio = open(audiof, 'rb').read()
RAM, RAMSZ = 0x20000000, 32 << 20

def is32(hw): return (hw >> 11) in (0x1D, 0x1E, 0x1F)

import bisect
funcs = sorted(fsyms)
faddr = [a for a, _ in funcs]
def func_of(addr):
    i = bisect.bisect_right(faddr, addr) - 1
    return funcs[i][1] if i >= 0 else '?'
profile = '--profile' in sys.argv

def run(which):
    mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    mu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M7)
    mu.mem_map(RAM, RAMSZ)
    mu.mem_map(0xE0000000, 0x100000)
    mu.mem_write(RAM, img)
    w32 = lambda name, v: mu.mem_write(syms[name], struct.pack('<i', v))
    mu.mem_write(syms['g_audio'], audio[:16 * 16000 * 4])
    w32('g_n', min(len(audio) // 4, 16 * 16000)); w32('g_which', which); w32('g_proto', 1 if proto == 'ft4' else 0)
    w32('g_passes', passes); w32('g_fine', fine)
    mu.reg_write(UC_ARM_REG_SP, RAM + RAMSZ - 16)
    cache, count, prof = {}, [0], {}
    def on_block(uc, addr, size, ud):
        n = cache.get((addr, size))
        if n is None:
            code = bytes(uc.mem_read(addr, size)); n = 0; i = 0
            while i < size:
                hw = code[i] | (code[i + 1] << 8)
                i += 4 if is32(hw) else 2; n += 1
            cache[(addr, size)] = (n, func_of(addr))
            n = cache[(addr, size)]
        count[0] += n[0]
        if profile and phase_now[0] == 'decode': prof[n[1]] = prof.get(n[1], 0) + n[0]
    phase_now = ['']
    mark = syms['mark']
    res = {}
    h = mu.hook_add(UC_HOOK_BLOCK, on_block)
    # phases: reset..mark(1) init, mark(1)..mark(2) push, mark(2)..mark(3) decode
    pc = syms['Reset_Handler'] | 1
    for phase in ('init', 'push', 'decode'):
        count[0] = 0
        phase_now[0] = phase
        mu.emu_start(pc, mark)                     # runs until the next mark() entry
        res[phase] = count[0]
        mu.reg_write(UC_ARM_REG_PC, mark | 1)
        lr = mu.reg_read(UC_ARM_REG_LR)
        mu.reg_write(UC_ARM_REG_PC, lr)            # skip mark(): return to the caller
        pc = lr
    nd = struct.unpack('<i', mu.mem_read(syms['g_ndec'], 4))[0]
    texts = [bytes(mu.mem_read(syms['g_text'] + 40 * i, 40)).split(b'\0')[0].decode() for i in range(min(nd, 64))]
    if profile:
        for f, n in sorted(prof.items(), key=lambda x: -x[1])[:25]: print(f'    {n / 1e6:8.1f} M  {f}')
    return res, texts

for which, name in ((0, 'baseline (ft8_lib monitor + decode, 1 pass)'), (1, 'new ftx_rx (defaults%s)' % ''.join(f', {k}={v}' for k, v in opt.items()))):
    r, texts = run(which)
    print(f'{name}: {len(texts)} decodes')
    print(f'  push  {r["push"] / 1e6:8.1f} M instructions for the captured slot')
    print(f'  decode {r["decode"] / 1e6:7.1f} M instructions -> {r["decode"] / 480e6 * 1e3:6.0f} ms at 480 MHz, CPI 1 '
          f'({r["decode"] * 0.8 / 480e6 * 1e3:.0f}..{r["decode"] * 1.5 / 480e6 * 1e3:.0f} ms for CPI 0.8..1.5)')
