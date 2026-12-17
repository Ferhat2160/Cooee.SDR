/* Golden vectors from STOCK 1.10d (Unicorn emulation of 0x08007eb4, 0x080076f0,
 * 0x0800776c): band lines, LF preselector and attenuator bus sequences. */
#include "frontend.h"
#include <stdio.h>
#include <string.h>
static uint8_t seq[64]; static int nseq;
void fe_bpf_lines(uint8_t v) { (void)v; }
void fe_sr_write(uint8_t b) { if (nseq < 64) seq[nseq++] = b; }
void fe_preamp(bool on) { (void)on; }
static char coil[64]; static int ncoil; static uint32_t delayed;
void fe_delay_us(uint32_t us) { delayed += us; if (ncoil < 63) coil[ncoil++] = 'd'; }
void fe_relay_coil(bool hiz, bool on) { if (ncoil < 63) coil[ncoil++] = hiz ? (on ? 'H' : 'h') : (on ? 'L' : 'l'); }
static int relay(bool hiz, uint32_t f, const char *want)
{
    ncoil = 0; delayed = 0; fe_set_antenna(hiz, f); coil[ncoil] = 0;
    if (strcmp(coil, want) || (*want && delayed != 10000)) { printf("FAIL relay hiz %d %u Hz: \"%s\" want \"%s\" (%u us)\n", hiz, f, coil, want, delayed); return 1; }
    return 0;
}
int main(void)
{
    int fails = 0;
    static const struct { uint32_t f; uint8_t code; } BPF[] = {
        {10000,0x14},{11999999,0x14},{12000000,0x0c},{26999999,0x0c},{27000000,0x30},{59999999,0x30},
        {60000000,0x08},{119999999,0x08},{120000000,0x0b},{249999999,0x0b},{250000000,0x09},
        {999999999,0x09},{1000000000,0x0a},{2000000000,0x0a} };
    for (unsigned i = 0; i < sizeof BPF / sizeof *BPF; ++i)
        if (fe_bpf_code(BPF[i].f) != BPF[i].code) { printf("FAIL bpf %u: %02x want %02x\n", BPF[i].f, fe_bpf_code(BPF[i].f), BPF[i].code); fails++; }
    static const struct { uint32_t f; uint8_t code; } LF[] = {
        {10000,0x1c},{539999,0x1c},{540000,0x1c},{540001,0x16},{1000000,0x16},{1499999,0x16},{1500000,0x16},
        {1500001,0x02},{4499999,0x02},{4500000,0x02},{4500001,0x08},{7000000,0x08},{30000000,0x08} };
    for (unsigned i = 0; i < sizeof LF / sizeof *LF; ++i)
        if (fe_lf_code(LF[i].f) != LF[i].code) { printf("FAIL lf %u: %02x want %02x\n", LF[i].f, fe_lf_code(LF[i].f), LF[i].code); fails++; }
    static const struct { uint8_t db; uint8_t s[22]; } ATT[] = {
        { 1, {0x00,0x00,0x00,0x40,0x40,0x00,0x40,0x40,0x00,0x40,0x40,0x00,0x40,0xc0,0x80,0xc0,0x40,0x00,0x40,0x40,0x60,0x20}},
        {10, {0x00,0x00,0x00,0x40,0xc0,0x80,0xc0,0x40,0x00,0x40,0xc0,0x80,0xc0,0x40,0x00,0x40,0x40,0x00,0x40,0x40,0x60,0x20}},
        {31, {0x00,0x80,0x80,0xc0,0xc0,0x80,0xc0,0xc0,0x80,0xc0,0xc0,0x80,0xc0,0xc0,0x80,0xc0,0x40,0x00,0x40,0x40,0x60,0x20}} };
    for (unsigned i = 0; i < 3; ++i) {
        fe_init(); nseq = 0;
        fe_set_attenuator_db(ATT[i].db);
        if (nseq != 22 || memcmp(seq, ATT[i].s, 22)) { printf("FAIL att %d dB sequence\n", ATT[i].db); fails++; }
    }
    /* HF board relay (stock 0x08009410, rule 0x0800e746): H/L = Hi-Z (PD11) / 50 ohm (PD8)
     * coil on, lower case = off, d = 10 ms wait. First call always pulses. */
    fe_init();
    fails += relay(false, 7000000, "hLdl");          /* boot: 50 ohm pulsed even unchanged */
    fails += relay(false, 7100000, "");              /* no change, no pulse */
    fails += relay(true, 7100000, "lHdh");           /* Hi-Z */
    fails += relay(true, 50000000, "");              /* 50 MHz still Hi-Z */
    fails += relay(true, 50000001, "hLdl");          /* above 50 MHz: forced 50 ohm */
    fails += relay(true, 145000000, "");
    fails += relay(true, 14000000, "lHdh");          /* back to HF: Hi-Z again */
    fails += relay(false, 14000000, "hLdl");
    fe_init();
    fails += relay(true, 3500000, "lHdh");           /* boot with Hi-Z set */
    printf(fails ? "FAILED\n" : "PASSED (front-end matches stock 1.10d)\n");
    return fails;
}
