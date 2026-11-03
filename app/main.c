/* main.c — Malahit open firmware, milestone 1: SSB receiver + FT8/FT4 decoder.
 *
 * Bench build: tunes 14.074 MHz USB, plays audio on the speaker, decodes FT8
 * and logs to SEGGER RTT (ST-Link + OpenOCD). No LCD/UI yet.
 * Clock bootstrap: press the encoder button exactly at the top of a UTC minute
 * (watch a synced phone clock); FT8 DT time-sync then fine-tunes it.
 */
#include "hal.h"
#include "rtt.h"
#include "msi001.h"
#include "codec_nau88c22.h"
#include "frontend.h"
#include "rx_chain.h"
#include "audio_out.h"
#include "ftx_rx.h"
#include "ft8_timesync.h"
#include "utc_clock.h"
#include "ili9488.h"
#include "ft6x36.h"
#include "gfx.h"
#include "spectrum.h"
#include "screen_bench.h"
#include "spec_fft.h"
#include <stdio.h>

#include <math.h>
#include <string.h>

#define IF_SHIFT_HZ 12000u            /* dial sits 12 kHz above the tuner LO (away from DC) */

static rx_t   s_rx;
static aout_t s_aout;
static volatile bool s_running;

/* decoder audio ring (16 kHz float) with time stamp of the newest sample */
#define DRING 32768u
__attribute__((section(".axisram"))) static float s_dring[DRING];
static volatile uint32_t s_dw;                       /* total samples written (wraps) */
static volatile int64_t  s_dw_utc;                   /* UTC ms at the end of the last block */
static volatile uint32_t s_dw_seq;

/* panorama snapshot: ISR copies SPEC_FFT_N IQ frames when the main loop asks */
static int16_t s_snap[SPEC_FFT_N * 2];
static volatile bool s_snap_req, s_snap_ready;
__attribute__((section(".axisram"))) static spec_t s_spec;
static uint32_t s_dial_hz;

/* stats */
static volatile uint32_t s_isr_cycles, s_isr_blocks;
static volatile float    s_iq_peak;

void app_tick_1khz(void) { utc_tick_1khz(); }

void app_sai_block(const int16_t *iq, int16_t *out, uint32_t frames)
{
    uint32_t c0 = DWT->CYCCNT;
    float audio[SAI_FRAMES / RX_DECIM + 4];
    size_t n = rx_process(&s_rx, iq, frames, audio, sizeof audio / sizeof audio[0]);

    int16_t pk = 0;
    for (uint32_t i = 0; i < frames * 2; i += 16) { int16_t v = iq[i] < 0 ? -iq[i] : iq[i]; if (v > pk) pk = v; }
    if (pk / 32768.0f > s_iq_peak) s_iq_peak = pk / 32768.0f;

    uint32_t w = s_dw;
    for (size_t i = 0; i < n; ++i) s_dring[(w + i) % DRING] = audio[i];
    s_dw_seq++;
    s_dw = w + (uint32_t)n;
    s_dw_utc = utc_now_ms();
    s_dw_seq++;

    if (s_snap_req && !s_snap_ready) {
        memcpy(s_snap, iq, sizeof s_snap);              /* frames >= SPEC_FFT_N */
        s_snap_req = false; s_snap_ready = true;
    }

    aout_push(&s_aout, audio, n);
    aout_render(&s_aout, out, frames);

    s_isr_cycles += DWT->CYCCNT - c0;
    s_isr_blocks++;
}

static void tune(uint32_t dial_hz, rx_mode_t mode)
{
    uint32_t lo = dial_hz - IF_SHIFT_HZ;
    msi001_gain_t g = { .if_gain_db = 40 };
    uint32_t real = msi001_tune(lo, &g);
    fe_set_frequency(dial_hz);
    /* signal at dial appears at (dial - real_LO) in the IQ: shift exactly that */
    rx_set_shift(&s_rx, (float)(dial_hz - real));
    rx_set_mode(&s_rx, mode, 100.0f, 3200.0f);
    s_dial_hz = dial_hz;
    s_spec.marker_x = 240 + (int)lroundf((float)(dial_hz - real) / spec_fft_hz_per_col());
    rtt_printf("tune dial %lu Hz, LO %lu (realised %lu), shift %ld Hz\n",
               (unsigned long)dial_hz, (unsigned long)lo, (unsigned long)real, (long)(dial_hz - real));
}

static void on_decode(const ftx_decode_t *d, void *u)
{
    (void)u;
    int64_t t = d->slot_start_ms / 1000;
    int hh = (int)((t / 3600) % 24), mm = (int)((t / 60) % 60), ss = (int)(t % 60);
    char line[80];
    snprintf(line, sizeof line, "%02d%02d%02d %+3d %+4.1f %4.0f ~ %s", hh, mm, ss, (int)lroundf(d->snr_db), d->dt_s, d->freq_hz, d->text);
    rtt_printf("%s\n", line);
    screen_decode(line);
    ts_add_dt(d->dt_s);
}

