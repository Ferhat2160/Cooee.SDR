#!/usr/bin/env python3
"""Count Cortex-M7 instructions of the neural NR (host/hn_m7/bench.c) in Unicorn.
usage: count.py bench.elf bench.bin [model 0 CW | 1 voice]"""
import struct, subprocess, sys
from unicorn import *
from unicorn.arm_const import *

elf, binf = sys.argv[1:3]
args = [a for a in sys.argv[3:] if not a.startswith('--')]
model = int(args[0]) if args else 1
syms, fsyms = {}, []
for line in subprocess.check_output(['arm-none-eabi-nm', elf], text=True).splitlines():
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)
        if p[1] in 'Tt': fsyms.append((int(p[0], 16) & ~1, p[2]))
import bisect
funcs = sorted(fsyms); faddr = [a for a, _ in funcs]
profile = '--profile' in sys.argv
prof = {}
RAM, RAMSZ = 0x20000000, 32 << 20
mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
mu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M7)
mu.mem_map(RAM, RAMSZ)
mu.mem_map(0xE0000000, 0x100000)
mu.mem_write(RAM, open(binf, 'rb').read())
mu.mem_write(syms['g_model'], struct.pack('<i', model))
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
    if profile:
        f = funcs[bisect.bisect_right(faddr, addr) - 1][1]
        prof[f] = prof.get(f, 0) + n
mu.hook_add(UC_HOOK_BLOCK, on_block)
res = {'init': 0, 'blocks': []}
def on_mark(uc, addr, size, ud):
    k = uc.reg_read(UC_ARM_REG_R0)
    c = count[0]; count[0] = 0
    if k == 1: res['init'] = c
    elif k == 2: res['blocks'].append(c)
    elif k == 3: uc.emu_stop()
mu.hook_add(UC_HOOK_CODE, on_mark, begin=syms['mark'] & ~1, end=syms['mark'] & ~1)
mu.emu_start(syms['Reset_Handler'] | 1, 0xFFFFFFFF)
b = res['blocks']
tot = sum(b)
print(f"neural NR ({'CW' if model == 0 else 'voice'} model) on M7 (Unicorn): init {res['init']/1e6:.2f} M instructions")
sec = len(b) * 102 / 16000
print(f"  {tot/sec/1e6:.2f} M instructions per second of audio ({tot/sec/480e6*100:.2f} % of 480 MHz at 1 IPC)")
print(f"  per 102-sample block: largest {max(b)/1e3:.0f} k, smallest {min(b)/1e3:.0f} k instructions")
if profile:
    T = sum(prof.values())
    for f, n in sorted(prof.items(), key=lambda kv: -kv[1])[:14]:
        print(f'    {f:32s} {n / T * 100:5.1f} %')
e = struct.unpack('<f', mu.mem_read(syms['g_e'], 4))[0]
last = struct.unpack('<4f', mu.mem_read(syms['g_last'], 16))
print('  output: ' + ' '.join('%.6e' % v for v in (e,) + last))
