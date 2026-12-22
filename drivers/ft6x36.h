/* ft6x36.h — FocalTech FT6236/FT6336U capacitive touch, I2C3 addr 0x38,
 * behaviour = stock 1.10d (init 0x08020280, poll 0x08020488, coords 0x08020358/0x080203ec):
 *   chip id reg 0xA3: 0x36 or 0x64 -> init writes 86=1 87=2 89=1E 88=04 A5=01 A4=00;
 *   any other id -> no writes, but stock polls anyway (its poll only checks INT), so
 *   touch works with the chip's defaults. Here 0x06 (FT6206, seen on a "hola-SDR
 *   Ver1.0" clone, issue #8) also gets the writes; other ids are polled without them.
 *   poll: INT (PC8) high => no touch; TD_STATUS (0x02) 1..2 => read point 0
 *   screen x = panel Y (regs 05/06, 12 bit), clamp 0..480
 *   screen y = 320 - panel X (regs 03/04), clamp 0..320
 *   jitter filter: coordinate only moves if it changed by more than 5 px
 *   valid touch: 1 <= x <= 478 and 1 <= y <= 318 */
#ifndef FT6X36_H
#define FT6X36_H
#include <stdint.h>
#include <stdbool.h>

/* board transport */
bool touch_i2c_read(uint8_t reg, uint8_t *val);           /* 7-bit addr 0x38 */
bool touch_i2c_write(uint8_t reg, uint8_t val);
void touch_reset_pin(bool high);                          /* PC7 */
bool touch_int_pin(void);                                 /* PC8 level */
void touch_delay_ms(uint32_t ms);

typedef struct { bool down; int16_t x, y; uint8_t points; } touch_t;   /* x, y: raw, uncalibrated, may lie off the screen */

typedef struct {
    uint8_t chip, vendor, fw;     /* registers A3, A8, A6 as read */
    uint8_t tries;                /* reset + read attempts made (1..3) */
    bool    configured;          /* a known chip: the stock register writes were sent */
} ft6x36_info_t;

/* reset and identify, up to 3 tries. True if the controller answers on I2C (poll
 * it then, whatever its id); *info is filled in either way. */
bool ft6x36_init(ft6x36_info_t *info);
/* poll (cheap when INT is high); updates *t. Returns true while touched. */
bool    ft6x36_poll(touch_t *t);
#endif
