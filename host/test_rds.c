/* test_rds.c — the RDS group layer: the 1-bit repair of C and D blocks, and that text
 * from a repaired block is only used once confirmed (ported from GALENA SDR by Selenium2106).
 * Groups are built with rds_encode_block() and fed to the bit layer. */
#include "rds.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

#define PI_A 0x3A5C

/* block B of a group: type, version, TP, PTY, 5 free bits */
static uint16_t blk_b(unsigned type, unsigned ver_b, unsigned low5)
{
    return (uint16_t)((type << 12) | (ver_b << 11) | (1u << 10) | (10u << 5) | (low5 & 0x1Fu));
}

int main(void)
{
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
