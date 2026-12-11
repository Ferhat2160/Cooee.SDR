/* bench.c — run the FT8/FT4 receiver (new ftx_rx and the old one, ftx0_*) on
 * a Cortex-M7 build inside Unicorn, to count instructions per decode. The
 * emulator (m7bench.py) writes the audio into g_audio and the settings below,
 * then runs from Reset_Handler; mark() calls delimit the measured phases. */
#include "ftx_rx.h"
#include <string.h>

bool ftx0_start(ftx_rx_proto_t proto, int sample_rate, float f_min, float f_max);
void ftx0_stop(void);
bool ftx0_push(const float *x, size_t n, int64_t t0_ms);
bool ftx0_decode_pending(void);
int  ftx0_decode(ftx_rx_cb cb, void *user, float min_snr_db);

#define FS 16000
#define NMAX (16 * FS)
float g_audio[NMAX];
volatile int g_n, g_which, g_proto, g_ndec, g_mark, g_passes, g_fine;
char g_text[64][40];

__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

static void on_decode(const ftx_decode_t *d, void *u)
{
    (void)u;
    if (g_ndec < 64) strncpy(g_text[g_ndec], d->text, 39);
    g_ndec++;
}

int main(void)
{
    const ftx_rx_proto_t proto = g_proto ? FTX_RX_FT4 : FTX_RX_FT8;
    const int64_t slot_ms = g_proto ? 7500 : 15000;
    const int64_t t0 = slot_ms * 100000 - 300;           /* stream starts 0.3 s before a slot */
    if (!g_which) ftx0_start(proto, FS, 200.0f, 3000.0f);
    else {
        ftx_rx_opts_t o; ftx_rx_default_opts(&o);
        if (g_passes) o.max_passes = g_passes;
        if (g_fine) o.fine_candidates = g_fine;
        ftx_rx_set_opts(&o);
        ftx_rx_start(proto, FS, 200.0f, 3000.0f);
    }
    mark(1);
    for (int k = 0; k + 1024 <= g_n; k += 1024) {
        int64_t t = t0 + (int64_t)k * 1000 / FS;
        bool pend = g_which ? (ftx_rx_push(g_audio + k, 1024, t), ftx_rx_decode_pending())
                            : (ftx0_push(g_audio + k, 1024, t), ftx0_decode_pending());
        if (pend) {
            mark(2);
            if (g_which) ftx_rx_decode(on_decode, 0, -40.0f); else ftx0_decode(on_decode, 0, -40.0f);
            mark(3);
            break;
        }
    }
    mark(4);
    for (;;) {}
}

void Reset_Handler(void)
{
    *(volatile unsigned *)0xE000ED88 |= 0xFu << 20;    /* CPACR: enable the FPU */
    __asm volatile("dsb\n isb");
    main();
}
