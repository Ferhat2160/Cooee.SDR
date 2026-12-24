/* wspr_map.h — spot map for WSPR, FT8 and FT4: in place of the audio scope, waterfall
 * and decoder lines when chosen (a long press on the scope; another on the map goes
 * back).
 *
 * World view: an equirectangular map centred on the Pacific (180 deg in the middle,
 * 0 deg at both edges), 60 S to 80 N: the countries in seven muted colours (neighbours
 * differ) with dark borders and coasts, no grid. The home locator (settings "QTH") is
 * an amber square; each spot is a teal dot at its locator's centre, joined to home by
 * its great-circle path. A tap zooms to the Maidenhead field under the finger
 * (20 x 10 deg): the spots inside with their call signs, and the paths that cross it.
 * A drag moves the zoomed view (wm_drag); a tap there goes back to the world.
 *
 * A strip at the bottom (WM_STRIP_H) says what is shown. Spots are kept per call sign
 * (the newest decode wins), at most WM_MAX_SPOTS (the oldest goes), and drop off
 * WM_KEEP_MS after their last decode; the map shows the WM_MAP_SPOTS newest. The store
 * (17 KB: 17-byte packed records) is a heap block, taken by wm_open() while a spot decoder runs and given back
 * by wm_close(); closed, spots are not kept. Countries: Natural Earth 1:110m (ui/world_map_gen.c).
 *
 * Drawing renders 16-row strips into a small 8-bit buffer (palette indices) and sends
 * each; nothing of the picture is kept (the decoders' heap needs the RAM). */
#ifndef WSPR_MAP_H
#define WSPR_MAP_H
#include <stdbool.h>
#include <stdint.h>

#define WM_W          480
#define WM_MAX_H      240                    /* the world map */
#define WM_AZ_MAX     284                    /* the azimuth map: at most this square */
#define WM_STRIP_H    14
#define WM_MAX_SPOTS  1024                   /* kept */
#define WM_MAP_SPOTS  64                     /* drawn: the newest */
#define WM_KEEP_MS    (60LL * 60 * 1000)     /* one hour (30 WSPR slots) */
#define WM_LAT_TOP    80                     /* world view: field rows Q .. D */
#define WM_LAT_BOT    (-60)

/* palette indices in the buffer */
enum { WMC_SEA, WMC_LAND, WMC_PATH, WMC_SPOT, WMC_HOME, WMC_TEXT, WMC_EDGE, WMC_STRIP, WMC_DIM, WMC_SEL, WMC_RING,
       WMC_C1, WMC_C2, WMC_C3, WMC_C4, WMC_C5, WMC_C6, WMC_C7, WMC_BORDER, WMC_N };   /* C1..C7: country colours */

/* A WSPR decode's text ("K1ABC FN42 37", "<PJ4/K1ABC> FK52UD 37"; type 2 "PJ4/K1ABC 37"
 * has no locator and places a call only if it was seen with one). snr in dB, t: UTC ms.
 * Returns true if the map changed. */
bool wm_add_wspr(const char *text, float snr_db, int64_t t_ms);
/* An FT8/FT4 message: the sender of a locator ("CQ K1ABC FN42", "K1ABC W9XYZ EN52") is
 * placed; other messages refresh the second call if it is placed. */
bool wm_add_ft8(const char *text, float snr_db, int64_t t_ms);
void wm_clear(void);
bool wm_open(void);                          /* the store from the heap (keeps it if open); false: no memory */
void wm_close(void);                         /* give the store back; no spots */
bool wm_is_open(void);
int  wm_shown(void);                         /* spots drawn at the last wm_draw */
int  wm_spots(void);
/* home locator ("" or invalid: none) and the label for it in the zoomed view */
bool wm_set_home(const char *locator, const char *mycall);   /* true if either changed */
/* drop spots older than WM_KEEP_MS; true if any went */
bool wm_expire(int64_t now_ms);
/* Azimuth view (in place of the world map when on): an azimuthal equidistant map
 * centred on the home locator, the whole Earth in a disc (the rim is the antipode),
 * north up, range rings every 5000 km and bearing lines every 30 deg. A great-circle
 * path from home is a straight line from the centre, so each spot's line shows its
 * beam heading. A tap selects the nearest spot (wm_sel_info: its call, locator, SNR,
 * distance and bearing, for a panel beside the map); a tap away from the spots clears
 * it. No strip: the map fills w x h (up to WM_AZ_MAX). Needs a home locator. */
void wm_set_azimuth(bool on);
bool wm_azimuth(void);
const char *wm_selected(void);               /* azimuth view: the selected call, "" if none */
typedef struct { char call[13], loc[7]; float snr, km, bearing; int64_t t_ms; } wm_sel_t;
bool wm_sel_info(wm_sel_t *o);               /* the selected spot; false if none */
bool wm_home_ok(void);                       /* a valid home locator */
bool wm_az_project(double lat, double lon, int w, int h, int *x, int *y);   /* for tests */
/* tap at (x, y) within a map of w x h: world -> that field, field -> world; azimuth:
 * select a spot */
void wm_tap(int x, int y, int w, int h);
void wm_world(void);
bool wm_zoomed(void);
/* zoomed: move the view with a drag of (dx, dy) px in a map of w x h (the map follows the finger) */
void wm_drag(int dx, int dy, int w, int h);
const char *wm_field(void);                  /* zoomed: the square at the view's centre ("QF22"), "" otherwise */
/* render and send the map, w <= WM_W, h <= WM_MAX_H (azimuth: WM_AZ_MAX) */
void wm_draw(int x, int y, int w, int h);
/* for tests */
uint32_t wm_color(int idx);                  /* 0xRRGGBB */
bool wm_project(double lat, double lon, int w, int h, int *x, int *y);   /* false: off the map */
#endif
