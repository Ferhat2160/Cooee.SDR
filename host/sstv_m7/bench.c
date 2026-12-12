/* bench.c — run sstv_rx on a Cortex-M7 build inside Unicorn to count
 * instructions per sstv_rx_push() call (host/sstv_m7/count.py).
 * The emulator writes float32 16 kHz audio into g_audio and its length into
 * g_n; mark() is called after create and after every 1024-sample push. */
#include "sstv_rx.h"
#include <stddef.h>

#define NMAX (40 * 16000)
float g_audio[NMAX];
volatile int g_n, g_npk, g_mark;
volatile unsigned g_mem;

__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

static void on_line(int line, int w, const uint8_t *rgb, void *u) { (void)line; (void)w; (void)rgb; (void)u; g_npk++; }

int main(void)
{
    sstv_rx_cfg_t c;
    sstv_rx_default_cfg(&c);
    sstv_rx_cbs_t cbs = { 0, on_line, 0 };
    sstv_rx_t *h = sstv_rx_create(&c, &cbs, NULL);
    g_mem = (unsigned)sstv_rx_mem_bytes(&c);
    mark(0);
    for (int k = 0; k + 1024 <= g_n; k += 1024) {
        sstv_rx_push(h, g_audio + k, 1024);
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
