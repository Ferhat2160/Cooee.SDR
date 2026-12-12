/* bench.c — run aprs_rx (default cfg) on a Cortex-M7 build inside Unicorn to
 * count instructions per aprs_rx_push() call (host/aprs_m7/count.py, the same
 * approach as host/horus_m7). The emulator writes float32 16 kHz audio (the
 * rx_chain NFM output dumped by `test_aprs dump`) into g_audio and its length
 * into g_n; mark() is called after create and after every 1024-sample push. */
#include "aprs_rx.h"
#include <stddef.h>

#define NMAX (40 * 16000)
float g_audio[NMAX];
volatile int g_n, g_npk, g_mark;
volatile unsigned g_mem;

__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

static void on_pkt(const aprs_packet_t *p, void *u) { (void)p; (void)u; g_npk++; }

int main(void)
{
    aprs_rx_cfg_t c;
    aprs_rx_default_cfg(&c);
    aprs_rx_t *h = aprs_rx_create(&c, on_pkt, NULL);
    g_mem = (unsigned)aprs_rx_mem_bytes(&c);
    mark(0);
    for (int k = 0; k + 1024 <= g_n; k += 1024) {
        aprs_rx_push(h, g_audio + k, 1024);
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
