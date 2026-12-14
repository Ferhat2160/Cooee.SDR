/* bench.c — run m17_rx on a Cortex-M7 build inside Unicorn to count
 * instructions per m17_rx_process() call (host/m17_m7/count.py).
 * The emulator writes 32 kHz complex int16 (test_m17 dumpiq) into g_iq and the
 * sample count into g_n; mark() is called after create and after every
 * 512-sample call (the firmware's chunk size). */
#include "m17_rx.h"
#include <stddef.h>

#define NMAX (60 * 32000)
int16_t g_iq[2 * NMAX];
volatile int g_n, g_nmsg;
volatile unsigned g_mem;

volatile int g_mark;
__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

static void on_msg(const m17_event_t *e, void *u) { (void)e; (void)u; g_nmsg++; }

int main(void)
{
    m17_rx_t *rx = m17_rx_create(32000.0f, on_msg, NULL);
    g_mem = (unsigned)m17_rx_state_size();
    mark(0);
    for (int k = 0; k + 512 <= g_n; k += 512) {
        m17_rx_process(rx, g_iq + 2 * k, 512);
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