int main(void)
{
    clock_init();
    mpu_cache_init();
    board_init();
    utc_init(0);
    rtt_printf("\nMalahit open firmware (milestone 1) - CPU %lu MHz, SAI Fs %lu Hz\n",
               (unsigned long)(clock_cpu_hz() / 1000000u), (unsigned long)HAL_SAI_FS_HZ);

    lcd_bus_init();
    ili9488_init();
    lcd_backlight(50);                       /* stock power-on value (CCR3 639/1279) */
    gfx_init();
    screen_init();
    spec_init(&s_spec);
    spec_fft_init();
    touch_bus_init();
    uint8_t tid = ft6x36_init();
    rtt_printf("touch controller: %s (id 0x%02x)\n", tid ? "FT6x36 found" : "NOT FOUND", tid);
    screen_status(tid ? "touch ok" : "touch NOT found");

    fe_init();
    fe_set_attenuator_db(0);
    fe_preamp(false);
    msi001_init();

    rx_init(&s_rx);
    aout_init(&s_aout);
    tune(14074000u, RX_MODE_USB);
    screen_freq(s_dial_hz, "USB");

    sai_dma_start();                  /* stock order: DMA + SAI first (MCLK running) ... */
    board_delay_ms(10);
    codec_init();                     /* ... then the codec */
    board_delay_ms(300);
    codec_set_volume(0x30);
    board_speaker(true);
    s_running = true;

    ts_init();
    if (!ftx_rx_start(FTX_RX_FT8, RX_FS_OUT, 200.0f, 3000.0f)) rtt_printf("FT8 start failed (heap)\n");

    uint32_t rd = 0, last_report = 0, last_spec = 0, last_clock = 0, last_touch = 0;
    bool was_down = false;
    touch_t tp = {0};
    bool btn_prev = false;
    static float buf[1024];
    for (;;) {
        /* drain decoder ring */
        uint32_t seq, w; int64_t w_utc;
        do { seq = s_dw_seq; w = s_dw; w_utc = s_dw_utc; } while (seq != s_dw_seq || (seq & 1u));
        if (w - rd > DRING) rd = w - DRING;                  /* overrun: skip ahead */
        uint32_t avail = w - rd;
        if (avail) {
            uint32_t n = avail > 1024 ? 1024 : avail;
            for (uint32_t i = 0; i < n; ++i) buf[i] = s_dring[(rd + i) % DRING];
            int64_t t0 = w_utc - (int64_t)(w - rd) * 1000 / RX_FS_OUT;
            ftx_rx_push(buf, n, t0);
            rd += n;
        }
        if (ftx_rx_decode_pending()) {
            uint32_t c0 = board_millis();
            int k = ftx_rx_decode(on_decode, NULL, -24.0f);
            int32_t corr = ts_end_slot();
            rtt_printf("-- %d decodes in %lu ms, time sync %s, correction %+ld ms\n", k,
                       (unsigned long)(board_millis() - c0),
                       ts_state() == TS_LOCKED ? "LOCKED" : ts_state() == TS_ACQUIRING ? "acquiring" : "unsynced",
                       (long)corr);
        }

        /* display: panorama ~10 fps, clock 4 Hz, touch 50 Hz */
        uint32_t now_ms = board_millis();
        if (s_snap_ready) {
            static float cols[SPEC_COLS];
            spec_fft_columns(s_snap, s_rx.iq_swap, s_rx.q_invert, cols);
            s_snap_ready = false;
            spec_push(&s_spec, cols);
        }
        if (now_ms - last_spec >= 100) { last_spec = now_ms; screen_spectrum(&s_spec); s_snap_req = true; }
        if (now_ms - last_clock >= 250) { last_clock = now_ms; screen_clock(utc_now_ms(), (int)ts_state()); }
        if (tid && now_ms - last_touch >= 20) {
            last_touch = now_ms;
            bool down = ft6x36_poll(&tp);
            if (down && !was_down) {
                rtt_printf("touch %d,%d\n", tp.x, tp.y);
                if (screen_hit_text_area(tp.x, tp.y)) screen_clear_decodes();
            }
            if (down != was_down || down) screen_touch_mark(tp.x, tp.y, down);
            was_down = down;
        }

        /* button: set clock to the top of the minute */
        bool b = board_button();
        if (b && !btn_prev) {
            int64_t now = utc_now_ms();
            int64_t m = (now + 30000) / 60000 * 60000;
            utc_set_ms(m);
            rtt_printf("clock set to top of minute (was %+ld ms off grid)\n", (long)(now - m));
        }
        btn_prev = b;

        if (board_millis() - last_report >= 5000) {
            last_report = board_millis();
            uint32_t blocks = s_isr_blocks; uint32_t cyc = s_isr_cycles;
            s_isr_blocks = 0; s_isr_cycles = 0;
            float load = blocks ? (float)cyc / blocks / ((float)clock_cpu_hz() * SAI_FRAMES / HAL_SAI_FS_HZ) * 100.0f : 0.0f;
            rtt_printf("stat: SAI blocks %lu (expect %lu), DSP load %.1f%%, IQ peak %.1f dBFS, AGC %.1f dB, audio underruns %lu\n",
                       (unsigned long)blocks, (unsigned long)(5u * HAL_SAI_FS_HZ / SAI_FRAMES), (double)load,
                       (double)(20.0f * log10f(s_iq_peak + 1e-6f)), (double)(20.0f * log10f(s_aout.agc_gain)),
                       (unsigned long)s_aout.underruns);
            s_iq_peak = 0;
        }
    }
}
