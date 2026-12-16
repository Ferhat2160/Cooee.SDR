/* test_qrcode.c — ui/qrcode.c against published values and a reader written here.
 *
 *   1. Reed-Solomon: "HELLO WORLD" as 1-M (the worked example in Thonky's QR tutorial):
 *      16 data codewords -> 10 EC codewords 196 35 39 119 235 215 231 226 93 23.
 *   2. Format information: the standard's table of the 15-bit strings for levels L and M.
 *   3. Symbols: finder, timing and dark modules where the standard puts them; both
 *      copies of the format information agree; then a reader written from the standard
 *      here (not using qrcode.c's tables) unmasks, collects the codewords in the zigzag
 *      order, checks the error-correction codewords and decodes the byte-mode text.
 *   writes host/qr_<n>.pgm of each symbol (with the quiet zone) to look at or scan. */
#include "../ui/qrcode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static int n;
static uint8_t M[QR_MAX_SIZE * QR_MAX_SIZE];
static int at(int r, int c) { return M[r * n + c]; }

static int is_function(int r, int c, int ver)
{
    if (r < 9 && c < 9) return 1;                       /* top-left finder, separator, format */
    if (r < 9 && c >= n - 8) return 1;                  /* top-right finder, separator, format row */
    if (r >= n - 8 && c < 9) return 1;                  /* bottom-left finder, separator, format col, dark */
    if (r == 6 || c == 6) return 1;                     /* timing */
    if (ver >= 2 && r >= n - 9 && r <= n - 5 && c >= n - 9 && c <= n - 5) return 1;   /* alignment */
    return 0;
}

static int decode(char *out, int ver)
{
    /* format: copy 1 read from its standard positions, MSB first along row 8 from col 0 */
    int f1 = 0, f2 = 0;
    const int r1[15] = { 8, 8, 8, 8, 8, 8, 8, 8, 7, 5, 4, 3, 2, 1, 0 };
    const int c1[15] = { 0, 1, 2, 3, 4, 5, 7, 8, 8, 8, 8, 8, 8, 8, 8 };
    for (int i = 0; i < 15; ++i) f1 = f1 << 1 | at(r1[i], c1[i]);
    for (int i = 0; i < 7; ++i) f2 = f2 << 1 | at(n - 1 - i, 8);          /* bits 14..8 up from the bottom */
    for (int i = 0; i < 8; ++i) f2 = f2 << 1 | at(8, n - 8 + i);          /* bits 7..0 along row 8 */
    CHECK(f1 == f2, "format copies differ %04x %04x", f1, f2);
    int fmt = f1 ^ 0x5412, ecl = fmt >> 13, mask = (fmt >> 10) & 7;
    CHECK(ecl == 0, "level M (format %04x)", f1);
    /* the 10 BCH bits */
    int r = fmt >> 10;
    for (int i = 0; i < 10; ++i) r = (r << 1) ^ ((r >> 9) & 1 ? 0x537 : 0);
    CHECK((r & 0x3FF) == (fmt & 0x3FF), "format BCH");
    /* codewords: two-column strips from the right, up then down, column 6 skipped */
    uint8_t cw[80] = { 0 };
    int bit = 0;
    for (int right = n - 1; right > 0; right -= 2) {
        if (right == 6) right = 5;
        int upward = ((n - 1 - right) / 2) % 2 == 0;   /* the first strip goes up */
        if (right < 6) upward = ((n - 1 - (right + 1)) / 2) % 2 == 0;
        for (int v = 0; v < n; ++v) {
            int rr = upward ? n - 1 - v : v;
            for (int j = 0; j < 2; ++j) {
                int cc = right - j;
                if (is_function(rr, cc, ver)) continue;
                int m;
                switch (mask) {
                case 0: m = (rr + cc) % 2 == 0; break;
                case 1: m = rr % 2 == 0; break;
                case 2: m = cc % 3 == 0; break;
                case 3: m = (rr + cc) % 3 == 0; break;
                case 4: m = (rr / 2 + cc / 3) % 2 == 0; break;
                case 5: m = (rr * cc) % 2 + (rr * cc) % 3 == 0; break;
                case 6: m = ((rr * cc) % 2 + (rr * cc) % 3) % 2 == 0; break;
                default: m = ((rr + cc) % 2 + (rr * cc) % 3) % 2 == 0; break;
                }
                if (bit < 80 * 8 && (at(rr, cc) ^ m)) cw[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7));
                ++bit;
            }
        }
    }
    static const int ND[4] = { 0, 16, 28, 44 }, NE[4] = { 0, 10, 16, 26 };
    int nd = ND[ver], ne = NE[ver];
    CHECK(bit / 8 >= nd + ne, "codeword count %d", bit / 8);
    uint8_t e[32];
    qr_rs_ecc(cw, nd, e, ne);
    CHECK(!memcmp(e, cw + nd, (size_t)ne), "error-correction codewords");
    /* byte mode */
    CHECK(cw[0] >> 4 == 4, "byte mode");
    int len = (cw[0] & 15) << 4 | cw[1] >> 4;
    for (int i = 0; i < len; ++i) out[i] = (char)((cw[1 + i] & 15) << 4 | cw[2 + i] >> 4);
    out[len] = 0;
    return mask;
}

