/* test_rds.c — the RDS group layer: the 1-bit repair of C and D blocks, and that text
 * from a repaired block is only used once confirmed, and the 4A clock time (ported from GALENA
 * SDR by Selenium2106).
 * Groups are built with rds_encode_block() and fed to the bit layer. */
#include "rds.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

#define PI_A 0x3A5C
#define PI_B 0x6201

/* push one group (blocks A..D; C may use the C' offset) */
static void group(rds_t *s, uint16_t pi, uint16_t b, uint16_t c, uint16_t d, int c_prime)
{
    const uint16_t data[4] = { pi, b, c, d };
    const int off[4] = { 0, 1, c_prime ? 3 : 2, 4 };
    for (int k = 0; k < 4; ++k) {
        uint32_t w = rds_encode_block(data[k], off[k]);
        for (int i = 25; i >= 0; --i) rds_push_bit(s, (int)((w >> i) & 1u));
    }
}

/* block B of a group: type, version, TP, PTY, 5 free bits */
static uint16_t blk_b(unsigned type, unsigned ver_b, unsigned low5)
{
    return (uint16_t)((type << 12) | (ver_b << 11) | (1u << 10) | (10u << 5) | (low5 & 0x1Fu));
}

int main(void)
{
    /* --- 4A clock time: MJD 45218 = 1982-09-06 (EN 50067 Annex G example), 17:30 UTC, local UTC-5 --- */
    {
        static rds_t s; rds_init(&s);
        for (int i = 0; i < 12; ++i) group(&s, PI_A, blk_b(0, 0, (unsigned)(i & 3)), 0xCDCD, 0x2020, 0);
        CHECK(rds_synced(&s) && !s.ct_valid, "synced, no clock time yet");
        const uint32_t mjd = 45218; const unsigned h = 17, m = 30, off = 10;
        uint16_t b = (uint16_t)(blk_b(4, 0, 0) | ((mjd >> 15) & 3u));
        uint16_t c = (uint16_t)(((mjd & 0x7FFFu) << 1) | (h >> 4));
        uint16_t d = (uint16_t)(((h & 15u) << 12) | (m << 6) | (1u << 5) | off);
        group(&s, PI_A, b, c, d, 0);
        CHECK(s.ct_valid && s.ct_mjd == 45218 && s.ct_h == 17 && s.ct_m == 30 && s.ct_off == -10,
              "clock time (%u mjd %ld %02u:%02u off %d)", s.ct_valid, (long)s.ct_mjd, s.ct_h, s.ct_m, s.ct_off);
        d = (uint16_t)(((h & 15u) << 12) | (m << 6) | 2u);                         /* UTC+1 */
        group(&s, PI_A, b, c, d, 0);
        CHECK(s.ct_off == 2 && s.ct_seq == 2, "positive offset, ct_seq counts (%d %lu)", s.ct_off, (unsigned long)s.ct_seq);
        s.ct_valid = 0;
        group(&s, PI_A, b, (uint16_t)(((mjd & 0x7FFFu) << 1) | 1u), (uint16_t)((9u << 12) | (m << 6)), 0);   /* hour 25 */
        CHECK(!s.ct_valid, "hour 25 rejected");
        group(&s, PI_A, b, c, d, 0);
        for (int i = 0; i < 4; ++i) group(&s, PI_B, blk_b(0, 0, (unsigned)i), 0xCDCD, 0x2020, 0);
        CHECK(s.pi == PI_B && !s.ct_valid, "a PI change clears the clock time");
        group(&s, PI_B, b, c, d, 0);
        rds_reset(&s);
        CHECK(!s.ct_valid, "rds_reset clears the clock time");
        CHECK(rds_ct_utc_ms(45218, 17, 30) == (4631LL * 86400 + 17 * 3600 + 30 * 60) * 1000, "rds_ct_utc_ms 1982-09-06 17:30");
        CHECK(rds_ct_utc_ms(40587, 0, 0) == 0, "MJD 40587 = 1970-01-01");
    }
    /* --- one wrong bit in the C / D blocks: repaired, and the text is only used once confirmed --- */
    {
        static rds_t t; rds_init(&t);
        static const char NAME[] = "TESTFM  ", RT[] = "Hello from the test station   ";
        unsigned rng = 12345u;
        #define RND() (rng = rng * 1664525u + 1013904223u, rng >> 8)
        #define SEND(pi, b, c, d, cp, errs) do { \
            const uint16_t data[4] = { (pi), (b), (c), (d) }; const int off[4] = { 0, 1, (cp) ? 3 : 2, 4 }; \
            for (int k_ = 0; k_ < 4; ++k_) { uint32_t w_ = rds_encode_block(data[k_], off[k_]); \
                if ((errs) && k_ >= 2 && RND() % 100 < 35) w_ ^= 1u << (RND() % 26); \
                for (int i_ = 25; i_ >= 0; --i_) rds_push_bit(&t, (int)((w_ >> i_) & 1u)); } } while (0)
        for (int i = 0; i < 12; ++i) SEND(PI_A, blk_b(0, 0, (unsigned)(i & 3)), 0xCDCD, 0x2020, 0, 0);
        int wrong = 0, got = 0;
        for (int n = 0; n < 400; ++n) {
            const unsigned seg = (unsigned)(n & 3);
            SEND(PI_A, blk_b(0, 0, seg), 0xCDCD, (uint16_t)((unsigned char)NAME[2 * seg] << 8 | (unsigned char)NAME[2 * seg + 1]), 0, 1);
            if (strncmp(rds_ps(&t), "        ", 8) != 0) { got = 1; if (strncmp(rds_ps(&t), NAME, 8) != 0) wrong++; }
            const unsigned rs = (unsigned)((n >> 2) & 15);
            if ((n & 3) == 3 && rs < 8) {
                const unsigned char *r = (const unsigned char *)RT + 4 * rs;
                SEND(PI_A, blk_b(2, 0, rs), (uint16_t)(r[0] << 8 | r[1]), (uint16_t)(r[2] << 8 | r[3]), 0, 1);
            }
        }
        CHECK(rds_synced(&t), "repair: still synced with 35%% of the C/D blocks hit");
        CHECK(got && wrong == 0, "repair: PS found, never wrong (%d wrong, got %d)", wrong, got);
        CHECK(t.blocks_fixed > 20, "repair: blocks repaired (%u)", (unsigned)t.blocks_fixed);
        CHECK(!strncmp(rds_ps(&t), NAME, 8), "repair: PS '%.8s'", rds_ps(&t));
        /* a block with 3 wrong bits must never be taken as good */
        rds_init(&t);
        for (int i = 0; i < 12; ++i) SEND(PI_A, blk_b(0, 0, (unsigned)(i & 3)), 0xCDCD, 0x2020, 0, 0);
        int wrong2 = 0; char last[9] = "";
        for (int n = 0; n < 2000; ++n) {
            const unsigned seg = (unsigned)(n & 3);
            const uint16_t d = (uint16_t)((unsigned char)NAME[2 * seg] << 8 | (unsigned char)NAME[2 * seg + 1]);
            const uint16_t data[4] = { PI_A, blk_b(0, 0, seg), 0xCDCD, d }; const int off[4] = { 0, 1, 2, 4 };
            for (int k = 0; k < 4; ++k) {
                uint32_t w = rds_encode_block(data[k], off[k]);
                if (k == 3 && RND() % 100 < 30) { for (int e = 0; e < 3; ++e) w ^= 1u << (RND() % 26); }
                for (int i = 25; i >= 0; --i) rds_push_bit(&t, (int)((w >> i) & 1u));
            }
            if (strncmp(rds_ps(&t), last, 8) != 0) {          /* count the times the PS changed to something wrong */
                memcpy(last, rds_ps(&t), 8); last[8] = 0;
                if (strncmp(last, "        ", 8) != 0 && strncmp(last, NAME, 8) != 0) wrong2++;
            }
        }
        CHECK(wrong2 <= 2, "repair: with 3-bit errors the PS rarely turns wrong (%d times in 2000 groups; only a 3-bit pattern that is itself a valid code word can)", wrong2);
        #undef SEND
        #undef RND
    }
    printf(fails ? "rds: FAILED\n" : "rds: OK\n");
    return fails;
}
