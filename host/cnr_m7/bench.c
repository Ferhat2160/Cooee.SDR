/* bench.c — the Cooee NR network (dsp/ap_cnr.c) on a Cortex-M7 build in Unicorn
 * (hn_m7/count.py): instructions for init and per 10 ms hop (whole hops, as one block each). */
#include "ap_cnr.h"

static ap_cnr_t c;
static float x[CNR_HOP], y[CNR_HOP];
volatile int g_model, g_mark;
volatile float g_e;

__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

int main(void)
{
    mark(0);
    ap_cnr_init(&c);
    mark(1);
    unsigned r = 1;
    float cs = 1.0f, sn = 0.0f;
    const float cr = 0.95324f, sr = 0.30224f;             /* 470 Hz at 9.6 kHz, by rotation */
    for (int b = 0; b < 50; ++b) {                        /* 0.5 s */
        for (int i = 0; i < CNR_HOP; ++i) {
            r = r * 1664525u + 1013904223u;
            float c2 = cs * cr - sn * sr; sn = sn * cr + cs * sr; cs = c2;
            x[i] = 0.1f * sn + 0.05f * ((float)(r >> 8) / 16777216.0f - 0.5f);
        }
        ap_cnr_hop(&c, x, y);
        for (int i = 0; i < CNR_HOP; ++i) g_e += y[i] * y[i];
        mark(2);
    }
    mark(3);
    for (;;) {}
}

void Reset_Handler(void)
{
    *(volatile unsigned *)0xE000ED88 |= 0xFu << 20;    /* CPACR: enable the FPU */
    __asm volatile("dsb\n isb");
    main();
}