static void pgm(const char *name)
{
    FILE *f = fopen(name, "wb");
    int q = 4, s = 8, w = (n + 2 * q) * s;
    fprintf(f, "P5\n%d %d\n255\n", w, w);
    for (int y = 0; y < w; ++y)
        for (int x = 0; x < w; ++x) {
            int r = y / s - q, c = x / s - q;
            fputc(r >= 0 && r < n && c >= 0 && c < n && at(r, c) ? 0 : 255, f);
        }
    fclose(f);
}

int main(void)
{
    /* 1. RS */
    const uint8_t hw[16] = { 32, 91, 11, 120, 209, 114, 220, 77, 67, 64, 236, 17, 236, 17, 236, 17 };
    const uint8_t he[10] = { 196, 35, 39, 119, 235, 215, 231, 226, 93, 23 };
    uint8_t e[10]; qr_rs_ecc(hw, 16, e, 10);
    CHECK(!memcmp(e, he, 10), "RS: HELLO WORLD 1-M error-correction codewords");

    /* 2. format strings (L = 01, M = 00), masks 0..7 */
    static const char *const FL[8] = { "111011111000100", "111001011110011", "111110110101010", "111100010011101",
                                       "110011000101111", "110001100011000", "110110001000001", "110100101110110" };
    static const char *const FM[8] = { "101010000010010", "101000100100101", "101111001111100", "101101101001011",
                                       "100010111111001", "100000011001110", "100111110010111", "100101010100000" };
    for (int k = 0; k < 8; ++k) {
        CHECK(qr_format_bits(1, k) == strtol(FL[k], NULL, 2), "format L mask %d", k);
        CHECK(qr_format_bits(0, k) == strtol(FM[k], NULL, 2), "format M mask %d", k);
    }

    /* 3. symbols */
    static const char *const T[] = { "geo:-37.81234,144.96321", "geo:47.16870,9.11166", "geo:-89.12345,-179.12345",
                                     "geo:0.00000,0.00000", "HELLO WORLD", "geo:-34.72076,138.69279,84", "https://example.org/a/b/c/d" };
    for (unsigned t = 0; t < sizeof T / sizeof T[0]; ++t) {
        int ver = qr_encode(T[t], M, &n);
        CHECK(ver >= 1 && n == 17 + 4 * ver, "'%s': version %d size %d", T[t], ver, n);
        if (!ver) continue;
        /* finders: dark ring, light ring, dark 3x3 centre; separators light */
        const int fr[3] = { 0, 0, n - 7 }, fc[3] = { 0, n - 7, 0 };
        for (int k = 0; k < 3; ++k)
            for (int dr = -1; dr <= 7; ++dr)
                for (int dc = -1; dc <= 7; ++dc) {
                    int r = fr[k] + dr, c = fc[k] + dc;
                    if (r < 0 || c < 0 || r >= n || c >= n) continue;
                    int d1 = dr < 3 ? 3 - dr : dr - 3, d2 = dc < 3 ? 3 - dc : dc - 3, d = d1 > d2 ? d1 : d2;
                    int want = d == 4 ? 0 : d == 2 ? 0 : 1;
                    if (at(r, c) != want) { CHECK(0, "'%s': finder %d at %d,%d", T[t], k, r, c); dr = 99; break; }
                }
        for (int i = 8; i < n - 8; ++i)
            if (at(6, i) != (i % 2 == 0) || at(i, 6) != (i % 2 == 0)) { CHECK(0, "'%s': timing at %d", T[t], i); break; }
        CHECK(at(n - 8, 8) == 1, "'%s': dark module", T[t]);
        char got[64];
        int mask = decode(got, ver);
        CHECK(!strcmp(got, T[t]), "'%s': read back '%s'", T[t], got);
        printf("  %-30s version %d (%d x %d), mask %d, read back %s\n", T[t], ver, n, n, mask, strcmp(got, T[t]) ? "WRONG" : "ok");
        char name[32]; snprintf(name, sizeof name, "qr_%u.pgm", t); pgm(name);
    }
    int big = qr_encode("0123456789012345678901234567890123456789012", M, &n);
    CHECK(big == 0, "43 bytes: too long for version 3-M");

    printf("qrcode: %s\n", fails ? "FAILED" : "OK");
    return fails != 0;
}
