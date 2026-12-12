/* bench.c — run mesh_rx (default LongFast, or LongSlow when g_preset = 1) on a
 * Cortex-M7 build inside Unicorn to count instructions per
 * mesh_rx_process(1024 samples) call (host/mesh_m7/count.py). The emulator
 * writes the 160 kHz int16 IQ (re,im) into g_iq and its length (complex
 * samples) into g_n; mark() is called after create and after every chunk. */
#include "mesh_rx.h"
#include <stddef.h>
#ifdef MESH_CMSIS_FFT
#include "arm_math.h"
#include "arm_const_structs.h"
static void cmsis_fft(void *ctx, float *buf, int n)
{
    (void)ctx;
    arm_cfft_f32(n == 4096 ? &arm_cfft_sR_f32_len4096 : n == 2048 ? &arm_cfft_sR_f32_len2048 :
                 n == 1024 ? &arm_cfft_sR_f32_len1024 : n == 512 ? &arm_cfft_sR_f32_len512 :
                 n == 256 ? &arm_cfft_sR_f32_len256 : &arm_cfft_sR_f32_len128, buf, 0, 1);
}
#endif

#define NMAX (12 * 160000)
int16_t g_iq[2 * NMAX];
volatile int g_n, g_npk, g_mark, g_preset;
volatile unsigned g_mem;

__attribute__((noinline)) void mark(int k) { g_mark = k; __asm volatile("" ::: "memory"); }

static void on_pkt(const mesh_pkt_t *p, void *u) { (void)p; (void)u; g_npk++; }

int main(void)
{
    mesh_rx_cfg_t c;
    mesh_rx_default_cfg(&c);
    if (g_preset) mesh_rx_set_preset(&c, (mesh_preset_t)g_preset);
    c.phy.chan_hz = 12000.0f;
    mesh_rx_t *rx = mesh_rx_create(&c, on_pkt, NULL);
    g_mem = rx ? (unsigned)mesh_rx_mem_bytes(rx) : 0;
#ifdef MESH_CMSIS_FFT
    if (rx) lora_rx_set_fft(mesh_rx_phy(rx), cmsis_fft, NULL);
#endif
    mark(0);
    for (int k = 0; rx && k + 1024 <= g_n; k += 1024) {
        mesh_rx_process(rx, g_iq + 2 * k, 1024);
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
