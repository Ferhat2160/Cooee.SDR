#!/usr/bin/env python3
"""Boot build/malahit.elf in Unicorn (Cortex-M7), fake peripheral ready bits,
and record: tuner/codec/shift-register bus words, and final SAI/DMA/RCC register
values. Compares them with what stock 1.10d programs. Host-only smoke test.

usage: tools/fw_smoke.py build/malahit.elf build/malahit.bin
"""
import struct, subprocess, sys
from unicorn import *
from unicorn.arm_const import *

elf, binf = sys.argv[1], sys.argv[2]
syms = {}
for line in subprocess.check_output(['arm-none-eabi-nm', elf], text=True).splitlines():
    p = line.split()
    if len(p) == 3: syms[p[2]] = int(p[0], 16)
img = open(binf, 'rb').read()

mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
mu.mem_map(0x08000000, 0x200000); mu.mem_write(0x08000000, img)
for base, size in [(0x20000000,0x20000),(0x24000000,0x80000),(0x30000000,0x48000),(0x38000000,0x10000),
                   (0x40000000,0x100000),(0x48000000,0x100000),(0x50000000,0x10000),(0x52000000,0x10000),
                   (0x58000000,0x30000),(0x5c000000,0x10000),(0xe0000000,0x100000),(0x0,0x10000)]:
    mu.mem_map(base, size)

regs = {}
def rd32(a): return struct.unpack('<I', mu.mem_read(a, 4))[0]
def wr32(a, v): mu.mem_write(a, struct.pack('<I', v & 0xffffffff))
cyc = [0]
RCC, PWR = 0x58024400, 0x58024800
def on_read(uc, acc, addr, size, val, ud):
    if addr == RCC + 0x00: wr32(addr, rd32(addr) | (1<<17)|(1<<25)|(1<<27)|(1<<13)|(1<<2)|(1<<29))  # HSERDY PLL1/2RDY HSI48RDY
    elif addr == RCC + 0x10: v = rd32(addr); wr32(addr, (v & ~0x38) | ((v & 7) << 3))                # SWS = SW
    elif addr == PWR + 0x04: wr32(addr, rd32(addr) | (1<<13))                                         # ACTVOSRDY
    elif addr == PWR + 0x18: wr32(addr, rd32(addr) | (1<<13))                                         # VOSRDY
    elif addr == 0xE0001004: cyc[0] += 50000; wr32(addr, cyc[0])                                       # DWT->CYCCNT
    elif addr == 0x5C001000: wr32(addr, 0x20036450)                                                    # DBGMCU IDCODE rev V
    elif addr == 0x40003C14: wr32(addr, 0x1002)                                                        # SPI3 SR: TXC|TXP
    elif addr == 0x40020000: wr32(addr, 1 << 21)                                                       # DMA1 LISR: TCIF2
    elif addr == 0x40005C18: wr32(addr, 1 << 4)                                                        # I2C3 ISR: NACK (no touch chip)
def on_write(uc, acc, addr, size, val, ud):
    regs[addr] = val
mu.hook_add(UC_HOOK_MEM_READ, on_read, begin=0x40000000, end=0xE00FFFFF)
mu.hook_add(UC_HOOK_MEM_WRITE, on_write, begin=0x40000000, end=0x5FFFFFFF)

log = []
taps = {syms['lcd_bus_cmd']: 'LCD', syms['msi001_write24']: 'MSI', syms['codec_write']: 'CODEC', syms['fe_sr_write']: 'SR', syms['fe_bpf_lines']: 'BPF'}
main_loop_hit = [False]
def on_code(uc, addr, size, ud):
    if addr in taps:
        r0, r1 = uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1)
        if taps[addr] == 'LCD':
            n = uc.reg_read(UC_ARM_REG_R2)
            log.append(('LCD', r0, bytes(uc.mem_read(r1, n)) if n else b''))
        else:
            log.append((taps[addr], r0, r1))
    if addr == syms['ftx_rx_decode_pending']: main_loop_hit[0] = True; uc.emu_stop()
for a in taps: mu.hook_add(UC_HOOK_CODE, on_code, begin=a, end=a)
mu.hook_add(UC_HOOK_CODE, on_code, begin=syms['ftx_rx_decode_pending'], end=syms['ftx_rx_decode_pending'])
# Unicorn does not deliver IRQs: fake one SAI block so the DSP path runs once
sp, reset = struct.unpack('<II', img[:8])
mu.reg_write(UC_ARM_REG_SP, sp)
try:
    mu.emu_start(reset, 0xFFFFFFFF, count=60_000_000)
except UcError as e:
    print('EMU ERROR', e, hex(mu.reg_read(UC_ARM_REG_PC))); sys.exit(1)

def check(name, got, want):
    global ok
    good = got == want
    ok &= good
    print(f"  {'OK ' if good else 'BAD'} {name:34s} {got!s:>14} {'' if good else '(stock: '+str(want)+')'}")

