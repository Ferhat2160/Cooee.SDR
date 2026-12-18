/* wspr_map.h — WSPR spot map: in place of the panorama while the WSPR decoder runs.
 *
 * World view: an equirectangular map centred on the Pacific (180 deg in the middle,
 * 0 deg at both edges), 60 S to 80 N, with the 2-character Maidenhead fields
 * (20 x 10 deg) as grid lines and labels. The home locator (settings "QTH") is a red
 * square; each spot is a cyan dot at its locator's centre, joined to home by its
 * great-circle path. A long press zooms to the field under the finger: its 100
 * 4-character squares (2 x 1 deg), the spots inside with their call signs, and the
 * paths that cross it. A long press there goes back to the world.
 *
 * A strip at the bottom (WM_STRIP_H) says what is shown. Spots are kept per call sign
 * (the newest decode wins), at most WM_MAX_SPOTS, and drop off WM_KEEP_MS after their
 * last decode. Land: Natural Earth 1:110m (ui/world_map_gen.c).
 *
 * Drawing renders into an 8-bit buffer (palette indices) and sends it in one window. */
#ifndef WSPR_MAP_H
#define WSPR_MAP_H
#include <stdbool.h>
#include <stdint.h>

#define WM_W          480
#define WM_MAX_H      176
#define WM_STRIP_H    14
#define WM_MAX_SPOTS  64
#define WM_KEEP_MS    (60LL * 60 * 1000)     /* one hour (30 WSPR slots) */
#define WM_LAT_TOP    80                     /* world view: field rows Q .. D */
#define WM_LAT_BOT    (-60)

/* palette indices in the buffer */
enum { WMC_SEA, WMC_LAND, WMC_GRID, WMC_LABEL, WMC_PATH, WMC_SPOT, WMC_HOME, WMC_TEXT, WMC_EDGE, WMC_STRIP, WMC_DIM, WMC_N };

/* A WSPR decode's text ("K1ABC FN42 37", "<PJ4/K1ABC> FK52UD 37"; type 2 "PJ4/K1ABC 37"
 * has no locator and places a call only if it was seen with one). snr in dB, t: UTC ms.
 * Returns true if the map changed. */
bool wm_add_wspr(const char *text, float snr_db, int64_t t_ms);
void wm_clear(void);
int  wm_spots(void);
/* home locator ("" or invalid: none) and the label for it in the zoomed view */
bool wm_set_home(const char *locator, const char *mycall);   /* true if either changed */
/* drop spots older than WM_KEEP_MS; true if any went */
bool wm_expire(int64_t now_ms);
/* long press at (x, y) within a map of w x h: world -> that field, field -> world */
void wm_long_press(int x, int y, int w, int h);
bool wm_zoomed(void);
const char *wm_field(void);                  /* "QF" when zoomed, "" otherwise */
/* render into the buffer (w <= WM_W, h <= WM_MAX_H), then wm_draw() sends it */
void wm_render(int w, int h);
void wm_draw(int x, int y, int w, int h);
/* for tests */
const uint8_t *wm_buffer(void);              /* row-major, stride WM_W */
uint32_t wm_color(int idx);                  /* 0xRRGGBB */
bool wm_project(double lat, double lon, int w, int h, int *x, int *y);   /* false: off the map */
#endif
