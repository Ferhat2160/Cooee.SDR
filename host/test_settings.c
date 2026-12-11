/* settings: defaults, sanitize, FRAM round trip, blank/foreign/corrupt areas. */
#include "settings.h"
#include <stdio.h>
#include <string.h>

static uint8_t fram[32768];
static bool rd(uint16_t a, void *d, uint32_t n) { if (a + n > sizeof fram) return false; memcpy(d, fram + a, n); return true; }
static bool wr(uint16_t a, const void *s, uint32_t n) { if (a + n > sizeof fram) return false; memcpy(fram + a, s, n); return true; }
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void)
{
    settings_t s, t;
    printf("settings_t = %u bytes (area %u)\n", (unsigned)sizeof s, SET_FRAM_SIZE);
    memset(fram, 0xff, sizeof fram);
    CHECK(settings_load(&s, rd) == SET_BLANK, "blank FF");
    memset(fram, 0x00, sizeof fram);
    CHECK(settings_load(&s, rd) == SET_BLANK, "blank 00");
    CHECK(s.freq_hz == 774000u && s.mode == DM_AM, "defaults");
    settings_t d; settings_defaults(&d); t = d; settings_sanitize(&t);
    CHECK(memcmp(&d, &t, sizeof d) == 0, "defaults survive sanitize");

    s.freq_hz = 14074000u; s.mode = DM_USB; s.mem[3].used = 1; s.mem[3].freq_hz = 7074000u;
    strcpy(s.mycall, "VK3TR");
    CHECK(settings_save(&s, wr, rd), "save");
    CHECK(settings_load(&t, rd) == SET_LOADED && memcmp(&s, &t, sizeof s) == 0, "round trip");
    for (unsigned a = 0; a < SET_FRAM_ADDR; ++a) CHECK(fram[a] == 0, "wrote below the area at %u", a);

    fram[SET_FRAM_ADDR + 40] ^= 1;
    CHECK(settings_load(&t, rd) == SET_BAD_CRC && t.freq_hz == 774000u, "corrupt -> defaults");

    memset(fram, 0xff, sizeof fram); fram[SET_FRAM_ADDR + 700] = 0x12;     /* stock data there? */
    CHECK(settings_load(&t, rd) == SET_FOREIGN, "foreign data detected");

    s.mode = 99; s.volume = 200; s.zoom = 3; s.bw_lo[DM_USB] = 3000; s.bw_hi[DM_USB] = 100;
    settings_sanitize(&s);
    CHECK(s.mode == DM_AM && s.volume == 63 && s.zoom == 1 && s.bw_hi[DM_USB] > s.bw_lo[DM_USB], "sanitize");
    CHECK(settings_crc32("123456789", 9) == 0xCBF43926u, "crc32 check value");
    printf(fails ? "settings: FAILED\n" : "settings: OK\n");
    return fails;
}
