/* bench.c — the neural NR (dsp/ap_hamnoise.c) on a Cortex-M7 build in Unicorn
 * (count.py): instructions for init, per second of audio, and per audio block. */
#include "ap_hamnoise.h"
#include <math.h>
#ifdef HOST_RUN
#include <stdio.h>
#include <stdlib.h>
#endif

#define FS 16000
#define BLK 102                        /* audio samples per SAI half-buffer (1024 frames / 10) */
static ap_hn_t h;
static float x[BLK];
volatile int g_model, g_mark;
volatile float g_e, g_last[4];                 /* output energy and last samples: checked against a host run */

__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

int main(void)
{
#ifdef HOST_RUN
    if (getenv("MODEL")) g_model = atoi(getenv("MODEL"));
#endif
    mark(0);
    ap_hn_init(&h);
    ap_hn_set(&h, (ap_hn_model_t)g_model, 1.0f);
    mark(1);
    unsigned r = 1;
    float c = 1.0f, s = 0.0f;                              /* 700 Hz by rotation: no libm in the count */
    const float cr = 0.98095f, sr = 0.19423f;              /* cos, sin of 2 pi 700 / 16000 */
    for (int b = 0; b < 2 * FS / BLK; ++b) {               /* 2 s */
        for (int i = 0; i < BLK; ++i) {
            r = r * 1664525u + 1013904223u;
            float c2 = c * cr - s * sr; s = s * cr + c * sr; c = c2;
            x[i] = 0.1f * s + 0.05f * ((float)(r >> 8) / 16777216.0f - 0.5f);
        }
        ap_hn_process(&h, x, BLK);
        for (int i = 0; i < BLK; ++i) g_e += x[i] * x[i];
        for (int i = 0; i < 4; ++i) g_last[i] = x[BLK - 4 + i];
        mark(2);
    }
    mark(3);
#ifdef HOST_RUN
    printf("%.6e %.6e %.6e %.6e %.6e\n", (double)g_e, (double)g_last[0], (double)g_last[1], (double)g_last[2], (double)g_last[3]);
    return 0;
#endif
    for (;;) {}
}

#ifndef HOST_RUN
void Reset_Handler(void)
{
    *(volatile unsigned *)0xE000ED88 |= 0xFu << 20;    /* CPACR: enable the FPU */
    __asm volatile("dsb\n isb");
    main();
}
#endif