ok = True
print('reached main loop:', 'yes' if main_loop_hit[0] else 'NO')
ok &= main_loop_hit[0]
r = lambda a: regs.get(a)
SAIA, SAIB = 0x40015804, 0x40015824
print('SAI1 / DMA (vs stock 1.10d):')
check('SAI1_A CR1 (w/o DMAEN,SAIEN)', hex(r(SAIA) & ~0x30000 if r(SAIA) else 0), hex(0x280))
check('SAI1_B CR1 (w/o DMAEN,SAIEN)', hex(rd32(SAIB) & ~0x30000), hex(0x683))
check('SAI1_A FRCR', hex(rd32(SAIA+8)), hex(0x50f1f))
check('SAI1_A SLOTR', hex(rd32(SAIA+0xc)), hex(0x30140))
check('SAI1_A CR2', hex(rd32(SAIA+4)), hex(4))
check('DMAMUX1 ch9 (Stream1)', rd32(0x40020824), 87)
check('DMAMUX1 ch13 (Stream5)', rd32(0x40020834), 88)
check('DMA2 S1 CR (w/o EN)', hex(rd32(0x40020428) & ~1), hex(0x62c40))
check('DMA2 S5 CR (w/o EN)', hex(rd32(0x40020488) & ~1), hex(0x62c10))
check('DMA2 S1/S5 NDTR', (rd32(0x4002042c), rd32(0x4002048c)), (4096, 4096))
print('Clocks:')
check('PLL2 N/P (Fs=160k)', ((rd32(RCC+0x38) & 0x1ff)+1, ((rd32(RCC+0x38)>>9)&0x7f)+1), (512, 25))
check('PLL1 N/P', ((rd32(RCC+0x30) & 0x1ff)+1, ((rd32(RCC+0x30)>>9)&0x7f)+1), (480, 2))
check('DIVM1/DIVM2', (((rd32(RCC+0x28)>>4)&0x3f), ((rd32(RCC+0x28)>>12)&0x3f)), (11, 11))
check('SAI1SEL (PLL2P)', rd32(RCC+0x50) & 7, 1)
check('USBSEL (HSI48)', (rd32(RCC+0x54) >> 20) & 3, 3)
print('Bus traffic:')
codec = [(a & 0x7f, b & 0x1ff) for k, a, b in log if k == 'CODEC']
stock_codec = [(0,0x1ff),(49,6),(1,0x10d),(2,0x1bf),(3,0x6f),(4,0x10),(6,0),(7,0),(10,0),(14,0x108),(43,0x10),(9,0x50),
               (13,0xde),(50,1),(51,1),(44,0x33),(45,0x180),(46,0x180),(65,0x114),(52,0x180),(53,0x180),(55,0x180),
               (54,0x180),(11,0x1ff),(12,0x1ff),(15,0x1ff),(16,0x1ff)]
check('codec init == stock sequence', codec[:len(stock_codec)] == stock_codec, True)
msi = ['%06x' % a for k, a, b in log if k == 'MSI']
check('MSI001 init == stock', msi[:9], ['063000','014001','201982','000003','000004','000205','1f4286','023e10','014001'])
print('  MSI001 tune words for 14.062 MHz LO:', ' '.join(msi[9:]))
print('  shift register writes:', ' '.join('%02x' % a for k, a, b in log if k == 'SR'))
print('  band lines:', ' '.join(format(a, '06b') for k, a, b in log if k == 'BPF'))
print('Display / touch (vs stock 1.10d):')
lcd = [(a & 0xff, b) for k, a, b in log if k == 'LCD' and a not in (0x2a, 0x2b, 0x2c)]
stock_lcd = [(0xe0, bytes([0,3,9,8,0x16,0xa,0x3f,0x78,0x4c,9,0xa,8,0x16,0x1a,0xf])),
             (0xe1, bytes([0,0x16,0x19,3,0xf,5,0x32,0x45,0x46,4,0xe,0xd,0x35,0x37,0xf])),
             (0x0e, b'\x0e'), (0xc0, b'\x17\x15'), (0xc1, b'\x41'), (0xc5, b'\x00\x12\x80'), (0x36, b'\x28'),
             (0x3a, b'\x66'), (0xb0, b'\x81'), (0xb1, b'\xa0\x1f'), (0xb4, b'\x02'), (0xb6, b'\x02\x02'),
             (0xe9, b'\x00'), (0xf7, b'\xa9\x51\x2c\x82'), (0x11, b''), (0x29, b'')]
check('ILI9488 init == stock sequence', lcd[:len(stock_lcd)] == stock_lcd, True)
check('SPI3 CFG1 (8-bit, TXDMAEN, /2)', hex(rd32(0x40003C08)), hex(0x8007))
check('SPI3 CFG2 (mode 3, master, SSM)', hex(rd32(0x40003C0C)), hex(0x17400000))
check('SPI123SEL (pll1_q)', (rd32(RCC+0x50) >> 12) & 7, 0)
check('DMAMUX1 ch2 (DMA1 S2 <- SPI3_TX)', rd32(0x40020808), 62)
check('TIM4 PSC/ARR/CCR3 (backlight)', (rd32(0x40000828), rd32(0x4000082C), rd32(0x4000083C)), (2, 1279, 639))
check('I2C3 TIMINGR', hex(rd32(0x40005C10)), hex(0x40912732))
print('Input (vs stock 1.10d 0x0800f778):')
check('EXTI rising edges lines 0-3', rd32(0x58000000) & 0xf, 0xf)
check('EXTI falling edges lines 0-3', rd32(0x58000004) & 0xf, 0xf)
check('EXTI CPU mask lines 0-3', rd32(0x58000080) & 0xf, 0xf)
check('SYSCFG EXTICR1 (port C)', hex(rd32(0x58000408) & 0xffff), hex(0x2222))
check('PC0..PC3 pull-up', hex(rd32(0x5802080C) & 0xff), hex(0x55))
nwin = sum(1 for k, a, b in log if k == 'LCD' and a == 0x2c)
print(f'  screen drawn with {nwin} window writes before the main loop; boot continued without touch chip')
print('ALL OK' if ok else 'MISMATCHES ABOVE')
sys.exit(0 if ok else 1)
