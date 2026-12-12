/* bench.c — run ais_rx (one channel) on a Cortex-M7 build inside Unicorn to
 * count instructions per ais_rx_process() call (host/ais_m7/count.py).
 * The emulator writes 32 kHz complex int16 I/Q (test_ais dump: channel A out of
 * sonde_iq, busy traffic at Eb/N0 15 dB) into g_iq and the sample count into
 * g_n; mark() is called after create and after every 512-sample chunk. */
#include "ais_rx.h"
#include <stddef.h>

#define NMAX (30 * 32000)
int16_t g_iq[2 * NMAX];
volatile int g_n, g_nmsg, g_mark;
volatile unsigned g_mem;

__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

static void on_msg(const ais_msg_t *m, void *u) { (void)m; (void)u; g_nmsg++; }

int main(void)
{
    ais_rx_t *rx = ais_rx_create(32000.0f, 'A', on_msg, NULL);
    g_mem = (unsigned)ais_rx_state_size();
    mark(0);
    for (int k = 0; k + 512 <= g_n; k += 512) {
        ais_rx_process(rx, g_iq + 2 * k, 512);
        mark(1);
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
