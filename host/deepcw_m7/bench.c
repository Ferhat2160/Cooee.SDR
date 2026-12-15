/* bench.c — run deepcw_net on a Cortex-M7 build inside Unicorn to count
 * instructions per model run and per step (host/deepcw_m7/count.py).
 * Inputs of 2, 4, 6 and 10 s (T = s*3200/48 + 1 frames, made from the
 * golden spectrogram, repeated); mark(1) after every step, mark(3) after
 * every run, mark(2) at the end. */
#include "deepcw_net.h"
#include <stdint.h>

#define TMAX 668
float g_spec[TMAX * 3];          /* written by the emulator: the golden input */
volatile int g_T0;               /* its frame count */
volatile int g_T;                /* the current run's frames (read by count.py) */
static uint8_t s_mem[400 * 1024] __attribute__((aligned(8)));
static float s_in[TMAX * 3];

volatile int g_mark;
__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

int main(void)
{
    deepcw_net_t *net = deepcw_net_init(s_mem, TMAX);   /* includes the model CRC check */
    mark(0);
    if (!net) { mark(2); for (;;) {} }
    static const int secs[] = { 2, 4, 6, 10 };
    for (int r = 0; r < 4; ++r) {
        int T = secs[r] * 3200 / 48 + 1;
        for (int i = 0; i < T * 3; ++i) s_in[i] = g_spec[i % (g_T0 * 3)];
        g_T = T;
        deepcw_net_begin(net, s_in, T, 0);
        mark(4);
        while (!deepcw_net_step(net, 1)) mark(1);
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
