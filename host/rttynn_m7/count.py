#!/usr/bin/env python3
"""Count Cortex-M7 instructions of rttynn_net runs and its front end
(host/rttynn_m7/bench.c) in Unicorn. usage: count.py bench.elf bench.bin golden.bin"""
import struct, subprocess, sys
from unicorn import *
from unicorn.arm_const import *

elf, binf, gold = sys.argv[1:4]
syms = {}
for line in subprocess.check_output(['arm-none-eabi-nm', elf], text=True).splitlines():
    p = line.split()
    if len(p) == 3: syms[p[2]] = int(p[0], 16)
img = open(binf, 'rb').read()
g = open(gold, 'rb').read()
ns, T0, N0 = struct.unpack('<III', g[4:16])
raw = 16 + 2 * ns
audio = [v / 8192.0 for v in struct.unpack('<%dh' % 16000, g[16:16 + 32000])]
RAM, RAMSZ = 0x20000000, 32 << 20
mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
mu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M7)
mu.mem_map(RAM, RAMSZ)
mu.mem_map(0xE0000000, 0x100000)
mu.mem_write(RAM, img)
mu.mem_write(syms['g_spec'], g[raw:raw + T0 * 25 * 4])
mu.mem_write(syms['g_audio'], struct.pack('<16000f', *audio))
mu.mem_write(syms['g_T0'], struct.pack('<i', T0))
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
runs, cur = [], {'tot': 0, 'max': 0, 'steps': 0, 'maxst': ''}
ST = ['idle', 'norm', 'gn1', 'gn2', 'proj', 'ffn1', 'kv', 'att', 'outp', 'cvin', 'dw', 'cvout', 'ffn2', 'out']
stage, st_now, init, fe = {}, [0], [0], [0]
smem = syms['s_mem']
def on_mark(uc, addr, size, ud):
    k = uc.reg_read(UC_ARM_REG_R0)
    c = count[0]; count[0] = 0
    if k == 0: init[0] = c
    elif k == 5: fe[0] = c
    elif k == 4: cur.update(tot=c, max=0, steps=0); stage.clear()
    elif k in (1, 3):
        nm = ST[st_now[0]]
        cur['tot'] += c; cur['steps'] += 1
        if c > cur['max']: cur['max'], cur['maxst'] = c, nm
        stage[nm] = stage.get(nm, 0) + c
        if k == 3:
            T = struct.unpack('<i', uc.mem_read(syms['g_T'], 4))[0]
            runs.append((T, cur['tot'], cur['steps'], cur['max'], cur['maxst'], dict(stage)))
    elif k == 2: uc.emu_stop()
    st_now[0] = struct.unpack('<i', uc.mem_read(smem + 20, 4))[0]
mu.hook_add(UC_HOOK_CODE, on_mark, begin=syms['mark'] & ~1, end=syms['mark'] & ~1)
mu.emu_start(syms['Reset_Handler'] | 1, 0xFFFFFFFF)
print(f'rttynn on M7 (Unicorn): init (model CRC) {init[0]/1e6:.1f} M instructions; front end {fe[0]/1e6:.2f} M per second of audio')
for T, tot, steps, mx, mxs, sg in runs:
    print(f'  window {T * 0.0075:4.1f} s ({T} frames): {tot/1e6:6.1f} M instructions in {steps} steps, largest step {mx/1e6:.2f} M ({mxs})')
    print('     ' + ', '.join(f'{k} {v/1e6:.1f}M' for k, v in sorted(sg.items(), key=lambda kv: -kv[1])))
