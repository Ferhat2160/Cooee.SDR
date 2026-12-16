/* mirror.h — the screen on a PC: a copy of every pixel drawn, and touch/knob input
 * back, over the third USB serial port ("Cooee SDR screen"). The browser page is
 * web/index.html (Web Serial). Portable: no hardware access; the USB side and the
 * main loop call in here, and gfx.c hands over each strip it sends to the panel.
 *
 * Threads: mirror_open/close/in/out run in the USB pump interrupt; everything else
 * in the main loop. The byte ring between them is single-producer/single-consumer.
 *
 * Wire format, both directions: frames of  C5 5D type len(u16 LE) payload[len].
 * Radio -> PC (all numbers little-endian):
 *   'H' hello   u8 version, u16 width, u16 height, firmware revision text
 *   'R' pixels  u16 x, y, w, h, then RLE of RGB565 pixels, row-major over the
 *               rectangle (runs may cross rows):
 *                 t < 0x80: t+1 literal pixels follow (2 bytes each)
 *                 t >= 0x80: the next pixel repeated t-0x7e times (2..129)
 *   'S' scroll  u16 x, y, w, h, dy: move rows [y, y+h-dy) of the rectangle down by
 *               dy; the top dy rows follow in an 'R' frame
 * PC -> radio:
 *   'H' hello   (no payload) restart the stream: hello, then the whole screen
 *   'T' touch   u16 x, y, u8 down (1 pressed / 0 released)
 *   'E' knobs   i8 tuning detents, i8 volume detents
 *   'B' button  u8 knob (1 tuning, 2 volume, 3 both), u8 long (0 short, 1 long)
 *   'M' mute    u8 1: radio speaker off while the page is open (the PC listens to
 *               the USB audio stream), 0: on. Ends when the port closes or reopens.
 *   'W' wheel   u16 x, y, i8 detents (version 2): the mouse wheel at a screen
 *               point. Over a frequency digit it steps that digit; elsewhere it
 *               turns the tuning knob. Pages seeing version 1 send 'E' instead. */
#ifndef MIRROR_H
#define MIRROR_H
#include <stdint.h>
#include <stdbool.h>
#include "gfx.h"

#define MIRROR_VERSION 2
#ifndef MIRROR_RAM_SECTION
#define MIRROR_RAM_SECTION              /* target: D3 SRAM (DTCM is nearly full) */
#endif

typedef struct {
    uint32_t (*millis)(void);   /* for the wait when the ring is full */
    void     (*idle)(void);     /* called while waiting (host tests drain here); may be NULL */
    const char *rev;            /* firmware revision for the hello */
} mirror_port_t;

void mirror_init(uint8_t *ring, uint32_t size_pow2, const mirror_port_t *port);

/* USB pump interrupt */
void     mirror_open(void);                          /* the PC opened the port (DTR) */
void     mirror_close(void);
void     mirror_in(const uint8_t *p, uint32_t n);    /* bytes from the PC */
uint32_t mirror_out(uint8_t *dst, uint32_t max);     /* bytes for the PC */

/* main loop */
bool mirror_active(void);
/* true: the PC needs the whole screen again; the caller redraws it with
 * gfx_mirror_only(true) so the panel itself does not flash */
bool mirror_poll(void);
/* browser touch: true while a browser touch is in progress or has just ended
 * (that poll reports the release); each press and release is seen by one poll */
bool mirror_touch(int *x, int *y, bool *down);
void mirror_knobs(int *tune, int *vol);              /* detents since the last call */
bool mirror_button(int *knob, bool *long_press);     /* one queued knob-button event */
bool mirror_wheel(int *x, int *y, int *detents);     /* one queued wheel event ('W') */
bool mirror_speaker_muted(void);                     /* the page asked for the radio's speaker off */

/* drawing (gfx.c and the waterfall) */
void mirror_strip(int x, int y, int w, int h, const uint8_t *rgb);  /* RGB888 as drawn */
void mirror_rows(int x, int y, int w, int h, gfx_row_fn fn, void *ctx); /* to the PC only */
void mirror_scroll(int x, int y, int w, int h, int dy);
void mirror_pause(bool on);                          /* gfx strips not copied while on */
/* The waterfall keeps the PC's copy of its rectangle and scrolls it. The copy is
 * valid if nothing else has been sent over that rectangle and nothing was lost
 * since mirror_region_set() with the same rectangle. */
bool mirror_region_valid(int x, int y, int w, int h);
void mirror_region_set(int x, int y, int w, int h);

/* statistics for the console */
void mirror_stats(uint32_t *bytes, uint32_t *resyncs, uint32_t *wait_ms);
#endif
