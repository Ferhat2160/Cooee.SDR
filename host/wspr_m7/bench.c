/* Cortex-M7 instruction count of the WSPR decoder (host/wspr_m7/count.py):
 * decodes one captured slot that the harness writes into g_iq. Bare metal,
 * everything in RAM, run under Unicorn (no peripherals). */
#include "wspr_dec.h"

wspr_iq_t g_iq;
volatile int g_ndec;
volatile unsigned g_fano_cycles;
char g_text[WSPR_MAX_RESULTS][WSPR_MSG_LEN];

static void cb(const wspr_dec_result_t *r, void *u)
{
    int *n = u;
    if (*n < WSPR_MAX_RESULTS)
        for (int i = 0; i < WSPR_MSG_LEN; ++i) g_text[*n][i] = r->text[i];
    (*n)++;
}

void __attribute__((noinline)) bench_done(void) { for (;;) __asm volatile ("nop"); }

void bench_entry(void)
{
    *(volatile unsigned *)0xE000ED88 |= 0xFu << 20;     /* CPACR: FPU on */
    __asm volatile ("dsb\n isb");
    wspr_dec_cfg_t c;
    wspr_dec_default_cfg(&c);
    int n = 0;
    g_ndec = wspr_decode_iq(&g_iq, &c, cb, &n);
    g_fano_cycles = (unsigned)wspr_dec_last_stats()->fano_cycles;
    bench_done();
}

void *_sbrk(int inc) { (void)inc; return (void *)-1; }
