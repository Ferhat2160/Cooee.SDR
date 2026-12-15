/* bench.c — run rttynn_net (and its front end) on a Cortex-M7 build inside
 * Unicorn to count instructions (host/rttynn_m7/count.py). Front end: 1 s of
 * the golden audio. Network: windows of 4, 6 and 8 s made from the golden
 * magnitudes (repeated); mark(1) after every step, mark(3) after every run,
 * mark(5) after the front end, mark(2) at the end. */
#include "rttynn_net.h"
#include <stdint.h>

#define TMAX 1061                /* 8 s */
float g_spec[TMAX * RTTYNN_NBINS];   /* written by the emulator: the golden magnitudes */
float g_audio[16000];                /* and 1 s of its audio */
volatile int g_T0;               /* golden frame count */
volatile int g_T;                /* the current run's frames (read by count.py) */
static uint8_t s_mem[300 * 1024] __attribute__((aligned(8)));
static float s_fe[140 * RTTYNN_NBINS];
static rttynn_half_t s_in[TMAX * RTTYNN_NBINS];
static rttynn_fe_t s_fe_st;

volatile int g_mark;
__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

int main(void)
{
    rttynn_net_t *net = rttynn_net_init(s_mem, TMAX);   /* includes the model CRC check */
    mark(0);
    if (!net) { mark(2); for (;;) {} }
    rttynn_fe_init(&s_fe_st, 2210.0f);
    mark(6);
    rttynn_fe_push(&s_fe_st, g_audio, 16000, s_fe, 140);
    mark(5);
    static const int frames[] = { 528, 795, 1061 };
    for (int r = 0; r < 3; ++r) {
        int T = frames[r];
        for (int i = 0; i < T * RTTYNN_NBINS; ++i) s_in[i] = (rttynn_half_t)g_spec[i % (g_T0 * RTTYNN_NBINS)];
        g_T = T;
        rttynn_net_begin(net, s_in, TMAX, 0, T, 0);
        mark(4);
        while (!rttynn_net_step(net, 1)) mark(1);
        mark(3);
    }
    mark(2);
    for (;;) {}
}

void Reset_Handler(void)
{
    *(volatile unsigned *)0xE000ED88 |= 0xFu << 20;    /* CPACR: enable the FPU */
    __asm volatile("dsb\n isb");
    main();
}
