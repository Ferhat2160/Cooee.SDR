/* audio_out.h — 16 kHz demod audio -> AGC -> x10 polyphase interpolation ->
 * 160 kHz stereo int16 for the codec DAC (the SAI runs both directions at Fs). */
#ifndef AUDIO_OUT_H
#define AUDIO_OUT_H
#include <stdint.h>
#include <stddef.h>

#define AOUT_FIFO 1024u                  /* 16 kHz samples (64 ms) */

typedef struct {
    float    fifo[AOUT_FIFO];
    uint32_t w, r;                       /* single producer/consumer (same ISR here) */
    float    hist[2 * 10]; int hpos, phase;
    float    agc_gain, agc_env;
    float    volume;                     /* linear, 0..1 */
    int      agc_bypass;                 /* 1: audio_proc does the AGC, only clamp here */
    uint32_t underruns;
} aout_t;

void   aout_init(aout_t *a);
void   aout_push(aout_t *a, const float *x, size_t n);          /* applies AGC */
void   aout_render(aout_t *a, int16_t *lr, size_t frames);      /* L = R = audio */
size_t aout_level(const aout_t *a);
#endif
