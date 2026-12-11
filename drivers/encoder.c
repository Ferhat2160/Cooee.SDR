/* encoder.c — see encoder.h */
#include "encoder.h"

static const int8_t TABLE[16] = { 0,-1, 1, 0,  1, 0, 0,-1,  -1, 0, 0, 1,  0, 1,-1, 0 };  /* stock 0x0803ef24 */

void enc_init(encoder_t *e, uint8_t ab, bool reverse)
{
    e->count = 0; e->state = ab & 3u; e->reverse = reverse; e->residue = 0;
}

void enc_edge(encoder_t *e, uint8_t ab)
{
    ab &= 3u;
    int d = TABLE[(e->state << 2) | ab];
    e->state = ab;
    e->count += e->reverse ? -d : d;
}

int32_t enc_take_detents(encoder_t *e)
{
    /* atomically take the ISR count (single-word read/modify on M7 under the caller's
     * short IRQ-off section on target; host is single-threaded) */
    int32_t c = e->count;
    e->count -= c;
    e->residue += c;
    int32_t d = e->residue / ENC_COUNTS_PER_DETENT;
    e->residue -= d * ENC_COUNTS_PER_DETENT;
    return d;
}

int knob_code(uint16_t adc)
{
    /* same order and unsigned-wrap tests as stock */
    if ((uint16_t)(adc - 20000u) <= 3000u) return 2;
    if ((uint16_t)(adc - 37000u) <= 4000u) return 1;
    if ((uint16_t)(adc - 10000u) <= 9000u) return 3;
    return 0;
}

btn_event_t btn_update(button_t *b, bool pressed, uint32_t now)
{
    if (pressed != b->raw_prev) { b->raw_prev = pressed; b->t_change = now; }
    if (now - b->t_change < BTN_DEBOUNCE_MS || pressed == b->stable) {
        if (b->stable && !b->long_sent && now - b->t_down >= BTN_LONG_MS) { b->long_sent = true; return BTN_LONG; }
        return BTN_NONE;
    }
    b->stable = pressed;
    if (pressed) { b->t_down = now; b->long_sent = false; return BTN_NONE; }
    return b->long_sent ? BTN_NONE : BTN_SHORT;          /* release after a short hold */
}
