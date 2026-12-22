/* ft6x36.c — see ft6x36.h */
#include "ft6x36.h"

static int16_t s_x, s_y;

bool ft6x36_init(ft6x36_info_t *info)
{
    ft6x36_info_t d = { 0, 0, 0, 0, false };
    bool ok = false;
    while (!ok && d.tries < 3) {
        d.tries++;
        touch_reset_pin(true);  touch_delay_ms(20);     /* stock: high, 20 ms, low */
        touch_reset_pin(false); touch_delay_ms(10);
        touch_reset_pin(true);  touch_delay_ms(300);    /* release, 300 ms boot */
        ok = touch_i2c_read(0xA3, &d.chip);
    }
    if (ok) {
        touch_i2c_read(0xA8, &d.vendor);
        touch_i2c_read(0xA6, &d.fw);
        if (d.chip == 0x36 || d.chip == 0x64 || d.chip == 0x06) {
            touch_delay_ms(20);
            static const uint8_t W[][2] = { {0x86,0x01}, {0x87,0x02}, {0x89,0x1E}, {0x88,0x04}, {0xA5,0x01}, {0xA4,0x00} };
            for (unsigned i = 0; i < sizeof W / sizeof W[0]; ++i) touch_i2c_write(W[i][0], W[i][1]);
            d.configured = true;
        }
    }
    if (info) *info = d;
    return ok;
}

static int16_t filt(int16_t prev, int v)
{
    int d = v - (int)prev; if (d < 0) d = -d;
    return (d > 5) ? (int16_t)v : prev;
}

bool ft6x36_poll(touch_t *t)
{
    t->down = false;
    if (touch_int_pin()) return false;
    uint8_t n = 0, xh, xl, yh, yl;
    if (!touch_i2c_read(0x02, &n)) return false;
    t->points = n & 0x0f;
    if (t->points < 1 || t->points > 2) return false;
    if (!touch_i2c_read(0x05, &yh) || !touch_i2c_read(0x06, &yl) ||
        !touch_i2c_read(0x03, &xh) || !touch_i2c_read(0x04, &xl)) return false;
    /* Not clamped to the screen: a panel off by some pixels (MENU > Display > Touch
     * calibration corrects it, ui_touch_map) must keep its full range for the fit. */
    int sx = ((yh & 0x0f) << 8) | yl;                     /* panel Y -> screen x */
    int px = ((xh & 0x0f) << 8) | xl;                     /* panel X -> screen y = 320 - X */
    int sy = 320 - px;
    s_x = filt(s_x, sx);
    s_y = filt(s_y, sy);
    t->x = s_x; t->y = s_y;
    t->down = true;
    return true;
}
