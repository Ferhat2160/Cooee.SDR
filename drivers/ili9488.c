/* ili9488.c — see ili9488.h. Sequence copied from stock 1.10d; verified against
 * an emulation of stock in host/test_display.c. */
#include "ili9488.h"

typedef struct { uint8_t cmd, n; uint8_t d[15]; } init_t;
static const init_t INIT[] = {
    { 0xF0,  1, {0xC3} },                    /* ST7796: Command Set Control enable 1 */
    { 0xF0,  1, {0x96} },                    /* ST7796: Command Set Control enable 2 */
    { 0x36,  1, {0x28} },                    /* MADCTL: MV | BGR -> landscape 480x320 */
    { 0x3A,  1, {0x55} },                    /* 16 bpp RGB565 */
    { 0xB4,  1, {0x01} },                    /* Column inversion */
    { 0xB6,  3, {0x80,0x02,0x3B} },          /* Display function control (480 lines) */
    { 0xE8,  8, {0x40,0x8A,0x00,0x00,0x29,0x19,0xA5,0x33} }, /* Display output ctrl adjust */
    { 0xC1,  1, {0x06} },                    /* Power control 2 */
    { 0xC2,  1, {0xA7} },                    /* Power control 3 */
    { 0xC5,  1, {0x18} },                    /* VCOM control */
    { 0xE0, 14, {0xF0,0x09,0x0B,0x06,0x04,0x15,0x2F,0x54,0x42,0x3C,0x17,0x14,0x18,0x1B} }, /* +gamma */
    { 0xE1, 14, {0xE0,0x09,0x0B,0x06,0x04,0x03,0x2B,0x43,0x42,0x3B,0x16,0x14,0x17,0x1B} }, /* -gamma */
    { 0xF0,  1, {0x3C} },                    /* ST7796: Command Set Control disable 1 */
    { 0xF0,  1, {0x69} },                    /* ST7796: Command Set Control disable 2 */
};

void ili9488_init(void)
{
    /* stock: 520 ms settle, RST high 5 ms, low 20 ms, high 150 ms */
    lcd_bus_delay_ms(520);
    lcd_bus_reset_pin(true);  lcd_bus_delay_ms(5);
    lcd_bus_reset_pin(false); lcd_bus_delay_ms(20);
    lcd_bus_reset_pin(true);  lcd_bus_delay_ms(150);
    for (unsigned i = 0; i < sizeof INIT / sizeof INIT[0]; ++i) lcd_bus_cmd(INIT[i].cmd, INIT[i].d, INIT[i].n);
    lcd_bus_cmd(0x11, 0, 0); lcd_bus_delay_ms(120);    /* sleep out */
    lcd_bus_cmd(0x29, 0, 0); lcd_bus_delay_ms(120);    /* display on */
}

void ili9488_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t c[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    uint8_t p[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
    lcd_bus_cmd(0x2A, c, 4);
    lcd_bus_cmd(0x2B, p, 4);
    lcd_bus_cmd(0x2C, 0, 0);
}

void ili9488_sleep(bool on)
{
    if (on) { lcd_bus_cmd(0x28, 0, 0); lcd_bus_cmd(0x10, 0, 0); }
    else    { lcd_bus_cmd(0x11, 0, 0); lcd_bus_delay_ms(120); lcd_bus_cmd(0x29, 0, 0); }
}

void ili9488_invert(bool on) { lcd_bus_cmd(on ? 0x21 : 0x20, 0, 0); }
